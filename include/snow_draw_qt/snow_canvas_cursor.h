#ifndef SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H
#define SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H

#include <QCursor>
#include <functional>

enum class SnowCanvasDrawingCursorMode { Plain, StrokePreview, BrushTipPreview };

// A standalone cursor can be native. Composition needs equivalent bitmap artwork
// with the same logical hotspot so the canvas can add the stroke sample.
enum class SnowCanvasCrosshairArtwork { Standalone, CompositableBitmap };
using SnowCanvasCrosshairCursorFactory =
    std::function<QCursor(qreal devicePixelRatio, SnowCanvasCrosshairArtwork artwork)>;

// The same cursor is shared by canvas shapes and host-owned selection decorations.
[[nodiscard]] QCursor snowCanvasCornerRadiusCursor(qreal devicePixelRatio = 1.0);

#endif // SNOW_DRAW_QT_SNOW_CANVAS_CURSOR_H
