// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <optional>

#include "quaternion.h"
#include "vector3.h"

namespace AE::Scene {
struct ColliderComponent;
}

namespace AE::Physics {

/// Symmetric 3x3 world-space inverse inertia tensor represented by its 6 unique components.
struct InverseInertiaTensor final {
    float m00 = 0.0F;
    float m01 = 0.0F;
    float m02 = 0.0F;
    float m11 = 0.0F;
    float m12 = 0.0F;
    float m22 = 0.0F;

    [[nodiscard]] bool operator==(const InverseInertiaTensor&) const noexcept = default;
};

/// Returns the diagonal inverse inertia tensor for a box of `halfExtents` and `mass`.
/// Finite box arithmetic is widened before each result is narrowed to a finite positive float;
/// constructible large boxes remain representable when their public inverse-inertia components do
/// so. The result is represented by its diagonal vector because this bounded slice has no rotation
/// integration or gyroscopic coupling; zero mass returns zero inverse inertia.
[[nodiscard]] std::optional<Math::Vector3> ComputeBoxInverseInertia(
    float mass, Math::Vector3 halfExtents) noexcept;

/// Returns the diagonal inverse inertia tensor for a solid sphere of `radius` and `mass`.
[[nodiscard]] std::optional<Math::Vector3> ComputeSphereInverseInertia(
    float mass, float radius) noexcept;

/// Returns the Y-up diagonal inverse inertia tensor for a solid cylinder of `radius`, `height`,
/// and `mass`.
[[nodiscard]] std::optional<Math::Vector3> ComputeCylinderInverseInertia(
    float mass, float radius, float height) noexcept;

/// Returns the Y-up diagonal inverse inertia tensor for a capsule of `radius`, total end-to-end
/// `totalHeight`, and `mass`.
[[nodiscard]] std::optional<Math::Vector3> ComputeCapsuleInverseInertiaForHeight(
    float mass, float radius, float totalHeight) noexcept;

/// Derives the local-space diagonal inverse inertia tensor for any authored `ColliderComponent`
/// scaled by `worldScale` and total `mass`. Static/terrain shapes (`Heightfield`) yield zero.
[[nodiscard]] std::optional<Math::Vector3> ComputeColliderInverseInertia(
    float mass, const Scene::ColliderComponent& collider,
    Math::Vector3 worldScale = Math::Vector3{1.0F, 1.0F, 1.0F}) noexcept;

/// Transforms a body-local diagonal inverse inertia vector into world space: `R * diag(invI) * R^T`.
[[nodiscard]] InverseInertiaTensor TransformWorldInverseInertia(
    const Math::Quaternion& worldRotation, Math::Vector3 localInverseInertia) noexcept;

/// Multiplies a world-space symmetric 3x3 inverse inertia tensor by an angular impulse vector.
[[nodiscard]] Math::Vector3 MultiplyInverseInertia(const InverseInertiaTensor& tensor,
                                                    Math::Vector3 angularImpulse) noexcept;

/// Integrates one copied angular-velocity value under a caller-supplied torque for one finite
/// timestep. The diagonal inverse inertia is caller-owned state; no ECS or body persistence is
/// accessed or mutated by this helper.
[[nodiscard]] std::optional<Math::Vector3> IntegrateAngularVelocity(
    Math::Vector3 angularVelocity, Math::Vector3 torque,
    Math::Vector3 inverseInertia, float deltaTimeSeconds) noexcept;

/// Applies one copied angular impulse through a diagonal inverse inertia tensor.
[[nodiscard]] std::optional<Math::Vector3> ApplyAngularImpulse(
    Math::Vector3 angularVelocity, Math::Vector3 angularImpulse,
    Math::Vector3 inverseInertia) noexcept;

/// Returns the diagonal-inertia gyroscopic torque term `angularVelocity x (inertia * angularVelocity)`.
/// The caller decides whether and how to subtract this term during integration.
[[nodiscard]] std::optional<Math::Vector3> EvaluateGyroscopicTorque(
    Math::Vector3 angularVelocity, Math::Vector3 inverseInertia) noexcept;

} // namespace AE::Physics
