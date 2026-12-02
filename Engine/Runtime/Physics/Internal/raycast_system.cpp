// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "raycast_system.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>

#include "aabb.h"
#include "collider_world_aabb_cache.h"
#include "shape_narrow_phase.h"
#include "physics_material.h"

namespace AE::Physics {

namespace {

/// Whether the caller's exclusion list names this entity. Linear over a bounded list.
[[nodiscard]] bool IsExcludedEntity(const RaycastQuery& query,
                                       const Scene::Entity entity) noexcept {
    for (const Scene::Entity excluded : query.excludedEntities) {
        if (excluded == entity) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] PhysicsMaterial ClampRaycastMaterial(const PhysicsMaterial& raw) noexcept {
    return PhysicsMaterial{
        std::isfinite(raw.friction) ? std::clamp(raw.friction, 0.0F, 1.0F) : 0.0F,
        std::isfinite(raw.restitution) ? std::clamp(raw.restitution, 0.0F, 1.0F) : 0.0F,
        (std::isfinite(raw.density) && raw.density > 0.0F) ? raw.density : 1.0F};
}

[[nodiscard]] std::optional<Math::RayHit> IntersectColliderShape(
    const RaycastQuery& query, const Detail::ColliderWorldAabb& collider,
    const float effectiveMaxDistance) noexcept {
    if (!Math::IntersectRay(query.ray, collider.worldAabb, effectiveMaxDistance).has_value()) {
        return std::nullopt;
    }
    switch (collider.shapeType) {
    case Scene::ColliderShapeType::Sphere:
        return Detail::IntersectRaySphere(
            query.ray, Math::Sphere{collider.worldAabb.GetCenter(), collider.shapeRadius},
            effectiveMaxDistance);
    case Scene::ColliderShapeType::Capsule:
        return Detail::IntersectRayCapsule(
            query.ray, collider.shapeSegmentStart, collider.shapeSegmentEnd, collider.shapeRadius,
            effectiveMaxDistance);
    case Scene::ColliderShapeType::Box:
        return Detail::IntersectRayOrientedBox(
            query.ray,
            Math::OrientedBox{collider.worldAabb.GetCenter(), collider.shapeHalfExtents,
                              collider.shapeRotation},
            effectiveMaxDistance);
    default:
        return Math::IntersectRay(query.ray, collider.worldAabb, effectiveMaxDistance);
    }
}

[[nodiscard]] std::optional<RaycastHit> RaycastLinear(
    const std::span<const Detail::ColliderWorldAabb> colliders, const RaycastQuery& query) noexcept {
    std::optional<RaycastHit> closestHit;
    float effectiveMaxDistance = query.maxDistance;
    for (const Detail::ColliderWorldAabb& collider : colliders) {
        if (collider.entity == query.ignoreEntity || IsExcludedEntity(query, collider.entity)) {
            continue;
        }
        if ((collider.collisionLayer & query.layerMask) == 0U) {
            continue;
        }
        const std::optional<Math::RayHit> hit =
            IntersectColliderShape(query, collider, effectiveMaxDistance);
        if (!hit.has_value()) {
            continue;
        }
        if (closestHit.has_value() && hit->distance >= closestHit->distance) {
            continue;
        }
        closestHit = RaycastHit{collider.entity, query.ray.origin + query.ray.direction * hit->distance,
                                hit->normal, hit->distance, ClampRaycastMaterial(collider.material)};
        effectiveMaxDistance = hit->distance;
    }
    return closestHit;
}

[[nodiscard]] std::optional<RaycastHit> RaycastBvh(const Detail::DynamicAabbBvh& bvh,
                                                   const RaycastQuery& query) noexcept {
    const std::vector<Detail::ColliderWorldAabb>& colliders = bvh.GetColliders();
    std::optional<RaycastHit> closestHit;
    std::size_t bestCacheIndex = static_cast<std::size_t>(-1);
    const bool traversed = bvh.QueryRayClosest(
        query.ray, query.maxDistance,
        [&](const std::size_t cacheIndex, float& effectiveMaxDistance) {
            const Detail::ColliderWorldAabb& collider = colliders[cacheIndex];
            if (collider.entity == query.ignoreEntity || IsExcludedEntity(query, collider.entity)) {
                return;
            }
            if ((collider.collisionLayer & query.layerMask) == 0U) {
                return;
            }
            const std::optional<Math::RayHit> hit =
                IntersectColliderShape(query, collider, effectiveMaxDistance);
            if (!hit.has_value()) {
                return;
            }
            // Ties at identical distance resolve deterministically by original encounter order (`cacheIndex`).
            const bool better =
                !closestHit.has_value() || hit->distance < closestHit->distance ||
                (hit->distance == closestHit->distance && cacheIndex < bestCacheIndex);
            if (!better) {
                return;
            }
            bestCacheIndex = cacheIndex;
            closestHit = RaycastHit{
                collider.entity, query.ray.origin + query.ray.direction * hit->distance,
                hit->normal, hit->distance, ClampRaycastMaterial(collider.material)};
            effectiveMaxDistance = hit->distance;
        });
    if (!traversed) {
        return RaycastLinear(colliders, query);
    }
    return closestHit;
}

class CachedRaycastSession final : public IRaycastQuerySession {
public:
    explicit CachedRaycastSession(Detail::DynamicAabbBvh bvh) noexcept : m_bvh(std::move(bvh)) {}

    [[nodiscard]] std::optional<RaycastHit> Raycast(const RaycastQuery& query) const override {
        return RaycastBvh(m_bvh, query);
    }

private:
    Detail::DynamicAabbBvh m_bvh;
};

} // namespace

std::optional<RaycastHit> RaycastSystem::Raycast(Scene::IEntityManager& entityManager,
                                                            const RaycastQuery& query) const {
    const std::vector<Detail::ColliderWorldAabb> colliders = Detail::BuildColliderWorldAabbCache(entityManager);
    return RaycastLinear(colliders, query);
}

std::unique_ptr<IRaycastQuerySession> RaycastSystem::CreateQuerySession(
    Scene::IEntityManager& entityManager) const {
    return std::make_unique<CachedRaycastSession>(
        Detail::DynamicAabbBvh(Detail::BuildColliderWorldAabbCache(entityManager)));
}

void RaycastSystem::RaycastBatch(Scene::IEntityManager& entityManager,
                                 const std::span<const RaycastQuery> queries,
                                 const std::span<std::optional<RaycastHit>> outHits) const {
    const std::size_t count = std::min(queries.size(), outHits.size());
    if (count == 0U) {
        return;
    }
    if (count == 1U) {
        outHits[0U] = Raycast(entityManager, queries[0U]);
        return;
    }
    const Detail::DynamicAabbBvh bvh(Detail::BuildColliderWorldAabbCache(entityManager));
    for (std::size_t i = 0U; i < count; ++i) {
        outHits[i] = RaycastBvh(bvh, queries[i]);
    }
}

} // namespace AE::Physics
