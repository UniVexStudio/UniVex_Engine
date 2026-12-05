// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// How big the level viewport's picture is drawn while the panels around it are resized. The picture is as big
// as the viewport's rect (every other viewport, the Entity Editor's too, always is). While a divider is being
// dragged it is not remade for every pixel of the drag: a new framebuffer costs more than a frame can spare, so it
// is remade at most every `kMinimumRemakeSeconds`, and in between the picture is shown at its own size (1:1, never
// stretched) in the corner of the rect it was made for. When the drag ends it is exact again at once.

#pragma once

#include <algorithm>
#include <cmath>

namespace AE::Editor {

inline constexpr double kViewportMinimumRemakeSeconds = 0.08;

struct ViewportResizeInput final {
    /// The viewport's rect in UI units and the pixels each unit is drawn with (the render scale included).
    float rectWidth = 0.0F;
    float rectHeight = 0.0F;
    float pixelsPerUnit = 1.0F;
    bool dividerDragging = false;
    /// The size the picture was last made at, in pixels (0: none yet), and when that was.
    float lastWidth = 0.0F;
    float lastHeight = 0.0F;
    double nowSeconds = 0.0;
    double lastRemakeSeconds = 0.0;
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
    const float exactWidth = std::max(1.0F, std::floor(in.rectWidth * scale));
    const float exactHeight = std::max(1.0F, std::floor(in.rectHeight * scale));
    const bool haveLast = in.lastWidth >= 1.0F && in.lastHeight >= 1.0F;
    const bool sameSize = haveLast && in.lastWidth == exactWidth && in.lastHeight == exactHeight;
    const bool tooSoon = in.nowSeconds - in.lastRemakeSeconds < kViewportMinimumRemakeSeconds;
    if (in.dividerDragging && haveLast && !sameSize && tooSoon) {
        plan.renderWidth = in.lastWidth;
        plan.renderHeight = in.lastHeight;
        plan.remake = false;
        // 1:1: the picture covers no more of the rect than its own size, and no more than the rect.
        plan.shownWidth = std::min(in.rectWidth, in.lastWidth / scale);
        plan.shownHeight = std::min(in.rectHeight, in.lastHeight / scale);
        return plan;
    }
    plan.renderWidth = exactWidth;
    plan.renderHeight = exactHeight;
    plan.remake = !sameSize;
    plan.shownWidth = in.rectWidth;
    plan.shownHeight = in.rectHeight;
    return plan;
}

} // namespace AE::Editor
