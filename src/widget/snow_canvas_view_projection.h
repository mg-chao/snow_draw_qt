#pragma once

#include <QMouseEvent>
#include <QRegion>
#include <QTransform>
#include <QtMath>
#include <cmath>
#include <optional>

// The engine draws an axis-aligned surface. Only the final widget projection
// and the inverse input projection rotate. A diagonal-sized surface covers all
// angles without resizing the engine at each tick of a rotation gesture.
struct SnowCanvasViewProjection {
    qreal degrees = 0;
    QTransform toWidget;
    QTransform toSurface;
    QSize size;

    qreal rotationRadians() const {
        return qDegreesToRadians(degrees);
    }

    void configure(QSize view, qreal angle) {
        degrees = angle;
        size = view;
        toWidget.reset();
        if (angle != 0 && !view.isEmpty()) {
            const int side = qCeil(std::hypot(view.width(), view.height()));
            size = {side, side};
            toWidget.translate(view.width() / 2.0, view.height() / 2.0)
                .rotate(angle)
                .translate(-side / 2.0, -side / 2.0);
        }
        toSurface = toWidget.inverted();
    }

    // Mapping a region as a polygon would turn even one rectangle into a
    // scanline per row. Keep the conservative bounds of each damaged tile.
    static QRegion mapped(const QTransform& transform, const QRegion& region) {
        if (transform.isIdentity())
            return region;
        QRegion result;
        for (const auto& rect : region)
            result += transform.mapRect(QRectF(rect)).adjusted(-1, -1, 1, 1).toAlignedRect();
        return result;
    }

    QRegion surfaceDamage(const QRegion& widgetRegion) const {
        return mapped(toSurface, widgetRegion);
    }

    QRegion damage(const QRegion& region) const {
        return mapped(toWidget, region);
    }
};

// Reuse the original event on the common path. Keep global coordinates and
// the original event's acceptance for context menus and mouse capture.
class SnowCanvasSurfaceMouseEvent {
  public:
    SnowCanvasSurfaceMouseEvent(QMouseEvent*& event, const SnowCanvasViewProjection& projection)
        : original(event) {
        if (projection.degrees != 0) {
            mapped.emplace(event->type(), projection.toSurface.map(event->position()),
                           event->scenePosition(), event->globalPosition(), event->button(),
                           event->buttons(), event->modifiers(), event->source(),
                           event->pointingDevice());
            mapped->setTimestamp(event->timestamp());
            mapped->setAccepted(event->isAccepted());
            event = &*mapped;
        }
    }
    ~SnowCanvasSurfaceMouseEvent() {
        if (mapped)
            original->setAccepted(mapped->isAccepted());
    }

  private:
    QMouseEvent* original;
    std::optional<QMouseEvent> mapped;
};
