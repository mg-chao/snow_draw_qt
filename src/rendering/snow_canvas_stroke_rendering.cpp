#include "snow_canvas_stroke_rendering.h"

#include "snow_canvas_display_item.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_type_conversions.h"
#include "snow_draw_qt/snow_canvas_path_geometry.h"

#include <QLineF>
#include <QPainterPathStroker>
#include <QPen>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace snow_canvas_stroke_rendering {
namespace {

thread_local Diagnostics diagnostics;
constexpr double kPi = 3.14159265358979323846;

std::uint64_t append(std::uint64_t hash, std::uint64_t value) {
    return hash ^ (value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2));
}

std::uint64_t appendDouble(std::uint64_t hash, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return append(hash, bits);
}

// Integer hashing gives stable independent samples, including seed zero. There
// is no frame-global PRNG state and no dependency on draw order or clipping.
double sample(std::uint32_t seed, std::uint32_t index) {
    std::uint32_t value = seed + 0x9e3779b9U * (index + 1U);
    value = (value ^ (value >> 16U)) * 0x85ebca6bU;
    value = (value ^ (value >> 13U)) * 0xc2b2ae35U;
    value ^= value >> 16U;
    return static_cast<double>(value) / 2147483647.5 - 1.0;
}

QPointF normal(const QPointF& delta) {
    const double length = std::hypot(delta.x(), delta.y());
    return length > 1e-9 ? QPointF(-delta.y() / length, delta.x() / length) : QPointF(0, 1);
}

struct Options {
    SnowStrokeRenderingStyle style = SNOW_STROKE_RENDERING_STYLE_ARCHITECT;
    SnowStrokeStyle pattern = SNOW_STROKE_STYLE_SOLID;
    std::uint32_t seed = 0;
    double width = 0;
    double smallAxis = std::numeric_limits<double>::infinity();
    double roughnessCap = -1;
    bool shapePattern = false;
    bool preserveVertices = true;
    bool ellipse = false;
    double ellipseAngle = 0;
    snow_canvas_render_geometry::ShaftEnds ends{};
};

double excursion(const Options& options, double scale) {
    double amount = snow_stroke_rendering_outset(options.style, std::min(scale, options.smallAxis));
    const double roughness = options.style == SNOW_STROKE_RENDERING_STYLE_CARTOONIST ? 2.0 : 1.0;
    if (options.roughnessCap >= 0)
        amount *= std::min(roughness, options.roughnessCap) / roughness;
    return amount;
}

QPainterPath variedEllipse(const QPainterPath& source, const Options& options, int pass) {
    const QRectF rect = source.boundingRect();
    const double rx = rect.width() / 2;
    const double ry = rect.height() / 2;
    if (!(rx > 0) || !(ry > 0))
        return source;
    const double limit = excursion(options, std::min(rx, ry) * 2);
    const double amplitude = limit * (pass == 0 ? 0.6 : 0.3);
    const std::uint32_t seed = options.seed ^ (pass == 0 ? 0x7f4a7c15U : 0x94d049bbU);
    const double wave2 = 0.55 * sample(seed, 0);
    const double wave3 = 0.3 * sample(seed, 1);
    const double wave1 = 0.15 * sample(seed, 2);
    const auto displacement = [&](const QPointF& point) {
        const double x = (point.x() - rect.center().x()) / rx;
        const double y = (point.y() - rect.center().y()) / ry;
        const double angle = std::atan2(y, x) - options.ellipseAngle;
        const double variation =
            wave2 * std::sin(2 * angle) + wave3 * std::cos(3 * angle) + wave1 * std::sin(angle);
        const QPointF gradient(x / rx, y / ry);
        const double length = std::hypot(gradient.x(), gradient.y());
        return length > 1e-12 ? gradient * (amplitude * variation / length) : QPointF();
    };
    // Differentiate the field along each endpoint tangent. Adjacent pieces
    // share these derivatives, retaining C1 continuity. Control offsets also
    // obey the excursion bound for very eccentric or tiny ellipses.
    const auto controlDisplacement = [&](const QPointF& point, const QPointF& tangent) {
        constexpr double step = 0.0001;
        const QPointF anchor = displacement(point);
        QPointF derivative =
            (displacement(point + tangent * step) - displacement(point - tangent * step)) /
            (2 * step);
        const double a = QPointF::dotProduct(derivative, derivative);
        const double b = 2 * std::abs(QPointF::dotProduct(anchor, derivative));
        const double c = QPointF::dotProduct(anchor, anchor) - limit * limit;
        if (a + b + c > 0 && a > 1e-24) {
            // Use the same bound for anchor +/- derivative so opposite
            // controls at a shared endpoint retain a common tangent.
            const double denominator = b + std::sqrt(std::max(0.0, b * b - 4 * a * c));
            derivative *= denominator > 0 ? std::clamp(-2 * c / denominator, 0.0, 1.0) : 0;
        }
        return anchor + derivative;
    };
    using Cubic = std::array<QPointF, 4>;
    const auto split = [](const Cubic& c, double t) {
        const QPointF a = c[0] + (c[1] - c[0]) * t;
        const QPointF b = c[1] + (c[2] - c[1]) * t;
        const QPointF d = c[2] + (c[3] - c[2]) * t;
        const QPointF e = a + (b - a) * t;
        const QPointF f = b + (d - b) * t;
        const QPointF m = e + (f - e) * t;
        return std::array<Cubic, 2>{{{{c[0], a, e, m}}, {{m, f, d, c[3]}}}};
    };
    QPainterPath path;
    QPointF at;
    for (int i = 0; i < source.elementCount(); ++i) {
        const auto element = source.elementAt(i);
        if (element.isMoveTo()) {
            at = QPointF(element.x, element.y);
            path.moveTo(at + displacement(at));
            continue;
        }
        if (element.type != QPainterPath::CurveToElement || i + 2 >= source.elementCount())
            continue;
        const auto c2 = source.elementAt(i + 1);
        const auto end = source.elementAt(i + 2);
        const Cubic cubic{
            {at, QPointF(element.x, element.y), QPointF(c2.x, c2.y), QPointF(end.x, end.y)}};
        const auto firstSplit = split(cubic, 1.0 / 3.0);
        const auto secondSplit = split(firstSplit[1], 0.5);
        for (const Cubic& piece : {firstSplit[0], secondSplit[0], secondSplit[1]}) {
            path.cubicTo(piece[1] + controlDisplacement(piece[0], piece[1] - piece[0]),
                         piece[2] + controlDisplacement(piece[3], piece[2] - piece[3]),
                         piece[3] + displacement(piece[3]));
        }
        at = cubic[3];
        i += 2;
    }
    path.closeSubpath();
    return path;
}

// Each base segment stays one cubic. Its control polygon is bounded by the
// central excursion contract, so generation is independent of image size/DPR.
QPainterPath variedPath(const QPainterPath& source, const Options& options, int pass) {
    QPainterPath result;
    result.setFillRule(Qt::WindingFill);
    QPointF at;
    QPointF originalAt;
    QPointF originalStart;
    QPointF start;
    std::uint32_t segment = 0;
    const std::uint32_t seed = options.seed ^ (pass == 0 ? 0x68bc21ebU : 0x02e5be93U);
    const double passGain = pass == 0 ? 0.98 : 0.5;
    const auto displacedVertex = [&](const QPointF& p, const QPointF& delta, double scale,
                                     std::uint32_t index) {
        if (options.preserveVertices)
            return p;
        return p + normal(delta) * (excursion(options, scale) * 0.22 * sample(seed, index));
    };
    for (int i = 0; i < source.elementCount(); ++i) {
        const auto e = source.elementAt(i);
        const QPointF p(e.x, e.y);
        if (e.isMoveTo()) {
            originalAt = originalStart = p;
            QPointF delta(1, 0);
            if (i + 1 < source.elementCount()) {
                const auto next = source.elementAt(i + 1);
                delta = QPointF(next.x, next.y) - p;
            }
            at = start = displacedVertex(p, delta, QLineF(QPointF(), delta).length(), segment * 8);
            result.moveTo(at);
            continue;
        }
        QPointF end = p;
        QPointF control1;
        QPointF control2;
        const bool cubic = e.type == QPainterPath::CurveToElement && i + 2 < source.elementCount();
        if (cubic) {
            const auto c2 = source.elementAt(i + 1);
            const auto e2 = source.elementAt(i + 2);
            control1 = p;
            control2 = QPointF(c2.x, c2.y);
            end = QPointF(e2.x, e2.y);
            i += 2;
        } else if (!e.isLineTo()) {
            continue;
        }
        const QPointF delta = end - originalAt;
        const double span = std::max({QLineF(originalAt, end).length(),
                                      cubic ? QLineF(originalAt, control1).length() : 0.0,
                                      cubic ? QLineF(originalAt, control2).length() : 0.0});
        if (span <= 1e-9) {
            originalAt = end;
            continue;
        }
        const QPointF n = normal(delta);
        const double amplitude = excursion(options, span) * passGain;
        const double bendSample = sample(options.seed ^ 0x632be59bU, segment * 8 + 5);
        const double bend = std::copysign(0.88 + 0.04 * std::abs(bendSample), bendSample) *
                            (pass == 0 ? 1 : -1) * (cubic ? 0.65 : 1.0);
        const auto jitter = [&](std::uint32_t index) {
            return n * (amplitude * (bend + 0.06 * sample(seed, index)));
        };
        if (!cubic) {
            control1 = originalAt + delta * (0.28 + 0.04 * sample(seed, segment * 8 + 1));
            control2 = originalAt + delta * (0.71 + 0.04 * sample(seed, segment * 8 + 2));
        }
        const bool closes = QLineF(end, originalStart).length() < 1e-8;
        const QPointF variedEnd =
            closes ? start : displacedVertex(end, delta, span, (segment + 1) * 8);
        // Two independently bowed traces meet at shared vertices. Continuous
        // rounded contours and arrow endpoints retain their exact joins.
        result.cubicTo(control1 + jitter(segment * 8 + 3), control2 + jitter(segment * 8 + 4),
                       variedEnd);
        at = variedEnd;
        originalAt = end;
        if (closes)
            result.closeSubpath();
        ++segment;
    }
    return result;
}

void mergeCoverage(QPainterPath& destination, const QPainterPath& coverage) {
    if (coverage.isEmpty())
        return;
    if (destination.isEmpty()) {
        destination = coverage;
    } else {
        destination = destination.united(coverage);
        ++diagnostics.coverageUnions;
    }
    destination.setFillRule(Qt::WindingFill);
}

template <typename Stroke> void configureShapeStroke(Stroke& stroke, SnowStrokeStyle style) {
    stroke.setCapStyle(style == SNOW_STROKE_STYLE_DASHED || style == SNOW_STROKE_STYLE_DOTTED
                           ? Qt::RoundCap
                           : Qt::FlatCap);
    if (style == SNOW_STROKE_STYLE_DASHED)
        stroke.setDashPattern(QVector<qreal>{4.0, 4.0});
    else if (style == SNOW_STROKE_STYLE_DOTTED)
        stroke.setDashPattern(QVector<qreal>{0.01, 3.0});
}

// Add only the outward half of a round cap. A full disk can protrude past
// the other end of a short dash. If the shoulder falls in the gap, stop the
// arc at the shoulder and join its two sides with a straight chord.
void addShaftCap(QPainterPath& ink, const QPainterPath& mark, bool start, double radius,
                 double clearance) {
    if (clearance <= 0)
        return;
    const QPointF center = start ? QPointF(mark.elementAt(0)) : mark.currentPosition();
    const double angle = mark.angleAtPercent(start ? 0 : 1) + (start ? 180 : 0);
    const QRectF circle(center - QPointF(radius, radius), QSizeF(2 * radius, 2 * radius));
    ink.arcMoveTo(circle, angle + 90);
    if (clearance >= radius) {
        ink.arcTo(circle, angle + 90, -180);
    } else {
        const double cut = std::acos(clearance / radius) * 180 / kPi;
        ink.arcTo(circle, angle + 90, cut - 90);
        ink.arcTo(circle, angle - cut, cut - 90);
    }
    ink.closeSubpath();
}

// A pen's cap style applies to every dash. Isolate only the marks that meet a
// flat shoulder, leaving Qt to stroke the intervening pattern with round caps.
QPainterPath strokeWithFlatEnds(QPainterPath path, QPainterPathStroker& pattern,
                                const snow_canvas_render_geometry::ShaftEnds& ends) {
    const double width = pattern.width();
    const double radius = width * 0.5;
    QPainterPathStroker solid;
    solid.setWidth(width);
    solid.setJoinStyle(pattern.joinStyle());
    solid.setCapStyle(Qt::FlatCap);
    QPainterPath ink;
    ink.setFillRule(Qt::WindingFill);
    const auto terminal = [&](const QPainterPath& mark, double before, double after) {
        if (mark.isEmpty())
            return;
        ink.addPath(solid.createStroke(mark));
        addShaftCap(ink, mark, true, radius, ends.flatStart ? before : radius);
        addShaftCap(ink, mark, false, radius, ends.flatEnd ? after : radius);
    };
    const auto dash = pattern.dashPattern();
    if (dash.isEmpty()) {
        terminal(path, 0, 0);
        return ink;
    }

    // Arrow patterns consist of a single mark and gap, in pen widths.
    Q_ASSERT(dash.size() == 2);
    const double mark = dash[0] * width;
    const double gap = dash[1] * width;
    const double period = mark + gap;
    path.setCachingEnabled(true);
    const double length = path.length();
    if (!(length > 0))
        return ink;
    // The phase is measured from the start of the current dash cycle. The
    // first visible mark may have begun before the shaft was trimmed.
    const double startPhase = std::fmod(pattern.dashOffset() * width, period);
    const double endPhase = std::fmod(startPhase + length, period);
    const double firstOrigin = startPhase < mark ? -startPhase : period - startPhase;
    const double lastOrigin = length - endPhase;
    const auto addMark = [&](double origin) {
        const double from = std::max(0.0, origin);
        const double to = std::min(length, origin + mark);
        if (from < to)
            terminal(path.trimmed(from / length, to / length), from, length - to);
    };
    // Split inside gaps so rounding at a dash boundary cannot add an extra cap.
    double middleStart = 0, middleEnd = length;
    if (ends.flatStart && firstOrigin < radius) {
        addMark(firstOrigin);
        middleStart = firstOrigin + mark + gap * 0.5;
    }
    // Both shoulders can fall on the same mark. Emit it just once.
    if (ends.flatEnd && endPhase > 0 && endPhase < mark + radius &&
        lastOrigin + mark > middleStart) {
        addMark(lastOrigin);
        middleEnd = lastOrigin - gap * 0.5;
    }
    if (middleStart < middleEnd) {
        pattern.setDashOffset((startPhase + middleStart) / width);
        ink.addPath(pattern.createStroke(path.trimmed(middleStart / length, middleEnd / length)));
    }
    return ink;
}

void addStroke(Cache& cache, const QPainterPath& source, const Options& options) {
    if (source.isEmpty() || !(options.width > 0) || !std::isfinite(options.width))
        return;
    QPainterPathStroker stroker;
    stroker.setWidth(options.width);
    stroker.setJoinStyle(Qt::RoundJoin);
    if (options.shapePattern) {
        configureShapeStroke(stroker, options.pattern);
    } else {
        stroker.setCapStyle(Qt::RoundCap);
        if (options.pattern == SNOW_STROKE_STYLE_DASHED)
            stroker.setDashPattern(Qt::DashLine);
        else if (options.pattern == SNOW_STROKE_STYLE_DOTTED)
            stroker.setDashPattern(Qt::DotLine);
    }
    if (options.pattern != SNOW_STROKE_STYLE_SOLID && options.ends.startTrim != 0)
        options.ends.applyDashOffset(stroker, options.width);
    const int passes = options.pattern == SNOW_STROKE_STYLE_SOLID &&
                               options.style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT
                           ? 2
                           : 1;
    for (int pass = 0; pass < passes; ++pass) {
        const QPainterPath path = options.style == SNOW_STROKE_RENDERING_STYLE_ARCHITECT ? source
                                  : options.ellipse ? variedEllipse(source, options, pass)
                                                    : variedPath(source, options, pass);
        const QPainterPath coverage = options.ends.flatStart || options.ends.flatEnd
                                          ? strokeWithFlatEnds(path, stroker, options.ends)
                                          : stroker.createStroke(path);
        if (cache.strokeCoverageOnly) {
            // Qt's stroker normalizes outer/inner winding. Appending those
            // contours gives union coverage in one fill without the costly
            // flattening and polygon clipping of a boolean path union.
            cache.ink.addPath(coverage);
            cache.ink.setFillRule(Qt::WindingFill);
        } else {
            mergeCoverage(cache.ink, coverage);
        }
        ++diagnostics.strokeBuilds;
    }
}

QPainterPath rectanglePath(double width, double height, const SnowCornerRadii& radii,
                           SnowDisplayRectShape shape) {
    const QRectF rect(-width / 2, -height / 2, width, height);
    QPainterPath path;
    if (shape == SNOW_DISPLAY_RECT_SHAPE_ELLIPSE)
        path.addEllipse(rect);
    else if (shape == SNOW_DISPLAY_RECT_SHAPE_DIAMOND)
        path = snow_canvas_render_geometry::roundedDiamondPath(rect, radii);
    else
        path = snow_canvas_render_geometry::roundedRectPath(
            rect, snow_canvas_render_geometry::toViewCornerRadii(radii, 1, rect));
    return path;
}

template <typename Item>
std::uint64_t geometryKey(const Item& item, bool rectangle, SnowStrokeStyle pattern,
                          std::uint64_t revision, SnowDisplayRectShape shape) {
    std::uint64_t hash = append(0x8cb92baa9d28ab3bULL, item.stroke_rendering_seed);
    for (double value : {item.width, item.height, item.stroke_width, item.corner_radii.top_left,
                         item.corner_radii.top_right, item.corner_radii.bottom_right,
                         item.corner_radii.bottom_left})
        hash = appendDouble(hash, value);
    hash = append(hash, static_cast<std::uint64_t>(item.stroke_rendering_style));
    hash = append(hash, static_cast<std::uint64_t>(pattern));
    hash = append(hash, static_cast<std::uint64_t>(shape));
    hash = append(hash, static_cast<std::uint64_t>(item.kind));
    hash = append(hash, rectangle);
    if (!rectangle) {
        for (double value : {item.center_x, item.center_y, item.rotation, item.arrow_ratio,
                             item.arrow_outline_width})
            hash = appendDouble(hash, value);
        hash = append(hash, revision);
        hash = append(hash, static_cast<std::uint64_t>(item.arrow_type));
        hash = append(hash, static_cast<std::uint64_t>(item.arrow_shaft_type));
        hash = append(hash, static_cast<std::uint64_t>(item.arrow_start_head));
        hash = append(hash, static_cast<std::uint64_t>(item.arrow_end_head));
    }
    return hash;
}

void addHead(Cache& cache, const SnowArrowheadPrimitive& primitive, const QTransform& toLocal,
             Options options) {
    QPainterPath path;
    options.ends = {};
    if (primitive.kind == SNOW_ARROWHEAD_PRIMITIVE_CIRCLE) {
        if (!(primitive.diameter > 0))
            return;
        path.addEllipse(QRectF(primitive.center.x - primitive.diameter / 2,
                               primitive.center.y - primitive.diameter / 2, primitive.diameter,
                               primitive.diameter));
        options.smallAxis = primitive.diameter;
        options.ellipse = true;
    } else {
        const auto count =
            std::min<std::uint32_t>(primitive.point_count, SNOW_ARROWHEAD_PRIMITIVE_POINT_CAPACITY);
        if (count < 2)
            return;
        path.moveTo(primitive.points[0].x, primitive.points[0].y);
        for (std::uint32_t i = 1; i < count; ++i)
            path.lineTo(primitive.points[i].x, primitive.points[i].y);
        if (primitive.kind == SNOW_ARROWHEAD_PRIMITIVE_POLYGON)
            path.closeSubpath();
    }
    path = toLocal.map(path);
    options.preserveVertices = true;
    options.roughnessCap = primitive.roughness_cap;
    if (primitive.dash_mode == SNOW_ARROWHEAD_DASH_SOLID)
        options.pattern = SNOW_STROKE_STYLE_SOLID;
    else if (primitive.dash_mode == SNOW_ARROWHEAD_DASH_DOTTED_CAP)
        options.pattern = SNOW_STROKE_STYLE_DOTTED;
    if (primitive.kind != SNOW_ARROWHEAD_PRIMITIVE_LINE) {
        if (primitive.fill_mode == SNOW_ARROWHEAD_FILL_BACKGROUND) {
            mergeCoverage(cache.backgroundHeads, path);
            if (!cache.ink.isEmpty()) {
                cache.ink = cache.ink.subtracted(path);
                cache.strokeCoverageOnly = false;
                ++diagnostics.coverageUnions;
            }
        } else {
            mergeCoverage(cache.ink, path);
            cache.strokeCoverageOnly = false;
            if (snow_canvas_render_geometry::isFillOnlyPolygon(primitive))
                return;
        }
    }
    addStroke(cache, path, options);
}

// Tapered shafts are a single filled ribbon. Apply a smooth displacement field
// to both edges, keeping the tips and head/neck vertices coherent. This avoids
// a doubled silhouette and keeps arbitrarily dense contour samples smooth.
QPainterPath variedRibbon(const QPainterPath& source, const Options& options, const QPointF& first,
                          const QPointF& last, const QPointF& firstTangent) {
    QPointF axis = last - first;
    double length = QLineF(first, last).length();
    double extent = 0;
    for (int i = 0; i < source.elementCount(); ++i) {
        const auto e = source.elementAt(i);
        extent = std::max(extent, QLineF(first, QPointF(e.x, e.y)).length());
    }
    const bool loop = length < extent * 0.05;
    if (loop && extent > 1e-6) {
        axis = firstTangent;
        if (std::hypot(axis.x(), axis.y()) <= 1e-6) {
            for (int i = 0; i < source.elementCount(); ++i) {
                const auto e = source.elementAt(i);
                axis = QPointF(e.x, e.y) - first;
                if (std::hypot(axis.x(), axis.y()) > 1e-6)
                    break;
            }
        }
        const double tangentLength = std::hypot(axis.x(), axis.y());
        if (tangentLength <= 1e-6)
            return source;
        axis /= tangentLength;
        length = 0;
        for (int i = 0; i < source.elementCount(); ++i) {
            const auto e = source.elementAt(i);
            length =
                std::max(length, std::abs(QPointF::dotProduct(QPointF(e.x, e.y) - first, axis)));
        }
        axis *= length;
    }
    if (length < 1e-6)
        return source;
    const QPointF tangent = axis / length;
    const QPointF n = normal(axis);
    const double amount = excursion(options, length) * 0.85;
    QPainterPath result = source;
    for (int i = 0; i < source.elementCount(); ++i) {
        const auto e = source.elementAt(i);
        const QPointF p(e.x, e.y);
        const QPointF relative = p - first;
        const double along = QPointF::dotProduct(relative, tangent) / length;
        const double t = std::clamp(loop ? std::abs(along) : along, 0.0, 1.0);
        // The first/last 20% includes the joined head and neck. The envelope
        // and its derivative vanish there, preserving all shared vertices.
        const double u = std::clamp((t - 0.2) / 0.6, 0.0, 1.0);
        const double envelope = std::sin(kPi * u);
        const double offset =
            amount * envelope * envelope *
            (0.7 * sample(options.seed, 0) + 0.3 * sample(options.seed, 1) * std::sin(2 * kPi * u));
        const QPointF moved = p + n * offset;
        result.setElementPositionAt(i, moved.x(), moved.y());
    }
    result.setFillRule(Qt::WindingFill);
    return result;
}

template <typename Item> void buildArrow(Cache& cache, const Item& item, QPainterPath path) {
    const QTransform toLocal =
        localToCanvas(item.center_x, item.center_y, item.rotation).inverted();
    path = toLocal.map(path);
    Options options{item.stroke_rendering_style, item.arrow_stroke_style,
                    item.stroke_rendering_seed, item.stroke_width};
    options.ends = snow_canvas_render_geometry::shaftEnds(item.arrowhead_primitives,
                                                          item.arrowhead_primitive_count);
    const bool tapered = item.arrow_shaft_type == SNOW_ARROW_SHAFT_TYPE_TAPERED;
    if (tapered) {
        QPointF first;
        QPointF last;
        QPointF firstTangent;
        if (item.arrow_points != nullptr && item.arrow_point_count >= 2) {
            first = toLocal.map(QPointF(item.arrow_points[0].x, item.arrow_points[0].y));
            const auto& endpoint = item.arrow_points[item.arrow_point_count - 1];
            last = toLocal.map(QPointF(endpoint.x, endpoint.y));
            for (std::uint32_t i = 1; i < item.arrow_point_count; ++i) {
                const auto& point = item.arrow_points[i];
                firstTangent = toLocal.map(QPointF(point.x, point.y)) - first;
                if (std::hypot(firstTangent.x(), firstTangent.y()) > 1e-6)
                    break;
            }
        }
        const QPainterPath ribbon = variedRibbon(path, options, first, last, firstTangent);
        const auto destination = item.arrow_end_head == SNOW_ARROWHEAD_NONE ? item.arrow_start_head
                                                                            : item.arrow_end_head;
        if (destination == SNOW_ARROWHEAD_TRIANGLE_OUTLINE) {
            // A hollow ribbon has one outline, using the same coherent field.
            options.style = SNOW_STROKE_RENDERING_STYLE_ARCHITECT;
            options.roughnessCap = 0;
            addStroke(cache, ribbon, options);
            if (options.pattern != SNOW_STROKE_STYLE_SOLID) {
                const QPointF tip = item.arrow_end_head == SNOW_ARROWHEAD_NONE ? first : last;
                for (int i = 1; i + 1 < ribbon.elementCount(); ++i) {
                    const auto p = ribbon.elementAt(i);
                    if (QLineF(QPointF(p.x, p.y), tip).length() > 1e-8)
                        continue;
                    const auto before = ribbon.elementAt(i - 1);
                    const auto after = ribbon.elementAt(i + 1);
                    QPainterPath headEdges;
                    headEdges.moveTo(before.x, before.y);
                    headEdges.lineTo(tip);
                    headEdges.lineTo(after.x, after.y);
                    options.pattern = SNOW_STROKE_STYLE_SOLID;
                    addStroke(cache, headEdges, options);
                    break;
                }
            }
        } else {
            mergeCoverage(cache.ink, ribbon);
            cache.strokeCoverageOnly = false;
        }
    } else {
        const bool closed =
            path.elementCount() > 2 &&
            QLineF(path.currentPosition(), QPointF(path.elementAt(0).x, path.elementAt(0).y))
                    .length() < 1e-8;
        if (closed) {
            cache.originalFill = path;
            cache.originalFill.closeSubpath();
        }
        addStroke(cache, path, options);
    }
    const auto count =
        std::min<std::uint32_t>(item.arrowhead_primitive_count, SNOW_ARROWHEAD_PRIMITIVE_CAPACITY);
    if (!item.arrowhead_primitives || !count)
        return;
    // Finish stroked decorations before adding filled contours. This makes the
    // result independent of whether a filled head is at the start or the end.
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& head = item.arrowhead_primitives[i];
        if (head.kind == SNOW_ARROWHEAD_PRIMITIVE_CONTOUR)
            continue;
        options.seed = item.stroke_rendering_seed ^ (0x517cc1b7U * (i + 1));
        if (head.kind == SNOW_ARROWHEAD_PRIMITIVE_CIRCLE && !path.isEmpty()) {
            const auto center = toLocal.map(QPointF(head.center.x, head.center.y));
            const bool atStart = QLineF(center, QPointF(path.elementAt(0))).length() <
                                 QLineF(center, path.currentPosition()).length();
            // Only the seeded texture needs orientation. Use the actual local
            // shaft tangent, including the engine's fitted control points.
            options.ellipseAngle =
                (atStart ? kPi : 0.0) - path.angleAtPercent(atStart ? 0 : 1) * kPi / 180.0;
        }
        addHead(cache, head, toLocal, options);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& head = item.arrowhead_primitives[i];
        if (head.kind != SNOW_ARROWHEAD_PRIMITIVE_CONTOUR)
            continue;
        const auto contour = toLocal.map(snow_canvas_render_geometry::arrowheadContour({}, head));
        if (head.outline_only) {
            options.ends = {};
            options.pattern = SNOW_STROKE_STYLE_SOLID;
            addStroke(cache, contour, options);
            continue;
        }
        // Only an independent outline needs the exterior boundary. Keep that
        // silhouette separate so toggling an outline never flattens the ink.
        if (item.arrow_outline_width > 0) {
            if (cache.arrowOutline.isEmpty())
                cache.arrowOutline = cache.ink;
            mergeCoverage(cache.arrowOutline, contour);
        }
        // Engine contours and the Qt stroker have the same outer winding.
        cache.ink.addPath(contour);
        cache.ink.setFillRule(Qt::WindingFill);
    }
}

QPainterPath sceneArrowPath(const SnowCanvasSceneItem& item) {
    if (item.kind == SNOW_SCENE_DISPLAY_ITEM_SPEECH_BUBBLE && !item.aggregateClosedPath().isEmpty())
        return item.aggregateClosedPath();
    if (item.pathChunks().empty())
        return snow_canvas_render_geometry::arrowPath({}, item);
    QPainterPath path;
    for (const auto& chunk : item.pathChunks()) {
        const auto& part = chunk.canvasPath;
        if (part.isEmpty())
            continue;
        const auto first = part.elementAt(0);
        if (!path.isEmpty() &&
            QLineF(path.currentPosition(), QPointF(first.x, first.y)).length() < 1e-8)
            path.connectPath(part);
        else
            path.addPath(part);
    }
    return path;
}

void buildPathGeometry(Cache& cache, const SnowCanvasSceneItem& item) {
    auto path = sceneArrowPath(item);
    if (item.kind != SNOW_SCENE_DISPLAY_ITEM_SPEECH_BUBBLE) {
        buildArrow(cache, item, path);
        return;
    }
    cache.originalFill =
        localToCanvas(item.center_x, item.center_y, item.rotation).inverted().map(path);
    cache.originalFill.setFillRule(Qt::WindingFill);
    Options options{item.stroke_rendering_style, item.stroke_style, item.stroke_rendering_seed,
                    item.stroke_width};
    options.shapePattern = true;
    options.smallAxis = std::min(item.width, item.height);
    addStroke(cache, cache.originalFill, options);
}

void buildPathGeometry(Cache& cache, const SnowCanvasOverlayItem& item) {
    buildArrow(cache, item, snow_canvas_render_geometry::arrowPath({}, item));
}

template <typename Item>
const Cache& prepare(const Item& item, bool rectangle, SnowStrokeStyle pattern,
                     SnowDisplayRectShape shape) {
    const auto key =
        geometryKey(item, rectangle, pattern, item.strokeRenderingGeometryRevision(), shape);
    const Cache* existing = item.strokeRenderingCacheIfPresent();
    if (existing != nullptr && existing->valid && existing->key == key) {
        ++diagnostics.cacheHits;
        return *existing;
    }
    Cache& cache = item.strokeRenderingCache();
    cache = {};
    cache.key = key;
    cache.valid = true;
    ++diagnostics.geometryBuilds;
    if (rectangle) {
        cache.originalFill = rectanglePath(item.width, item.height, item.corner_radii, shape);
        Options options{item.stroke_rendering_style, pattern, item.stroke_rendering_seed,
                        item.stroke_width};
        options.shapePattern = true;
        options.ellipse = shape == SNOW_DISPLAY_RECT_SHAPE_ELLIPSE;
        options.smallAxis = std::min(item.width, item.height);
        const bool rounded = item.corner_radii.top_left > 0 || item.corner_radii.top_right > 0 ||
                             item.corner_radii.bottom_left > 0 ||
                             item.corner_radii.bottom_right > 0;
        options.preserveVertices =
            rounded || shape == SNOW_DISPLAY_RECT_SHAPE_ELLIPSE ||
            item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_CARTOONIST;
        addStroke(cache, cache.originalFill, options);
    } else {
        buildPathGeometry(cache, item);
    }
    if (!rectangle && item.arrow_outline_width > 0.0 && !cache.ink.isEmpty()) {
        QPainterPathStroker stroker;
        stroker.setWidth(item.arrow_outline_width);
        stroker.setCapStyle(Qt::RoundCap);
        stroker.setJoinStyle(Qt::RoundJoin);
        cache.arrowOutline =
            stroker.createStroke(cache.arrowOutline.isEmpty() ? cache.ink : cache.arrowOutline);
    }
    for (const QPainterPath* path :
         {&cache.originalFill, &cache.backgroundHeads, &cache.ink, &cache.arrowOutline}) {
        if (!path->isEmpty())
            cache.paintBounds = cache.paintBounds.isEmpty()
                                    ? path->boundingRect()
                                    : cache.paintBounds.united(path->boundingRect());
    }
    return cache;
}

} // namespace

Diagnostics takeDiagnostics() {
    const auto result = diagnostics;
    diagnostics = {};
    return result;
}

void recordCacheAllocation(bool detach) {
    ++diagnostics.cacheAllocations;
    diagnostics.cacheDetaches += detach ? 1 : 0;
}

void applyShapeStrokeStyle(QPen& pen, SnowStrokeStyle style) {
    pen.setStyle(Qt::SolidLine);
    configureShapeStroke(pen, style);
}

const Cache& geometry(const SnowCanvasSceneItem& item) {
    const bool serial = item.kind == SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    const bool rectangle = item.kind == SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT || serial;
    const auto shape = serial ? (item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE
                                     ? SNOW_DISPLAY_RECT_SHAPE_RECTANGLE
                                     : SNOW_DISPLAY_RECT_SHAPE_ELLIPSE)
                              : static_cast<SnowDisplayRectShape>(item.rect_shape);
    const auto pattern = rectangle || item.kind == SNOW_SCENE_DISPLAY_ITEM_SPEECH_BUBBLE
                             ? item.stroke_style
                             : item.arrow_stroke_style;
    return prepare(item, rectangle, pattern, shape);
}

const Cache& geometry(const SnowCanvasOverlayItem& item) {
    return prepare(item, item.kind == SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT, item.arrow_stroke_style,
                   SNOW_DISPLAY_RECT_SHAPE_RECTANGLE);
}

const Cache* cachedGeometry(const SnowCanvasSceneItem& item) {
    const Cache* cache = item.strokeRenderingCacheIfPresent();
    if (cache == nullptr || !cache->valid)
        return nullptr;
    const bool serial = item.kind == SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    const bool rectangle = item.kind == SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT || serial;
    const auto shape = serial ? (item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE
                                     ? SNOW_DISPLAY_RECT_SHAPE_RECTANGLE
                                     : SNOW_DISPLAY_RECT_SHAPE_ELLIPSE)
                              : static_cast<SnowDisplayRectShape>(item.rect_shape);
    const auto pattern = rectangle || item.kind == SNOW_SCENE_DISPLAY_ITEM_SPEECH_BUBBLE
                             ? item.stroke_style
                             : item.arrow_stroke_style;
    const auto key =
        geometryKey(item, rectangle, pattern, item.strokeRenderingGeometryRevision(), shape);
    return cache->key == key ? cache : nullptr;
}

const Cache* cachedGeometry(const SnowCanvasOverlayItem& item) {
    const Cache* cache = item.strokeRenderingCacheIfPresent();
    if (cache == nullptr || !cache->valid)
        return nullptr;
    const auto key =
        geometryKey(item, item.kind == SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT, item.arrow_stroke_style,
                    item.strokeRenderingGeometryRevision(), SNOW_DISPLAY_RECT_SHAPE_RECTANGLE);
    return cache->key == key ? cache : nullptr;
}

QTransform localToCanvas(double centerX, double centerY, double rotation) {
    QTransform transform;
    transform.translate(centerX, centerY);
    transform.rotateRadians(rotation);
    return transform;
}

} // namespace snow_canvas_stroke_rendering

QPainterPath snowCanvasStrokeCoverage(const QPainterPath& path, qreal width,
                                      SnowCanvasStrokeStyle pattern,
                                      SnowCanvasStrokeRenderingStyle rendering, quint32 seed) {
    snow_canvas_stroke_rendering::Cache coverage;
    const snow_canvas_stroke_rendering::Options options{
        snow_canvas_types::toEngineStrokeRenderingStyle(rendering),
        snow_canvas_types::toEngineStrokeStyle(pattern), seed, width};
    snow_canvas_stroke_rendering::addStroke(coverage, path, options);
    return coverage.ink;
}

qreal snowCanvasStrokeRenderingOutset(SnowCanvasStrokeRenderingStyle rendering) {
    return snow_stroke_rendering_outset(snow_canvas_types::toEngineStrokeRenderingStyle(rendering),
                                        std::numeric_limits<double>::infinity());
}
