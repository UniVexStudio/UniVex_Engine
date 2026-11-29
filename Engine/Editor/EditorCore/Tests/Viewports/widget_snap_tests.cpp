// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <vector>

#include <gtest/gtest.h>

#include "editor_widget_snap.h"

namespace AE::Editor {
namespace {

const prism::Rect kCanvas{0.0F, 0.0F, 1920.0F, 1080.0F};

TEST(WidgetSnapTest, ALeftEdgeNearASiblingsLeftEdgeSnapsToIt) {
    const prism::Rect sibling{400.0F, 300.0F, 200.0F, 100.0F};
    const std::vector<prism::Rect> targets{sibling};
    const WidgetSnapResult result = SnapMove(prism::Rect{404.0F, 700.0F, 120.0F, 60.0F}, targets, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_TRUE(result.snappedX);
    EXPECT_FLOAT_EQ(result.offset.x, -4.0F);
    EXPECT_FALSE(result.snappedY);
    ASSERT_EQ(result.guides.size(), 1U);
    EXPECT_TRUE(result.guides[0].vertical);
    EXPECT_FLOAT_EQ(result.guides[0].position, 400.0F);
    // The guide reaches both widgets.
    EXPECT_FLOAT_EQ(result.guides[0].from, 300.0F);
    EXPECT_FLOAT_EQ(result.guides[0].to, 760.0F);
}

TEST(WidgetSnapTest, CentresAlignToo) {
    const std::vector<prism::Rect> targets{prism::Rect{800.0F, 100.0F, 400.0F, 100.0F}};
    // Its centre (x 1000 + 3) is near the sibling's centre (1000).
    const WidgetSnapResult result = SnapMove(prism::Rect{943.0F, 500.0F, 120.0F, 60.0F}, targets, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_TRUE(result.snappedX);
    EXPECT_FLOAT_EQ(result.offset.x, -3.0F);
}

TEST(WidgetSnapTest, FartherThanTheThresholdDoesNotSnap) {
    const std::vector<prism::Rect> targets{prism::Rect{400.0F, 300.0F, 200.0F, 100.0F}};
    const WidgetSnapResult result = SnapMove(prism::Rect{412.0F, 700.0F, 120.0F, 60.0F}, targets, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_FALSE(result.snappedX);
    EXPECT_FLOAT_EQ(result.offset.x, 0.0F);
    EXPECT_TRUE(result.guides.empty());
}

TEST(WidgetSnapTest, TheNearestLineWinsAndEachAxisSnapsByItself) {
    const std::vector<prism::Rect> targets{prism::Rect{400.0F, 300.0F, 200.0F, 100.0F}, prism::Rect{405.0F, 640.0F, 80.0F, 40.0F}};
    const WidgetSnapResult result = SnapMove(prism::Rect{403.0F, 636.0F, 120.0F, 60.0F}, targets, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_TRUE(result.snappedX);
    EXPECT_FLOAT_EQ(result.offset.x, 2.0F) << "405 is 2 away; 400 is 3 away";
    EXPECT_TRUE(result.snappedY);
    EXPECT_FLOAT_EQ(result.offset.y, 4.0F);
}

TEST(WidgetSnapTest, TheCanvasEdgesAndCentreAreSnapLinesToo) {
    const WidgetSnapResult edge = SnapMove(prism::Rect{3.0F, 400.0F, 100.0F, 50.0F}, {}, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_FLOAT_EQ(edge.offset.x, -3.0F);
    const WidgetSnapResult centre = SnapMove(prism::Rect{912.0F, 400.0F, 100.0F, 50.0F}, {}, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_FLOAT_EQ(centre.offset.x, -2.0F) << "its centre 962 to the canvas centre 960";
}

TEST(WidgetSnapTest, TheGridSnapsAnAxisNoWidgetSnapped) {
    const WidgetSnapResult result = SnapMove(prism::Rect{405.0F, 303.0F, 100.0F, 50.0F}, {}, kCanvas, WidgetSnapOptions{0.0F, 8.0F});
    EXPECT_FLOAT_EQ(result.offset.x, 3.0F) << "405 to 408";
    EXPECT_FLOAT_EQ(result.offset.y, 1.0F) << "303 to 304";
    EXPECT_TRUE(result.guides.empty());
    // A widget line beats the grid on its axis.
    const std::vector<prism::Rect> targets{prism::Rect{401.0F, 900.0F, 50.0F, 50.0F}};
    const WidgetSnapResult mixed = SnapMove(prism::Rect{405.0F, 303.0F, 100.0F, 50.0F}, targets, kCanvas, WidgetSnapOptions{6.0F, 8.0F});
    EXPECT_TRUE(mixed.snappedX);
    EXPECT_FLOAT_EQ(mixed.offset.x, -4.0F);
    EXPECT_FLOAT_EQ(mixed.offset.y, 1.0F);
}

TEST(WidgetSnapTest, ZeroThresholdAndZeroGridChangeNothing) {
    const std::vector<prism::Rect> targets{prism::Rect{400.0F, 300.0F, 200.0F, 100.0F}};
    const WidgetSnapResult result = SnapMove(prism::Rect{401.0F, 301.0F, 100.0F, 50.0F}, targets, kCanvas, WidgetSnapOptions{0.0F, 0.0F});
    EXPECT_FLOAT_EQ(result.offset.x, 0.0F);
    EXPECT_FLOAT_EQ(result.offset.y, 0.0F);
    EXPECT_FALSE(result.snappedX);
    EXPECT_FALSE(result.snappedY);
}

TEST(WidgetSnapTest, ResizePullsOnlyTheNamedEdges) {
    const std::vector<prism::Rect> targets{prism::Rect{700.0F, 100.0F, 100.0F, 100.0F}};
    std::vector<WidgetSnapGuide> guides;
    // The right edge (x 697) is near the sibling's left edge (700); the left edge is not touched.
    const prism::Rect snapped =
        SnapResize(prism::Rect{500.0F, 300.0F, 197.0F, 80.0F}, kEdgeRight, targets, kCanvas, WidgetSnapOptions{6.0F, 0.0F}, &guides);
    EXPECT_FLOAT_EQ(snapped.x, 500.0F);
    EXPECT_FLOAT_EQ(snapped.right(), 700.0F);
    EXPECT_FLOAT_EQ(snapped.y, 300.0F);
    EXPECT_FLOAT_EQ(snapped.bottom(), 380.0F);
    ASSERT_EQ(guides.size(), 1U);
    EXPECT_TRUE(guides[0].vertical);
    EXPECT_FLOAT_EQ(guides[0].position, 700.0F);
}

TEST(WidgetSnapTest, ResizeFromTheTopLeftSnapsBothEdgesToTheCanvasOrTheGrid) {
    const prism::Rect snapped =
        SnapResize(prism::Rect{4.0F, 3.0F, 200.0F, 100.0F}, kEdgeLeft | kEdgeTop, {}, kCanvas, WidgetSnapOptions{6.0F, 0.0F});
    EXPECT_FLOAT_EQ(snapped.x, 0.0F);
    EXPECT_FLOAT_EQ(snapped.y, 0.0F);
    EXPECT_FLOAT_EQ(snapped.right(), 204.0F) << "the right edge did not move";
    const prism::Rect onGrid =
        SnapResize(prism::Rect{100.0F, 100.0F, 203.0F, 100.0F}, kEdgeRight, {}, kCanvas, WidgetSnapOptions{0.0F, 16.0F});
    EXPECT_FLOAT_EQ(onGrid.right(), 304.0F);
}

} // namespace
} // namespace AE::Editor
