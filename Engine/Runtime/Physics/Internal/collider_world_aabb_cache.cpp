// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "collider_world_aabb_cache.h"

#include <algorithm>
#include <cmath>

#include "collider_component.h"
#include "world_transform_component.h"
#include "vector3.h"
#include "abstract_physics_objects_3d.h"
#include "collider_3d.h"

namespace AE::Physics::Detail {
namespace {

[[nodiscard]] bool IsValidAabb(const Math::Aabb& value) noexcept {
    return Math::IsFinite(value.min) && Math::IsFinite(value.max) && value.min.x <= value.max.x &&
           value.min.y <= value.max.y && value.min.z <= value.max.z;
}

} // namespace

std::vector<ColliderWorldAabb> BuildColliderWorldAabbCache(Scene::IEntityManager& entityManager) {
    std::vector<ColliderWorldAabb> cache;
    cache.reserve(std::min(entityManager.GetEntityCount(), DynamicAabbBvh::kMaximumProxies));
    entityManager.ForEach<Scene::WorldTransformComponent, Scene::ColliderComponent>(
        [&](Scene::Entity entity, const Scene::WorldTransformComponent& worldTransform,
                 const Scene::ColliderComponent& collider) {
            if (cache.size() >= DynamicAabbBvh::kMaximumProxies) {
                return;
            }
            // A physics object that has been taken out of the world is not here to be found by
            // anything: collisions, raycasts, shape casts and area overlaps all read this one
            // cache, so one answer covers every one of them.
            if (!Scene::IsPhysicsObjectInWorld(entityManager, entity) ||
                !Scene::Collider3D::IsParticipating(collider)) {
                return;
            }
            // The shape the mesh is actually drawn at. Everything below - broad-phase bounds,
            // narrow-phase extents, capsule segment - is read off this instead of the authored
            // collider, so one place decides what scale means and no consumer can disagree.
            const Scene::ColliderComponent scaled =
                Scene::ScaleCollider(collider, worldTransform.worldScale);
            const bool isSphere = scaled.shapeType == Scene::ColliderShapeType::Sphere;
            const bool isCapsule = scaled.shapeType == Scene::ColliderShapeType::Capsule;
            const bool isCylinder = scaled.shapeType == Scene::ColliderShapeType::Cylinder;
            const Math::Vector3 localHalfExtents = Scene::GetColliderLocalHalfExtents(scaled);
            Math::Quaternion shapeRotation{};
            if (!Math::TryNormalize(worldTransform.worldRotation, shapeRotation)) {
                shapeRotation = {};
            }
            const float halfSegment =
                isCapsule ? (scaled.height * 0.5F - scaled.radius)
                          : (isCylinder ? (scaled.height * 0.5F) : 0.0F);
            const Math::Vector3 localAxisOffset{0.0F, halfSegment, 0.0F};
            const Math::Vector3 worldAxisOffset =
                (isCapsule || isCylinder) ? Math::RotateVector(shapeRotation, localAxisOffset)
                                          : Math::Vector3{};
            const Math::Vector3 segmentStart = worldTransform.worldPosition - worldAxisOffset;
            const Math::Vector3 segmentEnd = worldTransform.worldPosition + worldAxisOffset;
            const Math::Aabb worldAabb = Scene::Collider3D::GetWorldAabb(
                collider, worldTransform.worldPosition, shapeRotation, worldTransform.worldScale);
            if (!IsValidAabb(worldAabb)) {
                return;
            }
            cache.push_back(ColliderWorldAabb{
                entity,
                worldAabb,
                scaled.collisionLayer,
                scaled.collisionMask,
                scaled.shapeType,
                (isSphere || isCapsule || isCylinder) ? scaled.radius : 0.0F,
                localHalfExtents,
                shapeRotation,
                segmentStart,
                segmentEnd,
                PhysicsMaterial{scaled.friction, scaled.restitution, scaled.density},
                worldTransform.worldPosition,
                (isCapsule || isCylinder) ? scaled.height : 1.0F,
                scaled.shapeType == Scene::ColliderShapeType::ConvexHull ? scaled.convexPoints
                                                                         : std::vector<Math::Vector3>{},
                scaled.shapeType == Scene::ColliderShapeType::Compound
                    ? scaled.compoundChildren
                    : std::vector<Scene::CompoundChildCollider>{},
                scaled.shapeType == Scene::ColliderShapeType::Heightfield
                    ? scaled.heightfield
                    : Scene::HeightfieldColliderData{},
            });
        });
    return cache;
}

} // namespace AE::Physics::Detail
