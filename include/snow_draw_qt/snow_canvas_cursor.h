#ifndef SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H
#define SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H

#include <QCursor>
#include <functional>

// StrokePreview requests a bitmap of the same crosshair, with its original hotspot.
// The canvas adds the stroke sample to this bitmap.
enum class SnowCanvasCrosshairKind { Plain, StrokePreview };
using SnowCanvasCrosshairCursorFactory =
    std::function<QCursor(qreal devicePixelRatio, SnowCanvasCrosshairKind kind)>;

// The same cursor is shared by canvas shapes and host-owned selection decorations.
[[nodiscard]] QCursor snowCanvasCornerRadiusCursor(qreal devicePixelRatio = 1.0);

#endif // SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H
