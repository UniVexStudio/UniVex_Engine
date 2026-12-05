// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// What a material or shader preview is drawn in front of. The choice is a setting
// (editor.preview.backgroundMode / .backgroundColor), not a colour in the window code: a bright neutral by
// default so a surface can be judged at a glance, a mid grey for judging value, a dark one for glow, the
// editor theme's own, or a colour of the author's.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace AE::Editor {

enum class PreviewBackgroundMode : std::int64_t {
    StudioLight = 0,
    NeutralGrey = 1,
    Dark = 2,
    FollowTheme = 3,
    Custom = 4,
};

inline constexpr std::int64_t kPreviewBackgroundModeCount = 5;

[[nodiscard]] inline std::vector<std::string> PreviewBackgroundNames() {
    return {"Studio Light", "Neutral Grey", "Dark", "Follow Theme", "Custom"};
}

/// The backdrop colour (red, green, blue, 0..1). `custom` and `theme` are what the Custom and Follow Theme
/// modes show; an unknown mode shows the default (Studio Light).
[[nodiscard]] inline std::array<float, 3> ResolvePreviewBackground(const std::int64_t mode, const std::array<float, 3>& custom,
                                                                   const std::array<float, 3>& theme) {
    switch (static_cast<PreviewBackgroundMode>(mode)) {
        case PreviewBackgroundMode::NeutralGrey: return {0.50F, 0.50F, 0.50F};
        case PreviewBackgroundMode::Dark: return {0.12F, 0.12F, 0.13F};
        case PreviewBackgroundMode::FollowTheme: return theme;
        case PreviewBackgroundMode::Custom: return custom;
        case PreviewBackgroundMode::StudioLight:
        default: return {0.84F, 0.85F, 0.87F};
    }
}

/// Relative luminance (sRGB weights) of a colour, to tell whether a preview's backdrop is bright.
[[nodiscard]] inline float PreviewBackgroundLuminance(const std::array<float, 3>& colour) {
    return 0.2126F * colour[0] + 0.7152F * colour[1] + 0.0722F * colour[2];
}

} // namespace AE::Editor
