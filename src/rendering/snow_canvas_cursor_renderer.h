#pragma once

#include "snow_draw_engine.h"
#include <QByteArray>
#include <QColor>
#include <QCursor>
#include <optional>

class QFont;
class SnowCanvasSceneItem;

namespace snow_canvas_cursor {

// Use the same dimensions for cache comparisons and rasterization.
double brushDiameter(double width);
// When the stroke does not fit, show the configured canvas width at any zoom.
std::optional<qreal> crosshairStrokeHeight(qreal viewWidth);
QCursor crosshairWithStroke(const QCursor& base, std::optional<qreal> height, double canvasWidth,
                            const QColor& color, QFont font);
QCursor strokeCursor(double diameter, const std::optional<QColor>& color, bool crosshair,
                     qreal devicePixelRatio = 1.0);
QCursor standardCursor(SnowCursorStyle style, qreal devicePixelRatio = 1.0);
QCursor serialNumberCursor(const SnowCanvasSceneItem& preview, const QFont& font, double zoom,
                           qreal devicePixelRatio = 1.0);
QByteArray serialNumberCursorKey(const SnowCanvasSceneItem& preview, const QFont& font,
                                 double zoom);

} // namespace snow_canvas_cursor
