// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "effect_anchor.h"

#include "hierarchy_component.h"
#include "i_entity_manager.h"
#include "scene_world_frame.h"
#include "skeleton_3d.h"
#include "transform_component.h"

namespace AE::Scene {

namespace {

/// How many parents a chain may have before it is treated as malformed: a corrupted parent link
/// must end the search, not hang the frame.
inline constexpr int kMaximumHierarchyDepth = 1024;

/// How many parents up from `entity` the `ancestor` is: 0 for the entity itself, -1 when it is not
/// above it (or the chain is malformed).
[[nodiscard]] int DepthBelow(IEntityManager& entityManager, const Entity ancestor, Entity entity) {
    for (int depth = 0; depth < kMaximumHierarchyDepth; ++depth) {
        if (entity == ancestor) {
            return depth;
        }
        if (entity == kInvalidEntity || !entityManager.IsAlive(entity) ||
            !entityManager.HasComponent<HierarchyComponent>(entity)) {
            return -1;
        }
        entity = entityManager.GetComponent<HierarchyComponent>(entity).parent;
    }
    return -1;
}

} // namespace

bool TryFindEffectAnchor(IEntityManager& entityManager, const Entity target, const std::string_view bone,
                         EffectAnchor& out) {
    if (target == kInvalidEntity || !entityManager.IsAlive(target) ||
        !entityManager.HasComponent<TransformComponent>(target)) {
        return false;
    }
    if (bone.empty()) {
        out = EffectAnchor{target, kInvalidSkeletonBoneIndex};
        return true;
    }

    // The nearest skeleton at or under the target that has the bone. Walking up from each skeleton
    // (rather than down from the target) needs no child lists and is bounded by the hierarchy depth.
    int bestDepth = -1;
    EffectAnchor best{};
    entityManager.ForEach<Skeleton3DComponent>(
        [&](const Entity skeletonEntity, const Skeleton3DComponent& skeleton) {
            if (!skeleton.enabled) {
                return;
            }
            std::uint32_t boneIndex = kInvalidSkeletonBoneIndex;
            if (!TryFindSkeletonBoneIndex(skeleton, bone, boneIndex)) {
                return;
            }
            if (!entityManager.HasComponent<TransformComponent>(skeletonEntity)) {
                return;
            }
            const int depth = DepthBelow(entityManager, target, skeletonEntity);
            if (depth < 0 || (bestDepth >= 0 && depth >= bestDepth)) {
                return;
            }
            bestDepth = depth;
            best = EffectAnchor{skeletonEntity, boneIndex};
        });
    if (bestDepth < 0) {
        return false;
    }
    out = best;
    return true;
}

bool TryResolveEffectAnchorFrame(IEntityManager& entityManager, const EffectAnchor& anchor,
                                 const Math::Vector3& offsetPosition, const Math::Quaternion& offsetRotation,
                                 ObjectWorldFrame& out) {
    if (anchor.frameEntity == kInvalidEntity || !entityManager.IsAlive(anchor.frameEntity) ||
        !entityManager.HasComponent<TransformComponent>(anchor.frameEntity)) {
        return false;
    }
    const ObjectWorldFrame objectFrame = ComposeSceneObjectWorldFrame(entityManager, anchor.frameEntity);
    ObjectWorldFrame base = objectFrame;
    if (anchor.RidesBone()) {
        if (!entityManager.HasComponent<Skeleton3DComponent>(anchor.frameEntity)) {
            return false;
        }
        const Skeleton3DComponent& skeleton = entityManager.GetComponent<Skeleton3DComponent>(anchor.frameEntity);
        if (!skeleton.enabled || anchor.boneIndex >= skeleton.bones.size() ||
            !TryResolveSkeletonBoneWorldFrame(skeleton, anchor.boneIndex, objectFrame, base)) {
            return false;
        }
    }
    ObjectWorldFrame frame{};
    frame.position = base.position + Math::RotateVector(base.rotation, offsetPosition);
    frame.rotation = Math::Multiply(base.rotation, offsetRotation);
    frame.scale = base.scale;
    out = frame;
    return true;
}

} // namespace AE::Scene
