// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "quaternion.h"
#include "vector3.h"

namespace AE::Scene {

/// Supported authored collider descriptors: primitive boxes/spheres/capsules/cylinders as well as
/// bounded convex hulls, multi-child compounds, and terrain heightfields.
enum class ColliderShapeType : std::uint8_t {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    Cylinder = 3,
    ConvexHull = 4,
    Compound = 5,
    Heightfield = 6,
};

inline constexpr std::size_t kMaximumColliderConvexPoints = 256U;
inline constexpr std::size_t kMaximumColliderCompoundChildren = 64U;
inline constexpr std::size_t kMaximumColliderHeightfieldDimension = 256U;

/// Local primitive sub-shape inside a Compound ColliderComponent.
struct CompoundChildCollider final {
    ColliderShapeType shapeType = ColliderShapeType::Box;
    Math::Vector3 localPosition{};
    Math::Quaternion localRotation{};
    Math::Vector3 halfExtents{0.5F, 0.5F, 0.5F};
    float radius = 0.5F;
    float height = 1.0F;
};

/// Grid-sampled terrain surface payload for a Heightfield ColliderComponent.
/// Sample (`col`, `row`) sits at local X = `(col - 0.5*(columns-1)) * cellSizeX`,
/// Y = `heights[row * columns + col]`, Z = `(row - 0.5*(rows-1)) * cellSizeZ`.
struct HeightfieldColliderData final {
    std::uint32_t columns = 0U;
    std::uint32_t rows = 0U;
    float cellSizeX = 1.0F;
    float cellSizeZ = 1.0F;
    std::vector<float> heights{};
};

/// One of the master spec's named built-in components. The original halfExtents/layer/material
/// fields remain in their established order so existing aggregate initializers stay source
/// compatible; shape fields and extended shape payloads are trailing defaults. Capsule height is
/// the total end-to-end height along the local Y axis, including both hemispherical caps.
struct ColliderComponent final {
    Math::Vector3 halfExtents{0.5F, 0.5F, 0.5F};
    std::uint32_t collisionLayer = 1;
    std::uint32_t collisionMask = 0xFFFFFFFFU;
    float friction = 0.0F;
    float restitution = 0.0F;
    float density = 1.0F;
    ColliderShapeType shapeType = ColliderShapeType::Box;
    float radius = 0.5F;
    float height = 1.0F;
    bool disabled = false;
    std::vector<Math::Vector3> convexPoints{};
    std::vector<CompoundChildCollider> compoundChildren{};
    HeightfieldColliderData heightfield{};
};

/// Returns conservative local half-extents for the supported descriptors. Collision and raycast
/// systems consume exact narrow phases per shape while using these bounds for broad-phase framing.
[[nodiscard]] Math::Vector3 GetColliderLocalHalfExtents(
    const ColliderComponent& collider) noexcept;

/// Smallest magnitude any one axis of a collider's world scale is allowed to reach.
///
/// A zero-scaled object still has to be a shape: a degenerate extent fails
/// `IsColliderComponentValid` and the body would leave the world entirely, which reads as an
/// object that ignores its own collider rather than as one the author shrank to nothing.
inline constexpr float kMinimumColliderWorldScale = 1.0e-4F;

/// The collider a body actually occupies once its world scale is taken into account.
///
/// The mesh is drawn at `worldScale`, so the shape has to be too - a scaled cube whose collider
/// stayed unit-sized is a floor you fall through, which is the exact complaint this exists to
/// answer. Rather than teach every reader of a collider about scale (mixing it up in any one of
/// them is a silent, shape-specific bug), the scaled shape is produced once, here, and every
/// consumer keeps reading a plain collider.
///
/// Shapes with a single major axis cannot follow a non-uniform scale exactly, so a round shape
/// takes its widest cross-section axis and its own axis for length: a capsule squashed on X by 4
/// and left alone on Y becomes a thinner-but-not-shorter capsule, never an ellipse nothing else in
/// the engine could collide against. `Height` is floored at `2 * radius` for the same reason the
/// authored value is validated that way - a capsule cannot be shorter than the two caps it is
/// made of.
[[nodiscard]] ColliderComponent ScaleCollider(const ColliderComponent& collider,
                                                    const Math::Vector3& worldScale) noexcept;

/// Validates the value-only collider contract before scene persistence and explicit validation
/// consumers. Collision masks remain opaque bit fields; a zero layer is rejected because it would
/// make the collider unreachable by the layer-mask raycast contract. Runtime material extraction
/// retains its established defensive friction/restitution clamp for legacy hand-authored values.
[[nodiscard]] bool IsColliderComponentValid(const ColliderComponent& collider) noexcept;

/// The height below which a capsule has no barrel at all: its two hemispherical caps meet exactly
/// and the shape is a sphere wearing a capsule's shape type.
[[nodiscard]] float MinimumCapsuleHeight(float radius) noexcept;

/// Gives a collider the proportions the shape it now names actually implies.
///
/// Called when the author changes `shapeType`, not on every edit, because it only rescues a shape
/// that cannot express itself with the numbers it inherited. Switching a Box to a Capsule is the
/// case that matters: the field default is height 1.0 and radius 0.5, so the cap height equals the
/// half height, the barrel is zero, and the author is shown a sphere while the Inspector says
/// Capsule. A capsule with a barrel is the shape they asked for, so the height is raised until the
/// barrel is as long as the capsule is wide - the proportion a capsule is drawn with everywhere -
/// and an authored height that already has a barrel is left untouched.
///
/// Nothing about the other shapes changes: a Box, Sphere or Cylinder is already exactly what its
/// numbers say.
[[nodiscard]] ColliderComponent FitColliderShape(const ColliderComponent& collider) noexcept;

} // namespace AE::Scene
