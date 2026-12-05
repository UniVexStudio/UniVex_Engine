// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "collision_system.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

#include "aabb.h"
#include "collider_world_aabb_cache.h"
#include "convex_narrow_phase.h"
#include "shape_narrow_phase.h"

namespace AE::Physics {
namespace {

[[nodiscard]] bool LayersAcceptPair(const Detail::ColliderWorldAabb& first,
                                    const Detail::ColliderWorldAabb& second) noexcept {
    return (first.collisionMask & second.collisionLayer) != 0U &&
           (second.collisionMask & first.collisionLayer) != 0U;
}

void AppendPairIfOverlapping(const std::vector<Detail::ColliderWorldAabb>& colliders,
                             const std::size_t firstIndex, const std::size_t secondIndex,
                             std::vector<CollisionPair>& pairs) {
    const Detail::ColliderWorldAabb& first = colliders[firstIndex];
    const Detail::ColliderWorldAabb& second = colliders[secondIndex];
    if (!LayersAcceptPair(first, second)) {
        return;
    }

    const std::optional<Math::Penetration> penetration =
        Detail::ComputeColliderPairPenetration(first, second);
    if (penetration.has_value()) {
        pairs.push_back(
            CollisionPair{first.entity, second.entity, penetration->axis, penetration->depth});
    }
}

void AppendManifoldsIfOverlapping(const std::vector<Detail::ColliderWorldAabb>& colliders,
                                  const std::size_t firstIndex, const std::size_t secondIndex,
                                  std::vector<ContactManifold>& manifolds) {
    const Detail::ColliderWorldAabb& first = colliders[firstIndex];
    const Detail::ColliderWorldAabb& second = colliders[secondIndex];
    if (!LayersAcceptPair(first, second)) {
        return;
    }

    Detail::AppendColliderPairManifolds(first, second, manifolds);
}

} // namespace

std::vector<CollisionPair> CollisionSystem::DetectCollisions(
    Scene::IEntityManager& entityManager) const {
    Detail::DynamicAabbBvh bvh(Detail::BuildColliderWorldAabbCache(entityManager));
    const std::vector<Detail::ColliderWorldAabb>& colliders = bvh.GetColliders();

    std::vector<CollisionPair> pairs;
    std::vector<std::size_t> candidates;
    for (std::size_t firstIndex = 0U; firstIndex < colliders.size(); ++firstIndex) {
        if (!bvh.Query(colliders[firstIndex].worldAabb, candidates)) {
            for (std::size_t secondIndex = firstIndex + 1U; secondIndex < colliders.size();
                 ++secondIndex) {
                AppendPairIfOverlapping(colliders, firstIndex, secondIndex, pairs);
            }
            continue;
        }

        std::sort(candidates.begin(), candidates.end());
        for (const std::size_t secondIndex : candidates) {
            if (secondIndex > firstIndex) {
                AppendPairIfOverlapping(colliders, firstIndex, secondIndex, pairs);
            }
        }
    }
    return pairs;
}

std::vector<ContactManifold> CollisionSystem::DetectContactManifolds(
    Scene::IEntityManager& entityManager) const {
    Detail::DynamicAabbBvh bvh(Detail::BuildColliderWorldAabbCache(entityManager));
    const std::vector<Detail::ColliderWorldAabb>& colliders = bvh.GetColliders();

    std::vector<ContactManifold> manifolds;
    std::vector<std::size_t> candidates;
    for (std::size_t firstIndex = 0U; firstIndex < colliders.size(); ++firstIndex) {
        if (!bvh.Query(colliders[firstIndex].worldAabb, candidates)) {
            for (std::size_t secondIndex = firstIndex + 1U; secondIndex < colliders.size();
                 ++secondIndex) {
                AppendManifoldsIfOverlapping(colliders, firstIndex, secondIndex, manifolds);
            }
            continue;
        }

        std::sort(candidates.begin(), candidates.end());
        for (const std::size_t secondIndex : candidates) {
            if (secondIndex > firstIndex) {
                AppendManifoldsIfOverlapping(colliders, firstIndex, secondIndex, manifolds);
            }
        }
    }
    return manifolds;
}

} // namespace AE::Physics

// EOF
