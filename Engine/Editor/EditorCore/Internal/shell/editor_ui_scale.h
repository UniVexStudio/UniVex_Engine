// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <cmath>

namespace AE::Editor {

/// How many layout units a touch screen's shorter edge shows at the default zoom. The interface is
/// drawn no larger than that: a layout unit is at most `shortEdge / kTouchShortEdgeUnits` pixels, so a
/// phone shows the same amount of editor at 100% whatever its pixel density (a 1080 px short edge
/// gives 1.3 px per unit). The Hub's zoom and the Interface settings zoom multiply on top.
inline constexpr float kTouchShortEdgeUnits = 833.0F;

/// The scale the interface is drawn at, as pixels per layout unit.
///
/// `displayScale` is the display's own scale (the OS content scale: 2.0 on a 200% screen), `user` the user's
/// zoom on top of it. With `autoDisplayScale` the display's scale is followed, so a layout unit is the same
/// physical size on every screen; without it only the user's zoom counts. On a touch screen (`fitShortEdge`)
/// the scale is also kept so the shorter edge stays at least `minShortEdge` layout units wide.
[[nodiscard]] inline float ResolveUiScale(const float displayScale, const float user, const int framebufferWidth,
                                          const int framebufferHeight, const bool autoDisplayScale, const bool fitShortEdge,
                                          const float minShortEdge = kTouchShortEdgeUnits) noexcept {
    const float safeUser = std::isfinite(user) && user > 0.0F ? user : 1.0F;
    const float display = std::isfinite(displayScale) && displayScale > 0.0F ? displayScale : 1.0F;
    if (framebufferWidth <= 0 || framebufferHeight <= 0) {
        return std::clamp(safeUser, 0.4F, 4.0F);
    }
    float base = autoDisplayScale ? display : 1.0F;
    if (fitShortEdge) {
        const float maxScale = std::max(1.0F, static_cast<float>(std::min(framebufferWidth, framebufferHeight)) / minShortEdge);
        base = std::clamp(base, 1.0F, maxScale);
    }
    return std::clamp(base * safeUser, 0.4F, 4.0F);
}

/// The zoom the user has asked for: the launcher's (or `--ui-scale`) times the one in Preferences > Interface.
/// Either one alone is 1 when unset; a value that is not a positive number counts as 1.
[[nodiscard]] inline float CombineInterfaceZoom(const float launcher, const float preference) noexcept {
    const auto sane = [](const float value) { return std::isfinite(value) && value > 0.0F ? value : 1.0F; };
    return sane(launcher) * sane(preference);
}

/// Physical pixels per layout unit, for turning a pointer position or a render-target size from one to the
/// other. It is the scale itself, at any zoom: raising it to 1 (as the viewports and the touch pad did)
/// puts a tap or a click in the wrong place whenever the interface is drawn below 100%.
[[nodiscard]] inline float PixelsPerUnit(const float dpiScale) noexcept {
    return std::isfinite(dpiScale) && dpiScale > 0.0F ? std::clamp(dpiScale, 0.25F, 8.0F) : 1.0F;
}

} // namespace AE::Editor
