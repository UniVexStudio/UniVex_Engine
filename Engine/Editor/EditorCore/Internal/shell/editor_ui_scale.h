// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <cmath>

namespace AE::Editor {

/// The scale the interface is drawn at, as pixels per layout unit.
///
/// `displayScale` is the display's own scale (the OS content scale: 2.0 on a 200% screen), `user` the user's
/// zoom on top of it. With `autoDisplayScale` the display's scale is followed, so a layout unit is the same
/// physical size on every screen; without it only the user's zoom counts. On a touch screen (`fitShortEdge`)
/// the scale is also kept so the shorter edge stays at least `minShortEdge` layout units wide.
[[nodiscard]] inline float ResolveUiScale(const float displayScale, const float user, const int framebufferWidth,
                                          const int framebufferHeight, const bool autoDisplayScale, const bool fitShortEdge,
                                          const float minShortEdge = 500.0F) noexcept {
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

} // namespace AE::Editor
