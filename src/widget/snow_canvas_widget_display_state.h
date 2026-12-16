#pragma once

#include "snow_canvas_display_cache.h"
#include "snow_canvas_state.h"

#include <QFont>
#include <QRect>
#include <QRegion>

#include <optional>

class SnowCanvasTextEditorSession;
class SnowCanvasViewport;

class SnowCanvasWidgetDisplayState final {
  public:
    SnowCanvasWidgetDisplayState();

    SnowCanvasDisplayCache& displayCache();
    const SnowCanvasDisplayCache& displayCache() const;
    const snow_canvas_state::Snapshot& snapshot() const;

    void resetRetainedState();
    void resetDocumentRetainedState();
    std::uint64_t initializeEngine(SnowRuntime runtime, SnowCanvasViewport& viewport);
    bool refreshState(SnowRuntime runtime, SnowViewport viewport,
                      snow_canvas_state::Changes* outChanges = nullptr);
    struct SyncResult {
        QRegion damage;
        std::optional<snow_canvas_state::Changes> changes;
    };
    SyncResult sync(SnowRuntime runtime, SnowViewport viewport, const QRect& widgetRect,
                    const QFont& font, SnowCanvasTextEditorSession& textEditorSession);

  private:
    SnowCanvasDisplayCache m_displayCache;
    snow_canvas_state::Store m_engineState;
};
