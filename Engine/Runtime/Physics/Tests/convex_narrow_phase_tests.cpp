// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "convex_narrow_phase.h"

#include <cmath>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

#include "collider_3d.h"
#include "collider_world_aabb_cache.h"
#include "quaternion.h"
#include "ray.h"

namespace AE::Physics::Detail::Tests {
namespace {

constexpr float kTol = 1.0e-3F;

[[nodiscard]] ColliderWorldAabb MakeBoxCache(const Scene::Entity entity,
                                             const Math::Vector3& center,
                                             const Math::Vector3& halfExtents,
                                             const Math::Quaternion& rotation = {}) {
    ColliderWorldAabb entry{};
    entry.entity = entity;
    entry.collisionLayer = 1U;
    entry.collisionMask = 0xFFFFFFFFU;
    entry.shapeType = Scene::ColliderShapeType::Box;
    entry.shapeOrigin = center;
    entry.shapeHalfExtents = halfExtents;
    entry.shapeRotation = rotation;
    entry.worldAabb = Scene::Collider3D::GetWorldAabb(Scene::Collider3D::MakeBox(halfExtents),
                                                      center, rotation, {1.0F, 1.0F, 1.0F});
    return entry;
}

[[nodiscard]] ColliderWorldAabb MakeCylinderCache(const Scene::Entity entity,
                                                  const Math::Vector3& center,
                                                  const float radius, const float height,
                                                  const Math::Quaternion& rotation = {}) {
    ColliderWorldAabb entry{};
    entry.entity = entity;
    entry.collisionLayer = 1U;
    entry.collisionMask = 0xFFFFFFFFU;
    entry.shapeType = Scene::ColliderShapeType::Cylinder;
    entry.shapeOrigin = center;
    entry.shapeRadius = radius;
    entry.shapeHeight = height;
    entry.shapeHalfExtents = {radius, height * 0.5F, radius};
    entry.shapeRotation = rotation;
    const Math::Vector3 offset = Math::RotateVector(rotation, {0.0F, height * 0.5F, 0.0F});
    entry.shapeSegmentStart = center - offset;
    entry.shapeSegmentEnd = center + offset;
    entry.worldAabb = Scene::Collider3D::GetWorldAabb(
        Scene::Collider3D::MakeCylinder(radius, height), center, rotation, {1.0F, 1.0F, 1.0F});
    return entry;
}

[[nodiscard]] ColliderWorldAabb MakeConvexHullCache(const Scene::Entity entity,
                                                    const Math::Vector3& center,
                                                    std::vector<Math::Vector3> points,
                                                    const Math::Quaternion& rotation = {}) {
    ColliderWorldAabb entry{};
    entry.entity = entity;
    entry.collisionLayer = 1U;
    entry.collisionMask = 0xFFFFFFFFU;
    entry.shapeType = Scene::ColliderShapeType::ConvexHull;
    entry.shapeOrigin = center;
    entry.shapeRotation = rotation;
    entry.shapeConvexPoints = std::move(points);
    const Scene::ColliderComponent comp = Scene::Collider3D::MakeConvexHull(entry.shapeConvexPoints);
    entry.shapeHalfExtents = comp.halfExtents;
    entry.worldAabb =
        Scene::Collider3D::GetWorldAabb(comp, center, rotation, {1.0F, 1.0F, 1.0F});
    return entry;
}

TEST(ConvexNarrowPhaseTest, GjkIntersectOrDistance_ReportsDisjointDistanceAndPointsAccurately) {
    const ColliderWorldAabb cyl = MakeCylinderCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, 1.0F, 2.0F);
    const ColliderWorldAabb box = MakeBoxCache({2U, 1U}, {3.0F, 0.0F, 0.0F}, {0.5F, 0.5F, 0.5F});

    const GjkClosestResult res = GjkIntersectOrDistance(
        MakeConvexSupportShape(cyl), MakeConvexSupportShape(box), true);

    EXPECT_FALSE(res.intersecting);
    // Cylinder extends to x = +1.0; box starts at x = 2.5 => gap = 1.5
    EXPECT_NEAR(res.distance, 1.5F, 2.0e-3F);
    EXPECT_NEAR(res.pointA.x, 1.0F, 5.0e-3F);
    EXPECT_NEAR(res.pointB.x, 2.5F, 5.0e-3F);
    EXPECT_NEAR(res.normal.x, 1.0F, 5.0e-3F);
}

TEST(ConvexNarrowPhaseTest, ComputeGjkEpaPenetration_CylinderVsBoxReportsDepthAndFirstToSecondNormal) {
    const ColliderWorldAabb box = MakeBoxCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, {5.0F, 0.5F, 5.0F});
    const ColliderWorldAabb cyl = MakeCylinderCache({2U, 1U}, {0.0F, 1.4F, 0.0F}, 0.5F, 2.0F);

    const std::optional<Math::Penetration> pen = ComputeColliderPairPenetration(box, cyl);
    ASSERT_TRUE(pen.has_value());
    // box top = 0.5, cylinder bottom = 1.4 - 1.0 = 0.4 => penetration depth = 0.1 along +Y (box -> cyl).
    EXPECT_NEAR(pen->depth, 0.1F, 5.0e-3F);
    EXPECT_NEAR(pen->axis.y, 1.0F, 5.0e-3F);
}

TEST(ConvexNarrowPhaseTest, ComputeGjkEpaPenetration_ConvexHullVsConvexHullOverlappingCube) {
    const std::vector<Math::Vector3> unitBoxPts{
        {-1.0F, -1.0F, -1.0F}, {1.0F, -1.0F, -1.0F}, {1.0F, 1.0F, -1.0F}, {-1.0F, 1.0F, -1.0F},
        {-1.0F, -1.0F, 1.0F},  {1.0F, -1.0F, 1.0F},  {1.0F, 1.0F, 1.0F},  {-1.0F, 1.0F, 1.0F},
    };
    const ColliderWorldAabb hullA = MakeConvexHullCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, unitBoxPts);
    const ColliderWorldAabb hullB = MakeConvexHullCache({2U, 1U}, {1.7F, 0.0F, 0.0F}, unitBoxPts);

    const std::optional<Math::Penetration> pen = ComputeColliderPairPenetration(hullA, hullB);
    ASSERT_TRUE(pen.has_value());
    EXPECT_NEAR(pen->depth, 0.3F, 5.0e-3F);
    EXPECT_NEAR(pen->axis.x, 1.0F, 5.0e-3F);
}

TEST(ConvexNarrowPhaseTest, BuildBoxBoxManifold_FlatStackGeneratesFourCornerContacts) {
    const ColliderWorldAabb floor = MakeBoxCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, {5.0F, 0.5F, 5.0F});
    const ColliderWorldAabb cube = MakeBoxCache({2U, 1U}, {0.0F, 0.9F, 0.0F}, {0.5F, 0.5F, 0.5F});

    std::vector<ContactManifold> manifolds;
    AppendColliderPairManifolds(floor, cube, manifolds);
    ASSERT_EQ(manifolds.size(), 1U);
    EXPECT_EQ(manifolds[0].first, floor.entity);
    EXPECT_EQ(manifolds[0].second, cube.entity);
    EXPECT_NEAR(manifolds[0].normal.y, 1.0F, kTol);
    ASSERT_EQ(manifolds[0].pointCount, 4U);
    for (std::size_t i = 0U; i < manifolds[0].pointCount; ++i) {
        EXPECT_NEAR(manifolds[0].points[i].penetrationDepth, 0.1F, kTol);
        EXPECT_NEAR(manifolds[0].points[i].worldPointA.y, 0.5F, kTol);
        EXPECT_NEAR(manifolds[0].points[i].worldPointB.y, 0.4F, kTol);
    }
}

TEST(ConvexNarrowPhaseTest, AppendManifolds_UprightCylinderOnBoxGeneratesMultiPointCapPatch) {
    const ColliderWorldAabb floor = MakeBoxCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, {5.0F, 0.5F, 5.0F});
    const ColliderWorldAabb cyl = MakeCylinderCache({2U, 1U}, {0.0F, 1.4F, 0.0F}, 0.5F, 2.0F);

    std::vector<ContactManifold> manifolds;
    AppendColliderPairManifolds(floor, cyl, manifolds);
    ASSERT_EQ(manifolds.size(), 1U);
    EXPECT_NEAR(manifolds[0].normal.y, 1.0F, 5.0e-3F);
    EXPECT_GE(manifolds[0].pointCount, 3U);
}

TEST(ConvexNarrowPhaseTest, ComputeColliderPairPenetration_CompoundAndHeightfieldWorkAccurately) {
    ColliderWorldAabb compound{};
    compound.entity = {1U, 1U};
    compound.collisionLayer = 1U;
    compound.collisionMask = 0xFFFFFFFFU;
    compound.shapeType = Scene::ColliderShapeType::Compound;
    compound.shapeOrigin = {0.0F, 0.0F, 0.0F};
    compound.shapeCompoundChildren = {
        Scene::CompoundChildCollider{Scene::ColliderShapeType::Sphere, {2.0F, 0.0F, 0.0F}, {},
                                     {0.5F, 0.5F, 0.5F}, 0.5F, 1.0F},
    };
    compound.worldAabb = Scene::Collider3D::GetWorldAabb(
        Scene::Collider3D::MakeCompound(compound.shapeCompoundChildren), {0.0F, 0.0F, 0.0F}, {},
        {1.0F, 1.0F, 1.0F});

    const ColliderWorldAabb targetBox =
        MakeBoxCache({2U, 1U}, {2.8F, 0.0F, 0.0F}, {0.5F, 0.5F, 0.5F});
    const auto compPen = ComputeColliderPairPenetration(compound, targetBox);
    ASSERT_TRUE(compPen.has_value());
    // Compound child sphere at x=2.0 radius=0.5 extends to 2.5; box at x=2.8 halfX=0.5 starts at 2.3 -> depth 0.2
    EXPECT_NEAR(compPen->depth, 0.2F, 5.0e-3F);
    EXPECT_NEAR(compPen->axis.x, 1.0F, 5.0e-3F);

    // Flat 3x3 heightfield at y = 0 tested against box overlapping internal diagonal
    ColliderWorldAabb hf{};
    hf.entity = {3U, 1U};
    hf.collisionLayer = 1U;
    hf.collisionMask = 0xFFFFFFFFU;
    hf.shapeType = Scene::ColliderShapeType::Heightfield;
    hf.shapeOrigin = {0.0F, 0.0F, 0.0F};
    hf.shapeHeightfield = Scene::HeightfieldColliderData{3U, 3U, 2.0F, 2.0F, std::vector<float>(9U, 0.0F)};
    hf.worldAabb = Scene::Collider3D::GetWorldAabb(
        Scene::Collider3D::MakeHeightfield(3U, 3U, 2.0F, 2.0F, hf.shapeHeightfield.heights),
        {0.0F, 0.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F});

    const ColliderWorldAabb diagonalBox =
        MakeBoxCache({4U, 1U}, {0.0F, 0.4F, 0.0F}, {0.5F, 0.5F, 0.5F});
    const auto hfPen = ComputeColliderPairPenetration(hf, diagonalBox);
    ASSERT_TRUE(hfPen.has_value());
    EXPECT_NEAR(hfPen->depth, 0.1F, 5.0e-3F);
    EXPECT_NEAR(hfPen->axis.y, 1.0F, 5.0e-3F);
}

TEST(ConvexNarrowPhaseTest, SweepConvexShapes_DetectsRotatedCylinderHitCleanly) {
    Math::Quaternion tilt{};
    ASSERT_TRUE(Math::TryMakeAxisAngle({0.0F, 0.0F, 1.0F}, std::numbers::pi_v<float> * 0.5F, tilt));
    const ColliderWorldAabb cyl = MakeCylinderCache({1U, 1U}, {0.0F, 0.0F, 0.0F}, 0.5F, 2.0F, tilt);

    ConvexSupportShape mover{};
    mover.kind = ConvexPrimitiveKind::Sphere;
    mover.center = {-4.0F, 0.0F, 0.0F};
    mover.radius = 0.5F;

    // Rotated by 90 deg around Z -> cylinder axis lies along X with half-length 1.0 (-1..+1).
    // Moving sphere center -4.0 radius 0.5 reaches x = -1.0 when center is at x = -1.5 -> dist = 2.5!
    const auto hit =
        SweepConvexVsCollider(Math::Ray{mover.center, {1.0F, 0.0F, 0.0F}}, mover, cyl, 20.0F);
    ASSERT_TRUE(hit.has_value());
    EXPECT_NEAR(hit->distance, 2.5F, 5.0e-3F);
    EXPECT_NEAR(hit->normal.x, -1.0F, 5.0e-3F);
}

TEST(ConvexNarrowPhaseTest, SweepConvexShapes_ObliqueSweepReportsSurfaceNormalRatherThanRayDirection) {
    const ColliderWorldAabb floor =
        MakeBoxCache({1U, 1U}, {0.0F, -1.0F, 0.0F}, {4.0F, 0.5F, 4.0F});
    ConvexSupportShape sphere{};
    sphere.kind = ConvexPrimitiveKind::Sphere;
    sphere.center = {0.0F, 0.0F, 0.0F};
    sphere.radius = 0.1F;

    // Sweeping obliquely at 45 degrees down and forward (normalized (0, -6, 6)).
    const float invSqrt2 = 1.0F / std::sqrt(2.0F);
    const auto hit = SweepConvexVsCollider(
        Math::Ray{sphere.center, {0.0F, -invSqrt2, invSqrt2}}, sphere, floor, 2.0F);
    ASSERT_TRUE(hit.has_value());
    // Must contact top face at y = -0.4 (dy = 0.4 along Y -> distance = 0.4 * sqrt(2)).
    EXPECT_NEAR(hit->distance, 0.4F * std::sqrt(2.0F), kTol);
    EXPECT_NEAR(hit->normal.x, 0.0F, kTol);
    EXPECT_NEAR(hit->normal.y, 1.0F, kTol);
    EXPECT_NEAR(hit->normal.z, 0.0F, kTol);
}

} // namespace
} // namespace AE::Physics::Detail::Tests
