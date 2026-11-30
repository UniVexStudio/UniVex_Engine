// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "scene_capture_component.h"

namespace AE::Scene {
namespace {

TEST(SceneCaptureComponentTest, TheDefaultsAreAUsablePicture) {
    EXPECT_TRUE(IsSceneCaptureComponentValid(SceneCaptureComponent{}));
}

TEST(SceneCaptureComponentTest, ASlotNameAndASaneSizeAreRequired) {
    SceneCaptureComponent capture;
    capture.slotName.clear();
    EXPECT_FALSE(IsSceneCaptureComponentValid(capture));
    capture = SceneCaptureComponent{};
    capture.width = kMinimumSceneCaptureSize - 1U;
    EXPECT_FALSE(IsSceneCaptureComponentValid(capture));
    capture = SceneCaptureComponent{};
    capture.height = kMaximumSceneCaptureSize + 1U;
    EXPECT_FALSE(IsSceneCaptureComponentValid(capture));
    capture = SceneCaptureComponent{};
    capture.width = kMaximumSceneCaptureSize;
    capture.height = kMinimumSceneCaptureSize;
    EXPECT_TRUE(IsSceneCaptureComponentValid(capture));
}

} // namespace
} // namespace AE::Scene
