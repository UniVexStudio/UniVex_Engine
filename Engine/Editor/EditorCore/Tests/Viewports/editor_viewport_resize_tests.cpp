// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "editor_viewport_resize.h"

namespace AE::Editor {
namespace {

TEST(ViewportResizeTest, ThePictureIsAlwaysTheRectsExactSizeInPixels) {
    ViewportResizeInput in;
    in.rectWidth = 800.0F;
    in.rectHeight = 450.0F;
    in.pixelsPerUnit = 1.5F;
    in.lastWidth = 640.0F;
    in.lastHeight = 360.0F;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_EQ(plan.renderWidth, 1200.0F);
    EXPECT_EQ(plan.renderHeight, 675.0F);
    EXPECT_TRUE(plan.remake);
    EXPECT_EQ(plan.shownWidth, 800.0F);
    EXPECT_EQ(plan.shownHeight, 450.0F);
}

TEST(ViewportResizeTest, EveryChangeOfTheRectFollowsAtOnceWithTheAspectOfTheRect) {
    ViewportResizeInput in;
    in.pixelsPerUnit = 2.0F;
    in.lastWidth = 2400.0F;
    in.lastHeight = 1000.0F;
    // A divider dragged a little at a time: each step is the picture's size, never an older one.
    for (float width = 1000.0F; width > 700.0F; width -= 37.0F) {
        in.rectWidth = width;
        in.rectHeight = 500.0F;
        const ViewportResizePlan plan = PlanViewportResize(in);
        EXPECT_EQ(plan.renderWidth, std::floor(width * 2.0F));
        EXPECT_EQ(plan.renderHeight, 1000.0F);
        EXPECT_EQ(plan.shownWidth, width);
        EXPECT_EQ(plan.shownHeight, 500.0F);
        EXPECT_TRUE(plan.remake);
        in.lastWidth = plan.renderWidth;
        in.lastHeight = plan.renderHeight;
    }
}

TEST(ViewportResizeTest, ASizeThatDidNotChangeIsNotRemade) {
    ViewportResizeInput in;
    in.rectWidth = 640.0F;
    in.rectHeight = 360.0F;
    in.lastWidth = 640.0F;
    in.lastHeight = 360.0F;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_FALSE(plan.remake);
    EXPECT_EQ(plan.shownWidth, 640.0F);
}

TEST(ViewportResizeTest, ATinyRectIsNeverZero) {
    ViewportResizeInput in;
    in.rectWidth = 0.2F;
    in.rectHeight = 0.2F;
    const ViewportResizePlan plan = PlanViewportResize(in);
    EXPECT_GE(plan.renderWidth, 1.0F);
    EXPECT_GE(plan.renderHeight, 1.0F);
}

} // namespace
} // namespace AE::Editor
