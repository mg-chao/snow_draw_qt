#include "snow_canvas_text_render.h"

#include "snow_canvas_fill_render.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_layout.h"

#include <QAbstractTextDocumentLayout>
#include <QBrush>
#include <QColor>
#include <QGuiApplication>
#include <QHashFunctions>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextLine>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace snow_canvas_text_render {
namespace {

namespace text_layout = snow_canvas_text_layout;

enum class RenderPhase { Background, Contents, Stroke, Geometry };

struct LayoutKey {
    QString text;
    QFont font;
    double scale = 1.0;
    double zoom = 1.0;
    double width = 1.0;
    double height = 1.0;
    SnowTextHorizontalAlign horizontalAlignment = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    SnowTextVerticalAlign verticalAlignment = SNOW_TEXT_VERTICAL_ALIGN_TOP;
    RenderPhase phase = RenderPhase::Geometry;
    QRgb color = 0;
    double strokeWidth = 0.0;
    BackgroundShape background;
    qreal devicePixelRatio = 1.0;
    int logicalDpiX = 0;
    int logicalDpiY = 0;

    bool operator==(const LayoutKey& other) const {
        return text == other.text && font == other.font && scale == other.scale &&
               zoom == other.zoom && width == other.width && height == other.height &&
               horizontalAlignment == other.horizontalAlignment &&
               verticalAlignment == other.verticalAlignment && phase == other.phase &&
               color == other.color && strokeWidth == other.strokeWidth &&
               background == other.background && devicePixelRatio == other.devicePixelRatio &&
               logicalDpiX == other.logicalDpiX && logicalDpiY == other.logicalDpiY;
    }
};

struct LayoutKeyHash {
    std::size_t operator()(const LayoutKey& key) const {
        return qHashMulti(0, key.text, key.font, key.scale, key.zoom, key.width, key.height,
                          static_cast<int>(key.horizontalAlignment),
                          static_cast<int>(key.verticalAlignment), static_cast<int>(key.phase),
                          key.color, key.strokeWidth, key.background.horizontalPadding,
                          key.background.verticalPadding, key.background.radius,
                          key.devicePixelRatio, key.logicalDpiX, key.logicalDpiY);
    }
};

struct PreparedLayout {
    text_layout::DocumentLayout layout;
    QPainterPath background;
};

struct RetainedLayout {
    LayoutKey key;
    std::shared_ptr<const PreparedLayout> prepared;
    std::size_t characters = 0;
    std::size_t estimatedBytes = 0;
};

struct RenderCache {
    std::list<RetainedLayout> layouts;
    std::unordered_map<LayoutKey, std::list<RetainedLayout>::iterator, LayoutKeyHash> entries;
    RenderCacheDiagnostics diagnostics;
    std::uint64_t fontDatabaseRevision = 0;
};

std::atomic<std::uint64_t> g_fontDatabaseRevision{1};

RenderCache& renderCache() {
    // Each QTextDocument is created, painted, and destroyed on its rendering thread.
    thread_local RenderCache cache;
    return cache;
}

void synchronizeFontDatabase(RenderCache& cache) {
    static std::once_flag connectionOnce;
    if (qGuiApp != nullptr) {
        std::call_once(connectionOnce, [] {
            QObject::connect(
                qGuiApp, &QGuiApplication::fontDatabaseChanged, qGuiApp,
                [] { g_fontDatabaseRevision.fetch_add(1, std::memory_order_relaxed); },
                Qt::DirectConnection);
        });
    }
    const auto revision = g_fontDatabaseRevision.load(std::memory_order_relaxed);
    if (cache.fontDatabaseRevision != revision) {
        cache.entries.clear();
        cache.layouts.clear();
        cache.diagnostics = {};
        cache.fontDatabaseRevision = revision;
    }
}

QColor toQColor(const SnowColorRgba8& color) {
    return QColor(color.r, color.g, color.b, color.a);
}

void appendSide(std::vector<QPointF>& side, double x, double top, double bottom) {
    if (side.empty() || side.back().x() != x) {
        side.emplace_back(x, top);
        side.emplace_back(x, bottom);
    } else {
        side.back().setY(bottom);
    }
}

QPainterPath rectanglePath(const QRectF& rect, double radius) {
    QPainterPath path;
    const double clampedRadius = std::min({radius, rect.width() / 2.0, rect.height() / 2.0});
    if (clampedRadius > 0.0) {
        path.addRoundedRect(rect, clampedRadius, clampedRadius);
    } else {
        path.addRect(rect);
    }
    return path;
}

QPainterPath roundedContour(const std::vector<QPointF>& vertices, double radius) {
    // Cubic control-point distance for a quarter circle, as a fraction of its radius.
    constexpr double kQuarterCircle = 0.5522847498307936;
    QPainterPath path;
    for (std::size_t index = 0; index < vertices.size(); ++index) {
        const QPointF corner = vertices[index];
        const QPointF incoming = vertices[index == 0 ? vertices.size() - 1 : index - 1] - corner;
        const QPointF outgoing = vertices[(index + 1) % vertices.size()] - corner;
        const double incomingLength = std::abs(incoming.x()) + std::abs(incoming.y());
        const double outgoingLength = std::abs(outgoing.x()) + std::abs(outgoing.y());
        const double extent = std::min({radius, incomingLength / 2.0, outgoingLength / 2.0});
        const QPointF startOffset = extent > 0.0 ? incoming * (extent / incomingLength) : QPointF();
        const QPointF start = corner + startOffset;
        if (index == 0) {
            path.moveTo(start);
        } else {
            path.lineTo(start);
        }
        if (extent > 0.0) {
            const QPointF endOffset = outgoing * (extent / outgoingLength);
            path.cubicTo(start - startOffset * kQuarterCircle,
                         corner + endOffset * (1.0 - kQuarterCircle), corner + endOffset);
        }
    }
    path.closeSubpath();
    return path;
}

std::shared_ptr<const PreparedLayout> preparedLayout(QPainter& painter,
                                                     const SnowSceneDisplayItem& item,
                                                     const QFont& baseFont, double zoom,
                                                     const QString& text, RenderPhase phase) {
    const double safeZoom = qMax(0.0001, zoom);
    const auto resolution = text_layout::resolveFont(baseFont, item, 1.0);
    LayoutKey key;
    key.text = text;
    key.font = resolution.font;
    key.scale = resolution.scale;
    key.zoom = safeZoom;
    key.width = qMax(1.0, item.width);
    key.height = qMax(1.0, item.height);
    key.horizontalAlignment = item.text_horizontal_align;
    key.verticalAlignment = item.text_vertical_align;
    key.phase = phase;
    if (phase == RenderPhase::Stroke) {
        key.color = toQColor(item.stroke).rgba();
        key.strokeWidth = item.stroke_width / resolution.scale;
    } else if (phase == RenderPhase::Background) {
        key.background = backgroundShape(item, resolution.scale);
    }
    if (painter.device() != nullptr) {
        key.devicePixelRatio = painter.device()->devicePixelRatioF();
        key.logicalDpiX = painter.device()->logicalDpiX();
        key.logicalDpiY = painter.device()->logicalDpiY();
    }

    auto& cache = renderCache();
    synchronizeFontDatabase(cache);
    const auto found = cache.entries.find(key);
    if (found != cache.entries.end()) {
        ++cache.diagnostics.hits;
        cache.layouts.splice(cache.layouts.begin(), cache.layouts, found->second);
        return found->second->prepared;
    }

    auto prepared = std::make_shared<PreparedLayout>(
        PreparedLayout{text_layout::createDocumentLayout(item, baseFont, safeZoom, text,
                                                         phase == RenderPhase::Background),
                       {}});
    ++cache.diagnostics.builds;
    QTextDocument& document = prepared->layout.textDocument();
    document.setUndoRedoEnabled(false);
    if (phase == RenderPhase::Stroke) {
        setDocumentOutline(document, QColor::fromRgba(key.color), key.strokeWidth);
    } else if (phase == RenderPhase::Background) {
        prepared->background = buildBackgroundPath(document, key.background);
    }
    const auto characters = static_cast<std::size_t>(document.characterCount());
    // Conservatively account for the document, blocks, glyph runs, key, and cache nodes.
    const auto estimatedBytes = 4096u + sizeof(RetainedLayout) + sizeof(LayoutKey) +
                                sizeof(PreparedLayout) + backgroundPathBytes(prepared->background) +
                                static_cast<std::size_t>(text.size()) * (64u + sizeof(QChar)) +
                                static_cast<std::size_t>(key.font.key().size()) * sizeof(QChar) +
                                static_cast<std::size_t>(document.blockCount()) * 256u;
    if (characters > kRenderCacheCharacterLimit || estimatedBytes > kRenderCacheByteLimit) {
        return prepared;
    }
    while (cache.layouts.size() >= kRenderCacheEntryLimit ||
           cache.diagnostics.retainedCharacters + characters > kRenderCacheCharacterLimit ||
           cache.diagnostics.estimatedBytes + estimatedBytes > kRenderCacheByteLimit) {
        const auto& oldest = cache.layouts.back();
        cache.diagnostics.retainedCharacters -= oldest.characters;
        cache.diagnostics.estimatedBytes -= oldest.estimatedBytes;
        cache.entries.erase(oldest.key);
        cache.layouts.pop_back();
        ++cache.diagnostics.evictions;
    }
    cache.layouts.push_front({std::move(key), prepared, characters, estimatedBytes});
    try {
        cache.entries.emplace(cache.layouts.front().key, cache.layouts.begin());
    } catch (...) {
        cache.layouts.pop_front();
        throw;
    }
    cache.diagnostics.retainedCharacters += characters;
    cache.diagnostics.estimatedBytes += estimatedBytes;
    cache.diagnostics.entries = cache.layouts.size();
    return prepared;
}

} // namespace

void setDocumentOutline(QTextDocument& document, const QColor& color, double width) {
    QTextCursor cursor(&document);
    cursor.select(QTextCursor::Document);
    QTextCharFormat format;
    QPen outlinePen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    outlinePen.setMiterLimit(2.0);
    format.setTextOutline(outlinePen);
    format.setForeground(QBrush(Qt::transparent));
    cursor.mergeCharFormat(format);
}

RenderCacheDiagnostics renderCacheDiagnosticsForCurrentThread() {
    auto& cache = renderCache();
    synchronizeFontDatabase(cache);
    return cache.diagnostics;
}

void clearRenderCacheForCurrentThread() {
    auto& cache = renderCache();
    cache.entries.clear();
    cache.layouts.clear();
    cache.diagnostics = {};
    cache.fontDatabaseRevision = g_fontDatabaseRevision.load(std::memory_order_relaxed);
}

void resetLayoutCacheForCurrentThread() {
    clearRenderCacheForCurrentThread();
}

LayoutCacheStats layoutCacheStatsForCurrentThread() {
    const auto diagnostics = renderCacheDiagnosticsForCurrentThread();
    return {static_cast<qsizetype>(diagnostics.entries),
            static_cast<qsizetype>(diagnostics.estimatedBytes), diagnostics.builds};
}

void drawContents(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& baseFont,
                  const QRectF& localRect, double zoom) {
    if (item.text_color.a == 0 || item.font_size <= 0.0) {
        return;
    }
    const QString text = snow_canvas_text::textFromSceneItem(item);
    if (text.isEmpty()) {
        return;
    }

    const auto prepared =
        preparedLayout(painter, item, baseFont, zoom, text, RenderPhase::Contents);
    const auto& layout = prepared->layout;

    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    // Foreground is paint state, so color changes can reuse the immutable layout.
    text_layout::drawDocument(painter, layout, toQColor(item.text_color));
    painter.restore();
}

void drawBackground(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& baseFont,
                    const QRectF& localRect, double zoom) {
    if (!snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style) ||
        item.font_size <= 0.0) {
        return;
    }

    const QString text = snow_canvas_text::textFromSceneItem(item);
    const auto prepared =
        preparedLayout(painter, item, baseFont, zoom, text, RenderPhase::Background);
    drawPreparedBackground(painter, item, localRect, prepared->layout, prepared->background);
}

BackgroundShape backgroundShape(const SnowSceneDisplayItem& item, double documentToCanvasScale) {
    // Use the same padding as the engine's paint bounds.
    const SnowTextPaintOutset fillOutset = snow_scene_text_fill_outset(&item);
    const auto& corners = item.corner_radii;
    const double radius = std::max(
        {0.0, corners.top_left, corners.top_right, corners.bottom_right, corners.bottom_left});
    return {fillOutset.x / documentToCanvasScale, fillOutset.y / documentToCanvasScale,
            radius / documentToCanvasScale};
}

QPainterPath buildBackgroundPath(const QTextDocument& document, const BackgroundShape& shape) {
    std::vector<QRectF> rows;
    const auto* documentLayout = document.documentLayout();
    double documentBottom = 0.0;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const auto* blockLayout = block.layout();
        if (blockLayout == nullptr) {
            continue;
        }
        const QRectF blockRect = documentLayout->blockBoundingRect(block);
        for (int index = 0; index < blockLayout->lineCount(); ++index) {
            const QTextLine line = blockLayout->lineAt(index);
            if (!line.isValid()) {
                continue;
            }
            // The natural rectangle includes Qt's alignment offset.
            QRectF rect = line.naturalTextRect().translated(blockRect.topLeft());
            if (line.textLength() == 0) {
                // Center the blank line's stem on its anchor without protruding past an
                // aligned edge of the text box.
                const double rightmostLeft = qMax(blockRect.left(), blockRect.right() - 1.0);
                rect.moveLeft(qBound(blockRect.left(), rect.left() - 0.5, rightmostLeft));
            }
            rect.setWidth(qMax(1.0, rect.width()));
            rows.push_back(
                rect.adjusted(-shape.horizontalPadding, 0.0, shape.horizontalPadding, 0.0));
            documentBottom = blockRect.bottom();
        }
    }
    if (rows.empty()) {
        return {};
    }
    // Match Qt's allocated block height at the end of the last visual line.
    rows.back().setBottom(qMax(rows.back().top() + 1.0, documentBottom));
    if (rows.size() == 1) {
        return rectanglePath(
            rows.front().adjusted(0.0, -shape.verticalPadding, 0.0, shape.verticalPadding),
            shape.radius);
    }

    std::vector<QPointF> leftSide;
    std::vector<QPointF> rightSide;
    const double firstTop = rows.front().top() - shape.verticalPadding;
    const double lastBottom = rows.back().bottom() + shape.verticalPadding;
    double top = firstTop;
    const auto appendBand = [&](double bottom, double left, double right) {
        if (bottom > top) {
            appendSide(leftSide, left, top, bottom);
            appendSide(rightSide, right, top, bottom);
            top = bottom;
        }
    };
    for (std::size_t index = 0; index + 1 < rows.size(); ++index) {
        const auto& current = rows[index];
        const auto& next = rows[index + 1];
        const double boundary = next.top();
        const double nextBottom = index + 2 < rows.size() ? rows[index + 2].top() : next.bottom();
        const double above = std::min(shape.verticalPadding, (boundary - current.top()) / 2.0);
        const double below = std::min(shape.verticalPadding, (nextBottom - boundary) / 2.0);
        appendBand(boundary - above, current.left(), current.right());
        // In the overlap, span both rows. This also joins paragraphs whose opposite text
        // directions give them disjoint horizontal spans.
        appendBand(boundary + below, std::min(current.left(), next.left()),
                   std::max(current.right(), next.right()));
    }
    appendBand(lastBottom, rows.back().left(), rows.back().right());
    if (leftSide.size() == 2 && rightSide.size() == 2) {
        return rectanglePath(QRectF(leftSide.front(), rightSide.back()), shape.radius);
    }
    leftSide.insert(leftSide.end(), rightSide.rbegin(), rightSide.rend());
    return roundedContour(leftSide, shape.radius);
}

std::size_t backgroundPathBytes(const QPainterPath& path) {
    return static_cast<std::size_t>(path.capacity()) * sizeof(QPainterPath::Element);
}

void drawPreparedBackground(QPainter& painter, const SnowSceneDisplayItem& item,
                            const QRectF& localRect, const text_layout::DocumentLayout& layout,
                            const QPainterPath& path) {
    if (path.isEmpty()) {
        return;
    }
    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    snow_canvas_fill_render::drawTextBackgroundFill(painter, path, item.fill, item.fill_style,
                                                    item.font_size,
                                                    1.0 / layout.documentToCanvasScale);
    painter.restore();
}

void drawStroke(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& baseFont,
                const QRectF& localRect, double zoom) {
    const double strokeWidth = item.stroke_width * zoom;
    if (item.stroke.a == 0 || strokeWidth <= 0.0 || item.font_size <= 0.0) {
        return;
    }
    const QString text = snow_canvas_text::textFromSceneItem(item);
    if (text.isEmpty()) {
        return;
    }

    const auto prepared = preparedLayout(painter, item, baseFont, zoom, text, RenderPhase::Stroke);
    const auto& layout = prepared->layout;

    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    text_layout::drawDocument(painter, layout);
    painter.restore();
}

void drawHoverUnderlines(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& baseFont,
                         const QRectF& localRect, double zoom, const QColor& color,
                         double strokeWidth) {
    const QString text = snow_canvas_text::textFromSceneItem(item);
    if (text.isEmpty() || !color.isValid() || color.alpha() == 0 || strokeWidth <= 0.0 ||
        item.font_size <= 0.0) {
        return;
    }

    const auto prepared =
        preparedLayout(painter, item, baseFont, zoom, text, RenderPhase::Geometry);
    const auto& layout = prepared->layout;
    const QTextDocument& document = layout.textDocument();

    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    painter.setPen(QPen(color, strokeWidth / layout.documentToViewScale(), Qt::SolidLine,
                        Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        QTextLayout* blockLayout = block.layout();
        if (blockLayout == nullptr) {
            continue;
        }
        const QRectF blockRect = document.documentLayout()->blockBoundingRect(block);
        for (int index = 0; index < blockLayout->lineCount(); ++index) {
            const QTextLine line = blockLayout->lineAt(index);
            if (!line.isValid()) {
                continue;
            }
            const QRectF lineRect = line.naturalTextRect().translated(blockRect.topLeft());
            if (lineRect.width() <= 0.0) {
                continue;
            }
            painter.drawLine(lineRect.bottomLeft(), lineRect.bottomRight());
        }
    }
    painter.restore();
}

} // namespace snow_canvas_text_render
