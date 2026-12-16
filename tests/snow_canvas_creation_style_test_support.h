#pragma once

#include "snow_canvas_type_conversions.h"
#include "snow_canvas_ffi_handles.h"

#include <QByteArray>
#include <cstdint>

#include <cstdlib>

inline SnowCanvasStyleDefaults textAndArrowTestDefaults() {
    SnowStyleDefaults engine{};
    if (snow_runtime_style_defaults_default(&engine) != SNOW_OK)
        std::abort();
    SnowCanvasStyleDefaults defaults;
    defaults.text = snow_canvas_types::toCanvasTextStyle(engine.text);
    defaults.arrow = snow_canvas_types::toCanvasShapeStyle(engine.arrow);
    return defaults;
}

inline bool commitStandaloneTestText(SnowRuntime runtime, SnowViewport viewport, double x, double y,
                                     const QByteArray& text, double width, double height) {
    SnowTextCommitDraft draft{};
    if (snow_runtime_get_text_creation_style(runtime, SNOW_TEXT_SCENARIO_STANDALONE,
                                             &draft.style) != SNOW_OK)
        return false;
    draft.auto_resize = 1;
    draft.center_x = x;
    draft.center_y = y;
    draft.text_utf8 = text.constData();
    draft.text_utf8_len = static_cast<std::uint32_t>(text.size());
    draft.measured_layout = {width, height, 0, 0};
    ScopedChangedViewportList changed;
    return snow_viewport_commit_text_draft_payload_ex(runtime, viewport, &draft,
                                                      changed.outParam()) == SNOW_OK;
}
