// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "editor_widget_arrange.h"
#include "editor_widget_image.h"
#include "editor_widget_safe_zone.h"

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

TEST(WidgetSafeZoneTest, OffIsTheWholeScreenAndEachZoneKeepsRoomWhereItShould) {
    const prism::Rect whole = SafeZoneRect(WidgetSafeZone::Off, 1920.0F, 1080.0F);
    EXPECT_FLOAT_EQ(whole.x, 0.0F);
    EXPECT_FLOAT_EQ(whole.w, 1920.0F);
    EXPECT_FLOAT_EQ(whole.h, 1080.0F);

    const prism::Rect tv = SafeZoneRect(WidgetSafeZone::Television, 1920.0F, 1080.0F);
    EXPECT_FLOAT_EQ(tv.w, 1728.0F) << "90% of the width";
    EXPECT_FLOAT_EQ(tv.h, 972.0F) << "90% of the height";
    EXPECT_FLOAT_EQ(tv.x, 96.0F);
    EXPECT_FLOAT_EQ(tv.y, 54.0F);

    const prism::Rect landscape = SafeZoneRect(WidgetSafeZone::PhoneLandscape, 2340.0F, 1080.0F);
    EXPECT_GT(landscape.x, 0.0F) << "room on the short sides";
    EXPECT_FLOAT_EQ(landscape.y, 0.0F);
    EXPECT_FLOAT_EQ(landscape.x + landscape.w, 2340.0F - landscape.x) << "the same on both sides";
    EXPECT_LT(landscape.h, 1080.0F) << "and a little at the bottom for the gesture bar";

    const prism::Rect portrait = SafeZoneRect(WidgetSafeZone::PhonePortrait, 1080.0F, 2340.0F);
    EXPECT_GT(portrait.y, 0.0F);
    EXPECT_FLOAT_EQ(portrait.x, 0.0F);
    EXPECT_FLOAT_EQ(portrait.w, 1080.0F);
    EXPECT_LT(portrait.y + portrait.h, 2340.0F);
}

TEST(WidgetSafeZoneTest, ANegativeOrZeroScreenGivesAnEmptyRectangleNotAnInvertedOne) {
    const prism::Rect none = SafeZoneRect(WidgetSafeZone::Television, 0.0F, -5.0F);
    EXPECT_GE(none.w, 0.0F);
    EXPECT_GE(none.h, 0.0F);
    for (const WidgetSafeZone zone : {WidgetSafeZone::Off, WidgetSafeZone::Television, WidgetSafeZone::PhoneLandscape, WidgetSafeZone::PhonePortrait}) {
        EXPECT_GT(std::string(SafeZoneName(zone)).size(), 0U);
    }
}

TEST(WidgetArrangeTest, ScalingAGroupAboutACornerMovesAndGrowsEachInProportion) {
    const std::vector<prism::Rect> rects{{100.0F, 100.0F, 100.0F, 50.0F}, {300.0F, 200.0F, 100.0F, 50.0F}};
    // About the top-left of the box (100, 100); the box is 300 x 150 and is made twice as wide, same height.
    const std::vector<prism::Rect> scaled = ScaleRectsAbout(rects, prism::Vec2{100.0F, 100.0F}, 2.0F, 1.0F, 4.0F);
    EXPECT_FLOAT_EQ(scaled[0].x, 100.0F);
    EXPECT_FLOAT_EQ(scaled[0].w, 200.0F);
    EXPECT_FLOAT_EQ(scaled[1].x, 500.0F) << "100 + (300 - 100) * 2";
    EXPECT_FLOAT_EQ(scaled[1].w, 200.0F);
    EXPECT_FLOAT_EQ(scaled[1].y, 200.0F);
    EXPECT_FLOAT_EQ(scaled[1].h, 50.0F);
}

TEST(WidgetArrangeTest, ScalingDownNeverMakesAWidgetSmallerThanTheMinimum) {
    const std::vector<prism::Rect> rects{{0.0F, 0.0F, 40.0F, 40.0F}};
    const std::vector<prism::Rect> scaled = ScaleRectsAbout(rects, prism::Vec2{0.0F, 0.0F}, 0.01F, 0.01F, 4.0F);
    EXPECT_FLOAT_EQ(scaled[0].w, 4.0F);
    EXPECT_FLOAT_EQ(scaled[0].h, 4.0F);
}

namespace {
Asset::TextureAsset MakeTexture(const std::uint32_t w, const std::uint32_t h, const std::uint8_t r, const std::uint8_t g, const std::uint8_t b,
                                const std::uint8_t a) {
    Asset::TextureAsset texture;
    texture.width = w;
    texture.height = h;
    texture.format = Asset::TextureAssetFormat::RGBA8Unorm;
    for (std::uint32_t i = 0U; i < w * h; ++i) {
        texture.pixels.push_back(static_cast<std::byte>(r));
        texture.pixels.push_back(static_cast<std::byte>(g));
        texture.pixels.push_back(static_cast<std::byte>(b));
        texture.pixels.push_back(static_cast<std::byte>(a));
    }
    return texture;
}
} // namespace

TEST(WidgetImageTest, PixelsAreRepackedAsAlphaRedGreenBlue) {
    const std::uint8_t white[3] = {255, 255, 255};
    const WidgetImagePixels pixels = MakeWidgetImagePixels(MakeTexture(2U, 2U, 0x11, 0x22, 0x33, 0x80), 512, white, 1.0F);
    ASSERT_EQ(pixels.width, 2);
    ASSERT_EQ(pixels.height, 2);
    EXPECT_EQ(pixels.argb[0], 0x80112233U);
}

TEST(WidgetImageTest, TintAndAlphaMultiplyTheirChannels) {
    const std::uint8_t tint[3] = {255, 128, 0};
    const WidgetImagePixels pixels = MakeWidgetImagePixels(MakeTexture(1U, 1U, 200, 200, 200, 255), 512, tint, 0.5F);
    ASSERT_FALSE(pixels.Empty());
    const std::uint32_t p = pixels.argb[0];
    EXPECT_EQ((p >> 16U) & 255U, 200U) << "red kept";
    EXPECT_EQ((p >> 8U) & 255U, 100U) << "green halved";
    EXPECT_EQ(p & 255U, 0U) << "blue gone";
    EXPECT_EQ(p >> 24U, 128U) << "alpha halved";
}

TEST(WidgetImageTest, ABigPictureIsShrunkByWholeStepsToFit) {
    const std::uint8_t white[3] = {255, 255, 255};
    const WidgetImagePixels pixels = MakeWidgetImagePixels(MakeTexture(2048U, 1024U, 1, 2, 3, 255), 512, white, 1.0F);
    EXPECT_EQ(pixels.width, 512);
    EXPECT_EQ(pixels.height, 256);
    EXPECT_EQ(pixels.argb.size(), 512U * 256U);
}

TEST(WidgetImageTest, WhatTheDesignerCannotReadIsEmpty) {
    const std::uint8_t white[3] = {255, 255, 255};
    Asset::TextureAsset wrongSize = MakeTexture(2U, 2U, 1, 2, 3, 255);
    wrongSize.pixels.pop_back();
    EXPECT_TRUE(MakeWidgetImagePixels(wrongSize, 512, white, 1.0F).Empty());
    Asset::TextureAsset half = MakeTexture(2U, 2U, 1, 2, 3, 255);
    half.format = Asset::TextureAssetFormat::RGBA16Float;
    EXPECT_TRUE(MakeWidgetImagePixels(half, 512, white, 1.0F).Empty());
    EXPECT_TRUE(MakeWidgetImagePixels(Asset::TextureAsset{}, 512, white, 1.0F).Empty());
    EXPECT_TRUE(MakeWidgetImagePixels(MakeTexture(2U, 2U, 1, 2, 3, 255), 0, white, 1.0F).Empty());
}

} // namespace
} // namespace AE::Editor
