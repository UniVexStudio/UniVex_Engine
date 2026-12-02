// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <vector>

#include "collision_pair.h"
#include "contact_manifold.h"
#include "i_entity_manager.h"

namespace AE::Physics {

/// ICollisionSystem is the spec's `CollisionSystem` (Part 7.5): pure collision *detection*
/// over every entity with both `Scene::WorldTransformComponent` and
/// `Scene::ColliderComponent`. The implementation uses a copied per-query median-split AABB BVH to
/// reduce broad-phase candidate work while performing exact narrow-phase intersection and manifold
/// generation across all supported collider descriptors (Boxes, Spheres, Capsules, Cylinders,
/// ConvexHulls, Compounds, and Heightfields); each returned pair remains oriented and ordered by
/// the original cache encounter indices so sequential resolution stays deterministic. Deliberately
/// returns plain `CollisionPair`/`ContactManifold` values rather than mutating anything: resolving
/// overlaps and integrating contacts is `IPhysicsSystem`'s job, not this one's.
/// Thread-safety: the public collision service remains stateless (holding no members), matching
/// `CameraSystem`'s/`MeshRenderer`'s contract — every method only reads the
/// `IEntityManager` passed in.
class ICollisionSystem {
public:
    virtual ~ICollisionSystem() = default;

    /// Returns every overlapping pair of entities with both `WorldTransformComponent` and
    /// `ColliderComponent`, in a deterministic order matching the cache's encounter-index
    /// nested-pair order, independent of BVH traversal order — callers that resolve pairs
    /// sequentially can rely on this order being stable run-to-run given the same entity
    /// creation sequence.
    [[nodiscard]] virtual std::vector<CollisionPair> DetectCollisions(
        Scene::IEntityManager& entityManager) const = 0;

    /// Returns multi-point contact manifolds for all overlapping entity pairs. Default
    /// implementation wraps `DetectCollisions` into single-point manifolds for custom test doubles.
    [[nodiscard]] virtual std::vector<ContactManifold> DetectContactManifolds(
        Scene::IEntityManager& entityManager) const {
        const std::vector<CollisionPair> pairs = DetectCollisions(entityManager);
        std::vector<ContactManifold> manifolds;
        manifolds.reserve(pairs.size());
        for (const CollisionPair& pair : pairs) {
            ContactManifold manifold{};
            manifold.first = pair.first;
            manifold.second = pair.second;
            manifold.normal = pair.separationAxis;
            manifold.penetrationDepth = pair.penetrationDepth;
            manifold.pointCount = 1U;
            manifold.points[0].penetrationDepth = pair.penetrationDepth;
            manifolds.push_back(manifold);
        }
        return manifolds;
    }
};

} // namespace AE::Physics
