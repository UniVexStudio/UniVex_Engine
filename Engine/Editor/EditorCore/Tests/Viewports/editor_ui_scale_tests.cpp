// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <cmath>

#include "editor_host.h"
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
    // 1080 px short edge: at most 1080 / 833 = 1.2965, whatever the display claims - so a phone shows
    // the same amount of editor at 100% whatever its pixel density (the old default was 2.16, which
    // read as a 200% zoom).
    EXPECT_NEAR(ResolveUiScale(2.75F, 1.0F, 2400, 1080, true, true), 1080.0F / kTouchShortEdgeUnits, 1e-4F);
    EXPECT_NEAR(ResolveUiScale(3.5F, 1.0F, 3200, 1440, true, true), 1440.0F / kTouchShortEdgeUnits, 1e-4F);
    // The zoom on top is a plain factor: 60% of the old default is the new default.
    EXPECT_NEAR(ResolveUiScale(2.75F, 1.0F, 2400, 1080, true, true), 0.6F * 2.16F, 5e-3F);
    EXPECT_NEAR(ResolveUiScale(2.75F, 1.5F, 2400, 1080, true, true), 1.5F * 1080.0F / kTouchShortEdgeUnits, 1e-4F);
    // A small display is not scaled below one.
    EXPECT_FLOAT_EQ(ResolveUiScale(0.5F, 1.0F, 2400, 1080, true, true), 1.0F);
    // Not a touch screen: the cap does not apply.
    EXPECT_FLOAT_EQ(ResolveUiScale(2.75F, 1.0F, 2400, 1080, true, false), 2.75F);
}

TEST(EditorUiScaleTest, TheLauncherZoomAndThePreferencesZoomMultiply) {
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(1.0F, 1.0F), 1.0F);
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(1.5F, 1.0F), 1.5F);
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(1.0F, 0.75F), 0.75F);
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(1.5F, 0.5F), 0.75F);
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(0.0F, 0.8F), 0.8F) << "an unset launcher zoom counts as 1";
    EXPECT_FLOAT_EQ(CombineInterfaceZoom(1.2F, std::nanf("")), 1.2F);
}

TEST(EditorUiScaleTest, ThePreferencesZoomIsKeptAndBounded) {
    SetPreferenceInterfaceScale(0.75F);
    EXPECT_FLOAT_EQ(PreferenceInterfaceScale(), 0.75F);
    SetPreferenceInterfaceScale(10.0F);
    EXPECT_FLOAT_EQ(PreferenceInterfaceScale(), 4.0F);
    SetPreferenceInterfaceScale(-2.0F);
    EXPECT_FLOAT_EQ(PreferenceInterfaceScale(), 1.0F);
    SetPreferenceInterfaceScale(1.0F);
}

TEST(EditorUiScaleTest, PointerAndRenderTargetMathUsesTheRealScaleBelowOneHundredPercent) {
    // The viewports and the touch pad used to raise the scale to 1 before dividing a touch position by
    // it, so at a 60% zoom every tap landed 0.78 of the way to where it was aimed.
    EXPECT_FLOAT_EQ(PixelsPerUnit(0.78F), 0.78F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(1.0F), 1.0F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(2.16F), 2.16F);
    for (const float scale : {0.5F, 0.6F, 0.78F, 1.0F, 1.3F, 2.0F}) {
        const float physical = 640.0F;
        const float unit = physical / PixelsPerUnit(scale);
        EXPECT_NEAR(unit * PixelsPerUnit(scale), physical, 1e-3F) << "a tap maps back to where it was";
    }
    // Nonsense falls back to one; the result stays in a range a render target can use.
    EXPECT_FLOAT_EQ(PixelsPerUnit(0.0F), 1.0F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(-1.0F), 1.0F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(std::nanf("")), 1.0F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(0.01F), 0.25F);
    EXPECT_FLOAT_EQ(PixelsPerUnit(50.0F), 8.0F);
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
