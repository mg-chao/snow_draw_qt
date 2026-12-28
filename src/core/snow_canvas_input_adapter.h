#pragma once

#include <QPointF>
#include <Qt>

#include <cstdint>

#include "snow_draw_engine.h"

class QKeyEvent;
class QMouseEvent;
class QTabletEvent;
class QWheelEvent;

namespace snow_canvas_input {

inline constexpr std::uint32_t kMousePointerId = 1;

SnowInputEvent makePointerInput(const QMouseEvent& event, SnowPointerEventType eventType);
SnowInputEvent makePointerInput(const QTabletEvent& event, SnowPointerEventType eventType);
SnowInputEvent makePointerInput(const QPointF& position, Qt::MouseButton button,
                                Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers,
                                SnowPointerEventType eventType);
SnowInputEvent makeWheelInput(const QWheelEvent& event);
SnowInputEvent makeKeyInput(const QKeyEvent& event, SnowKeyEventType eventType);

SnowPointerButton mapButton(Qt::MouseButton button);
std::uint8_t mapButtons(Qt::MouseButtons buttons);
SnowModifiers mapModifiers(Qt::KeyboardModifiers modifiers);
SnowKeyCode mapKeyCode(const QKeyEvent& event, std::uint32_t* outCodepoint);

} // namespace snow_canvas_input
