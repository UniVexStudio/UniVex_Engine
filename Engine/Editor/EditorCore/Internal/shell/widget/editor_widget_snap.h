// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Core.h"

#include <span>
#include <vector>

namespace AE::Editor {

/// A guide line drawn while a widget is held: the edge or centre it snapped to. All in design pixels.
struct WidgetSnapGuide {
    /// True: a vertical line at x = `position`, from y = `from` to y = `to`. False: horizontal.
    bool vertical = true;
    float position = 0.0F;
    float from = 0.0F;
    float to = 0.0F;
};

struct WidgetSnapOptions {
    /// Snaps when an edge or centre is this close (design pixels). 0 or less: no widget snapping.
    float threshold = 6.0F;
    /// Grid size in design pixels (0: no grid). The grid snaps an axis that no widget snapped.
    float grid = 0.0F;
};

struct WidgetSnapResult {
    /// What to add to the moved rectangle.
    prism::Vec2 offset{};
    bool snappedX = false;
    bool snappedY = false;
    std::vector<WidgetSnapGuide> guides;
};

/// The edges of a rectangle a resize moves.
enum WidgetEdge : unsigned {
    kEdgeLeft = 1U,
    kEdgeTop = 2U,
    kEdgeRight = 4U,
    kEdgeBottom = 8U,
};

/// Where `moving` should be nudged so its left, centre or right (and top, middle or bottom) lines
/// up with those of the `targets` and of the `canvas`, when within the threshold. The nearest line
/// on each axis wins; ties keep the first target. Pure: no window, no entities.
[[nodiscard]] WidgetSnapResult SnapMove(const prism::Rect& moving, std::span<const prism::Rect> targets, const prism::Rect& canvas,
                                        const WidgetSnapOptions& options);

/// `rect` with the edges named in `edges` (WidgetEdge bits) pulled to the nearest line of the
/// targets and canvas within the threshold (or the grid). The edges not named stay where they are.
[[nodiscard]] prism::Rect SnapResize(const prism::Rect& rect, unsigned edges, std::span<const prism::Rect> targets,
                                     const prism::Rect& canvas, const WidgetSnapOptions& options,
                                     std::vector<WidgetSnapGuide>* guides = nullptr);

} // namespace AE::Editor
