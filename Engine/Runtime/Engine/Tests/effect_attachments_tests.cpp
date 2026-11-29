// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>

#include "effect_attachments.h"
#include "entity_manager.h"
#include "event_system.h"
#include "memory_manager.h"
#include "particle_system_asset.h"
#include "scene_graph.h"
#include "skeleton_3d.h"
#include "transform_component.h"
#include "vfx_templates.h"
#include "vfx_world.h"

namespace AE::Core::Tests {
namespace {

constexpr float kEpsilon = 1e-4F;

class ScopedTempDir final {
public:
    ScopedTempDir() {
        m_path = std::filesystem::temp_directory_path() / "ae_effect_attachments_test";
        std::filesystem::remove_all(m_path);
        std::filesystem::create_directories(m_path);
    }
    ~ScopedTempDir() {
        std::error_code error;
        std::filesystem::remove_all(m_path, error);
    }
    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }

private:
    std::filesystem::path m_path;
};

class EffectAttachmentsTest : public ::testing::Test {
protected:
    ScopedTempDir tempDir;
    VFX::VfxWorld world;
    EffectAttachments effects;
    Memory::MemoryManager memoryManager;
    Events::EventSystem eventSystem;
    Scene::EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    Scene::SceneGraph sceneGraph;

    void SetUp() override {
        // A looping effect: it keeps playing until something stops it.
        Asset::ParticleSystemAsset system = VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
        system.looping = true;
        ASSERT_TRUE(Asset::SaveParticleSystemAsset(system, tempDir.Path() / "Spark.aefx"));
        world.SetProjectRoot(tempDir.Path());
    }

    [[nodiscard]] Scene::Entity MakeObject(const Math::Vector3& position, const Scene::Entity parent = Scene::kInvalidEntity) {
        const Scene::Entity entity = entityManager.CreateEntity();
        Scene::TransformComponent transform;
        transform.localPosition = position;
        sceneGraph.AttachTransform(entityManager, entity, transform);
        if (parent != Scene::kInvalidEntity) {
            sceneGraph.SetParent(entityManager, entity, parent);
        }
        return entity;
    }

    void Move(const Scene::Entity entity, const Math::Vector3& position) {
        entityManager.GetComponent<Scene::TransformComponent>(entity).localPosition = position;
    }

    [[nodiscard]] Math::Vector3 PositionOf(const VFX::VfxHandle handle) const {
        const VFX::VfxOwner* const owner = world.TryGetOwner(handle);
        EXPECT_NE(owner, nullptr);
        return owner != nullptr ? owner->position : Math::Vector3{};
    }
};

TEST_F(EffectAttachmentsTest, AnEffectStartsAtAWorldPlaceAndStaysThere) {
    const VFX::VfxHandle handle = effects.SpawnAt(world, "Spark.aefx", {1.0F, 2.0F, 3.0F}, {});
    ASSERT_TRUE(handle.IsValid());
    EXPECT_TRUE(world.IsAlive(handle));
    const Math::Vector3 place = PositionOf(handle);
    EXPECT_NEAR(place.x, 1.0F, kEpsilon);
    EXPECT_NEAR(place.y, 2.0F, kEpsilon);
    EXPECT_NEAR(place.z, 3.0F, kEpsilon);

    effects.Update(world, entityManager, 0.016F);
    world.Tick(0.016F);
    EXPECT_EQ(effects.FollowingCount(), 0U) << "a fixed effect follows nothing";
    EXPECT_EQ(effects.SpawnedCount(), 1U);
}

TEST_F(EffectAttachmentsTest, AnEffectThatCannotStartAnswersTheInvalidHandleAndIsNotTracked) {
    EXPECT_FALSE(effects.SpawnAt(world, "", {}, {}).IsValid());
    EXPECT_FALSE(effects.SpawnAt(world, "Missing.aefx", {}, {}).IsValid()) << "no such file";
    EXPECT_FALSE(effects.SpawnAt(world, "Spark.aefx", {NAN, 0.0F, 0.0F}, {}).IsValid());
    const Scene::Entity target = MakeObject({});
    EXPECT_FALSE(effects.SpawnAttached(world, entityManager, "Missing.aefx", target, "", {}, {}, true).IsValid());
    EXPECT_FALSE(effects.SpawnAttached(world, entityManager, "Spark.aefx", Scene::kInvalidEntity, "", {}, {}, true).IsValid());
    EXPECT_FALSE(effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "no_such_bone", {}, {}, true).IsValid())
        << "a bone that does not resolve starts nothing";
    EXPECT_EQ(effects.SpawnedCount(), 0U);
    EXPECT_EQ(effects.FollowingCount(), 0U);
    EXPECT_EQ(world.GetStats().activeInstanceCount, 0U);
}

TEST_F(EffectAttachmentsTest, AnAttachedEffectFollowsItsObjectAndTakesItsSpeed) {
    const Scene::Entity target = MakeObject({0.0F, 0.0F, 0.0F});
    const VFX::VfxHandle handle =
        effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "", {0.0F, 0.5F, 0.0F}, {}, true);
    ASSERT_TRUE(handle.IsValid());
    EXPECT_EQ(effects.FollowingCount(), 1U);
    EXPECT_NEAR(PositionOf(handle).y, 0.5F, kEpsilon) << "placed where it rides before the first step";

    Move(target, {2.0F, 0.0F, 0.0F});
    effects.Update(world, entityManager, 0.5F);
    EXPECT_NEAR(PositionOf(handle).x, 2.0F, kEpsilon);
    EXPECT_NEAR(PositionOf(handle).y, 0.5F, kEpsilon) << "the offset goes with it";
    const VFX::VfxOwner* const owner = world.TryGetOwner(handle);
    ASSERT_NE(owner, nullptr);
    EXPECT_NEAR(owner->velocity.x, 4.0F, kEpsilon) << "2 m in half a second";
}

TEST_F(EffectAttachmentsTest, WithoutFollowItIsPlacedOnceAndStays) {
    const Scene::Entity target = MakeObject({1.0F, 0.0F, 0.0F});
    const VFX::VfxHandle handle = effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "", {}, {}, false);
    ASSERT_TRUE(handle.IsValid());
    EXPECT_EQ(effects.FollowingCount(), 0U);
    Move(target, {9.0F, 0.0F, 0.0F});
    effects.Update(world, entityManager, 0.016F);
    EXPECT_NEAR(PositionOf(handle).x, 1.0F, kEpsilon);
}

TEST_F(EffectAttachmentsTest, ABoneIsFoundUnderTheTargetAndTheEffectRidesIt) {
    const Scene::Entity character = MakeObject({10.0F, 0.0F, 0.0F});
    const Scene::Entity model = MakeObject({}, character);
    Scene::Skeleton3DComponent skeleton;
    skeleton.skeletonAssetPath = "assets/character.aeskel";
    skeleton.bones = {Scene::SkeletonBone{"root", -1, {}, {}, {1.0F, 1.0F, 1.0F}},
                      Scene::SkeletonBone{"hand", 0, {0.5F, 0.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    entityManager.AddComponent<Scene::Skeleton3DComponent>(model, skeleton);

    const VFX::VfxHandle handle =
        effects.SpawnAttached(world, entityManager, "Spark.aefx", character, "hand", {0.0F, 0.1F, 0.0F}, {}, true);
    ASSERT_TRUE(handle.IsValid());
    EXPECT_NEAR(PositionOf(handle).x, 10.5F, kEpsilon);
    EXPECT_NEAR(PositionOf(handle).y, 0.1F, kEpsilon);

    // The animation raises the root a metre: the hand, and the effect on it, go up with it.
    entityManager.GetComponent<Scene::Skeleton3DComponent>(model).pose = {
        Scene::SkeletonBonePose{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    effects.Update(world, entityManager, 0.016F);
    EXPECT_NEAR(PositionOf(handle).x, 10.5F, kEpsilon);
    EXPECT_NEAR(PositionOf(handle).y, 1.1F, kEpsilon);

    // The skeleton is switched off: the effect keeps its last place, and picks up again when it returns.
    entityManager.GetComponent<Scene::Skeleton3DComponent>(model).enabled = false;
    Move(character, {20.0F, 0.0F, 0.0F});
    effects.Update(world, entityManager, 0.016F);
    EXPECT_NEAR(PositionOf(handle).x, 10.5F, kEpsilon);
    EXPECT_EQ(effects.FollowingCount(), 1U);
    entityManager.GetComponent<Scene::Skeleton3DComponent>(model).enabled = true;
    effects.Update(world, entityManager, 0.016F);
    EXPECT_NEAR(PositionOf(handle).x, 20.5F, kEpsilon);
}

TEST_F(EffectAttachmentsTest, WhenTheObjectItRidesIsDestroyedTheEffectStopsWhereItWas) {
    const Scene::Entity target = MakeObject({4.0F, 0.0F, 0.0F});
    const VFX::VfxHandle handle = effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "", {}, {}, true);
    ASSERT_TRUE(handle.IsValid());
    Move(target, {5.0F, 0.0F, 0.0F});
    effects.Update(world, entityManager, 0.1F);
    ASSERT_NEAR(PositionOf(handle).x, 5.0F, kEpsilon);
    // Some particles are in the air, so stopping has something to let finish.
    for (int step = 0; step < 5; ++step) {
        world.Tick(0.1F);
    }
    ASSERT_GT(world.TryGetInstance(handle)->GetLiveCount(), 0U);

    entityManager.DestroyEntity(target);
    effects.Update(world, entityManager, 0.1F);
    EXPECT_EQ(effects.FollowingCount(), 0U);
    EXPECT_NEAR(PositionOf(handle).x, 5.0F, kEpsilon) << "it stays where the object last was";
    const VFX::VfxOwner* const owner = world.TryGetOwner(handle);
    ASSERT_NE(owner, nullptr);
    EXPECT_NEAR(owner->velocity.x, 0.0F, kEpsilon) << "no speed left over from the object";

    // Stopped: it stops emitting and the world lets it finish and removes it.
    for (int step = 0; step < 100 && world.IsAlive(handle); ++step) {
        world.Tick(0.1F);
    }
    EXPECT_FALSE(world.IsAlive(handle));
}

TEST_F(EffectAttachmentsTest, AnEffectThatEndedIsForgottenAndItsOldIdNeverReachesAnotherEffect) {
    const Scene::Entity target = MakeObject({});
    const VFX::VfxHandle first = effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "", {}, {}, true);
    ASSERT_TRUE(first.IsValid());
    EXPECT_TRUE(world.Kill(first));
    effects.Update(world, entityManager, 0.016F);
    EXPECT_EQ(effects.FollowingCount(), 0U);
    EXPECT_EQ(effects.SpawnedCount(), 0U);

    const VFX::VfxHandle second = effects.SpawnAt(world, "Spark.aefx", {}, {});
    ASSERT_TRUE(second.IsValid());
    EXPECT_EQ(second.index, first.index) << "the slot is reused";
    EXPECT_NE(second.ToPackedInt64(), first.ToPackedInt64());
    EXPECT_FALSE(world.IsAlive(first));
    EXPECT_FALSE(world.Stop(first)) << "the old id is stale, it does not stop the new effect";
    EXPECT_TRUE(world.IsAlive(second));
}

TEST_F(EffectAttachmentsTest, KillAllRemovesOnlyTheEffectsStartedThroughIt) {
    const VFX::VfxHandle mine = effects.SpawnAt(world, "Spark.aefx", {}, {});
    const Scene::Entity target = MakeObject({});
    const VFX::VfxHandle riding = effects.SpawnAttached(world, entityManager, "Spark.aefx", target, "", {}, {}, true);
    const VFX::VfxHandle theirs = world.Spawn("Spark.aefx");
    ASSERT_TRUE(mine.IsValid() && riding.IsValid() && theirs.IsValid());
    EXPECT_EQ(world.GetStats().activeInstanceCount, 3U);

    effects.KillAll(world);
    EXPECT_FALSE(world.IsAlive(mine));
    EXPECT_FALSE(world.IsAlive(riding));
    EXPECT_TRUE(world.IsAlive(theirs)) << "an effect of the level's own is not one of them";
    EXPECT_EQ(effects.FollowingCount(), 0U);
    EXPECT_EQ(effects.SpawnedCount(), 0U);
}

} // namespace
} // namespace AE::Core::Tests
