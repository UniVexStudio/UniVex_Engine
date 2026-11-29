// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "editor_ui_scale.h"

namespace AE::Editor {
namespace {

TEST(EditorUiScaleTest, ADisplayAtOneHundredPercentIsOneToOne) {
    EXPECT_FLOAT_EQ(ResolveUiScale(1.0F, 1.0F, 1920, 1080, true, false), 1.0F);
}

TEST(EditorUiScaleTest, AutoFollowsTheDisplayScaleAndTheUsersZoomAddsToIt) {
    EXPECT_FLOAT_EQ(ResolveUiScale(2.0F, 1.0F, 3840, 2160, true, false), 2.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(1.5F, 1.25F, 2880, 1620, true, false), 1.875F);
}

TEST(EditorUiScaleTest, ManualIgnoresTheDisplayAndUsesOnlyTheUsersZoom) {
    EXPECT_FLOAT_EQ(ResolveUiScale(2.0F, 1.0F, 3840, 2160, false, false), 1.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(2.0F, 1.5F, 3840, 2160, false, false), 1.5F);
}

TEST(EditorUiScaleTest, ATouchScreenKeepsTheShortEdgeWideEnough) {
    // 1080 px short edge: at most 1080 / 500 = 2.16, whatever the display claims.
    EXPECT_FLOAT_EQ(ResolveUiScale(2.75F, 1.0F, 2400, 1080, true, true), 2.16F);
    // A small display is not scaled below one.
    EXPECT_FLOAT_EQ(ResolveUiScale(0.5F, 1.0F, 2400, 1080, true, true), 1.0F);
    // Not a touch screen: the cap does not apply.
    EXPECT_FLOAT_EQ(ResolveUiScale(2.75F, 1.0F, 2400, 1080, true, false), 2.75F);
}

TEST(EditorUiScaleTest, NonsenseInputsFallBackAndTheResultIsBounded) {
    EXPECT_FLOAT_EQ(ResolveUiScale(0.0F, 1.0F, 1920, 1080, true, false), 1.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(-3.0F, 1.0F, 1920, 1080, true, false), 1.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(1.0F, 0.0F, 1920, 1080, true, false), 1.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(3.0F, 3.0F, 1920, 1080, true, false), 4.0F);
    EXPECT_FLOAT_EQ(ResolveUiScale(1.0F, 0.1F, 1920, 1080, true, false), 0.4F);
    EXPECT_FLOAT_EQ(ResolveUiScale(2.0F, 1.0F, 0, 0, true, false), 1.0F) << "no framebuffer yet: only the user's zoom";
}

} // namespace
} // namespace AE::Editor
