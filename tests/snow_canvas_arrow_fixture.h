#pragma once

#include "snow_canvas_display_item.h"

#include <array>
#include <cstdlib>
#include <vector>

namespace snow_canvas_test {

// Standalone renderer tests and benchmarks use the same Rust geometry as a
// viewport patch. The returned item owns the copied path and endpoint data.
inline SnowCanvasSceneItem resolvedArrow(SnowSceneDisplayItem source, bool hover = false) {
    std::vector<SnowArrowPathCommand> path(2 * source.arrow_point_count);
    std::array<SnowArrowheadPrimitive, SNOW_ARROWHEAD_PRIMITIVE_CAPACITY> heads;
    std::size_t commandCount = 0;
    std::size_t headCount = 0;
    if (snow_build_arrow_path(source.arrow_points, source.arrow_point_count, source.arrow_type,
                              source.arrow_start_head, source.arrow_end_head,
                              source.arrow_stroke_style, source.stroke_width, source.arrow_ratio,
                              hover, path.data(), path.size(), &commandCount, heads.data(),
                              heads.size(), &headCount) != SNOW_OK)
        std::abort();
    source.arrow_path_commands = path.data();
    source.arrow_path_command_count = static_cast<std::uint32_t>(commandCount);
    source.arrowhead_primitives = heads.data();
    source.arrowhead_primitive_count = static_cast<std::uint32_t>(headCount);
    return SnowCanvasSceneItem(source);
}

inline SnowCanvasOverlayItem arrowHover(const SnowSceneDisplayItem& scene, double zoom) {
    const auto geometry = resolvedArrow(scene, true);
    SnowOverlayDisplayItem hover{};
    hover.kind = SNOW_OVERLAY_DISPLAY_ITEM_FOCUS_CONNECTION;
    hover.stroke = {64, 150, 255, 255};
    hover.stroke_width = 1.0 / zoom;
    hover.arrow_stroke_style = SNOW_STROKE_STYLE_SOLID;
    hover.arrow_type = geometry.arrow_type;
    hover.arrow_start_head = geometry.arrow_start_head;
    hover.arrow_end_head = geometry.arrow_end_head;
    hover.arrow_ratio = geometry.arrow_ratio;
    hover.arrow_points = geometry.arrow_points;
    hover.arrow_point_count = geometry.arrow_point_count;
    hover.arrow_path_commands = geometry.arrow_path_commands;
    hover.arrow_path_command_count = geometry.arrow_path_command_count;
    hover.arrowhead_primitives = geometry.arrowhead_primitives;
    hover.arrowhead_primitive_count = geometry.arrowhead_primitive_count;
    return SnowCanvasOverlayItem(hover);
}

} // namespace snow_canvas_test
