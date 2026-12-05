// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "aabb.h"
#include "collider_component.h"
#include "contact_manifold.h"
#include "quaternion.h"
#include "ray.h"
#include "vector3.h"

namespace AE::Physics::Detail {

struct ColliderWorldAabb;

/// Underlying convex primitive descriptor consumed by the support-function GJK/EPA solver and
/// manifold generator. Non-owning (`hullPoints`) for zero-allocation narrow-phase checks.
enum class ConvexPrimitiveKind : std::uint8_t {
    Sphere = 0,
    Capsule = 1,
    Box = 2,
    Cylinder = 3,
    ConvexHull = 4,
    TrianglePrism = 5,
};

struct ConvexSupportShape final {
    ConvexPrimitiveKind kind = ConvexPrimitiveKind::Box;
    Math::Vector3 center{};
    Math::Quaternion rotation{};
    Math::Vector3 halfExtents{0.5F, 0.5F, 0.5F};
    float radius = 0.5F;
    float height = 1.0F;
    Math::Vector3 segmentStart{};
    Math::Vector3 segmentEnd{};
    std::span<const Math::Vector3> hullPoints{};
    std::array<Math::Vector3, 6U> prismVertices{};
};

/// Result of GJK intersection or closest-distance evaluation between two convex support shapes.
/// When intersecting (`intersecting == true`), `distance` is zero; otherwise `pointA` and `pointB`
/// hold the closest points on the two shapes and `normal` points from `first` toward `second`.
struct GjkClosestResult final {
    bool intersecting = false;
    float distance = 0.0F;
    Math::Vector3 pointA{};
    Math::Vector3 pointB{};
    Math::Vector3 normal{};
};

/// Contact result produced by Expanding Polytope Algorithm (EPA) on overlapping convex shapes.
/// `normal` is the unit minimum-translation direction pointing from `first` toward `second`.
struct EpaContact final {
    Math::Vector3 normal{};
    float depth = 0.0F;
    Math::Vector3 pointOnFirst{};
    Math::Vector3 pointOnSecond{};
};

/// Builds a `ConvexSupportShape` representing one primitive `ColliderWorldAabb` (Sphere, Capsule,
/// Box, Cylinder, or ConvexHull).
[[nodiscard]] ConvexSupportShape MakeConvexSupportShape(const ColliderWorldAabb& collider) noexcept;

/// Builds a `ConvexSupportShape` from an authored `CompoundChildCollider` positioned in world space.
[[nodiscard]] ConvexSupportShape MakeCompoundChildSupportShape(
    const Scene::CompoundChildCollider& child, const Math::Vector3& parentOrigin,
    const Math::Quaternion& parentRotation) noexcept;

/// Evaluates the furthest world-space point on `shape` along `worldDirection`.
[[nodiscard]] Math::Vector3 SupportPoint(const ConvexSupportShape& shape,
                                         const Math::Vector3& worldDirection) noexcept;

/// Computes exact sphere-vs-cylinder penetration oriented in 3D space. The returned axis points
/// from the sphere center toward the cylinder center.
[[nodiscard]] std::optional<Math::Penetration> ComputeSphereCylinderPenetration(
    const Math::Vector3& sphereCenter, float sphereRadius, const Math::Vector3& cylinderCenter,
    float cylinderRadius, float cylinderHeight, const Math::Quaternion& cylinderRotation) noexcept;

/// Evaluates GJK intersection between two convex support shapes and optionally computes exact
/// witness points and separating distance when disjoint.
[[nodiscard]] GjkClosestResult GjkIntersectOrDistance(
    const ConvexSupportShape& first, const ConvexSupportShape& second,
    bool computeWitnessWhenDisjoint = false) noexcept;

/// Evaluates GJK + EPA narrow-phase penetration and witness points between two convex shapes.
/// Returns `std::nullopt` when shapes are disjoint or strictly touching at a boundary.
[[nodiscard]] std::optional<EpaContact> ComputeGjkEpaPenetration(
    const ConvexSupportShape& first, const ConvexSupportShape& second) noexcept;

/// Computes exact narrow-phase penetration across all supported collider shape types (including
/// Cylinder, ConvexHull, Compound, and Heightfield).
[[nodiscard]] std::optional<Math::Penetration> ComputeColliderPairPenetration(
    const ColliderWorldAabb& first, const ColliderWorldAabb& second) noexcept;

/// Sweeps `movingShape` linearly along `ray` (`[0, maxDistance]`) against stationary `targetShape`
/// via conservative advancement / bisection over GJK distance.
[[nodiscard]] std::optional<Math::RayHit> SweepConvexShapes(
    const Math::Ray& ray, const ConvexSupportShape& movingShape,
    const ConvexSupportShape& targetShape, float maxDistance) noexcept;

/// Sweeps `movingShape` against any `ColliderWorldAabb` (handling Compound and Heightfield grids).
[[nodiscard]] std::optional<Math::RayHit> SweepConvexVsCollider(
    const Math::Ray& ray, const ConvexSupportShape& movingShape,
    const ColliderWorldAabb& targetCollider, float maxDistance) noexcept;

/// Exact entry raycast against any `ColliderWorldAabb` shape descriptor (Sphere, Capsule, Box,
/// Cylinder, ConvexHull, Compound, Heightfield).
[[nodiscard]] std::optional<Math::RayHit> IntersectRayColliderEntry(
    const Math::Ray& ray, const ColliderWorldAabb& collider, float maxDistance) noexcept;

/// Builds a Sutherland-Hodgman clipped up-to-4-point manifold between two oriented boxes using
/// the precomputed SAT `penetration` (`first -> second`).
[[nodiscard]] ContactManifold BuildBoxBoxManifold(
    Scene::Entity firstEntity, const Math::Vector3& firstCenter,
    const Math::Vector3& firstHalfExtents, const Math::Quaternion& firstRotation,
    Scene::Entity secondEntity, const Math::Vector3& secondCenter,
    const Math::Vector3& secondHalfExtents, const Math::Quaternion& secondRotation,
    const Math::Penetration& penetration) noexcept;

/// Builds a multi-point contact manifold between two arbitrary convex shapes along `epaContact`.
[[nodiscard]] ContactManifold BuildConvexContactManifold(
    Scene::Entity firstEntity, const ConvexSupportShape& first,
    Scene::Entity secondEntity, const ConvexSupportShape& second,
    const EpaContact& epaContact) noexcept;

/// Appends zero or more exact contact manifolds between `first` and `second` (supports Compound
/// decomposition and Heightfield triangle grids).
void AppendColliderPairManifolds(const ColliderWorldAabb& first, const ColliderWorldAabb& second,
                                 std::vector<ContactManifold>& outManifolds);

} // namespace AE::Physics::Detail
