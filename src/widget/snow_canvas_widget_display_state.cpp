#include "snow_canvas_widget_display_state.h"

#include "snow_canvas_lifecycle.h"
#include "snow_canvas_text_editor_session.h"

SnowCanvasWidgetDisplayState::SnowCanvasWidgetDisplayState() {
    resetRetainedState();
}

SnowCanvasDisplayCache& SnowCanvasWidgetDisplayState::displayCache() {
    return m_displayCache;
}

const SnowCanvasDisplayCache& SnowCanvasWidgetDisplayState::displayCache() const {
    return m_displayCache;
}

const snow_canvas_state::Snapshot& SnowCanvasWidgetDisplayState::snapshot() const {
    return m_engineState.snapshot();
}

void SnowCanvasWidgetDisplayState::resetRetainedState() {
    resetDocumentRetainedState();
    m_engineState.reset();
}

void SnowCanvasWidgetDisplayState::resetDocumentRetainedState() {
    m_displayCache.reset(SnowColorRgba8{255, 255, 255, 255});
}

std::uint64_t SnowCanvasWidgetDisplayState::initializeEngine(SnowRuntime runtime,
                                                             SnowCanvasViewport& viewport) {
    const snow_canvas_lifecycle::InitializeEngineResult result =
        snow_canvas_lifecycle::initializeEngine(runtime, viewport, m_displayCache);
    return result.viewportId;
}

bool SnowCanvasWidgetDisplayState::refreshState(SnowRuntime runtime, SnowViewport viewport,
                                                snow_canvas_state::Changes* outChanges) {
    return m_engineState.refresh(runtime, viewport, outChanges);
}

SnowCanvasWidgetDisplayState::SyncResult
SnowCanvasWidgetDisplayState::sync(SnowRuntime runtime, SnowViewport viewport,
                                   const QRect& widgetRect, const QFont& font,
                                   SnowCanvasTextEditorSession& textEditorSession) {
    SyncResult result;
    const bool textEditorActive = textEditorSession.isActive();
    const SnowTextStyle previousTextStyle =
        textEditorActive ? textEditorSession.currentTextStyle() : SnowTextStyle{};
    if (textEditorActive)
        result.damage = textEditorSession.editingRegion(font, m_displayCache.sceneInfo());

    if (m_displayCache.sync(runtime, viewport)) {
        result.damage += snow_canvas_display::dirtyRegion(m_displayCache, widgetRect);
        if (textEditorActive) {
            QRegion activeDraftPresentationRegion;
            const bool syncedActiveDraft = textEditorSession.syncActiveDraftPresentation(
                runtime, viewport, font, m_displayCache.sceneInfo(),
                &activeDraftPresentationRegion);
            if (!syncedActiveDraft) {
                textEditorSession.updateGeometry(font, m_displayCache.sceneInfo());
            }
            result.damage += textEditorSession.editingRegion(font, m_displayCache.sceneInfo());
            result.damage += activeDraftPresentationRegion;
        }
    } else {
        result.damage = {};
    }

    snow_canvas_state::Changes changes;
    if (refreshState(runtime, viewport, &changes)) {
        if (textEditorActive && textEditorSession.isActive() &&
            !snow_canvas_state::textStylesEqual(previousTextStyle,
                                                textEditorSession.currentTextStyle()))
            changes.styleToolbarChanged = true;
        result.changes = changes;
    }
    return result;
}
