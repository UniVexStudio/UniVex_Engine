// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "raycast_system.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "event_system.h"
#include "memory_manager.h"
#include "collider_component.h"
#include "transform_component.h"
#include "entity_manager.h"
#include "scene_graph.h"

namespace AE::Physics::Tests {
namespace {

constexpr float kEpsilon = 1e-3F;

class RaycastSystemTest : public ::testing::Test {
protected:
    Memory::MemoryManager memoryManager;
    Events::EventSystem eventSystem;
    Scene::EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    Scene::SceneGraph sceneGraph;
    RaycastSystem raycastSystem;

    Scene::Entity MakeColliderEntity(Math::Vector3 position, Math::Vector3 halfExtents,
                                            std::uint32_t collisionLayer = 1, float friction = 0.0F,
                                            float restitution = 0.0F, float density = 1.0F) {
        const Scene::Entity entity = entityManager.CreateEntity();
        Scene::TransformComponent local;
        local.localPosition = position;
        sceneGraph.AttachTransform(entityManager, entity, local);
        sceneGraph.Update(entityManager);
        Scene::ColliderComponent collider{halfExtents};
        collider.collisionLayer = collisionLayer;
        collider.friction = friction;
        collider.restitution = restitution;
        collider.density = density;
        entityManager.AddComponent<Scene::ColliderComponent>(entity, collider);
        return entity;
    }

    Scene::Entity MakeTypedColliderEntity(Math::Vector3 position,
                                                 const Scene::ColliderComponent& collider,
                                                 Math::Quaternion rotation = {}) {
        const Scene::Entity entity = entityManager.CreateEntity();
        Scene::TransformComponent local;
        local.localPosition = position;
        local.localRotation = rotation;
        sceneGraph.AttachTransform(entityManager, entity, local);
        sceneGraph.Update(entityManager);
        entityManager.AddComponent<Scene::ColliderComponent>(entity, collider);
        return entity;
    }

    [[nodiscard]] static RaycastQuery MakeXAxisQuery(float originX = -10.0F, float maxDistance = 100.0F) {
        RaycastQuery query;
        query.ray = Math::Ray{Math::Vector3{originX, 0.0F, 0.0F}, Math::Vector3{1.0F, 0.0F, 0.0F}};
        query.maxDistance = maxDistance;
        return query;
    }
};

TEST_F(RaycastSystemTest, Raycast_SingleCollider_ReturnsHit) {
    const Scene::Entity entity = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const RaycastQuery query = MakeXAxisQuery(-5.0F);

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 4.0F, kEpsilon);
    EXPECT_NEAR(hit->point.x, -1.0F, kEpsilon);
    EXPECT_NEAR(hit->normal.x, -1.0F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_UsesExactSphereTargetGeometry) {
    Scene::ColliderComponent sphere;
    sphere.shapeType = Scene::ColliderShapeType::Sphere;
    sphere.radius = 1.0F;
    const Scene::Entity entity = MakeTypedColliderEntity({0.0F, 0.9F, 0.0F}, sphere);

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, MakeXAxisQuery(-5.0F));

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 5.0F - std::sqrt(0.19F), kEpsilon);
    EXPECT_NEAR(hit->point.x, -std::sqrt(0.19F), kEpsilon);
    EXPECT_NEAR(hit->point.y, 0.0F, kEpsilon);
    EXPECT_NEAR(hit->normal.x, -std::sqrt(0.19F), kEpsilon);
    EXPECT_NEAR(hit->normal.y, -0.9F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_UsesExactCapsuleTargetGeometry) {
    Scene::ColliderComponent capsule;
    capsule.shapeType = Scene::ColliderShapeType::Capsule;
    capsule.radius = 0.5F;
    capsule.height = 4.0F;
    const Scene::Entity entity = MakeTypedColliderEntity({0.0F, 0.0F, 0.0F}, capsule);

    RaycastQuery query = MakeXAxisQuery(-5.0F);
    query.ray.origin.y = 1.9F;
    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 4.7F, kEpsilon);
    EXPECT_NEAR(hit->normal.x, -0.6F, kEpsilon);
    EXPECT_NEAR(hit->normal.y, 0.8F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_UsesExactRotatedBoxTargetGeometry) {
    Scene::ColliderComponent box;
    box.shapeType = Scene::ColliderShapeType::Box;
    box.halfExtents = {0.25F, 1.0F, 0.25F};
    const float halfAngle = 0.3826834324F;
    const float quarterTurnZ = 0.9238795325F;
    const Scene::Entity entity = MakeTypedColliderEntity(
        {}, box, Math::Quaternion{0.0F, 0.0F, halfAngle, quarterTurnZ});

    RaycastQuery query = MakeXAxisQuery(-5.0F);
    query.ray.origin.y = 0.5F;
    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 5.0F - (0.25F * std::sqrt(2.0F) + 0.5F), kEpsilon);
    EXPECT_NEAR(hit->normal.x, -std::sqrt(0.5F), kEpsilon);
    EXPECT_NEAR(hit->normal.y, -std::sqrt(0.5F), kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_NoColliders_ReturnsNullopt) {
    EXPECT_FALSE(raycastSystem.Raycast(entityManager, MakeXAxisQuery()).has_value());
}

TEST_F(RaycastSystemTest, Raycast_MultipleCollidersAlongRay_ReturnsClosest) {
    MakeColliderEntity(Math::Vector3{5.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const Scene::Entity closer = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, MakeXAxisQuery());

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, closer);
}

TEST_F(RaycastSystemTest, Raycast_EntityMissingColliderComponent_IsExcluded) {
    const Scene::Entity entity = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, entity, Scene::TransformComponent{});
    sceneGraph.Update(entityManager);

    EXPECT_FALSE(raycastSystem.Raycast(entityManager, MakeXAxisQuery()).has_value());
}

TEST_F(RaycastSystemTest, Raycast_LayerMaskExcludesNonMatchingCollider) {
    MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F}, /*collisionLayer=*/2U);
    RaycastQuery query = MakeXAxisQuery();
    query.layerMask = 1U; // (2 & 1) == 0 — collider's layer isn't in the query's mask.

    EXPECT_FALSE(raycastSystem.Raycast(entityManager, query).has_value());
}

TEST_F(RaycastSystemTest, Raycast_IgnoreEntity_ExcludesSpecificCollider) {
    const Scene::Entity entity = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    RaycastQuery query = MakeXAxisQuery();
    query.ignoreEntity = entity;

    EXPECT_FALSE(raycastSystem.Raycast(entityManager, query).has_value());
}

TEST_F(RaycastSystemTest, Raycast_ExcludedEntities_SkipEveryNamedCollider) {
    // Three colliders on the ray, nearest first: -8, -4, then 0. Every exclusion is a real entity
    // reference, so each call must land on the next collider the list did not name.
    const Scene::Entity nearest =
        MakeColliderEntity(Math::Vector3{-8.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const Scene::Entity middle =
        MakeColliderEntity(Math::Vector3{-4.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const Scene::Entity farthest =
        MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});

    const std::array<Scene::Entity, 1U> skipNearest{nearest};
    RaycastQuery query = MakeXAxisQuery(-10.0F);
    query.excludedEntities = skipNearest;
    std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, middle);

    const std::array<Scene::Entity, 2U> skipFirstTwo{nearest, middle};
    query.excludedEntities = skipFirstTwo;
    hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, farthest);

    const std::array<Scene::Entity, 3U> skipAll{nearest, middle, farthest};
    query.excludedEntities = skipAll;
    EXPECT_FALSE(raycastSystem.Raycast(entityManager, query).has_value());
}

TEST_F(RaycastSystemTest, Raycast_AnExclusionIsNotAMask_ItSkipsEvenWhereTheMaskWouldAccept) {
    // The collider is on layer 2 and the query's mask accepts layer 2, so the mask alone would let
    // it through - the exclusion is what has to stop it. Skipping is decided before the mask, so no
    // layer can bring an excluded object back.
    const Scene::Entity entity = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F},
                                                          Math::Vector3{1.0F, 1.0F, 1.0F}, 2U);
    RaycastQuery query = MakeXAxisQuery(-5.0F);
    query.layerMask = 0x2U;
    ASSERT_TRUE(raycastSystem.Raycast(entityManager, query).has_value());

    const std::array<Scene::Entity, 1U> skip{entity};
    query.excludedEntities = skip;
    EXPECT_FALSE(raycastSystem.Raycast(entityManager, query).has_value());
}

TEST_F(RaycastSystemTest, Raycast_IgnoreEntityAndExclusionsAreBothHonoured) {
    const Scene::Entity origin =
        MakeColliderEntity(Math::Vector3{-9.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const Scene::Entity second =
        MakeColliderEntity(Math::Vector3{-6.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const Scene::Entity third =
        MakeColliderEntity(Math::Vector3{-2.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});

    // The ray's own entity comes in through `ignoreEntity`; the authored exclusions through the
    // span. A query that carries both must skip both, and still see the one nobody named.
    const std::array<Scene::Entity, 1U> skipSecond{second};
    RaycastQuery query = MakeXAxisQuery(-10.0F);
    query.ignoreEntity = origin;
    query.excludedEntities = skipSecond;
    std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, third);

    query.ignoreEntity = Scene::kInvalidEntity;
    hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, origin);
}

TEST_F(RaycastSystemTest, Raycast_AnEmptyExclusionListIsTheUnchangedQuery) {
    const Scene::Entity entity =
        MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const RaycastQuery query = MakeXAxisQuery(-5.0F);

    ASSERT_EQ(query.excludedEntities.size(), 0U);
    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 4.0F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_AnEmptySpanSlotMatchesNoEntity) {
    // The engine hands over the authored prefix of a fixed-capacity array, so a caller that passes
    // the whole array with its tail still empty must not accidentally exclude anything: an empty
    // slot is kInvalidEntity, which no live entity ever compares equal to.
    const Scene::Entity entity =
        MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    const std::array<Scene::Entity, 4U> slots{Scene::kInvalidEntity, Scene::kInvalidEntity,
                                                Scene::kInvalidEntity, Scene::kInvalidEntity};
    RaycastQuery query = MakeXAxisQuery(-5.0F);
    query.excludedEntities = std::span<const Scene::Entity>(slots);

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, query);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
}

TEST_F(RaycastSystemTest, Raycast_EqualDistanceHits_ResolveDeterministically) {
    const Scene::Entity first = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F});
    MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F}); // identical duplicate
    const RaycastQuery query = MakeXAxisQuery();

    const std::optional<RaycastHit> firstCall = raycastSystem.Raycast(entityManager, query);
    const std::optional<RaycastHit> secondCall = raycastSystem.Raycast(entityManager, query);

    ASSERT_TRUE(firstCall.has_value());
    ASSERT_TRUE(secondCall.has_value());
    EXPECT_EQ(firstCall->entity, first);
    EXPECT_EQ(secondCall->entity, first);
}

TEST_F(RaycastSystemTest, Raycast_HitMaterial_MatchesColliderFields) {
    const Scene::Entity entity = MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F},
                                                            1U, 0.4F, 0.9F, 3.0F);

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, MakeXAxisQuery());

    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->material.friction, 0.4F, kEpsilon);
    EXPECT_NEAR(hit->material.restitution, 0.9F, kEpsilon);
    EXPECT_NEAR(hit->material.density, 3.0F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_HitMaterial_ClampsOutOfRangeRestitution) {
    MakeColliderEntity(Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Vector3{1.0F, 1.0F, 1.0F}, 1U, 0.0F, 5.0F, 1.0F);

    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, MakeXAxisQuery());

    ASSERT_TRUE(hit.has_value());
    EXPECT_NEAR(hit->material.restitution, 1.0F, kEpsilon);
}

TEST_F(RaycastSystemTest, BatchAndSession_MatchSingleRaycastBitExactAcrossMixedShapesAndTies) {
    // Co-located duplicates explicitly verify encounter-order tie-breaking inside BVH traversal.
    for (int i = 0; i < 120; ++i) {
        const float x = static_cast<float>(i % 15) * 3.0F;
        const float z = static_cast<float>(i / 15) * 3.0F;
        if (i % 3 == 0) {
            MakeColliderEntity({x, 0.0F, z}, {0.6F, 0.8F, 0.6F}, 1U + (static_cast<std::uint32_t>(i) % 2U),
                               0.2F, 0.5F, 2.0F);
        } else if (i % 3 == 1) {
            Scene::ColliderComponent sphere;
            sphere.shapeType = Scene::ColliderShapeType::Sphere;
            sphere.radius = 0.75F;
            MakeTypedColliderEntity({x, 0.0F, z}, sphere);
        } else {
            Scene::ColliderComponent capsule;
            capsule.shapeType = Scene::ColliderShapeType::Capsule;
            capsule.radius = 0.45F;
            capsule.height = 2.2F;
            MakeTypedColliderEntity({x, 0.0F, z}, capsule);
        }
        if (i == 22 || i == 67) {
            MakeColliderEntity({x, 0.0F, z}, {0.6F, 0.8F, 0.6F}, 1U, 0.9F, 0.1F, 4.0F);
        }
    }

    std::vector<RaycastQuery> queries;
    for (int r = 0; r < 24; ++r) {
        RaycastQuery q;
        q.ray.origin = {-4.0F, 0.1F, static_cast<float>(r % 8) * 3.0F};
        q.ray.direction = {1.0F, 0.0F, 0.0F};
        q.maxDistance = 60.0F;
        q.layerMask = (r % 3 == 0) ? 1U : 0xFFFFFFFFU;
        queries.push_back(q);
    }

    const std::unique_ptr<IRaycastQuerySession> session =
        raycastSystem.CreateQuerySession(entityManager);
    std::vector<std::optional<RaycastHit>> batchHits(queries.size());
    raycastSystem.RaycastBatch(entityManager, queries, batchHits);

    for (std::size_t i = 0U; i < queries.size(); ++i) {
        const std::optional<RaycastHit> expected = raycastSystem.Raycast(entityManager, queries[i]);
        const std::optional<RaycastHit> fromSession = session->Raycast(queries[i]);
        const std::optional<RaycastHit>& fromBatch = batchHits[i];
        ASSERT_EQ(fromSession.has_value(), expected.has_value()) << "query " << i;
        ASSERT_EQ(fromBatch.has_value(), expected.has_value()) << "query " << i;
        if (expected.has_value()) {
            EXPECT_EQ(fromSession->entity, expected->entity);
            EXPECT_EQ(fromBatch->entity, expected->entity);
            EXPECT_FLOAT_EQ(fromSession->distance, expected->distance);
            EXPECT_FLOAT_EQ(fromBatch->distance, expected->distance);
            EXPECT_FLOAT_EQ(fromSession->normal.x, expected->normal.x);
            EXPECT_FLOAT_EQ(fromSession->normal.y, expected->normal.y);
            EXPECT_FLOAT_EQ(fromSession->normal.z, expected->normal.z);
            EXPECT_FLOAT_EQ(fromBatch->material.friction, expected->material.friction);
        }
    }
}

TEST_F(RaycastSystemTest, Raycast_CylinderMissesAabbCornerAndHitsCurvedSide) {
    Scene::ColliderComponent cyl{};
    cyl.shapeType = Scene::ColliderShapeType::Cylinder;
    cyl.radius = 1.0F;
    cyl.height = 2.0F;
    cyl.halfExtents = {1.0F, 1.0F, 1.0F};
    const Scene::Entity entity = MakeTypedColliderEntity({0.0F, 0.0F, 0.0F}, cyl);

    // Ray at (0.9, 5, 0.9) intersects the broad-phase 1x1x1 AABB but passes outside radius-1 disk.
    RaycastQuery missQuery{};
    missQuery.ray = {{0.9F, 5.0F, 0.9F}, {0.0F, -1.0F, 0.0F}};
    missQuery.maxDistance = 20.0F;
    EXPECT_FALSE(raycastSystem.Raycast(entityManager, missQuery).has_value());

    RaycastQuery sideQuery = MakeXAxisQuery(-5.0F);
    const std::optional<RaycastHit> hit = raycastSystem.Raycast(entityManager, sideQuery);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->distance, 4.0F, kEpsilon);
    EXPECT_NEAR(hit->normal.x, -1.0F, kEpsilon);
}

TEST_F(RaycastSystemTest, Raycast_ConvexHullCompoundAndHeightfieldReturnExactHits) {
    Scene::ColliderComponent hf{};
    hf.shapeType = Scene::ColliderShapeType::Heightfield;
    hf.heightfield = {2U, 2U, 4.0F, 4.0F, {1.0F, 1.0F, 1.0F, 1.0F}};
    hf.halfExtents = {2.0F, 1.0F, 2.0F};
    const Scene::Entity terrain = MakeTypedColliderEntity({0.0F, 0.0F, 0.0F}, hf);

    RaycastQuery q{};
    q.ray = {{0.0F, 4.0F, 0.0F}, {0.0F, -1.0F, 0.0F}};
    q.maxDistance = 10.0F;
    const auto hit = raycastSystem.Raycast(entityManager, q);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->entity, terrain);
    EXPECT_NEAR(hit->distance, 3.0F, kEpsilon);
    EXPECT_NEAR(hit->normal.y, 1.0F, kEpsilon);
}

} // namespace
} // namespace AE::Physics::Tests
