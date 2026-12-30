#include "snow_canvas_cursor_controller.h"

#include <QWidget>
#include "snow_canvas_cursor_renderer.h"
#include "snow_canvas_type_conversions.h"

#include <cmath>
#include <utility>

SnowCanvasCursorController::SnowCanvasCursorController(QWidget& widget) : m_widget(widget) {}

void SnowCanvasCursorController::setCursor(SnowCanvasCursorLayer layer, const QCursor& cursor) {
    if (layer == SnowCanvasCursorLayer::Host) {
        m_hostCursor = cursor;
    } else {
        m_toolOverride = cursor;
    }
    applyResolvedCursor(m_widget.devicePixelRatioF());
}

void SnowCanvasCursorController::clearCursor(SnowCanvasCursorLayer layer) {
    if (layer == SnowCanvasCursorLayer::Host) {
        m_hostCursor.reset();
    } else {
        discardToolOverride();
        m_toolCursor = SNOW_CURSOR_STYLE_DEFAULT;
        clearSerialNumberCursor();
    }
    applyResolvedCursor(m_widget.devicePixelRatioF());
}

void SnowCanvasCursorController::setCrosshairCursorFactory(
    SnowCanvasCrosshairCursorFactory factory) {
    m_crosshairCursorFactory = std::move(factory);
    m_cache.crosshairs = {};
    applyResolvedCursor(m_widget.devicePixelRatioF());
}

void SnowCanvasCursorController::setDrawingCursorMode(SnowCanvasDrawingCursorMode mode) {
    if (m_drawingCursorMode == mode)
        return;
    m_drawingCursorMode = mode;
    applyResolvedCursor(m_widget.devicePixelRatioF());
}

void SnowCanvasCursorController::discardToolOverride() {
    m_toolOverride.reset();
}

void SnowCanvasCursorController::invalidateFontMetrics() {
    clearSerialNumberCursor();
    auto& preview = m_cache.crosshairs.preview;
    if (preview && !preview->height)
        preview.reset();
}

void SnowCanvasCursorController::syncToolCursor(const SnowToolState& tool, double zoom,
                                                std::optional<SnowCursorStyle> symbolHover) {
    m_toolCursor = symbolHover.value_or(tool.cursor);
    m_zoom = zoom;
    m_stroke.width = tool.stroke_width;
    m_stroke.color = tool.has_stroke_color ? std::optional(snow_canvas_types::toQColor(tool.stroke))
                                           : std::nullopt;
    applyResolvedCursor(m_widget.devicePixelRatioF());
}

void SnowCanvasCursorController::refreshDevicePixelRatio(qreal devicePixelRatio) {
    applyResolvedCursor(devicePixelRatio);
}

void SnowCanvasCursorController::applyResolvedCursor(qreal devicePixelRatio) {
    const qreal dpr =
        std::isfinite(devicePixelRatio) && devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    if (dpr != m_cache.devicePixelRatio) {
        m_cache = {};
        m_cache.devicePixelRatio = dpr;
    }

    // QWidget forwards every cursor change to the platform window. On Windows even
    // a short-lived intermediate cursor is visible, so publish only the winning layer.
    const auto cursor = resolvedCursor();
    const bool hasCursor = m_widget.testAttribute(Qt::WA_SetCursor);
    // Top-level widgets keep WA_SetCursor even after unsetCursor(). Release ownership
    // once, before invoking any synchronous CursorChange observers.
    const bool ownedCursor = std::exchange(m_ownsWidgetCursor, cursor.has_value());
    if (cursor) {
        if (!hasCursor || m_widget.cursor() != *cursor)
            m_widget.setCursor(*cursor);
    } else if (ownedCursor && hasCursor) {
        m_widget.unsetCursor();
    }
}

std::optional<QCursor> SnowCanvasCursorController::resolvedCursor() {
    if (m_hostCursor)
        return plainCursor(*m_hostCursor);
    if (m_toolOverride)
        return plainCursor(*m_toolOverride);
    if (m_toolCursor == SNOW_CURSOR_STYLE_DEFAULT)
        return std::nullopt;
    return engineCursor(m_toolCursor);
}

QCursor SnowCanvasCursorController::plainCursor(const QCursor& cursor) {
    return cursor.shape() == Qt::CrossCursor ? plainCrosshair() : cursor;
}

QCursor SnowCanvasCursorController::plainCrosshair() {
    if (!m_crosshairCursorFactory)
        return QCursor(Qt::CrossCursor);
    auto& plain = m_cache.crosshairs.plain;
    if (!plain)
        plain = m_crosshairCursorFactory(m_cache.devicePixelRatio,
                                         SnowCanvasCrosshairArtwork::Standalone);
    return *plain;
}

QCursor SnowCanvasCursorController::drawingCrosshair() {
    // The camera already maps canvas units to logical pixels, just as for scene strokes.
    const double viewWidth = m_stroke.width * m_zoom;
    if (!m_stroke.color || !std::isfinite(viewWidth) || viewWidth <= 0.0)
        return plainCrosshair();

    switch (m_drawingCursorMode) {
    case SnowCanvasDrawingCursorMode::Plain:
        return plainCrosshair();
    case SnowCanvasDrawingCursorMode::StrokePreview:
        return strokePreviewCursor(viewWidth, *m_stroke.color);
    case SnowCanvasDrawingCursorMode::BrushTipPreview:
        return brushCursor(viewWidth);
    }
    return plainCrosshair();
}

QCursor SnowCanvasCursorController::strokePreviewCursor(double viewWidth, const QColor& color) {
    if (!m_crosshairCursorFactory || !color.alpha())
        return plainCrosshair();

    auto& crosshairs = m_cache.crosshairs;
    if (!crosshairs.previewBase)
        crosshairs.previewBase = m_crosshairCursorFactory(
            m_cache.devicePixelRatio, SnowCanvasCrosshairArtwork::CompositableBitmap);

    const auto height = snow_canvas_cursor::crosshairStrokeHeight(viewWidth);
    auto& preview = crosshairs.preview;
    if (!preview || preview->stroke != m_stroke || preview->height != height) {
        const auto cursor = snow_canvas_cursor::crosshairWithStroke(
            *crosshairs.previewBase, height, m_stroke.width, color, m_widget.font());
        preview = CrosshairPreview{m_stroke, height, cursor};
    }
    return preview->cursor;
}

QCursor SnowCanvasCursorController::brushCursor(double viewWidth) {
    const Stroke brush{snow_canvas_cursor::brushDiameter(viewWidth), m_stroke.color};
    if (!m_cache.brush || m_cache.brush->stroke != brush)
        m_cache.brush =
            BrushCursor{brush, snow_canvas_cursor::strokeCursor(brush.width, brush.color, true,
                                                                m_cache.devicePixelRatio)};
    return m_cache.brush->cursor;
}

QCursor SnowCanvasCursorController::engineCursor(SnowCursorStyle style) {
    const qreal dpr = m_cache.devicePixelRatio;
    switch (style) {
    case SNOW_CURSOR_STYLE_DRAWING_CROSSHAIR:
        return drawingCrosshair();
    case SNOW_CURSOR_STYLE_STROKE:
        return brushCursor(m_stroke.width * m_zoom);
    case SNOW_CURSOR_STYLE_CORNER_RADIUS:
    case SNOW_CURSOR_STYLE_ERASER: {
        auto& cursor = style == SNOW_CURSOR_STYLE_ERASER ? m_cache.eraser : m_cache.cornerRadius;
        if (!cursor)
            cursor = snow_canvas_cursor::standardCursor(style, dpr);
        return *cursor;
    }
    case SNOW_CURSOR_STYLE_SERIAL_NUMBER:
        if (!m_serialNumberPreview)
            return plainCrosshair();
        if (!m_cache.serialNumber) {
            const auto& preview = *m_serialNumberPreview;
            m_cache.serialNumber = snow_canvas_cursor::serialNumberCursor(
                preview.item, preview.font, preview.zoom, dpr);
        }
        return plainCursor(*m_cache.serialNumber);
    default:
        return plainCursor(snow_canvas_cursor::standardCursor(style, dpr));
    }
}

void SnowCanvasCursorController::clearSerialNumberCursor() {
    m_serialNumberPreview.reset();
    m_cache.serialNumber.reset();
}

void SnowCanvasCursorController::stageSerialNumberCursor(const SnowCanvasSceneItem& preview,
                                                         const QFont& font, double zoom) {
    const QByteArray key = snow_canvas_cursor::serialNumberCursorKey(preview, font, zoom);
    if (m_serialNumberPreview && key == m_serialNumberPreview->key)
        return;
    m_serialNumberPreview = SerialNumberPreview{preview, font, zoom, key};
    m_cache.serialNumber.reset();
}
