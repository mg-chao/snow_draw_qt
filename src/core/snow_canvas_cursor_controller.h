#pragma once

#include "snow_draw_qt/snow_canvas_cursor.h"
#include "snow_draw_qt/snow_canvas_types.h"

#include <QColor>
#include <QFont>
#include "snow_draw_engine.h"
#include "snow_canvas_display_item.h"

#include <optional>

class QWidget;

class SnowCanvasCursorController final {
  public:
    explicit SnowCanvasCursorController(QWidget& widget);

    void setCursor(SnowCanvasCursorLayer layer, const QCursor& cursor);
    void clearCursor(SnowCanvasCursorLayer layer);
    void setCrosshairCursorFactory(SnowCanvasCrosshairCursorFactory factory);
    SnowCanvasDrawingCursorMode drawingCursorMode() const {
        return m_drawingCursorMode;
    }
    void setDrawingCursorMode(SnowCanvasDrawingCursorMode mode);
    bool hasHostCursor() const {
        return m_hostCursor.has_value();
    }

    // Local overrides last until the next canvas input or explicit tool selection.
    // Publish the result together with the engine snapshot in syncToolCursor().
    void discardToolOverride();
    void invalidateFontMetrics();
    void stageSerialNumberCursor(const SnowCanvasSceneItem& preview, const QFont& font,
                                 double zoom);
    void clearSerialNumberCursor();
    void syncToolCursor(const SnowToolState& tool, double zoom,
                        std::optional<SnowCursorStyle> symbolHover);
    void refreshDevicePixelRatio(qreal devicePixelRatio);

  private:
    struct Stroke {
        double width;
        std::optional<QColor> color;
        bool operator!=(const Stroke& other) const {
            return width != other.width || color != other.color;
        }
    };
    struct BrushCursor {
        Stroke stroke;
        QCursor cursor;
    };
    struct CrosshairPreview {
        Stroke stroke;
        std::optional<qreal> height;
        QCursor cursor;
    };

    struct SerialNumberPreview {
        SnowCanvasSceneItem item;
        QFont font;
        double zoom;
        QByteArray key;
    };
    struct CrosshairCache {
        std::optional<QCursor> plain;
        std::optional<QCursor> previewBase;
        std::optional<CrosshairPreview> preview;
    };
    // All rasterized cursors have the same display-scale lifetime.
    struct CursorCache {
        qreal devicePixelRatio = 0.0;
        CrosshairCache crosshairs;
        std::optional<BrushCursor> brush;
        std::optional<QCursor> eraser;
        std::optional<QCursor> cornerRadius;
        std::optional<QCursor> serialNumber;
    };

    void applyResolvedCursor(qreal devicePixelRatio);
    std::optional<QCursor> resolvedCursor();
    QCursor engineCursor(SnowCursorStyle style);
    QCursor plainCursor(const QCursor& cursor);
    QCursor plainCrosshair();
    QCursor drawingCrosshair();
    QCursor strokePreviewCursor(double viewWidth, const QColor& color);
    QCursor brushCursor(double viewWidth);

    QWidget& m_widget;
    bool m_ownsWidgetCursor = false;
    std::optional<QCursor> m_hostCursor;
    std::optional<QCursor> m_toolOverride;
    SnowCursorStyle m_toolCursor = SNOW_CURSOR_STYLE_DEFAULT;
    Stroke m_stroke{0.0, std::nullopt};
    double m_zoom = 1.0;
    std::optional<SerialNumberPreview> m_serialNumberPreview;
    SnowCanvasCrosshairCursorFactory m_crosshairCursorFactory;
    SnowCanvasDrawingCursorMode m_drawingCursorMode = SnowCanvasDrawingCursorMode::StrokePreview;
    CursorCache m_cache;
};
