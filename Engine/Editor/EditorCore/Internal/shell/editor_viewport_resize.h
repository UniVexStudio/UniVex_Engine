// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// How big the level viewport's picture is drawn while the panels around it are resized: exactly the viewport's rect,
// every frame, as the Entity Editor's viewport always is. The picture is remade whenever the rect's size changes (while a
// divider drags too), so it is never a stretched or cropped picture of an older size, and its aspect always matches
// what the rect shows.

#pragma once

#include <algorithm>
#include <cmath>

namespace AE::Editor {

struct ViewportResizeInput final {
    /// The viewport's rect in UI units and the pixels each unit is drawn with (the render scale included).
    float rectWidth = 0.0F;
    float rectHeight = 0.0F;
    float pixelsPerUnit = 1.0F;
    /// The size the picture was last made at, in pixels (0: none yet).
    float lastWidth = 0.0F;
    float lastHeight = 0.0F;
};

struct ViewportResizePlan final {
    /// The picture to render, in pixels.
    float renderWidth = 1.0F;
    float renderHeight = 1.0F;
    /// The picture is remade at a new size (false: the last one is reused as it is).
    bool remake = true;
    /// What the picture covers of the rect, in UI units (the whole rect unless it is held at an older size).
    float shownWidth = 0.0F;
    float shownHeight = 0.0F;
};

[[nodiscard]] inline ViewportResizePlan PlanViewportResize(const ViewportResizeInput& in) {
    ViewportResizePlan plan;
    const float scale = in.pixelsPerUnit > 0.0F ? in.pixelsPerUnit : 1.0F;
    plan.renderWidth = std::max(1.0F, std::floor(in.rectWidth * scale));
    plan.renderHeight = std::max(1.0F, std::floor(in.rectHeight * scale));
    plan.remake = !(in.lastWidth == plan.renderWidth && in.lastHeight == plan.renderHeight);
    plan.shownWidth = in.rectWidth;
    plan.shownHeight = in.rectHeight;
    return plan;
}

} // namespace AE::Editor
