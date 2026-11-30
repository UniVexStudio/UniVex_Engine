// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "scene_capture_component.h"

namespace AE::Scene {

bool IsSceneCaptureComponentValid(const SceneCaptureComponent& component) noexcept {
    return !component.slotName.empty() && component.slotName.size() <= 64U &&
           component.width >= kMinimumSceneCaptureSize && component.width <= kMaximumSceneCaptureSize &&
           component.height >= kMinimumSceneCaptureSize && component.height <= kMaximumSceneCaptureSize;
}

} // namespace AE::Scene
