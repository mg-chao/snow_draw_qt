#include "snow_canvas_interaction.h"

#include <QWidget>

namespace snow_canvas_interaction {

bool Controller::isEnabled() const {
    return m_enabled;
}

void Controller::setEnabled(QWidget& widget, bool enabled) {
    m_enabled = enabled;
    if (!enabled)
        releasePointerCapture(widget);
}

void Controller::releasePointerCapture(QWidget& widget) {
    if (m_capturedPointerId != 0) {
        m_capturedPointerId = 0;
        widget.releaseMouse();
    }
}

void Controller::syncPointerCapture(QWidget& widget, bool active) {
    if (!active) {
        releasePointerCapture(widget);
    }
}

void Controller::applyOutput(QWidget& widget, const SnowInteractionOutput& output) {
    if (!m_enabled)
        return;
    switch (output.capture_kind) {
    case SNOW_POINTER_CAPTURE_CAPTURE:
        if (m_capturedPointerId == 0) {
            m_capturedPointerId = output.capture_pointer_id;
            widget.grabMouse();
        } else {
            m_capturedPointerId = output.capture_pointer_id;
        }
        break;
    case SNOW_POINTER_CAPTURE_RELEASE:
        releasePointerCapture(widget);
        break;
    case SNOW_POINTER_CAPTURE_NO_CHANGE:
    default:
        break;
    }
}

} // namespace snow_canvas_interaction
