// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "editor_soft_keyboard.h"

namespace AE::Editor {
namespace {

TEST(SoftKeyboardTest, AFieldAboveTheKeysIsLeftAlone) {
    // 500 tall window, 220 tall keyboard: the keys start at 280.
    EXPECT_FALSE(KeyboardCoversField(prism::Rect{10.0F, 40.0F, 200.0F, 24.0F}, 500.0F, 220.0F));
    EXPECT_FALSE(KeyboardCoversField(prism::Rect{10.0F, 240.0F, 200.0F, 24.0F}, 500.0F, 220.0F)) << "ends at 264, 16 above the keys";
}

TEST(SoftKeyboardTest, AFieldUnderOrTouchingTheKeysIsCovered) {
    EXPECT_TRUE(KeyboardCoversField(prism::Rect{10.0F, 420.0F, 200.0F, 24.0F}, 500.0F, 220.0F)) << "the dock's search field";
    EXPECT_TRUE(KeyboardCoversField(prism::Rect{10.0F, 250.0F, 200.0F, 24.0F}, 500.0F, 220.0F)) << "ends at 274: less than the margin";
}

TEST(SoftKeyboardTest, NoKeyboardOrNoFieldCoversNothing) {
    EXPECT_FALSE(KeyboardCoversField(prism::Rect{10.0F, 420.0F, 200.0F, 24.0F}, 500.0F, 0.0F));
    EXPECT_FALSE(KeyboardCoversField(prism::Rect{}, 500.0F, 220.0F));
    EXPECT_FALSE(KeyboardCoversField(prism::Rect{10.0F, 420.0F, 200.0F, 24.0F}, 0.0F, 220.0F));
}

TEST(SoftKeyboardTest, TheSimulatedKeyboardOnlyShowsWhileSomethingTakesTyping) {
    EXPECT_FLOAT_EQ(EffectiveKeyboardHeight(0.0F, 260.0F, true, 600.0F), 260.0F);
    EXPECT_FLOAT_EQ(EffectiveKeyboardHeight(0.0F, 260.0F, false, 600.0F), 0.0F);
    EXPECT_FLOAT_EQ(EffectiveKeyboardHeight(300.0F, 0.0F, false, 600.0F), 300.0F) << "the system's own keyboard always counts";
    EXPECT_FLOAT_EQ(EffectiveKeyboardHeight(900.0F, 0.0F, true, 600.0F), 480.0F) << "never more than most of the window";
    EXPECT_FLOAT_EQ(EffectiveKeyboardHeight(-5.0F, 0.0F, true, 600.0F), 0.0F);
}

} // namespace
} // namespace AE::Editor
