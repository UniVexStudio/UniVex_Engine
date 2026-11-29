// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "effect_anchor.h"

#include <cmath>

#include <gtest/gtest.h>

#include "entity_manager.h"
#include "event_system.h"
#include "hierarchy_component.h"
#include "memory_manager.h"
#include "scene_graph.h"
#include "skeleton_3d.h"
#include "transform_component.h"

namespace AE::Scene::Tests {
namespace {

constexpr float kEpsilon = 1e-4F;

class EffectAnchorTest : public ::testing::Test {
protected:
    Memory::MemoryManager memoryManager;
    Events::EventSystem eventSystem;
    EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    SceneGraph sceneGraph;

    [[nodiscard]] Entity MakeObject(const Entity parent, const Math::Vector3& position = {},
                                    const Math::Quaternion& rotation = {},
                                    const Math::Vector3& scale = {1.0F, 1.0F, 1.0F}) {
        const Entity entity = entityManager.CreateEntity();
        TransformComponent transform;
        transform.localPosition = position;
        transform.localRotation = rotation;
        transform.localScale = scale;
        sceneGraph.AttachTransform(entityManager, entity, transform);
        if (parent != kInvalidEntity) {
            sceneGraph.SetParent(entityManager, entity, parent);
        }
        return entity;
    }

    /// A skeleton object under `parent`: a root at its origin and a hand `handX` along the root's X.
    [[nodiscard]] Entity MakeSkeleton(const Entity parent, const float handX = 0.5F, const bool enabled = true) {
        const Entity skeleton = MakeObject(parent);
        Skeleton3DComponent component;
        component.skeletonAssetPath = "assets/character.aeskel";
        component.enabled = enabled;
        component.bones = {SkeletonBone{"root", -1, {}, {}, {1.0F, 1.0F, 1.0F}},
                           SkeletonBone{"hand", 0, {handX, 0.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
        entityManager.AddComponent<Skeleton3DComponent>(skeleton, component);
        return skeleton;
    }

    [[nodiscard]] static Math::Quaternion TurnAboutY(const float radians) {
        Math::Quaternion turned{};
        EXPECT_TRUE(Math::TryMakeEuler(Math::Vector3{0.0F, radians, 0.0F}, turned));
        return turned;
    }
};

TEST_F(EffectAnchorTest, AnEmptyBoneRidesTheObjectItself) {
    const Entity target = MakeObject(kInvalidEntity, {3.0F, 1.0F, 0.0F});
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, target, "", anchor));
    EXPECT_EQ(anchor.frameEntity, target);
    EXPECT_FALSE(anchor.RidesBone());

    ObjectWorldFrame frame{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {0.0F, 0.25F, 0.0F}, {}, frame));
    EXPECT_NEAR(frame.position.x, 3.0F, kEpsilon);
    EXPECT_NEAR(frame.position.y, 1.25F, kEpsilon);
    EXPECT_NEAR(frame.position.z, 0.0F, kEpsilon);
}

TEST_F(EffectAnchorTest, ANamedBoneIsFoundOnTheSkeletonUnderTheTarget) {
    // A character at x=10 with its skeleton (the model) one level down: the effect is aimed at the
    // character and still lands on the hand.
    const Entity character = MakeObject(kInvalidEntity, {10.0F, 0.0F, 0.0F});
    const Entity skeleton = MakeSkeleton(character);
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, character, "hand", anchor));
    EXPECT_EQ(anchor.frameEntity, skeleton);
    EXPECT_EQ(anchor.boneIndex, 1U);
    EXPECT_TRUE(anchor.RidesBone());

    ObjectWorldFrame frame{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {0.0F, 0.1F, 0.0F}, {}, frame));
    EXPECT_NEAR(frame.position.x, 10.5F, kEpsilon) << "the hand's half metre, in the character's place";
    EXPECT_NEAR(frame.position.y, 0.1F, kEpsilon);
    EXPECT_NEAR(frame.position.z, 0.0F, kEpsilon);
}

TEST_F(EffectAnchorTest, TheOffsetTurnsWithTheAnchorButIsNotStretchedByItsScale) {
    // A skeleton imported in centimetres under a 1/100 object: the bone frame carries that scale, the
    // effect's 10 cm offset must still be 10 cm in the world.
    const Math::Quaternion quarterTurn = TurnAboutY(1.5707964F);
    const Entity character = MakeObject(kInvalidEntity, {}, quarterTurn, {0.01F, 0.01F, 0.01F});
    const Entity skeleton = MakeSkeleton(character, 50.0F);
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, character, "hand", anchor));
    EXPECT_EQ(anchor.frameEntity, skeleton);

    ObjectWorldFrame withoutOffset{};
    ObjectWorldFrame withOffset{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, {}, withoutOffset));
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {1.0F, 0.0F, 0.0F}, {}, withOffset));

    const Math::Vector3 expected = Math::RotateVector(withoutOffset.rotation, Math::Vector3{1.0F, 0.0F, 0.0F});
    EXPECT_NEAR(withOffset.position.x - withoutOffset.position.x, expected.x, kEpsilon);
    EXPECT_NEAR(withOffset.position.y - withoutOffset.position.y, expected.y, kEpsilon);
    EXPECT_NEAR(withOffset.position.z - withoutOffset.position.z, expected.z, kEpsilon);
    EXPECT_NEAR(withoutOffset.scale.x, 0.01F, kEpsilon) << "the result keeps the anchor's scale";
}

TEST_F(EffectAnchorTest, TheOffsetRotationIsAppliedOnTheAnchorsOwn) {
    const Math::Quaternion anchorTurn = TurnAboutY(0.5F);
    const Math::Quaternion offsetTurn = TurnAboutY(0.25F);
    const Entity target = MakeObject(kInvalidEntity, {}, anchorTurn);
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, target, "", anchor));
    ObjectWorldFrame frame{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, offsetTurn, frame));
    const Math::Quaternion expected = TurnAboutY(0.75F);
    // Same turn up to sign: |dot| = 1.
    const float dot = frame.rotation.x * expected.x + frame.rotation.y * expected.y +
                      frame.rotation.z * expected.z + frame.rotation.w * expected.w;
    EXPECT_NEAR(std::abs(dot), 1.0F, kEpsilon);
}

TEST_F(EffectAnchorTest, FollowsTheSkeletonsRuntimePose) {
    const Entity character = MakeObject(kInvalidEntity);
    const Entity skeleton = MakeSkeleton(character);
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, character, "hand", anchor));

    // Something raised the root a metre: the hand goes with it.
    Skeleton3DComponent& posed = entityManager.GetComponent<Skeleton3DComponent>(skeleton);
    posed.pose = {SkeletonBonePose{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    ObjectWorldFrame frame{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, {}, frame));
    EXPECT_NEAR(frame.position.x, 0.5F, kEpsilon);
    EXPECT_NEAR(frame.position.y, 1.0F, kEpsilon);
}

TEST_F(EffectAnchorTest, TheNearestSkeletonWinsAndOthersAreNotConsidered) {
    const Entity character = MakeObject(kInvalidEntity);
    const Entity model = MakeObject(character);
    const Entity inner = MakeSkeleton(model, 0.5F);
    const Entity outer = MakeSkeleton(character, 2.0F);
    // The outer one sits directly under the character, one step closer than the inner one.
    EffectAnchor anchor{};
    ASSERT_TRUE(TryFindEffectAnchor(entityManager, character, "hand", anchor));
    EXPECT_EQ(anchor.frameEntity, outer);
    EXPECT_NE(anchor.frameEntity, inner);

    // A skeleton that is not under the target is nobody's: another character's hand is not this one's.
    const Entity stranger = MakeObject(kInvalidEntity);
    EffectAnchor none{};
    EXPECT_FALSE(TryFindEffectAnchor(entityManager, stranger, "hand", none));
    EXPECT_EQ(none.frameEntity, kInvalidEntity) << "a failed find leaves the anchor as it was";
}

TEST_F(EffectAnchorTest, WhatDoesNotResolveFailsClosed) {
    const Entity character = MakeObject(kInvalidEntity);
    const Entity skeleton = MakeSkeleton(character);
    EffectAnchor anchor{};
    EXPECT_FALSE(TryFindEffectAnchor(entityManager, character, "no_such_bone", anchor));
    EXPECT_FALSE(TryFindEffectAnchor(entityManager, kInvalidEntity, "", anchor));

    ASSERT_TRUE(TryFindEffectAnchor(entityManager, character, "hand", anchor));
    ObjectWorldFrame frame{};
    ASSERT_TRUE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, {}, frame));

    // A switched-off skeleton poses nothing, so nothing rides it - neither new nor already found.
    entityManager.GetComponent<Skeleton3DComponent>(skeleton).enabled = false;
    EXPECT_FALSE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, {}, frame));
    EffectAnchor again{};
    EXPECT_FALSE(TryFindEffectAnchor(entityManager, character, "hand", again));

    // A destroyed object stops resolving.
    entityManager.DestroyEntity(skeleton);
    EXPECT_FALSE(TryResolveEffectAnchorFrame(entityManager, anchor, {}, {}, frame));
    entityManager.DestroyEntity(character);
    EXPECT_FALSE(TryFindEffectAnchor(entityManager, character, "", again));
}

} // namespace
} // namespace AE::Scene::Tests
