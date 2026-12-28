#include "snow_canvas_cursor_renderer.h"
#include "snow_draw_qt/snow_canvas_cursor.h"
#include "icons/draw_engine_icons.h"
#include "icon_renderer.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_renderer.h"

#include <QDataStream>
#include <QFontMetricsF>
#include <QIODevice>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

#include <algorithm>
#include <cmath>

QCursor snowCanvasCornerRadiusCursor(qreal devicePixelRatio) {
    constexpr int kCursorLogicalSize = 32;
    constexpr QPoint kHotSpot(3, 3);
    return adqt::icons::makeCursor(snow::draw_engine::icons::cursor::CornerRadius(),
                                   QSize(kCursorLogicalSize, kCursorLogicalSize), kHotSpot,
                                   devicePixelRatio);
}

namespace snow_canvas_cursor {
namespace {
constexpr int kOutlineAlpha = 140;
constexpr qreal kOutlineWidth = 1.0;
constexpr double kMaxCursorExtent = 1024.0;

QColor strokeContrast(const QColor& color, int alpha) {
    const double luma = 0.299 * color.red() + 0.587 * color.green() + 0.114 * color.blue();
    const int channel = luma > 128.0 ? 0 : 255;
    return QColor(channel, channel, channel, alpha);
}
} // namespace

QByteArray serialNumberCursorKey(const SnowCanvasSceneItem& item, const QFont& font, double zoom) {
    QByteArray key;
    QDataStream stream(&key, QIODevice::WriteOnly);
    const auto color = [&stream](SnowColorRgba8 value) {
        stream << value.r << value.g << value.b << value.a;
    };
    const bool rough = (item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE ||
                        item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE) &&
                       item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT;
    stream << font << zoom << item.width << item.height << item.rotation << item.opacity
           << item.font_size << item.stroke_width << quint32(item.serial_number_type)
           << quint32(item.fill_style) << quint32(item.stroke_style)
           << quint32(item.stroke_rendering_style) << (rough ? item.stroke_rendering_seed : 0u)
           << item.corner_radii.top_left
           << QByteArray(item.text_utf8, static_cast<qsizetype>(item.text_utf8_len))
           << QByteArray(item.font_family_utf8, static_cast<qsizetype>(item.font_family_utf8_len));
    color(item.stroke);
    color(item.fill);
    color(item.text_color);
    return key;
}

QCursor serialNumberCursor(const SnowCanvasSceneItem& preview, const QFont& font, double zoom,
                           qreal devicePixelRatio) {
    SnowCanvasSceneItem item(preview);
    item.center_x = 0.0;
    item.center_y = 0.0;
    SceneDisplayInfo info;
    info.camera_zoom = std::isfinite(zoom) && zoom > 0.0 ? zoom : 1.0;
    QRectF bounds = snow_canvas_render_geometry::sceneItemBounds(info, item);
    double extent = 2.0 * std::max({std::abs(bounds.left()), std::abs(bounds.right()),
                                    std::abs(bounds.top()), std::abs(bounds.bottom())});
    if (!std::isfinite(extent) || extent <= 0.0) {
        return QCursor(Qt::CrossCursor);
    }
    // Match the stroke cursor's allocation guard, scaling the entire badge together.
    if (extent > kMaxCursorExtent) {
        info.camera_zoom *= kMaxCursorExtent / extent;
        extent = kMaxCursorExtent;
    }
    const qreal dpr =
        std::isfinite(devicePixelRatio) && devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const int radius = static_cast<int>(std::ceil(extent / 2.0)) + 2;
    const int size = radius * 2 + 1;
    QPixmap pixmap(static_cast<int>(std::ceil(size * dpr)),
                   static_cast<int>(std::ceil(size * dpr)));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    info.surface_width = radius * 2;
    info.surface_height = radius * 2;
    QPainter painter(&pixmap);
    painter.setFont(font);
    painter.setRenderHint(QPainter::Antialiasing);
    snow_canvas_renderer::SceneRenderRequest request;
    request.painter = &painter;
    request.displayInfo = &info;
    request.sceneItems = &item;
    request.sceneItemCount = 1;
    request.exposedRegion = QRegion(0, 0, size, size);
    snow_canvas_renderer::renderSceneItems(request);
    painter.end();
    return QCursor(pixmap, radius, radius);
}

std::optional<qreal> crosshairStrokeHeight(qreal viewWidth) {
    constexpr qreal maxHeight = 12.0;
    if (viewWidth > maxHeight)
        return std::nullopt;
    return viewWidth;
}

QCursor crosshairWithStroke(const QCursor& base, std::optional<qreal> height, double canvasWidth,
                            const QColor& color, QFont font) {
    const QPixmap artwork = base.pixmap();
    if (artwork.isNull())
        return base;
    constexpr qreal offset = 8.0;
    const qreal dpr = artwork.devicePixelRatio();
    const QPoint hotspot = base.hotSpot();
    // Like the width editor, snap the origin but preserve fractional stroke coverage.
    const auto align = [dpr](qreal value) { return std::round(value * dpr) / dpr; };
    QRectF sample(align(hotspot.x() + offset), align(hotspot.y() + offset), 20.0,
                  height.value_or(0.0));
    QString label;
    if (!height) {
        label = QString::number(canvasWidth, 'g', 3);
        font.setPixelSize(11);
        font.setWeight(QFont::DemiBold);
        const QFontMetricsF metrics(font);
        sample.setSize(QSizeF(std::max(sample.width(), metrics.horizontalAdvance(label) + 6.0),
                              metrics.height() + 2.0));
    }
    const qreal radius = std::min(sample.height() / 2.0, 3.0);
    const QRectF outer =
        sample.adjusted(-kOutlineWidth, -kOutlineWidth, kOutlineWidth, kOutlineWidth);
    const QSize extent(qCeil(outer.right() * dpr), qCeil(outer.bottom() * dpr));
    QPixmap pixmap(artwork.size().expandedTo(extent));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.drawPixmap(0, 0, artwork);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath fill;
    fill.addRoundedRect(sample, radius, radius);
    // Keep the outline outside the full stroke, including translucent samples.
    QPainterPath outline;
    outline.addRoundedRect(outer, radius + kOutlineWidth, radius + kOutlineWidth);
    outline.addPath(fill);
    painter.fillPath(outline, strokeContrast(color, kOutlineAlpha));
    painter.fillPath(fill, color);
    if (!label.isEmpty()) {
        painter.setFont(font);
        painter.setPen(strokeContrast(color, 255));
        painter.drawText(sample, Qt::AlignCenter, label);
    }
    painter.end();
    return QCursor(pixmap, hotspot.x(), hotspot.y());
}

double brushDiameter(double width) {
    return std::isfinite(width) ? std::clamp(width, 1.0, kMaxCursorExtent) : 1.0;
}

QCursor strokeCursor(double diameter, const std::optional<QColor>& color, bool crosshair,
                     qreal devicePixelRatio) {
    diameter = brushDiameter(diameter);
    const qreal dpr =
        std::isfinite(devicePixelRatio) && devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const qreal brushRadius = diameter / 2.0;
    const int radius = static_cast<int>(std::ceil(brushRadius + (crosshair ? 12.0 : 2.0)));
    const int size = radius * 2 + 1;
    QPixmap pixmap(static_cast<int>(std::ceil(size * dpr)),
                   static_cast<int>(std::ceil(size * dpr)));
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(radius, radius);
    const QColor fill = color.value_or(QColor(255, 255, 255, 20));
    const QColor outline = strokeContrast(fill, kOutlineAlpha);
    const qreal outlineRadius = brushRadius + kOutlineWidth / 2.0;
    painter.setPen(QPen(outline, kOutlineWidth));
    painter.drawEllipse(QPointF(), outlineRadius, outlineRadius);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawEllipse(QPointF(), brushRadius, brushRadius);
    if (crosshair) {
        // Only the footprint previews opacity. Keep the target visible even for clear ink.
        QColor arm = color.value_or(outline);
        if (color)
            arm.setAlpha(255);
        const QColor halo = strokeContrast(arm, kOutlineAlpha);
        const qreal inner = brushRadius + 4.0;
        const qreal outer = inner + 6.0;
        for (const QPointF& direction :
             {QPointF(1, 0), QPointF(-1, 0), QPointF(0, 1), QPointF(0, -1)}) {
            painter.setPen(QPen(halo, 2.0));
            painter.drawLine(direction * inner, direction * outer);
            painter.setPen(QPen(arm, 1.0));
            painter.drawLine(direction * inner, direction * outer);
        }
    }
    painter.end();
    return QCursor(pixmap, radius, radius);
}

QCursor standardCursor(SnowCursorStyle style, qreal devicePixelRatio) {
    switch (style) {
    case SNOW_CURSOR_STYLE_STROKE:
        return strokeCursor(2.0, std::nullopt, true, devicePixelRatio);
    case SNOW_CURSOR_STYLE_ERASER:
        return strokeCursor(16.0, std::nullopt, false, devicePixelRatio);
    case SNOW_CURSOR_STYLE_DRAWING_CROSSHAIR:
    case SNOW_CURSOR_STYLE_CROSSHAIR:
    case SNOW_CURSOR_STYLE_SERIAL_NUMBER:
        return QCursor(Qt::CrossCursor);
    case SNOW_CURSOR_STYLE_CORNER_RADIUS:
        return snowCanvasCornerRadiusCursor(devicePixelRatio);
    case SNOW_CURSOR_STYLE_GRAB:
    case SNOW_CURSOR_STYLE_GRABBING:
#ifdef Q_OS_WIN
        return QCursor(Qt::PointingHandCursor);
#else
        return QCursor(style == SNOW_CURSOR_STYLE_GRAB ? Qt::OpenHandCursor : Qt::ClosedHandCursor);
#endif
    case SNOW_CURSOR_STYLE_MOVE:
        return QCursor(Qt::SizeAllCursor);
    case SNOW_CURSOR_STYLE_RESIZE_HORIZONTAL:
        return QCursor(Qt::SizeHorCursor);
    case SNOW_CURSOR_STYLE_RESIZE_VERTICAL:
        return QCursor(Qt::SizeVerCursor);
    case SNOW_CURSOR_STYLE_RESIZE_NWSE:
        return QCursor(Qt::SizeFDiagCursor);
    case SNOW_CURSOR_STYLE_RESIZE_NESW:
        return QCursor(Qt::SizeBDiagCursor);
    case SNOW_CURSOR_STYLE_TEXT:
        return QCursor(Qt::IBeamCursor);
    case SNOW_CURSOR_STYLE_NOT_ALLOWED:
        return QCursor(Qt::ForbiddenCursor);
    case SNOW_CURSOR_STYLE_HIDDEN:
        return QCursor(Qt::BlankCursor);
    case SNOW_CURSOR_STYLE_DEFAULT:
    default:
        return QCursor(Qt::ArrowCursor);
    }
}

} // namespace snow_canvas_cursor
