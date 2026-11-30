// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <string_view>

#include "entity.h"
#include "quaternion.h"
#include "skeleton_3d.h"
#include "vector3.h"

namespace AE::Scene {

class IEntityManager;

/// What a visual effect rides: an object, or one bone of a skeleton under it.
struct EffectAnchor final {
    /// The object whose world frame the effect starts from: the target itself, or - when a bone was
    /// named - the skeleton object that owns that bone.
    Entity frameEntity = kInvalidEntity;
    /// The bone on `frameEntity`'s skeleton; kInvalidSkeletonBoneIndex rides the object itself.
    std::uint32_t boneIndex = kInvalidSkeletonBoneIndex;

    [[nodiscard]] bool RidesBone() const noexcept { return boneIndex != kInvalidSkeletonBoneIndex; }
};

/// Finds what an effect aimed at `target` should ride. An empty `bone` rides the object itself. A
/// named bone is looked up on `target`'s own skeleton, else on the nearest skeleton under it (the
/// usual case: a character object whose model, with the skeleton, hangs below it); the bone is
/// found by exact name. False - and `out` untouched - when `target` is not a live object with a
/// transform, or when no enabled skeleton at or under it has that bone.
[[nodiscard]] bool TryFindEffectAnchor(IEntityManager& entityManager, Entity target, std::string_view bone,
                                       EffectAnchor& out);

/// Where the effect stands this frame: the anchor's world frame, then `offsetPosition` (metres,
/// turned with the anchor so "10 cm up the hand" stays up the hand) and `offsetRotation` applied on
/// it. The anchor's scale never stretches the offset - an effect keeps its authored size on a
/// skeleton imported at a different unit - and the result's scale is the anchor's.
///
/// Reads the LOCAL transforms up the hierarchy and the skeleton's runtime pose (the rest pose when
/// it has none), as the bone-attachment pass does, so it is right in the frame the pose arrives,
/// before the scene graph propagates world transforms. False when the anchor no longer resolves
/// (the object is gone, the skeleton is switched off, the bone is out of range); `out` is then
/// untouched.
[[nodiscard]] bool TryResolveEffectAnchorFrame(IEntityManager& entityManager, const EffectAnchor& anchor,
                                               const Math::Vector3& offsetPosition,
                                               const Math::Quaternion& offsetRotation, ObjectWorldFrame& out);

} // namespace AE::Scene
