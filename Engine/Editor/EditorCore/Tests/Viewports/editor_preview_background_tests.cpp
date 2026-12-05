// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <algorithm>

#include "editor_preview_background.h"

namespace AE::Editor {
namespace {

constexpr std::array<float, 3> kCustom{0.2F, 0.4F, 0.6F};
constexpr std::array<float, 3> kTheme{0.10F, 0.11F, 0.13F};

TEST(PreviewBackgroundTest, TheDefaultIsABrightNeutralThatContrastsWithAMetalAndWithAWhiteSurface) {
    const std::array<float, 3> shown = ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::StudioLight), kCustom, kTheme);
    EXPECT_GT(PreviewBackgroundLuminance(shown), 0.7F) << "bright, so the preview reads at once";
    EXPECT_LT(PreviewBackgroundLuminance(shown), 0.95F) << "not white: a white surface still stands out from it";
    // Neutral: no channel is far from the others.
    EXPECT_LT(std::max({shown[0], shown[1], shown[2]}) - std::min({shown[0], shown[1], shown[2]}), 0.06F);
}

TEST(PreviewBackgroundTest, EveryModeChoosesItsOwnColourAndTheThemeAndCustomModesFollowTheirInputs) {
    EXPECT_EQ(ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::Custom), kCustom, kTheme), kCustom);
    EXPECT_EQ(ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::FollowTheme), kCustom, kTheme), kTheme);
    const float grey = PreviewBackgroundLuminance(ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::NeutralGrey), kCustom, kTheme));
    const float dark = PreviewBackgroundLuminance(ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::Dark), kCustom, kTheme));
    const float light = PreviewBackgroundLuminance(ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::StudioLight), kCustom, kTheme));
    EXPECT_LT(dark, grey);
    EXPECT_LT(grey, light);
    EXPECT_EQ(PreviewBackgroundNames().size(), static_cast<std::size_t>(kPreviewBackgroundModeCount));
}

TEST(PreviewBackgroundTest, AnUnknownModeShowsTheDefault) {
    EXPECT_EQ(ResolvePreviewBackground(99, kCustom, kTheme),
              ResolvePreviewBackground(static_cast<std::int64_t>(PreviewBackgroundMode::StudioLight), kCustom, kTheme));
}

} // namespace
} // namespace AE::Editor
