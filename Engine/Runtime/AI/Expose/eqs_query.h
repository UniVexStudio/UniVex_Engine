// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "vector3.h"

namespace AE::AI {

struct EqsQueryDesc final {
    Math::Vector3 origin{};
    Math::Vector3 target{};
    float ringRadiusMeters = 12.0F;
    float gridStepMeters = 3.0F;
    float preferredTargetDistance = 8.0F;
    float distanceWeight = 1.0F;
    float lineOfSightWeight = 2.0F;
};

struct EqsScoredCandidate final {
    Math::Vector3 position{};
    float score = 0.0F;
    bool hasLineOfSight = true;
};

/// Environment Query System (EQS) candidate generator and multi-factor scorer.
[[nodiscard]] std::vector<EqsScoredCandidate> EvaluateEqsGrid(
    const EqsQueryDesc& desc,
    const std::function<bool(const Math::Vector3& from, const Math::Vector3& to)>& lineOfSightFn = {});

/// AI LOD tick budgeter: scales update interval by distance to the active player/camera.
[[nodiscard]] bool ShouldTickAiAgentThisFrame(std::uint64_t frameIndex, std::uint32_t agentId,
                                              float distanceToViewerMeters) noexcept;

} // namespace AE::AI
