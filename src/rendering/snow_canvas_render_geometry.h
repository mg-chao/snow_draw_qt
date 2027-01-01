#pragma once

#include <QPainterPath>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRegion>
#include <QSizeF>
#include <QVector>

#include "snow_canvas_display_cache.h"
#include "snow_draw_engine.h"

#include <cmath>
#include <cstdint>
#include <numeric>

namespace snow_canvas_render_geometry {

struct ViewProjection {
    double cameraCenterX = 0.0;
    double cameraCenterY = 0.0;
    double cameraZoom = 1.0;
    double surfaceWidth = 0.0;
    double surfaceHeight = 0.0;
};

struct ViewCornerRadii {
    double topLeft = 0.0;
    double topRight = 0.0;
    double bottomRight = 0.0;
    double bottomLeft = 0.0;
};

ViewProjection sceneProjection(const SceneDisplayInfo& displayInfo);
ViewProjection overlayProjection(const OverlayDisplayInfo& displayInfo);

QPointF canvasToView(double cameraCenterX, double cameraCenterY, double cameraZoom,
                     double surfaceWidth, double surfaceHeight, double x, double y);
QPointF canvasToView(const ViewProjection& projection, double x, double y);

QPointF viewToCanvas(double cameraCenterX, double cameraCenterY, double cameraZoom,
                     double surfaceWidth, double surfaceHeight, const QPointF& position);
QPointF viewToCanvas(const ViewProjection& projection, const QPointF& position);

QRect alignedRectForBounds(const QRectF& bounds, int paddingPx = 1);
QRectF pointBounds(const QPointF& point, double radius);
QRectF rotatedRectBounds(const QPointF& center, double width, double height, double rotationRadians,
                         double strokeWidth);

QPointF rotatePoint(const QPointF& point, const QPointF& center, double radians);

std::uint32_t clampedArrowPointCount(std::uint32_t count);
QVector<QPointF> arrowPointsToView(double cameraCenterX, double cameraCenterY, double cameraZoom,
                                   double surfaceWidth, double surfaceHeight,
                                   const SnowArrowPoint* points, std::uint32_t pointCount);
QVector<QPointF> arrowPointsToView(const ViewProjection& projection, const SnowArrowPoint* points,
                                   std::uint32_t pointCount);
struct ShaftEnds {
    double startTrim = 0;
    bool flatStart = false;
    bool flatEnd = false;
    bool filled = false;
    bool hasOtherHeads = false;

    // Offsets are measured in pen widths. Pinning a curved shaft to a neck
    // can make it longer, so wrap a negative correction into the same cycle
    // for both Qt's pen and the manual flat-cap dash splitter.
    template <typename Stroke>
    void applyDashOffset(Stroke& stroke, double width, double chunkStart = 0) const {
        double offset = (startTrim + chunkStart) / width;
        if (offset < 0) {
            const auto pattern = stroke.dashPattern();
            const double period = std::accumulate(pattern.begin(), pattern.end(), 0.0);
            if (period > 0) {
                offset = std::fmod(offset, period);
                if (offset < 0)
                    offset += period;
            }
        }
        stroke.setDashOffset(offset);
    }
};

ShaftEnds shaftEnds(const SnowArrowheadPrimitive* heads, std::uint32_t count);
inline bool isFillOnlyPolygon(const SnowArrowheadPrimitive& head) {
    return head.kind == SNOW_ARROWHEAD_PRIMITIVE_POLYGON &&
           head.fill_mode == SNOW_ARROWHEAD_FILL_STROKE;
}

QPainterPath arrowheadContour(const ViewProjection& projection, const SnowArrowheadPrimitive& head);
QPainterPath polylinePath(const QVector<QPointF>& points);
QPainterPath arrowPathFromCommands(const ViewProjection& projection,
                                   const SnowArrowPathCommand* commands,
                                   std::uint32_t commandCount);

// Routed paths are engine commands. Raw point streams (e.g. pen contours)
// describe straight segments only, and never require endpoint reconstruction.
template <typename Item>
QPainterPath arrowPath(const ViewProjection& projection, const Item& item) {
    if (item.arrow_path_command_count)
        return arrowPathFromCommands(projection, item.arrow_path_commands,
                                     item.arrow_path_command_count);
    return polylinePath(arrowPointsToView(projection, item.arrow_points, item.arrow_point_count));
}

// Shaft and heads before any outline, independent of the stroke cache.
QRectF arrowInkBounds(const ViewProjection& projection, const SnowCanvasSceneItem& item);
QRectF sceneItemBounds(const SceneDisplayInfo& displayInfo, const SnowSceneDisplayItem& item);
QRectF sceneItemBounds(const SceneDisplayInfo& displayInfo, const SnowCanvasSceneItem& item);
QRectF overlayItemBounds(const OverlayDisplayInfo& displayInfo, const SnowOverlayDisplayItem& item);
QRectF overlayItemBounds(const OverlayDisplayInfo& displayInfo, const SnowCanvasOverlayItem& item);

ViewCornerRadii toViewCornerRadii(const SnowCornerRadii& radii, double zoom, const QRectF& rect);
QPainterPath roundedRectPath(const QRectF& rect, const ViewCornerRadii& radii);
QPainterPath roundedDiamondPath(const QRectF& rect, const SnowCornerRadii& radii);

} // namespace snow_canvas_render_geometry
