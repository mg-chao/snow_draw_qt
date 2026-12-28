#include "snow_canvas_input_adapter.h"
#include "snow_draw_qt/snow_canvas_wheel_input.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QTabletEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace snow_canvas_input {

SnowInputEvent makePointerInput(const QMouseEvent& event, SnowPointerEventType eventType) {
    auto input = makePointerInput(event.position(), event.button(), event.buttons(),
                                  event.modifiers(), eventType);
    input.pointer.timestamp_ms = event.timestamp();
    return input;
}

SnowInputEvent makePointerInput(const QTabletEvent& event, SnowPointerEventType eventType) {
    auto input = makePointerInput(event.position(), event.button(), event.buttons(),
                                  event.modifiers(), eventType);
    input.pointer.pointer_id = 2;
    input.pointer.device = SNOW_POINTER_DEVICE_PEN;
    input.pointer.timestamp_ms = event.timestamp();
    if (event.pointingDevice() != nullptr &&
        event.pointingDevice()->capabilities().testFlag(QInputDevice::Capability::Pressure) &&
        std::isfinite(event.pressure())) {
        input.pointer.has_pressure = 1;
        input.pointer.pressure = std::clamp(event.pressure(), 0.0, 1.0);
    }
    return input;
}

SnowInputEvent makePointerInput(const QPointF& position, Qt::MouseButton button,
                                Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers,
                                SnowPointerEventType eventType) {
    SnowInputEvent input{};
    input.kind = SNOW_INPUT_EVENT_POINTER;
    input.pointer.pointer_id = kMousePointerId;
    input.pointer.event_type = eventType;
    input.pointer.device = SNOW_POINTER_DEVICE_MOUSE;
    input.pointer.position_x = position.x();
    input.pointer.position_y = position.y();
    input.pointer.button = mapButton(button);
    input.pointer.buttons = mapButtons(buttons);
    input.pointer.modifiers = mapModifiers(modifiers);
    return input;
}

SnowInputEvent makeWheelInput(const QWheelEvent& event) {
    SnowInputEvent input{};
    input.kind = SNOW_INPUT_EVENT_WHEEL;
    input.wheel.position_x = event.position().x();
    input.wheel.position_y = event.position().y();
    const bool precise = snow_canvas_wheel::usesPreciseDelta(event);
    const QPoint delta = precise ? event.pixelDelta() : event.angleDelta();
    input.wheel.delta_x = delta.x();
    input.wheel.delta_y = delta.y();
    input.wheel.delta_kind = precise ? SNOW_WHEEL_DELTA_PIXEL : SNOW_WHEEL_DELTA_ANGLE;
    input.wheel.modifiers = mapModifiers(event.modifiers());
    return input;
}

SnowInputEvent makeKeyInput(const QKeyEvent& event, SnowKeyEventType eventType) {
    SnowInputEvent input{};
    input.kind = SNOW_INPUT_EVENT_KEY;
    input.key.event_type = eventType;
    input.key.key_code = mapKeyCode(event, &input.key.codepoint);
    auto modifiers = event.modifiers();
    const bool pressed = eventType == SNOW_KEY_EVENT_DOWN;
    // Key events may have been remapped by the command-key resolver. Normalize
    // the transitioning flag so mouse and key input both report the current state.
    switch (event.key()) {
    case Qt::Key_Control:
        modifiers.setFlag(Qt::ControlModifier, pressed);
        break;
    case Qt::Key_Shift:
        modifiers.setFlag(Qt::ShiftModifier, pressed);
        break;
    case Qt::Key_Alt:
        modifiers.setFlag(Qt::AltModifier, pressed);
        break;
    case Qt::Key_Meta:
        modifiers.setFlag(Qt::MetaModifier, pressed);
        break;
    default:
        break;
    }
    input.key.modifiers = mapModifiers(modifiers);
    input.key.repeat = event.isAutoRepeat();
    return input;
}

SnowPointerButton mapButton(Qt::MouseButton button) {
    switch (button) {
    case Qt::LeftButton:
        return SNOW_POINTER_BUTTON_PRIMARY;
    case Qt::RightButton:
        return SNOW_POINTER_BUTTON_SECONDARY;
    case Qt::MiddleButton:
        return SNOW_POINTER_BUTTON_MIDDLE;
    case Qt::NoButton:
    default:
        return SNOW_POINTER_BUTTON_NONE;
    }
}

std::uint8_t mapButtons(Qt::MouseButtons buttons) {
    std::uint8_t value = 0;
    if (buttons.testFlag(Qt::LeftButton)) {
        value |= 0b0000'0001;
    }
    if (buttons.testFlag(Qt::RightButton)) {
        value |= 0b0000'0010;
    }
    if (buttons.testFlag(Qt::MiddleButton)) {
        value |= 0b0000'0100;
    }
    return value;
}

SnowModifiers mapModifiers(Qt::KeyboardModifiers modifiers) {
    SnowModifiers value{};
    value.ctrl = modifiers.testFlag(Qt::ControlModifier);
    value.shift = modifiers.testFlag(Qt::ShiftModifier);
    value.alt = modifiers.testFlag(Qt::AltModifier);
    value.meta = modifiers.testFlag(Qt::MetaModifier);
    return value;
}

SnowKeyCode mapKeyCode(const QKeyEvent& event, std::uint32_t* outCodepoint) {
    if (outCodepoint != nullptr) {
        *outCodepoint = 0;
    }

    switch (event.key()) {
    case Qt::Key_Space:
        return SNOW_KEY_CODE_SPACE;
    case Qt::Key_Escape:
        return SNOW_KEY_CODE_ESCAPE;
    case Qt::Key_Up:
        return SNOW_KEY_CODE_ARROW_UP;
    case Qt::Key_Down:
        return SNOW_KEY_CODE_ARROW_DOWN;
    case Qt::Key_Left:
        return SNOW_KEY_CODE_ARROW_LEFT;
    case Qt::Key_Right:
        return SNOW_KEY_CODE_ARROW_RIGHT;
    case Qt::Key_Backspace:
        return SNOW_KEY_CODE_BACKSPACE;
    case Qt::Key_Delete:
        return SNOW_KEY_CODE_DELETE;
    default:
        break;
    }

    const QString text = event.text();
    const auto codepoints = text.toUcs4();
    if (outCodepoint != nullptr && codepoints.size() == 1 && !text.isEmpty() &&
        text.front().isPrint()) {
        *outCodepoint = codepoints.front();
        return SNOW_KEY_CODE_CHARACTER;
    }

    return SNOW_KEY_CODE_UNKNOWN;
}

} // namespace snow_canvas_input
