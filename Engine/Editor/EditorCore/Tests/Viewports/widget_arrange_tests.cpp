// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <vector>

#include <gtest/gtest.h>

#include "editor_widget_arrange.h"

namespace AE::Editor {
namespace {

TEST(WidgetArrangeTest, AlignLeftBringsEveryLeftEdgeToTheFurthestLeft) {
    const std::vector<prism::Rect> rects{{300.0F, 10.0F, 50.0F, 20.0F}, {120.0F, 90.0F, 80.0F, 40.0F}, {500.0F, 200.0F, 10.0F, 10.0F}};
    const std::vector<prism::Vec2> offsets = AlignOffsets(rects, WidgetAlign::Left);
    EXPECT_FLOAT_EQ(offsets[0].x, -180.0F);
    EXPECT_FLOAT_EQ(offsets[1].x, 0.0F);
    EXPECT_FLOAT_EQ(offsets[2].x, -380.0F);
    for (const prism::Vec2& offset : offsets) {
        EXPECT_FLOAT_EQ(offset.y, 0.0F) << "only the aligned axis moves";
    }
}

TEST(WidgetArrangeTest, AlignRightBottomTopAndCentres) {
    const std::vector<prism::Rect> rects{{0.0F, 0.0F, 100.0F, 50.0F}, {40.0F, 100.0F, 20.0F, 30.0F}};
    EXPECT_FLOAT_EQ(AlignOffsets(rects, WidgetAlign::Right)[1].x, 40.0F) << "right edge 60 to 100";
    EXPECT_FLOAT_EQ(AlignOffsets(rects, WidgetAlign::Top)[1].y, -100.0F);
    EXPECT_FLOAT_EQ(AlignOffsets(rects, WidgetAlign::Bottom)[0].y, 80.0F) << "bottom 50 to 130";
    EXPECT_FLOAT_EQ(AlignOffsets(rects, WidgetAlign::HorizontalCentre)[1].x, 0.0F) << "its centre 50 is already the box's centre";
    const std::vector<prism::Rect> off{{0.0F, 0.0F, 100.0F, 50.0F}, {10.0F, 100.0F, 20.0F, 30.0F}};
    EXPECT_FLOAT_EQ(AlignOffsets(off, WidgetAlign::HorizontalCentre)[1].x, 30.0F) << "centre 20 to 50";
    EXPECT_FLOAT_EQ(AlignOffsets(rects, WidgetAlign::VerticalCentre)[0].y, 40.0F) << "centre 25 to the box's 65";
}

TEST(WidgetArrangeTest, AlignNeedsTwoRectangles) {
    const std::vector<prism::Rect> one{{10.0F, 10.0F, 5.0F, 5.0F}};
    EXPECT_FLOAT_EQ(AlignOffsets(one, WidgetAlign::Left)[0].x, 0.0F);
    EXPECT_TRUE(AlignOffsets({}, WidgetAlign::Left).empty());
}

TEST(WidgetArrangeTest, DistributeKeepsTheEndsAndMakesTheGapsEqual) {
    // Out of order on purpose: the order on the axis decides.
    const std::vector<prism::Rect> rects{{200.0F, 0.0F, 20.0F, 10.0F}, {0.0F, 0.0F, 20.0F, 10.0F}, {500.0F, 0.0F, 20.0F, 10.0F}, {330.0F, 0.0F, 20.0F, 10.0F}};
    const std::vector<prism::Vec2> offsets = DistributeOffsets(rects, true);
    // Ends: 0..20 and 500..520; two middle widgets of 20: total gap 500 - 40 = 460... 4 widgets: 3 gaps.
    // span 520 - occupied 80 = 440; 440 / 3 = 146 remainder 2: gaps 147, 147, 146.
    EXPECT_FLOAT_EQ(offsets[1].x, 0.0F) << "the first stays";
    EXPECT_FLOAT_EQ(offsets[2].x, 0.0F) << "the last stays";
    EXPECT_FLOAT_EQ(rects[0].x + offsets[0].x, 20.0F + 147.0F);
    EXPECT_FLOAT_EQ(rects[3].x + offsets[3].x, 20.0F + 147.0F + 20.0F + 147.0F);
    // The last gap, from the second middle widget's right edge to the last one, is what is left.
    const float secondRight = rects[3].x + offsets[3].x + 20.0F;
    EXPECT_FLOAT_EQ(500.0F - secondRight, 146.0F);
}

TEST(WidgetArrangeTest, DistributeVerticallyAndNeedsThree) {
    const std::vector<prism::Rect> rects{{0.0F, 0.0F, 10.0F, 10.0F}, {0.0F, 15.0F, 10.0F, 10.0F}, {0.0F, 100.0F, 10.0F, 10.0F}};
    const std::vector<prism::Vec2> offsets = DistributeOffsets(rects, false);
    EXPECT_FLOAT_EQ(offsets[1].y, 35.0F) << "the middle one goes to y 50: gaps of 40 either side";
    EXPECT_FLOAT_EQ(offsets[1].x, 0.0F);
    const std::vector<prism::Rect> two{rects[0], rects[2]};
    EXPECT_FLOAT_EQ(DistributeOffsets(two, false)[0].y, 0.0F);
}

TEST(WidgetArrangeTest, AMarqueeTouchesWhatItOverlapsEvenALittle) {
    const std::vector<prism::Rect> rects{{0.0F, 0.0F, 100.0F, 100.0F}, {200.0F, 0.0F, 100.0F, 100.0F}, {0.0F, 200.0F, 100.0F, 100.0F}};
    const std::vector<std::size_t> hit = RectsTouching(rects, prism::Rect{90.0F, 90.0F, 150.0F, 20.0F});
    ASSERT_EQ(hit.size(), 2U);
    EXPECT_EQ(hit[0], 0U);
    EXPECT_EQ(hit[1], 1U);
    EXPECT_TRUE(RectsTouching(rects, prism::Rect{100.0F, 100.0F, 50.0F, 50.0F}).empty()) << "touching an edge only is not overlap";
}

} // namespace
} // namespace AE::Editor
