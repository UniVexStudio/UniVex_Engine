// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "raycast_audio_occlusion.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

#include "ray.h"
#include "vector3.h"
#include "i_raycast_system.h"
#include "raycast_hit.h"
#include "raycast_query.h"

namespace AE::Core {

namespace {

[[nodiscard]] bool TryBuildOcclusionRay(const Math::Vector3& from, const Math::Vector3& to,
                                        const Audio::AudioOcclusionQuery& query,
                                        Physics::RaycastQuery& outRay) noexcept {
    const Math::Vector3 delta = to - from;
    const float distanceSquared = Math::LengthSquared(delta);
    if (!std::isfinite(distanceSquared) ||
        distanceSquared < RaycastAudioOcclusion::kMinimumTraceDistanceMeters *
                              RaycastAudioOcclusion::kMinimumTraceDistanceMeters) {
        return false; // source on top of the listener: nothing can be in between
    }
    const float distance = std::sqrt(distanceSquared);
    if (!std::isfinite(distance)) {
        return false;
    }

    outRay.ray.origin = from;
    outRay.ray.direction = delta * (1.0F / distance);
    // Stop just short of the source so a collider wrapped around the emitter does not read as a wall.
    outRay.maxDistance = std::max(0.0F, distance - 0.01F);
    outRay.layerMask = query.layerMask;
    outRay.ignoreEntity = query.sourceEntity;
    outRay.excludedEntities = {};
    return true;
}

} // namespace

RaycastAudioOcclusion::RaycastAudioOcclusion(Scene::IEntityManager& entityManager,
                                                   const Physics::IRaycastSystem& raycastSystem) noexcept
    : m_entityManager(entityManager), m_raycastSystem(raycastSystem) {}

float RaycastAudioOcclusion::QueryOcclusion(const Audio::AudioOcclusionQuery& query) const {
    float answer = 0.0F;
    QueryOcclusionBatch(std::span<const Audio::AudioOcclusionQuery>{&query, 1U},
                        std::span<float>{&answer, 1U});
    return answer;
}

void RaycastAudioOcclusion::QueryOcclusionBatch(
    const std::span<const Audio::AudioOcclusionQuery> queries,
    const std::span<float> outBlockages) const {
    const std::size_t count = std::min(queries.size(), outBlockages.size());
    if (count == 0U) {
        return;
    }

    struct QueryRaySlot final {
        std::size_t queryIndex = 0U;
    };
    std::vector<Physics::RaycastQuery> rayQueries;
    std::vector<QueryRaySlot> rayOwners;
    rayQueries.reserve(count * 3U);
    rayOwners.reserve(count * 3U);

    for (std::size_t i = 0U; i < count; ++i) {
        outBlockages[i] = 0.0F;
        const Audio::AudioOcclusionQuery& query = queries[i];
        const Math::Vector3 earOffset = query.listenerRight * kEarOffsetMeters;
        const Math::Vector3& listener = query.listenerPosition;
        const Math::Vector3& source = query.sourcePosition;
        const std::array<Math::Vector3, 3> origins{listener - earOffset, listener,
                                                   listener + earOffset};
        for (const Math::Vector3& origin : origins) {
            Physics::RaycastQuery rayQuery{};
            if (TryBuildOcclusionRay(origin, source, query, rayQuery)) {
                rayQueries.push_back(rayQuery);
                rayOwners.push_back(QueryRaySlot{i});
            }
        }
    }

    if (rayQueries.empty()) {
        return;
    }

    std::vector<std::optional<Physics::RaycastHit>> rayHits(rayQueries.size());
    m_raycastSystem.RaycastBatch(m_entityManager, rayQueries, rayHits);

    std::vector<int> blockedCounts(count, 0);
    for (std::size_t rayIndex = 0U; rayIndex < rayHits.size(); ++rayIndex) {
        if (rayHits[rayIndex].has_value()) {
            ++blockedCounts[rayOwners[rayIndex].queryIndex];
        }
    }
    for (std::size_t i = 0U; i < count; ++i) {
        outBlockages[i] = static_cast<float>(blockedCounts[i]) / 3.0F;
    }
}

} // namespace AE::Core
