// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "editor_viewport_resize.h"

namespace AE::Editor {
namespace {

TEST(ViewportResizeTest, WithNoDragThePictureIsAlwaysTheRectsExactSize) {
    ViewportResizeInput in;
    in.rectWidth = 800.0F;
    in.rectHeight = 450.0F;
    in.pixelsPerUnit = 1.5F;
    in.lastWidth = 640.0F;
    in.lastHeight = 360.0F;
    in.nowSeconds = 10.0;
    in.lastRemakeSeconds = 9.99;   // even a moment after the last remake: no drag, no holding
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_EQ(plan.renderWidth, 1200.0F);
    EXPECT_EQ(plan.renderHeight, 675.0F);
    EXPECT_TRUE(plan.remake);
    EXPECT_EQ(plan.shownWidth, 800.0F);
    EXPECT_EQ(plan.shownHeight, 450.0F);
}

TEST(ViewportResizeTest, ADragRemakesTheFramebufferAtMostOncePerInterval) {
    ViewportResizeInput in;
    in.rectWidth = 900.0F;
    in.rectHeight = 500.0F;
    in.dividerDragging = true;
    in.lastWidth = 1000.0F;
    in.lastHeight = 500.0F;
    in.lastRemakeSeconds = 5.0;
    in.nowSeconds = 5.01;   // too soon: the picture of 1000x500 is kept
    ViewportResizePlan held = PlanViewportResize(in);
    EXPECT_FALSE(held.remake);
    EXPECT_EQ(held.renderWidth, 1000.0F);
    EXPECT_EQ(held.renderHeight, 500.0F);
    // Shown 1:1 in the corner, never stretched, never past the rect.
    EXPECT_EQ(held.shownWidth, 900.0F);
    EXPECT_EQ(held.shownHeight, 500.0F);
    in.nowSeconds = 5.1;    // time enough: remade at the rect's size
    ViewportResizePlan remade = PlanViewportResize(in);
    EXPECT_TRUE(remade.remake);
    EXPECT_EQ(remade.renderWidth, 900.0F);
    EXPECT_EQ(remade.shownWidth, 900.0F);
}

TEST(ViewportResizeTest, AHeldPictureSmallerThanTheRectCoversOnlyItsOwnSize) {
    ViewportResizeInput in;
    in.rectWidth = 1000.0F;
    in.rectHeight = 600.0F;
    in.dividerDragging = true;
    in.lastWidth = 700.0F;
    in.lastHeight = 400.0F;
    in.lastRemakeSeconds = 1.0;
    in.nowSeconds = 1.02;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_FALSE(plan.remake);
    EXPECT_EQ(plan.shownWidth, 700.0F);
    EXPECT_EQ(plan.shownHeight, 400.0F);
}

TEST(ViewportResizeTest, TheFirstPictureAndATinyRectAreNeverHeldOrZero) {
    ViewportResizeInput in;
    in.rectWidth = 0.2F;
    in.rectHeight = 0.2F;
    in.dividerDragging = true;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_TRUE(plan.remake);
    EXPECT_GE(plan.renderWidth, 1.0F);
    EXPECT_GE(plan.renderHeight, 1.0F);
}

TEST(ViewportResizeTest, ASizeThatDidNotChangeIsNotRemade) {
    ViewportResizeInput in;
    in.rectWidth = 640.0F;
    in.rectHeight = 360.0F;
    in.lastWidth = 640.0F;
    in.lastHeight = 360.0F;
    in.dividerDragging = true;
    in.nowSeconds = 3.0;
    in.lastRemakeSeconds = 3.0;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_FALSE(plan.remake);
    EXPECT_EQ(plan.shownWidth, 640.0F);
}

} // namespace
} // namespace AE::Editor
