// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Core.h"

#include <algorithm>

namespace AE::Editor {

/// Whether a text field at `field` (layout units) is hidden by a soft keyboard `keyboardHeight` tall over the bottom of
/// a window `windowHeight` tall, wanting `margin` units of air above the keys.
///
/// The editor does not push its whole window up when the keyboard opens (the dock, the viewport and the panels stay
/// where they are); when this says the field the user is typing in is covered, a typing strip is shown just above the
/// keyboard instead, editing that field.
[[nodiscard]] inline bool KeyboardCoversField(const prism::Rect& field, const float windowHeight, const float keyboardHeight,
                                              const float margin = 8.0F) noexcept {
    if (keyboardHeight <= 0.0F || field.w <= 0.0F || field.h <= 0.0F || windowHeight <= 0.0F) {
        return false;
    }
    return field.bottom() + margin > windowHeight - keyboardHeight;
}

/// The height of the soft keyboard to plan for: what the system reports, or, when the keyboard is only simulated (to
/// check the touch layout on a computer) and something takes typing, the simulated height. Never more than the window.
[[nodiscard]] inline float EffectiveKeyboardHeight(const float reported, const float simulated, const bool typing,
                                                   const float windowHeight) noexcept {
    const float height = std::max(reported, typing ? simulated : 0.0F);
    return std::clamp(height, 0.0F, std::max(0.0F, windowHeight * 0.8F));
}

} // namespace AE::Editor
