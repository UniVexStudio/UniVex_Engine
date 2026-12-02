// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "entity.h"
#include "vector3.h"

namespace AE::Physics {

/// One contact vertex inside a ContactManifold between two colliding bodies. Accumulated
/// normal/tangent impulses allow iterative Sequential Impulse warm-starting across physics substeps.
struct ContactPoint final {
    Math::Vector3 worldPointA{};
    Math::Vector3 worldPointB{};
    float penetrationDepth = 0.0F;
    float normalImpulse = 0.0F;
    float tangentImpulse1 = 0.0F;
    float tangentImpulse2 = 0.0F;
    std::uint32_t featureId = 0U;

    [[nodiscard]] bool operator==(const ContactPoint&) const noexcept = default;
};

/// Multi-point contact manifold between `first` and `second`. `normal` follows CollisionPair's
/// convention: unit vector pointing from `first` toward `second`.
struct ContactManifold final {
    static constexpr std::size_t kMaximumContactPoints = 4U;

    Scene::Entity first{};
    Scene::Entity second{};
    Math::Vector3 normal{};
    float penetrationDepth = 0.0F;
    std::array<ContactPoint, kMaximumContactPoints> points{};
    std::size_t pointCount = 0U;

    [[nodiscard]] bool operator==(const ContactManifold&) const noexcept = default;
};

} // namespace AE::Physics
