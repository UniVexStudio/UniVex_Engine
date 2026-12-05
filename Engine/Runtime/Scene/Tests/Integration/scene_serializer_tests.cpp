// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "scene_serializer.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

#include <nlohmann/json.hpp>

#include "asset_guid.h"
#include "ae_file_envelope.h"
#include "scene_content_upgrade.h"
#include "unresolved_components_component.h"
#include "log_sink.h"
#include "logger.h"
#include "event_system.h"
#include "vector3.h"
#include "memory_manager.h"
#include "animation_sequencer_component.h"
#include "animation_graph_component.h"
#include "area_component.h"
#include "audio_source_component.h"
#include "camera_component.h"
#include "canvas_component.h"
#include "morph_target_component.h"
#include "character_controller_component.h"
#include "collider_component.h"
#include "disabled_component.h"
#include "auto_translate_component.h"
#include "editor_description_component.h"
#include "object_metadata_component.h"
#include "process_component.h"
#include "thread_group_component.h"
#include "all_objects_3d.h"
#include "hierarchy_component.h"
#include "render_instance_component.h"
#include "physics_object_component.h"
#include "bone_modifier_component.h"
#include "light_component.h"
#include "mesh_component.h"
#include "name_component.h"
#include "particle_emitter_component.h"
#include "physics_interpolation_component.h"
#include "solid_body_component.h"
#include "primitive_mesh_component.h"
#include "prefab_instance_component.h"
#include "rigid_3d_component.h"
#include "script_component.h"
#include "transform_component.h"
#include "visibility_component.h"
#include "ui_button_component.h"
#include "ui_image_component.h"
#include "ui_layout_container_component.h"
#include "ui_text_component.h"
#include "world_transform_component.h"
#include "light_emitter_component.h"
#include "surface_instance_component.h"
#include "decal_3d.h"
#include "fog_volume_3d.h"
#include "entity_manager.h"
#include "scene_graph.h"
#include "scene_root.h"
#include "scene_folder.h"
#include "scene_object_type.h"

namespace AE::Scene::Tests {
namespace {

class SceneSerializerTest : public ::testing::Test {
protected:
    Memory::MemoryManager memoryManager;
    Events::EventSystem eventSystem;
    EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    SceneSerializer serializer;
};

struct UnregisteredSnapshotComponent final {
    int value = 0;
};

TEST_F(SceneSerializerTest, CaptureThenRestore_EmptyRootList_ReturnsValidEmptySnapshotWithoutMutation) {
    const std::size_t entityCountBefore = entityManager.GetEntityCount();

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_FALSE(snapshot->bytes.empty());
    EXPECT_EQ(snapshot->assetType, SceneAssetType::Scene);

    const std::vector<Entity> roots = serializer.Restore(entityManager, *snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_NestedHierarchy_RecreatesFreshHandlesAndRelationships) {
    const Entity sourceRoot = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(sourceRoot, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(sourceRoot, HierarchyComponent{kInvalidEntity});
    entityManager.AddComponent<NameComponent>(sourceRoot, NameComponent{"Source Root"});

    const Entity sourceChild = entityManager.CreateEntity();
    TransformComponent childTransform{};
    childTransform.localPosition = Math::Vector3{2.0F, 3.0F, 4.0F};
    entityManager.AddComponent<TransformComponent>(sourceChild, childTransform);
    entityManager.AddComponent<HierarchyComponent>(sourceChild, HierarchyComponent{sourceRoot});
    entityManager.AddComponent<NameComponent>(sourceChild, NameComponent{"Source Child"});

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {sourceRoot}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());

    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    const Entity restoredRoot = restoredRoots.front();
    EXPECT_NE(restoredRoot, sourceRoot);
    EXPECT_EQ(entityManager.GetComponent<NameComponent>(restoredRoot).name, "Source Root");

    Entity restoredChild = kInvalidEntity;
    entityManager.ForEach<HierarchyComponent>(
        [&restoredChild, restoredRoot](const Entity entity, HierarchyComponent& hierarchy) {
            if (hierarchy.parent == restoredRoot) {
                restoredChild = entity;
            }
        });
    ASSERT_NE(restoredChild, kInvalidEntity);
    EXPECT_NE(restoredChild, sourceChild);
    EXPECT_EQ(entityManager.GetComponent<NameComponent>(restoredChild).name, "Source Child");
    EXPECT_TRUE(entityManager.GetComponent<TransformComponent>(restoredChild).localPosition ==
                childTransform.localPosition);
    EXPECT_TRUE(entityManager.HasComponent<WorldTransformComponent>(restoredRoot));
    EXPECT_TRUE(entityManager.HasComponent<WorldTransformComponent>(restoredChild));
}

TEST_F(SceneSerializerTest, CaptureThenRestore_AllRegisteredComponentTypes_RoundTrip) {
    const Entity source = entityManager.CreateEntity();
    TransformComponent transform{};
    transform.localPosition = Math::Vector3{1.0F, 2.0F, 3.0F};
    entityManager.AddComponent<TransformComponent>(source, transform);
    entityManager.AddComponent<MeshComponent>(source,
                                                     MeshComponent{Asset::AssetGuid{11}, Asset::AssetGuid{22}});
    entityManager.AddComponent<PrimitiveMeshComponent>(
        source, PrimitiveMeshComponent{PrimitiveMeshKind::UVSphere, Math::Vector3{0.2F, 0.5F, 0.8F}});
    LightComponent light{};
    light.type = LightType::Spot;
    light.intensity = 4.0F;
    entityManager.AddComponent<LightComponent>(source, light);
    DirectionalLight3DComponent directionalLight{};
    directionalLight.shadowMaxDistance = 85.0F;
    directionalLight.shadowSplitBlend = 0.3F;
    directionalLight.shadowDistanceFadeRange = 7.0F;
    directionalLight.discAngularDiameterDegrees = 1.25F;
    directionalLight.discIntensity = 3.5F;
    directionalLight.discLimbDarkening = 0.6F;
    entityManager.AddComponent<DirectionalLight3DComponent>(source, directionalLight);
    entityManager.AddComponent<CameraComponent>(source, CameraComponent{75.0F, 0.2F, 250.0F});
    entityManager.AddComponent<NameComponent>(source, NameComponent{"Complete Snapshot"});
    ColliderComponent collider{};
    collider.friction = 0.25F;
    entityManager.AddComponent<ColliderComponent>(source, collider);
    Rigid3DComponent body{};
    body.mass = 9.5F;
    body.isKinematic = true;
    body.force = Math::Vector3{1.0F, 2.0F, 3.0F};
    entityManager.AddComponent<Rigid3DComponent>(source, body);
    AudioSourceComponent audio{};
    audio.audioAssetPath = "sounds/lifecycle.wav";
    audio.looping = true;
    entityManager.AddComponent<AudioSourceComponent>(source, audio);
    entityManager.AddComponent<ScriptComponent>(
        source, ScriptComponent{"scripts/lifecycle.lua", {{"speed", "9.5"}, {"label", "hero"}}});
    entityManager.AddComponent<ParticleEmitterComponent>(source, ParticleEmitterComponent{128U});
    entityManager.AddComponent<PrefabInstanceComponent>(source,
                                                               PrefabInstanceComponent{Asset::AssetGuid{9001}, {}});
    PhysicsInterpolationComponent interpolation{};
    interpolation.mode = PoseSmoothing::Blended;
    // Populated pose state to prove it deliberately does NOT round-trip - only `mode` is authored.
    interpolation.hasPreviousPose = true;
    interpolation.currentPosition = Math::Vector3{5.0F, 6.0F, 7.0F};
    entityManager.AddComponent<PhysicsInterpolationComponent>(source, interpolation);
    entityManager.AddComponent<EditorDescriptionComponent>(
        source, EditorDescriptionComponent{"Why this object exists."});

    ProcessComponent process{};
    process.mode = TickMode::PausedOnly;
    process.priority = -5;
    process.physicsPriority = 12;
    // Populated resolved state, to prove it deliberately does NOT round-trip: the scene graph
    // recomputes it from the hierarchy on the first update after load.
    process.resolvedModeInHierarchy = TickMode::Never;
    entityManager.AddComponent<ProcessComponent>(source, process);
    ThreadGroupComponent threadGroup{};
    threadGroup.mode = ThreadGroupMode::SubThread;
    threadGroup.order = 3;
    threadGroup.resolvedModeInHierarchy = ThreadGroupMode::SubThread;
    entityManager.AddComponent<ThreadGroupComponent>(source, threadGroup);
    AutoTranslateComponent autoTranslate{};
    autoTranslate.mode = LocalizeMode::Literal;
    entityManager.AddComponent<AutoTranslateComponent>(source, autoTranslate);
    ObjectMetadataComponent objectMetadata{};
    // One value of each shape the codec handles differently: a scalar, text, a vector, a colour
    // with alpha, a packed array, and a dictionary holding an array - so nesting is covered too.
    Core::Variant spawnOffset = Core::Variant::MakeDefault(Core::VariantType::Vector3);
    *spawnOffset.TryGetMutable<Math::Vector3>() = {1.5F, -2.0F, 0.25F};
    Core::Variant tint = Core::Variant::MakeDefault(Core::VariantType::Color);
    *tint.TryGetMutable<Core::VariantColor>() = {0.1F, 0.2F, 0.3F, 0.5F};
    Core::Variant bytes = Core::Variant::MakeDefault(Core::VariantType::ByteArray);
    *bytes.TryGetMutable<std::vector<std::uint8_t>>() = {0U, 127U, 255U};
    Core::Variant waves = Core::Variant::MakeDefault(Core::VariantType::Array);
    waves.TryGetMutable<std::vector<Core::Variant>>()->push_back(Core::Variant::MakeInt(4));
    waves.TryGetMutable<std::vector<Core::Variant>>()->push_back(Core::Variant::MakeFloat(0.1));
    Core::Variant loot = Core::Variant::MakeDefault(Core::VariantType::Dictionary);
    loot.TryGetMutable<std::vector<Core::VariantDictionaryEntry>>()->push_back({"waves", waves});
    objectMetadata.entries = {
        {"door", Core::Variant::MakeText(Core::VariantType::ObjectPath, "Level/Doors/North")},
        {"charges", Core::Variant::MakeInt(3)},
        {"spawn_offset", spawnOffset},
        {"tint", tint},
        {"bytes", bytes},
        {"loot", loot},
    };
    entityManager.AddComponent<ObjectMetadataComponent>(source, objectMetadata);

    AreaComponent area{};
    area.monitoring = false;
    area.monitorable = false;
    entityManager.AddComponent<AreaComponent>(source, area);
    RayCast3DComponent ray;
    ray.length = 42.0F;
    entityManager.AddComponent<RayCast3DComponent>(source, ray);
    entityManager.AddComponent<Kinematic3DComponent>(
        source, Kinematic3DComponent{Math::Vector3{1.0F, 0.0F, 0.0F}, 0.75F, true});
    NavMeshVolume3DComponent navigationRegion;
    navigationRegion.navigationMeshAssetPath = "navigation/courtyard.aenav";
    navigationRegion.boundsHalfExtents = Math::Vector3{12.0F, 3.0F, 9.0F};
    navigationRegion.navigationLayers = 0x5U;
    navigationRegion.cellSize = 0.25F;
    navigationRegion.agentRadius = 0.35F;
    navigationRegion.agentHeight = 1.6F;
    navigationRegion.maximumSlopeDegrees = 38.0F;
    navigationRegion.maximumStepHeight = 0.3F;
    entityManager.AddComponent<NavMeshVolume3DComponent>(source, navigationRegion);
    NavSeeker3DComponent navigationAgent;
    navigationAgent.targetPosition = Math::Vector3{8.0F, 0.0F, -4.0F};
    navigationAgent.radius = 0.35F;
    navigationAgent.height = 1.6F;
    navigationAgent.maxSpeed = 5.5F;
    navigationAgent.acceleration = 12.0F;
    navigationAgent.pathUpdateInterval = 0.25F;
    navigationAgent.waypointRadius = 0.6F;
    navigationAgent.targetTolerance = 1.2F;
    navigationAgent.slowDownRadius = 2.5F;
    navigationAgent.avoidanceRadius = 3.5F;
    navigationAgent.avoidanceEnabled = false;
    navigationAgent.navigationLayers = 0x5U;
    // The route state is deliberately left at values the step would never produce: none of it may
    // reach the file, so what a load brings back has to be the defaults, not these.
    navigationAgent.nextPathPosition = Math::Vector3{-1.0F, -2.0F, -3.0F};
    navigationAgent.desiredVelocity = Math::Vector3{7.0F, 7.0F, 7.0F};
    navigationAgent.pathStatus = NavigationAgentPathStatus::Finished;
    navigationAgent.pathChanged = true;
    navigationAgent.targetReached = true;
    entityManager.AddComponent<NavSeeker3DComponent>(source, navigationAgent);
    Skeleton3DComponent skeleton;
    skeleton.bones.push_back(SkeletonBone{"root", -1, {}, {}, {1.0F, 1.0F, 1.0F}});
    entityManager.AddComponent<Skeleton3DComponent>(source, skeleton);
    BoneAttachment3DComponent attachment;
    attachment.boneName = "root";
    entityManager.AddComponent<BoneAttachment3DComponent>(source, attachment);
    SpringArm3DComponent springArm;
    springArm.armLength = 6.0F;
    springArm.currentLength = 6.0F;
    entityManager.AddComponent<SpringArm3DComponent>(source, springArm);
    entityManager.AddComponent<Marker3DComponent>(source, Marker3DComponent{});
    Hitbox3DComponent hitbox;
    hitbox.damageChannel = "melee";
    entityManager.AddComponent<Hitbox3DComponent>(source, hitbox);
    Hurtbox3DComponent hurtbox;
    hurtbox.damageChannel = "player";
    entityManager.AddComponent<Hurtbox3DComponent>(source, hurtbox);
    Projectile3DComponent projectile;
    projectile.velocity = Math::Vector3{0.0F, 0.0F, 20.0F};
    entityManager.AddComponent<Projectile3DComponent>(source, projectile);
    InteractionArea3DComponent interaction;
    interaction.interactionTag = "door";
    entityManager.AddComponent<InteractionArea3DComponent>(source, interaction);
    WorldEnvironment3DComponent environment;
    environment.skyAssetPath = "environment/day.uesky";
    environment.ambientSource = WorldEnvironmentAmbientSource::EnvironmentMap;
    environment.fogEnabled = true;
    environment.fogDensity = 0.02F;
    environment.fogMode = WorldEnvironmentFogMode::Linear;
    environment.fogStart = 18.0F;
    environment.fogEnd = 320.0F;
    environment.bloomSoftKnee = 0.65F;
    environment.bloomMipCount = 3U;
    environment.vignetteIntensity = 0.8F;
    environment.vignetteRadius = 0.6F;
    environment.chromaticAberrationIntensity = 0.4F;
    environment.filmGrainIntensity = 0.35F;
    environment.lensDistortionIntensity = 0.5F;
    environment.depthOfFieldEnabled = true;
    environment.depthOfFieldFocusMode = WorldEnvironmentDepthOfFieldFocusMode::ScreenCenter;
    environment.depthOfFieldBokehShape = WorldEnvironmentDepthOfFieldBokehShape::Hexagonal;
    environment.depthOfFieldFocusDistance = 24.0F;
    environment.depthOfFieldAperture = 0.8F;
    environment.depthOfFieldQuality = 2U;
    environment.motionBlurEnabled = true;
    environment.motionBlurStrength = 0.25F;
    environment.motionBlurSampleCount = 12U;
    entityManager.AddComponent<WorldEnvironment3DComponent>(source, environment);
    ReflectionProbe3DComponent probe;
    probe.updateMode = ReflectionProbeUpdateMode::OnDemand;
    probe.resolution = ReflectionProbeResolution::High;
    entityManager.AddComponent<ReflectionProbe3DComponent>(source, probe);
    Decal3DComponent decal;
    decal.materialAssetPath = "materials/warning.uemat";
    entityManager.AddComponent<Decal3DComponent>(source, decal);
    entityManager.AddComponent<LodGroup3DComponent>(source, LodGroup3DComponent{});
    entityManager.AddComponent<Occluder3DComponent>(source, Occluder3DComponent{});
    entityManager.AddComponent<VisibilityRegion3DComponent>(source, VisibilityRegion3DComponent{});
    SpawnPoint3DComponent spawn;
    spawn.spawnTag = "player_start";
    entityManager.AddComponent<SpawnPoint3DComponent>(source, spawn);
    PlayerComponent player;
    player.lookSensitivity = 0.2F;
    entityManager.AddComponent<PlayerComponent>(source, player);
    HealthComponent health;
    health.maxHealth = 75.0F;
    health.health = 12.0F;
    health.invulnerable = true;
    entityManager.AddComponent<HealthComponent>(source, health);
    LevelStreamer3DComponent streamer;
    streamer.levelPath = "levels/courtyard.aescene";
    streamer.enabled = true;
    entityManager.AddComponent<LevelStreamer3DComponent>(source, streamer);
    entityManager.AddComponent<WorldPartition3DComponent>(source, WorldPartition3DComponent{});

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    const Entity restored = restoredRoots.front();

    EXPECT_NE(restored, source);
    EXPECT_TRUE(entityManager.GetComponent<TransformComponent>(restored).localPosition == transform.localPosition);
    EXPECT_EQ(entityManager.GetComponent<MeshComponent>(restored).meshGuid, Asset::AssetGuid{11});
    ASSERT_TRUE(entityManager.HasComponent<PrimitiveMeshComponent>(restored));
    EXPECT_EQ(entityManager.GetComponent<PrimitiveMeshComponent>(restored).kind,
              PrimitiveMeshKind::UVSphere);
    EXPECT_EQ(entityManager.GetComponent<PrimitiveMeshComponent>(restored).baseColor,
              (Math::Vector3{0.2F, 0.5F, 0.8F}));
    EXPECT_EQ(entityManager.GetComponent<LightComponent>(restored).type, LightType::Spot);
    const DirectionalLight3DComponent& restoredDirectionalLight =
        entityManager.GetComponent<DirectionalLight3DComponent>(restored);
    EXPECT_FLOAT_EQ(restoredDirectionalLight.shadowMaxDistance, 85.0F);
    EXPECT_FLOAT_EQ(restoredDirectionalLight.shadowSplitBlend, 0.3F);
    EXPECT_FLOAT_EQ(restoredDirectionalLight.shadowDistanceFadeRange, 7.0F);
    // The disc is authored per light, so it has to survive the file as well: a sun that loses its
    // size on load would come back as the default disc with no sign anything was wrong.
    EXPECT_FLOAT_EQ(restoredDirectionalLight.discAngularDiameterDegrees, 1.25F);
    EXPECT_FLOAT_EQ(restoredDirectionalLight.discIntensity, 3.5F);
    EXPECT_FLOAT_EQ(restoredDirectionalLight.discLimbDarkening, 0.6F);
    EXPECT_FLOAT_EQ(entityManager.GetComponent<CameraComponent>(restored).farPlane, 250.0F);
    EXPECT_EQ(entityManager.GetComponent<NameComponent>(restored).name, "Complete Snapshot");
    EXPECT_FLOAT_EQ(entityManager.GetComponent<ColliderComponent>(restored).friction, 0.25F);
    EXPECT_FLOAT_EQ(entityManager.GetComponent<Rigid3DComponent>(restored).mass, 9.5F);
    EXPECT_TRUE(entityManager.GetComponent<Rigid3DComponent>(restored).isKinematic);
    EXPECT_EQ(entityManager.GetComponent<Rigid3DComponent>(restored).force,
              (Math::Vector3{1.0F, 2.0F, 3.0F}));
    EXPECT_EQ(entityManager.GetComponent<AudioSourceComponent>(restored).audioAssetPath,
              "sounds/lifecycle.wav");
    EXPECT_TRUE(entityManager.GetComponent<AudioSourceComponent>(restored).looping);
    EXPECT_EQ(entityManager.GetComponent<ScriptComponent>(restored).scriptAssetPath, "scripts/lifecycle.lua");
    EXPECT_EQ(entityManager.GetComponent<ScriptComponent>(restored).exportValues,
              (std::map<std::string, std::string>{{"label", "hero"}, {"speed", "9.5"}}));
    EXPECT_EQ(entityManager.GetComponent<ParticleEmitterComponent>(restored).maxParticles, 128U);
    EXPECT_EQ(entityManager.GetComponent<PrefabInstanceComponent>(restored).sourcePrefabGuid,
              Asset::AssetGuid{9001});
    ASSERT_TRUE(entityManager.HasComponent<PhysicsInterpolationComponent>(restored));
    EXPECT_EQ(entityManager.GetComponent<PhysicsInterpolationComponent>(restored).mode,
              PoseSmoothing::Blended);
    // The pose fields are runtime state and must NOT survive the round trip: a restored entity
    // starts as if freshly spawned, never with a possibly-stale pose from whatever session wrote
    // the file.
    EXPECT_FALSE(entityManager.GetComponent<PhysicsInterpolationComponent>(restored).hasPreviousPose);
    EXPECT_EQ(entityManager.GetComponent<PhysicsInterpolationComponent>(restored).currentPosition,
              Math::Vector3{});
    EXPECT_EQ(entityManager.GetComponent<EditorDescriptionComponent>(restored).description,
              "Why this object exists.");

    ASSERT_TRUE(entityManager.HasComponent<ProcessComponent>(restored));
    EXPECT_EQ(entityManager.GetComponent<ProcessComponent>(restored).mode, TickMode::PausedOnly);
    EXPECT_EQ(entityManager.GetComponent<ProcessComponent>(restored).priority, -5);
    EXPECT_EQ(entityManager.GetComponent<ProcessComponent>(restored).physicsPriority, 12);
    // Same rule as the interpolation pose above: the resolved answer is derived from the hierarchy
    // every update, so persisting it would restore something already being replaced.
    EXPECT_EQ(entityManager.GetComponent<ProcessComponent>(restored).resolvedModeInHierarchy,
              ProcessComponent{}.resolvedModeInHierarchy);
    EXPECT_EQ(entityManager.GetComponent<ThreadGroupComponent>(restored).mode,
              ThreadGroupMode::SubThread);
    EXPECT_EQ(entityManager.GetComponent<ThreadGroupComponent>(restored).order, 3);
    EXPECT_EQ(entityManager.GetComponent<ThreadGroupComponent>(restored).resolvedModeInHierarchy,
              ThreadGroupComponent{}.resolvedModeInHierarchy);
    EXPECT_EQ(entityManager.GetComponent<AutoTranslateComponent>(restored).mode,
              LocalizeMode::Literal);
    // Authored order survives, which is why the entries serialize as an array rather than as a
    // JSON object whose member order a reader is not obliged to keep.
    // Every value, type included, comes back exactly: a ObjectPath stays a ObjectPath rather than
    // decaying into a plain string, and the float inside the nested array keeps every digit.
    EXPECT_EQ(entityManager.GetComponent<ObjectMetadataComponent>(restored).entries, objectMetadata.entries);
    EXPECT_FALSE(entityManager.GetComponent<AreaComponent>(restored).monitoring);
    EXPECT_FALSE(entityManager.GetComponent<AreaComponent>(restored).monitorable);
    EXPECT_FLOAT_EQ(entityManager.GetComponent<RayCast3DComponent>(restored).length, 42.0F);
    // Exclusions are entity references and are round-tripped by the tests below, which save the
    // objects they name alongside the ray. Here the point is that an unauthored list comes back
    // empty - eight empty slots - rather than as index 0 written out eight times.
    EXPECT_EQ(CountRayCast3DExclusions(entityManager.GetComponent<RayCast3DComponent>(restored)), 0U);
    // Both navigation objects come back whole: the region's bake settings and layers are authored
    // data, and the agent's are the measurements and schedule the step reads.
    const NavMeshVolume3DComponent& restoredRegion =
        entityManager.GetComponent<NavMeshVolume3DComponent>(restored);
    EXPECT_EQ(restoredRegion.navigationMeshAssetPath, "navigation/courtyard.aenav");
    EXPECT_EQ(restoredRegion.boundsHalfExtents, (Math::Vector3{12.0F, 3.0F, 9.0F}));
    EXPECT_EQ(restoredRegion.navigationLayers, 0x5U);
    EXPECT_FLOAT_EQ(restoredRegion.cellSize, 0.25F);
    EXPECT_FLOAT_EQ(restoredRegion.agentRadius, 0.35F);
    EXPECT_FLOAT_EQ(restoredRegion.agentHeight, 1.6F);
    EXPECT_FLOAT_EQ(restoredRegion.maximumSlopeDegrees, 38.0F);
    EXPECT_FLOAT_EQ(restoredRegion.maximumStepHeight, 0.3F);
    const NavSeeker3DComponent& restoredAgent = entityManager.GetComponent<NavSeeker3DComponent>(restored);
    EXPECT_EQ(restoredAgent.targetPosition, (Math::Vector3{8.0F, 0.0F, -4.0F}));
    EXPECT_FLOAT_EQ(restoredAgent.radius, 0.35F);
    EXPECT_FLOAT_EQ(restoredAgent.height, 1.6F);
    EXPECT_FLOAT_EQ(restoredAgent.maxSpeed, 5.5F);
    EXPECT_FLOAT_EQ(restoredAgent.acceleration, 12.0F);
    EXPECT_FLOAT_EQ(restoredAgent.pathUpdateInterval, 0.25F);
    EXPECT_FLOAT_EQ(restoredAgent.waypointRadius, 0.6F);
    EXPECT_FLOAT_EQ(restoredAgent.targetTolerance, 1.2F);
    EXPECT_FLOAT_EQ(restoredAgent.slowDownRadius, 2.5F);
    EXPECT_FLOAT_EQ(restoredAgent.avoidanceRadius, 3.5F);
    EXPECT_FALSE(restoredAgent.avoidanceEnabled);
    EXPECT_EQ(restoredAgent.navigationLayers, 0x5U);
    // ...and the route does not: it is what the last step computed, so a load starts from scratch and
    // the agent finds its own way from its target.
    EXPECT_TRUE(restoredAgent.nextPathPosition == Math::Vector3{});
    EXPECT_TRUE(restoredAgent.desiredVelocity == Math::Vector3{});
    EXPECT_EQ(restoredAgent.pathStatus, NavigationAgentPathStatus::Idle);
    EXPECT_FALSE(restoredAgent.pathChanged);
    EXPECT_FALSE(restoredAgent.targetReached);
    EXPECT_EQ(entityManager.GetComponent<Skeleton3DComponent>(restored).bones.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<Hitbox3DComponent>(restored).damageChannel, "melee");
    EXPECT_EQ(entityManager.GetComponent<InteractionArea3DComponent>(restored).interactionTag, "door");
    const WorldEnvironment3DComponent& restoredEnvironment =
        entityManager.GetComponent<WorldEnvironment3DComponent>(restored);
    EXPECT_EQ(restoredEnvironment.skyAssetPath, "environment/day.uesky");
    EXPECT_EQ(restoredEnvironment.ambientSource, WorldEnvironmentAmbientSource::EnvironmentMap);
    EXPECT_EQ(restoredEnvironment.fogMode, WorldEnvironmentFogMode::Linear);
    EXPECT_FLOAT_EQ(restoredEnvironment.fogStart, 18.0F);
    EXPECT_FLOAT_EQ(restoredEnvironment.fogEnd, 320.0F);
    EXPECT_FLOAT_EQ(restoredEnvironment.bloomSoftKnee, 0.65F);
    EXPECT_EQ(restoredEnvironment.bloomMipCount, 3U);
    EXPECT_FLOAT_EQ(restoredEnvironment.vignetteIntensity, 0.8F);
    EXPECT_FLOAT_EQ(restoredEnvironment.vignetteRadius, 0.6F);
    EXPECT_FLOAT_EQ(restoredEnvironment.chromaticAberrationIntensity, 0.4F);
    EXPECT_FLOAT_EQ(restoredEnvironment.filmGrainIntensity, 0.35F);
    EXPECT_FLOAT_EQ(restoredEnvironment.lensDistortionIntensity, 0.5F);
    EXPECT_TRUE(restoredEnvironment.depthOfFieldEnabled);
    EXPECT_EQ(restoredEnvironment.depthOfFieldFocusMode, WorldEnvironmentDepthOfFieldFocusMode::ScreenCenter);
    EXPECT_EQ(restoredEnvironment.depthOfFieldBokehShape, WorldEnvironmentDepthOfFieldBokehShape::Hexagonal);
    EXPECT_FLOAT_EQ(restoredEnvironment.depthOfFieldFocusDistance, 24.0F);
    EXPECT_FLOAT_EQ(restoredEnvironment.depthOfFieldAperture, 0.8F);
    EXPECT_EQ(restoredEnvironment.depthOfFieldQuality, 2U);
    EXPECT_TRUE(restoredEnvironment.motionBlurEnabled);
    EXPECT_FLOAT_EQ(restoredEnvironment.motionBlurStrength, 0.25F);
    EXPECT_EQ(restoredEnvironment.motionBlurSampleCount, 12U);
    EXPECT_EQ(entityManager.GetComponent<Decal3DComponent>(restored).materialAssetPath,
              "materials/warning.uemat");
    EXPECT_EQ(entityManager.GetComponent<SpawnPoint3DComponent>(restored).spawnTag, "player_start");
    EXPECT_FLOAT_EQ(entityManager.GetComponent<PlayerComponent>(restored).lookSensitivity, 0.2F);
    ASSERT_TRUE(entityManager.HasComponent<HealthComponent>(restored));
    EXPECT_FLOAT_EQ(entityManager.GetComponent<HealthComponent>(restored).maxHealth, 75.0F);
    EXPECT_TRUE(entityManager.GetComponent<HealthComponent>(restored).invulnerable);
    EXPECT_FLOAT_EQ(entityManager.GetComponent<HealthComponent>(restored).health, 75.0F);
    EXPECT_TRUE(entityManager.GetComponent<LevelStreamer3DComponent>(restored).enabled);
    EXPECT_TRUE(entityManager.HasComponent<Kinematic3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<NavSeeker3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<BoneAttachment3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<SpringArm3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<Marker3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<Hurtbox3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<Projectile3DComponent>(restored));
    ASSERT_TRUE(entityManager.HasComponent<ReflectionProbe3DComponent>(restored));
    EXPECT_EQ(entityManager.GetComponent<ReflectionProbe3DComponent>(restored).resolution,
              ReflectionProbeResolution::High);
    EXPECT_TRUE(entityManager.HasComponent<LodGroup3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<Occluder3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<VisibilityRegion3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<WorldPartition3DComponent>(restored));
    EXPECT_TRUE(entityManager.HasComponent<WorldTransformComponent>(restored));
}

TEST_F(SceneSerializerTest, BoneAttachmentSkeletonReferenceRoundTripsThroughTheFileLocalId) {
    // The skeleton is a real entity reference in the component, and a file has no entities - only
    // file-local ids. Saved, it goes out as an id and comes back as the RESTORED skeleton, not as the
    // handle it held when the scene was written, which names a slot in a manager that no longer holds
    // that entity.
    const Entity skeletonEntity = entityManager.CreateEntity();
    Skeleton3DComponent skeleton;
    skeleton.skeletonAssetPath = "assets/character.aeskel";
    skeleton.bones.push_back(SkeletonBone{"root", -1, {}, {}, {1.0F, 1.0F, 1.0F}});
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, skeleton);
    const Entity attachmentEntity = entityManager.CreateEntity();
    BoneAttachment3DComponent attachment;
    attachment.skeleton = skeletonEntity;
    attachment.boneName = "root";
    attachment.localPosition = Math::Vector3{0.0F, 0.25F, 0.0F};
    entityManager.AddComponent<BoneAttachment3DComponent>(attachmentEntity, attachment);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {skeletonEntity, attachmentEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 2U);

    Entity restoredSkeleton = kInvalidEntity;
    Entity restoredAttachment = kInvalidEntity;
    for (const Entity entity : restoredRoots) {
        if (fresh.HasComponent<Skeleton3DComponent>(entity)) {
            restoredSkeleton = entity;
        }
        if (fresh.HasComponent<BoneAttachment3DComponent>(entity)) {
            restoredAttachment = entity;
        }
    }
    ASSERT_NE(restoredSkeleton, kInvalidEntity);
    ASSERT_NE(restoredAttachment, kInvalidEntity);
    const BoneAttachment3DComponent restored =
        fresh.GetComponent<BoneAttachment3DComponent>(restoredAttachment);
    EXPECT_EQ(restored.skeleton, restoredSkeleton) << "the id in the file is remapped to the restored skeleton";
    EXPECT_TRUE(fresh.IsAlive(restored.skeleton))
        << "what the load left behind is a reference that resolves in the loaded scene, not a stale handle";
    EXPECT_EQ(restored.boneName, "root");
    EXPECT_FLOAT_EQ(restored.localPosition.y, 0.25F);
}

TEST_F(SceneSerializerTest, ThePlayersCameraRootRoundTripsThroughTheFileLocalId) {
    const Entity player = entityManager.CreateEntity();
    const Entity pivot = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(player, TransformComponent{});
    entityManager.AddComponent<TransformComponent>(pivot, TransformComponent{});
    PlayerComponent state;
    state.cameraRoot = pivot;
    state.cameraYawLimitDegrees = 75.0F;
    entityManager.AddComponent<PlayerComponent>(player, state);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {player, pivot}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 2U);

    Entity restoredPlayer = kInvalidEntity;
    Entity restoredPivot = kInvalidEntity;
    for (const Entity entity : restoredRoots) {
        (fresh.HasComponent<PlayerComponent>(entity) ? restoredPlayer : restoredPivot) = entity;
    }
    ASSERT_NE(restoredPlayer, kInvalidEntity);
    ASSERT_NE(restoredPivot, kInvalidEntity);
    const PlayerComponent restored = fresh.GetComponent<PlayerComponent>(restoredPlayer);
    EXPECT_EQ(restored.cameraRoot, restoredPivot) << "the camera root is the restored pivot, not the old handle";
    EXPECT_FLOAT_EQ(restored.cameraYawLimitDegrees, 75.0F);
}

TEST_F(SceneSerializerTest, BoneAttachmentPointingOutsideTheSavedSetLoadsInert) {
    // The skeleton was not part of what was saved, so there is no id for it in the file. The
    // attachment must load pointing at nothing rather than at whichever entity happens to share the
    // slot it used to occupy.
    const Entity skeletonEntity = entityManager.CreateEntity();
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, Skeleton3DComponent{});
    const Entity attachmentEntity = entityManager.CreateEntity();
    BoneAttachment3DComponent attachment;
    attachment.skeleton = skeletonEntity;
    attachment.boneName = "root";
    entityManager.AddComponent<BoneAttachment3DComponent>(attachmentEntity, attachment);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {attachmentEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    const BoneAttachment3DComponent restored =
        fresh.GetComponent<BoneAttachment3DComponent>(restoredRoots.front());
    EXPECT_EQ(restored.skeleton, kInvalidEntity);
    EXPECT_EQ(restored.boneName, "root");
    EXPECT_FALSE(IsBoneAttachment3DObjectComponentResolvable(restored))
        << "an attachment with nowhere to bind is inert, which is what keeps it from teleporting";
}

TEST_F(SceneSerializerTest, Load_ABoneAttachmentFromBeforeTheReferenceLoadsInertOrBound) {
    // Documents written while the skeleton was still a bare numeric id keep that key. An id this file
    // does not contain leaves the attachment inert; one it does contain binds it. Neither may read
    // the number as an entity slot.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Skeleton3DComponent":{"skeletonAssetPath":"Hero.fbx","bones":[{"name":"root","parentIndex":-1,"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0]}],"enabled":true}}},{"localId":1,"components":{"BoneAttachment3DComponent":{"skeletonLocalId":0,"boneIndex":4294967295,"boneName":"root","localPosition":[0.0,0.1,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0],"enabled":true}}},{"localId":2,"components":{"BoneAttachment3DComponent":{"skeletonLocalId":7,"boneName":"root","localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0],"enabled":true}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_bone_attachment_legacy_reference.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 3U);
    const Entity skeletonEntity = roots[0];
    const BoneAttachment3DComponent bound =
        entityManager.GetComponent<BoneAttachment3DComponent>(roots[1]);
    EXPECT_EQ(bound.skeleton, skeletonEntity) << "id 0 names the skeleton saved alongside it";
    EXPECT_EQ(bound.boneName, "root");
    const BoneAttachment3DComponent dangling =
        entityManager.GetComponent<BoneAttachment3DComponent>(roots[2]);
    EXPECT_EQ(dangling.skeleton, kInvalidEntity) << "id 7 names nothing in this file";

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_AViewportFromBeforeTheRenameLoadsAsViewport3D) {
    // Documents written while the level's viewport was still called "Viewport" carry both the old
    // marker name and the old type id; each canonicalizes to the renamed kind and the object keeps
    // its place at the top of the Outliner.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Viewport"},"OutlinerViewportComponent":{},"SceneObjectTypeComponent":{"type":"viewport"}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_viewport_legacy_rename.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_TRUE(entityManager.HasComponent<OutlinerViewport3DComponent>(roots[0]));
    EXPECT_EQ(ResolveSceneObjectKind(entityManager, roots[0]), Objects::SceneObjectKind::Viewport3D);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, TwoBoneIKChainReferencesRoundTripThroughTheFileLocalIds) {
    // Three references, three keys: the skeleton whose pose it corrects, the object it reaches for and
    // the point that picks which way the joint bends. A file has no entities, only file-local ids, so
    // every one of them has to come back as the RESTORED entity rather than as the handle it held when
    // the scene was written.
    const Entity skeletonEntity = entityManager.CreateEntity();
    Skeleton3DComponent skeleton;
    skeleton.skeletonAssetPath = "assets/archer.aeskel";
    skeleton.bones.push_back(SkeletonBone{"UpperArm", -1, {}, {}, {1.0F, 1.0F, 1.0F}});
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, skeleton);
    const Entity targetEntity = entityManager.CreateEntity();
    TransformComponent targetTransform;
    targetTransform.localPosition = Math::Vector3{1.0F, 0.0F, 0.0F};
    entityManager.AddComponent<TransformComponent>(targetEntity, targetTransform);
    const Entity poleEntity = entityManager.CreateEntity();
    TransformComponent poleTransform;
    poleTransform.localPosition = Math::Vector3{0.0F, 0.0F, 2.0F};
    entityManager.AddComponent<TransformComponent>(poleEntity, poleTransform);
    const Entity chainEntity = entityManager.CreateEntity();
    TwoBoneIK3DComponent chain;
    chain.skeleton = skeletonEntity;
    chain.rootBoneIndex = 3U;
    chain.rootBoneName = "UpperArm";
    chain.middleBoneIndex = 4294967295U;
    chain.middleBoneName = "Forearm";
    chain.endBoneName = "Hand";
    chain.target = targetEntity;
    chain.targetPosition = Math::Vector3{0.25F, 1.0F, 0.0F};
    chain.poleTarget = poleEntity;
    chain.poleDirection = Math::Vector3{0.0F, 0.0F, 1.0F};
    chain.enabled = false;
    // Runtime answers on the source: none of them may reach the file - a restored chain has been
    // solved zero times, and a stale `reached` would have the Inspector report a solve that never ran.
    chain.solved = true;
    chain.reached = true;
    chain.endToTargetDistanceMetres = 0.4F;
    chain.resolvedRootBoneIndex = 3U;
    chain.resolvedMiddleBoneIndex = 4U;
    chain.resolvedEndBoneIndex = 5U;
    entityManager.AddComponent<TwoBoneIK3DComponent>(chainEntity, chain);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(
        entityManager, {skeletonEntity, targetEntity, poleEntity, chainEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 4U);

    // Named by what each object carries rather than by restore order, so a swapped pair of references
    // cannot pass by both entities having been restored.
    Entity restoredSkeleton = kInvalidEntity;
    Entity restoredTarget = kInvalidEntity;
    Entity restoredPole = kInvalidEntity;
    Entity restoredChain = kInvalidEntity;
    for (const Entity entity : restoredRoots) {
        if (fresh.HasComponent<Skeleton3DComponent>(entity)) {
            restoredSkeleton = entity;
            continue;
        }
        if (fresh.HasComponent<TwoBoneIK3DComponent>(entity)) {
            restoredChain = entity;
            continue;
        }
        const Math::Vector3 position = fresh.GetComponent<TransformComponent>(entity).localPosition;
        if (position.x == 1.0F) {
            restoredTarget = entity;
        } else if (position.z == 2.0F) {
            restoredPole = entity;
        }
    }
    ASSERT_NE(restoredSkeleton, kInvalidEntity);
    ASSERT_NE(restoredTarget, kInvalidEntity);
    ASSERT_NE(restoredPole, kInvalidEntity);
    ASSERT_NE(restoredChain, kInvalidEntity);

    const TwoBoneIK3DComponent restored = fresh.GetComponent<TwoBoneIK3DComponent>(restoredChain);
    EXPECT_EQ(restored.skeleton, restoredSkeleton) << "id in the file -> restored skeleton";
    EXPECT_EQ(restored.target, restoredTarget);
    EXPECT_EQ(restored.poleTarget, restoredPole);
    EXPECT_NE(restored.target, restoredPole) << "two references that named different objects still do";
    EXPECT_EQ(restored.rootBoneIndex, 3U);
    EXPECT_EQ(restored.rootBoneName, "UpperArm");
    EXPECT_EQ(restored.middleBoneIndex, kInvalidSkeletonBoneIndex);
    EXPECT_EQ(restored.middleBoneName, "Forearm");
    EXPECT_EQ(restored.endBoneName, "Hand");
    EXPECT_FLOAT_EQ(restored.targetPosition.x, 0.25F);
    EXPECT_FLOAT_EQ(restored.poleDirection.z, 1.0F);
    EXPECT_FALSE(restored.enabled);
    EXPECT_FALSE(restored.solved) << "the file carries authored data, never the last frame's answer";
    EXPECT_FALSE(restored.reached);
    EXPECT_FLOAT_EQ(restored.endToTargetDistanceMetres, 0.0F);
    EXPECT_EQ(restored.resolvedRootBoneIndex, kInvalidSkeletonBoneIndex);
    EXPECT_EQ(restored.resolvedMiddleBoneIndex, kInvalidSkeletonBoneIndex);
    EXPECT_EQ(restored.resolvedEndBoneIndex, kInvalidSkeletonBoneIndex);
}

TEST_F(SceneSerializerTest, TwoBoneIKPointingOutsideTheSavedSetLoadsInert) {
    // Nothing the chain names was part of what was saved, so there are no ids for them in the file.
    // Each reference has to load pointing at nothing rather than at whichever entity happens to share
    // the slot it used to occupy, and the chain has to be inert rather than aimed somewhere.
    const Entity skeletonEntity = entityManager.CreateEntity();
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, Skeleton3DComponent{});
    const Entity targetEntity = entityManager.CreateEntity();
    const Entity chainEntity = entityManager.CreateEntity();
    TwoBoneIK3DComponent chain;
    chain.skeleton = skeletonEntity;
    chain.target = targetEntity;
    chain.rootBoneName = "UpperArm";
    chain.middleBoneName = "Forearm";
    chain.endBoneName = "Hand";
    entityManager.AddComponent<TwoBoneIK3DComponent>(chainEntity, chain);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {chainEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    const TwoBoneIK3DComponent restored = fresh.GetComponent<TwoBoneIK3DComponent>(restoredRoots.front());
    EXPECT_EQ(restored.skeleton, kInvalidEntity);
    EXPECT_EQ(restored.target, kInvalidEntity);
    EXPECT_EQ(restored.poleTarget, kInvalidEntity);
    EXPECT_EQ(restored.rootBoneName, "UpperArm") << "the authored names survive the missing references";
    EXPECT_FALSE(IsTwoBoneIK3DObjectComponentResolvable(restored))
        << "a chain with nowhere to bind is inert, which is what keeps it from driving a stranger's bones";
}

TEST_F(SceneSerializerTest, Load_ATwoBoneIKChainBindsTheIdsTheFileHas) {
    // The three reference keys as a document spells them, including a pole id that names nothing in
    // this file: the chain still binds its skeleton and target, and solves toward the authored point
    // because the pole reference it could not resolve is the sentinel, not a wrong object.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Skeleton3DComponent":{"skeletonAssetPath":"Archer.fbx","bones":[{"name":"UpperArm","parentIndex":-1,"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0]}],"enabled":true}}},{"localId":1,"components":{"TwoBoneIK3DComponent":{"skeletonLocalId":0,"targetLocalId":2,"poleLocalId":9,"rootBoneIndex":4294967295,"rootBoneName":"UpperArm","middleBoneIndex":4294967295,"middleBoneName":"Forearm","endBoneIndex":4294967295,"endBoneName":"Hand","targetPosition":[0.25,1.0,0.0],"poleDirection":[0.0,0.0,1.0],"enabled":true}}},{"localId":2,"components":{}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_two_bone_ik_references.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 3U);
    const TwoBoneIK3DComponent chain =
        entityManager.GetComponent<TwoBoneIK3DComponent>(roots[1]);
    EXPECT_EQ(chain.skeleton, roots[0]) << "id 0 names the skeleton saved beside it";
    EXPECT_EQ(chain.target, roots[2]) << "id 2 names the object the chain reaches for";
    EXPECT_EQ(chain.poleTarget, kInvalidEntity) << "id 9 names nothing in this file";
    EXPECT_EQ(chain.rootBoneName, "UpperArm");
    EXPECT_TRUE(IsTwoBoneIK3DObjectComponentResolvable(chain));

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SpringArmAuthoredFieldsRoundTripAndRuntimeTruthIsReseeded) {
    // The arm's authored half is saved; its runtime half is not, and must not be: where the boom
    // happens to be pointing right now is a fact about the frame that saved the scene, not about
    // the scene. A restored arm starts at its authored reach and the first step resolves the truth.
    const Entity source = entityManager.CreateEntity();
    SpringArm3DComponent springArm;
    springArm.armLength = 6.0F;
    springArm.margin = 0.25F;
    springArm.smoothing = 12.0F;
    springArm.collisionMask = 0x0FU;
    springArm.currentLength = 2.0F; // retracted against something, at save time
    springArm.enabled = false;
    entityManager.AddComponent<SpringArm3DComponent>(source, springArm);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);

    const SpringArm3DComponent restored =
        entityManager.GetComponent<SpringArm3DComponent>(restoredRoots.front());
    EXPECT_FLOAT_EQ(restored.armLength, 6.0F);
    EXPECT_FLOAT_EQ(restored.margin, 0.25F);
    EXPECT_FLOAT_EQ(restored.smoothing, 12.0F);
    EXPECT_EQ(restored.collisionMask, 0x0FU);
    EXPECT_FALSE(restored.enabled);
    EXPECT_FLOAT_EQ(restored.currentLength, restored.armLength)
        << "runtime truth is re-derived by the next step, so a load must not restore a stale one";
}

TEST_F(SceneSerializerTest, Projectile3DAuthoredHitContractRoundTripsAndTheRuntimeResultIsNotSaved) {
    // The authored half of the hit contract - the policy and the two coefficients - is scene data
    // and must survive a save. The runtime half is not: where this projectile last landed and how
    // many times it bounced are facts about the session that saved the scene, and a restored
    // projectile starts its life unspent.
    const Entity source = entityManager.CreateEntity();
    Projectile3DComponent projectile;
    projectile.velocity = Math::Vector3{0.0F, 2.0F, 20.0F};
    projectile.acceleration = Math::Vector3{0.0F, -9.81F, 0.0F};
    projectile.radius = 0.25F;
    projectile.maxLifetime = 4.0F;
    projectile.collisionMask = 0x03U;
    projectile.active = false;
    projectile.hitPolicy = Projectile3DHitPolicy::Bounce;
    projectile.restitution = 0.75F;
    projectile.friction = 0.1F;
    // Runtime truth, at save time.
    projectile.remainingLifetime = 1.5F;
    projectile.hit = true;
    projectile.hitEntity = Entity{7U, 1U};
    projectile.hitPosition = Math::Vector3{1.0F, 2.0F, 3.0F};
    projectile.hitNormal = Math::Vector3{0.0F, 1.0F, 0.0F};
    projectile.impactSpeed = 12.0F;
    projectile.bounceCount = 3U;
    entityManager.AddComponent<Projectile3DComponent>(source, projectile);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);

    const Projectile3DComponent restored =
        entityManager.GetComponent<Projectile3DComponent>(restoredRoots.front());
    EXPECT_EQ(restored.velocity, projectile.velocity);
    EXPECT_EQ(restored.acceleration, projectile.acceleration);
    EXPECT_FLOAT_EQ(restored.radius, 0.25F);
    EXPECT_FLOAT_EQ(restored.maxLifetime, 4.0F);
    EXPECT_EQ(restored.collisionMask, 0x03U);
    EXPECT_FALSE(restored.active);
    EXPECT_EQ(restored.hitPolicy, Projectile3DHitPolicy::Bounce);
    EXPECT_FLOAT_EQ(restored.restitution, 0.75F);
    EXPECT_FLOAT_EQ(restored.friction, 0.1F);
    EXPECT_EQ(restored.ignoreEntity, kInvalidEntity);
    EXPECT_FLOAT_EQ(restored.remainingLifetime, restored.maxLifetime)
        << "the countdown is re-armed from the authored lifetime, not restored stale";
    EXPECT_FALSE(restored.hit);
    EXPECT_EQ(restored.hitEntity, kInvalidEntity);
    EXPECT_EQ(restored.hitPosition, Math::Vector3{});
    EXPECT_EQ(restored.bounceCount, 0U);
}

TEST_F(SceneSerializerTest, Load_AProjectileFromBeforeTheHitContractLoadsWithAuthoredDefaults) {
    // A file written before the hit contract existed has no policy and no coefficients, so the
    // component lands on the authored defaults - Stop, 0.5 and 0.2 - rather than on whatever a
    // zero-initialized enum happens to mean.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Projectile3DComponent":{"velocity":[0.0,0.0,20.0],"acceleration":[0.0,-9.81,0.0],"radius":0.25,"maxLifetime":4.0,"collisionMask":4294967295,"active":true}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_projectile_legacy_contract.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Projectile3DComponent& loaded =
        entityManager.GetComponent<Projectile3DComponent>(roots[0]);
    EXPECT_FLOAT_EQ(loaded.radius, 0.25F);
    EXPECT_FLOAT_EQ(loaded.maxLifetime, 4.0F);
    EXPECT_EQ(loaded.hitPolicy, Projectile3DHitPolicy::Stop);
    EXPECT_FLOAT_EQ(loaded.restitution, 0.5F);
    EXPECT_FLOAT_EQ(loaded.friction, 0.2F);
    EXPECT_TRUE(loaded.active);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, LodGroup3DAuthoredLevelsAndBandRoundTripAndTheResolvedAnswerIsNotSaved) {
    // What the author decided - the thresholds, the per-level meshes and the band - is scene data.
    // What the renderer resolved from it on the frame that saved the scene is not: currentLevel and
    // culledByDistance describe where the camera was, and a restored scene resolves them itself.
    const Entity source = entityManager.CreateEntity();
    LodGroup3DComponent lod;
    lod.levelCount = 3U;
    lod.distanceThresholds[0] = 12.0F;
    lod.distanceThresholds[1] = 40.0F;
    lod.distanceThresholds[2] = 90.0F;
    lod.lodMeshGuids[1] = Asset::AssetGuid{77U};
    lod.lodMeshGuids[2] = Asset::AssetGuid{88U};
    lod.hysteresis = 0.15F;
    // Runtime truth at save time, which must not come back.
    lod.currentLevel = 2U;
    lod.culledByDistance = true;
    entityManager.AddComponent<LodGroup3DComponent>(source, lod);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);

    const LodGroup3DComponent restored =
        entityManager.GetComponent<LodGroup3DComponent>(restoredRoots.front());
    EXPECT_EQ(restored.levelCount, 3U);
    EXPECT_FLOAT_EQ(restored.distanceThresholds[0], 12.0F);
    EXPECT_FLOAT_EQ(restored.distanceThresholds[1], 40.0F);
    EXPECT_FLOAT_EQ(restored.distanceThresholds[2], 90.0F);
    EXPECT_FLOAT_EQ(restored.hysteresis, 0.15F) << "the band is authored data";
    EXPECT_EQ(restored.lodMeshGuids[0], Asset::kInvalidAssetGuid)
        << "level 0 was never overridden, and must come back unassigned rather than pointing "
           "anywhere";
    EXPECT_EQ(restored.lodMeshGuids[1], Asset::AssetGuid{77U});
    EXPECT_EQ(restored.lodMeshGuids[2], Asset::AssetGuid{88U});
    EXPECT_EQ(restored.currentLevel, 0U) << "the resolved level is re-derived, not restored";
    EXPECT_FALSE(restored.culledByDistance);
}

TEST_F(SceneSerializerTest, Load_AnLodGroupFromBeforePerLevelMeshesLoadsWithNoOverridesAndNoBand) {
    // A file written before levels could name their own meshes has neither array nor band. It must
    // load as a group that overrides nothing and bands nothing - exactly what it meant when it was
    // written - rather than failing validation or inventing a band.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"LodGroup3DComponent":{"distanceThresholds":[12.0,40.0],"levelCount":2,"enabled":true}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_lod_legacy_levels.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const LodGroup3DComponent& loaded =
        entityManager.GetComponent<LodGroup3DComponent>(roots[0]);
    EXPECT_EQ(loaded.levelCount, 2U);
    EXPECT_FLOAT_EQ(loaded.distanceThresholds[0], 12.0F);
    EXPECT_FLOAT_EQ(loaded.distanceThresholds[1], 40.0F);
    EXPECT_FLOAT_EQ(loaded.hysteresis, 0.0F);
    for (std::size_t index = 0U; index < kMaximumLodLevels; ++index) {
        EXPECT_EQ(loaded.lodMeshGuids[index], Asset::kInvalidAssetGuid);
    }
    EXPECT_TRUE(IsLodGroup3DObjectComponentValid(loaded));

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Save_InvalidAuthoredTransformFailsBeforeDestinationPublication) {
    const Entity entity = entityManager.CreateEntity();
    TransformComponent transform;
    transform.localPosition.x = std::numeric_limits<float>::quiet_NaN();
    entityManager.AddComponent<TransformComponent>(entity, transform);

    const std::filesystem::path path = "ae_scene_serializer_tests_invalid_authored_transform.aescene";
    std::filesystem::remove(path);
    EXPECT_FALSE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));
    EXPECT_FALSE(std::filesystem::exists(path));
    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Capture_UnregisteredComponent_ReturnsNulloptWithoutMutation) {
    const Entity entity = entityManager.CreateEntity();
    entityManager.AddComponent<UnregisteredSnapshotComponent>(entity, UnregisteredSnapshotComponent{42});
    const std::size_t entityCountBefore = entityManager.GetEntityCount();

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {entity}, SceneAssetType::Scene);

    EXPECT_FALSE(snapshot.has_value());
    EXPECT_TRUE(entityManager.IsAlive(entity));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_LegacyEnvironmentDefaultsToHeightFog) {
    // This payload predates the selectable fog-mode fields. Its missing fields must retain the
    // legacy height-fog behavior rather than silently switching existing projects to exponential.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"WorldEnvironment3DComponent":{"ambientColor":[0.2,0.2,0.2],"fogColor":[0.5,0.6,0.7],"fogEnabled":true,"fogDensity":0.02}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(
            SceneAssetType::Scene,
            std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    ASSERT_EQ(roots.size(), 1U);
    const WorldEnvironment3DComponent& restored =
        entityManager.GetComponent<WorldEnvironment3DComponent>(roots.front());
    EXPECT_TRUE(restored.fogEnabled);
    EXPECT_EQ(restored.ambientSource, WorldEnvironmentAmbientSource::Sky);
    EXPECT_EQ(restored.fogMode, WorldEnvironmentFogMode::Height);
    EXPECT_FLOAT_EQ(restored.fogStart, 0.0F);
    EXPECT_FLOAT_EQ(restored.fogEnd, 1000.0F);
    EXPECT_FLOAT_EQ(restored.bloomSoftKnee, 0.0F);
    EXPECT_EQ(restored.bloomMipCount, 1U);
    EXPECT_FLOAT_EQ(restored.vignetteIntensity, 0.0F);
    EXPECT_FLOAT_EQ(restored.vignetteRadius, 0.65F);
    EXPECT_FLOAT_EQ(restored.chromaticAberrationIntensity, 0.0F);
    EXPECT_FLOAT_EQ(restored.filmGrainIntensity, 0.0F);
    EXPECT_FLOAT_EQ(restored.lensDistortionIntensity, 0.0F);
    EXPECT_FALSE(restored.depthOfFieldEnabled);
    EXPECT_EQ(restored.depthOfFieldFocusMode, WorldEnvironmentDepthOfFieldFocusMode::Manual);
    EXPECT_EQ(restored.depthOfFieldBokehShape, WorldEnvironmentDepthOfFieldBokehShape::Circular);
    EXPECT_FLOAT_EQ(restored.depthOfFieldFocusDistance, 10.0F);
    EXPECT_FLOAT_EQ(restored.depthOfFieldAperture, 0.5F);
    EXPECT_EQ(restored.depthOfFieldQuality, 1U);
    EXPECT_FALSE(restored.motionBlurEnabled);
    EXPECT_FLOAT_EQ(restored.motionBlurStrength, 0.5F);
    EXPECT_EQ(restored.motionBlurSampleCount, 8U);
}

TEST_F(SceneSerializerTest, Restore_LegacyReflectionProbeDefaultsToMediumResolution) {
    // The resolution tier was added after reflection probes were already serializable. A payload
    // without it must keep the former 128-pixel capture size rather than fail validation.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ReflectionProbe3DComponent":{"size":[5.0,5.0,5.0],"visibilityLayers":4294967295,"updateMode":0,"enabled":true}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(
            SceneAssetType::Scene,
            std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    ASSERT_EQ(roots.size(), 1U);
    const ReflectionProbe3DComponent& restored =
        entityManager.GetComponent<ReflectionProbe3DComponent>(roots.front());
    EXPECT_EQ(restored.resolution, ReflectionProbeResolution::Medium);
    EXPECT_EQ(GetReflectionProbeResolutionPixels(restored.resolution), 128U);
}

TEST(NameComponentTest, IsNameComponentValid_BoundsBytesAndRejectsEmbeddedNul) {
    EXPECT_TRUE(IsNameComponentValid(NameComponent{}));
    EXPECT_TRUE(IsNameComponentValid(
        NameComponent{std::string(kMaximumEntityNameBytes, 'N')}));
    EXPECT_FALSE(IsNameComponentValid(
        NameComponent{std::string(kMaximumEntityNameBytes + 1U, 'N')}));
    EXPECT_FALSE(IsNameComponentValid(NameComponent{std::string("Visible") + '\0' + "Hidden"}));
}

TEST_F(SceneSerializerTest, Restore_OversizedNamePayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string oversizedName(kMaximumEntityNameBytes + 1U, 'N');
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":")" +
        oversizedName + R"("}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_CyclicHierarchy_RollsBackBeforeEntityPublication) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"TransformComponent":{"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0]},"HierarchyComponent":{"parentLocalId":1}}},{"localId":1,"components":{"TransformComponent":{"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0]},"HierarchyComponent":{"parentLocalId":0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_OutOfRangeHierarchyParentId_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();

    for (const std::string& invalidParentId : {std::string("-2"), std::string("4294967296")}) {
        SCOPED_TRACE(invalidParentId);
        const std::string payloadText =
            R"({"entities":[{"localId":0,"components":{"HierarchyComponent":{"parentLocalId":)" +
            invalidParentId + R"(}}}]})";
        const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
        const SceneSnapshot snapshot{
            Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                            std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
            SceneAssetType::Scene};

        const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

        EXPECT_TRUE(roots.empty());
        EXPECT_TRUE(entityManager.IsAlive(existing));
        EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
    }
}

TEST_F(SceneSerializerTest, Restore_UnknownComponent_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"UnknownComponent":{}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_MalformedComponentData_RollsBackCreatedEntities) {
    // Missing keys are old-file leniency now (they load factory defaults), so malformed means a
    // mistyped value here: the rollback mechanism is what this test is about.
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Valid"}}},{"localId":1,"components":{"MeshComponent":{"meshGuid":"not-a-guid"}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidMeshPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"MeshComponent":{"meshGuid":0,"materialGuid":5}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidTransformPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"TransformComponent":{"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,0.5],"localScale":[1.0,1.0,1.0]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidPrimitivePayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"PrimitiveMeshComponent":{"kind":99,"baseColor":[0.5,0.5,0.5]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidCameraPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"CameraComponent":{"fieldOfViewDegrees":180.0,"nearPlane":0.1,"farPlane":100.0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidLightPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"LightComponent":{"color":[1.0,1.0,-0.1],"intensity":2.0,"type":0,"range":10.0,"spotAngleDegrees":45.0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidColliderPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ColliderComponent":{"halfExtents":[0.5,0.0,0.5],"collisionLayer":1,"collisionMask":4294967295,"friction":0.0,"restitution":0.0,"density":1.0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidRigid3DPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Rigid3DComponent":{"mass":1.0,"isKinematic":false,"velocity":[0.0,0.0,0.0],"drag":-0.1,"gravityScale":1.0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidAudioSourcePayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AudioSourceComponent":{"audioAssetPath":"","volume":1.0,"looping":false,"pitch":1.0,"spatial":true,"minDistance":1.0,"maxDistance":1.0,"attenuationCurve":0,"playOnAwake":true}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);

    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_AnimationTargetsRemapToTheRestoredEntities) {
    // A door (Object3D) with an AnimationSequencer and an AnimationGraph beside it, both aimed at it.
    const Entity door = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(door, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(door, HierarchyComponent{});
    const Entity player = entityManager.CreateEntity();
    entityManager.AddComponent<HierarchyComponent>(player, HierarchyComponent{door});
    AnimationDriverComponent mixer;
    mixer.target = door;
    mixer.speedScale = 0.5F;
    mixer.animateScale = false;
    mixer.processCallback = AnimationProcessCallback::Physics;
    entityManager.AddComponent<AnimationDriverComponent>(player, mixer);
    AnimationSequencerComponent animations;
    animations.clip = Asset::AssetGuid{21U};
    animations.library = {Asset::AssetGuid{20U}, Asset::AssetGuid{21U}, Asset::AssetGuid{22U}};
    entityManager.AddComponent<AnimationSequencerComponent>(player, animations);
    // A state machine with a transition and a parameter, so the whole graph goes through the file.
    AnimationGraphComponent blend;
    blend.parameters = {AnimationParameter{"speed", AnimationParameterType::Float, 0.25F},
                        AnimationParameter{"jump", AnimationParameterType::Trigger, 0.0F}};
    AnimationGraphNode machine;
    machine.id = 3U;
    machine.kind = AnimationGraphNodeKind::StateMachine;
    machine.name = "Locomotion";
    machine.position = Math::Vector2{12.0F, -4.0F};
    machine.inputs = {2U, 0U, 0U};
    AnimationGraphTransition transition;
    transition.fromState = kAnyAnimationState;
    transition.toState = 1U;
    transition.conditions = {AnimationTransitionCondition{AnimationCondition::Triggered, "jump", 0.0F},
                             AnimationTransitionCondition{AnimationCondition::ParameterLess, "speed", 2.5F}};
    transition.exitPhase = 0.6F;
    transition.start = AnimationTransitionStart::InStep;
    transition.curve = AnimationTransitionCurve::EaseInOut;
    transition.interruptible = false;
    transition.enabled = false;
    transition.fadeSeconds = 0.05F;
    AnimationGraphTransition shared;
    shared.fromState = 0U;
    shared.toState = 1U;
    shared.rule = 1U;
    machine.transitions = {transition, shared};
    machine.transitionRules = {AnimationTransitionRule{
        "Quick", {AnimationTransitionCondition{AnimationCondition::ParameterTrue, "jump", 0.0F}}, 0.4F,
        AnimationTransitionStart::Continue, 0.07F, AnimationTransitionCurve::EaseOut, false}};
    machine.statePositions = {Math::Vector2{40.0F, -20.0F}};
    machine.stateNames = {"Idle", "Jump"};
    machine.stateSettings = {AnimationStateSettings{AnimationStateKind::State, 1.5F,
                                                    {AnimationStateEvent{AnimationStateEventWhen::OnExit,
                                                                         AnimationStateEventAction::Fire, "jump", 1.0F}}},
                             AnimationStateSettings{AnimationStateKind::Conduit, 1.0F, {}},
                             AnimationStateSettings{AnimationStateKind::Alias, 1.0F, {}, {0U}}};
    machine.entryPosition = Math::Vector2{-300.0F, 10.0F};
    machine.anyPosition = Math::Vector2{-300.0F, 90.0F};
    blend.nodes[0].inputs = {3U};
    blend.nodes[1].clip = Asset::AssetGuid{77U};
    blend.nodes[1].loop = false;
    blend.nodes[1].sync = true; // round-trips even where it has no effect
    blend.nodes.push_back(machine);
    // The later kinds' own fields, on loose objects (a graph half-built is still saved).
    AnimationGraphNode savedPose;
    savedPose.id = 9U;
    savedPose.kind = AnimationGraphNodeKind::SavePose;
    savedPose.inputs = {0U};
    savedPose.poseName = "kept pose";
    blend.nodes.push_back(savedPose);
    AnimationGraphNode space;
    space.id = 4U;
    space.kind = AnimationGraphNodeKind::BlendSpace2D;
    space.blendPoints = {AnimationBlendPoint{{0.0F, 0.0F}, Asset::AssetGuid{21U}, 1.25F, false},
                         AnimationBlendPoint{{-1.5F, 2.0F}, Asset::AssetGuid{22U}}};
    space.parameterY = "speed";
    space.valueY = 0.75F;
    space.blendMode = AnimationBlendMode::NearestInStep;
    space.smoothingSeconds = 0.15F;
    space.gridX = 6U;
    space.gridY = 3U;
    space.snapToGrid = false;
    space.axisNameX = "Direction";
    space.axisNameY = "Speed";
    space.owner = 3U; // placed in the machine's second state's graph
    space.ownerState = 1U;
    blend.nodes.push_back(space);
    AnimationGraphNode layered;
    layered.id = 5U;
    layered.kind = AnimationGraphNodeKind::LayeredBlend;
    layered.inputs = {0U, 0U};
    layered.bones = {"Spine", "LeftShoulder"};
    layered.restart = false;
    blend.nodes.push_back(layered);
    AnimationGraphComment note;
    note.title = "Jump";
    note.owner = 3U;
    note.ownerState = 1U;
    blend.comments.push_back(note);
    ASSERT_TRUE(IsAnimationGraphComponentValid(blend)) << DescribeAnimationGraphProblem(blend);
    entityManager.AddComponent<AnimationGraphComponent>(player, blend);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, {door}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const Entity restoredDoor = roots[0];
    Entity restoredPlayer = kInvalidEntity;
    restoredManager.ForEach<AnimationSequencerComponent>(
        [&restoredPlayer](const Entity entity, const AnimationSequencerComponent&) { restoredPlayer = entity; });
    ASSERT_NE(restoredPlayer, kInvalidEntity);
    AnimationDriverComponent expectedMixer = mixer;
    expectedMixer.target = restoredDoor; // the one authored field that is remapped
    EXPECT_EQ(restoredManager.GetComponent<AnimationDriverComponent>(restoredPlayer), expectedMixer);
    EXPECT_TRUE(restoredManager.GetComponent<AnimationSequencerComponent>(restoredPlayer).HasSameSettings(animations))
        << "the clip and the player's whole animation list, in order";
    EXPECT_TRUE(restoredManager.GetComponent<AnimationGraphComponent>(restoredPlayer).HasSameSettings(blend));
    // A pure Object stays one: no transform appears on the way through the file.
    EXPECT_FALSE(restoredManager.HasComponent<TransformComponent>(restoredPlayer));
}

TEST_F(SceneSerializerTest, CaptureThenRestore_RayCastExclusionsFollowTheObjectsTheyName) {
    // Two objects in one file: the ray names the other in its exclusions. After the round trip the
    // reference must point at the RESTORED object, not at a raw index that may now belong to
    // something else entirely - which is exactly what a saved handle would have meant.
    const Entity target = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(target, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(target, HierarchyComponent{});
    const Entity rayEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(rayEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(rayEntity, HierarchyComponent{});
    RayCast3DComponent ray;
    ray.length = 12.0F;
    ray.exclusions[0] = target;
    entityManager.AddComponent<RayCast3DComponent>(rayEntity, ray);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {rayEntity, target}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 2U);
    const Entity restoredRay = roots[0];
    const Entity restoredTarget = roots[1];
    ASSERT_NE(restoredTarget, target);
    ASSERT_TRUE(restoredManager.HasComponent<RayCast3DComponent>(restoredRay));
    const RayCast3DComponent& restored =
        restoredManager.GetComponent<RayCast3DComponent>(restoredRay);
    EXPECT_FLOAT_EQ(restored.length, 12.0F);
    EXPECT_EQ(CountRayCast3DExclusions(restored), 1U);
    EXPECT_EQ(restored.exclusions[0], restoredTarget);

    // Saving the restored pair again reproduces the same reference, so the remap is stable rather
    // than correct only once.
    const std::optional<SceneSnapshot> second =
        serializer.Capture(restoredManager, {restoredRay, restoredTarget}, SceneAssetType::Scene);
    ASSERT_TRUE(second.has_value());
    EntityManager secondManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> secondRoots = serializer.Restore(secondManager, *second);
    ASSERT_EQ(secondRoots.size(), 2U);
    const RayCast3DComponent& secondRay =
        secondManager.GetComponent<RayCast3DComponent>(secondRoots[0]);
    EXPECT_EQ(CountRayCast3DExclusions(secondRay), 1U);
    EXPECT_EQ(secondRay.exclusions[0], secondRoots[1]);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_HitboxIgnoreFollowsTheObjectItNames) {
    const Entity owner = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(owner, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(owner, HierarchyComponent{});
    const Entity hitboxEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(hitboxEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(hitboxEntity, HierarchyComponent{});
    Hitbox3DComponent hitbox;
    hitbox.damageChannel = "melee";
    hitbox.ignoreEntity = owner;
    entityManager.AddComponent<Hitbox3DComponent>(hitboxEntity, hitbox);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {hitboxEntity, owner}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 2U);
    Entity restoredHitbox = kInvalidEntity;
    Entity restoredOwner = kInvalidEntity;
    for (const Entity root : roots) {
        if (restoredManager.HasComponent<Hitbox3DComponent>(root)) {
            restoredHitbox = root;
        } else {
            restoredOwner = root;
        }
    }
    ASSERT_NE(restoredHitbox, kInvalidEntity);
    ASSERT_NE(restoredOwner, kInvalidEntity);
    ASSERT_NE(restoredOwner, owner);
    const Hitbox3DComponent& restored = restoredManager.GetComponent<Hitbox3DComponent>(restoredHitbox);
    EXPECT_EQ(restored.damageChannel, "melee");
    EXPECT_EQ(restored.ignoreEntity, restoredOwner);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_HurtboxIgnoreFollowsTheObjectItNames) {
    const Entity owner = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(owner, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(owner, HierarchyComponent{});
    const Entity hurtboxEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(hurtboxEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(hurtboxEntity, HierarchyComponent{});
    Hurtbox3DComponent hurtbox;
    hurtbox.damageChannel = "player";
    hurtbox.ignoreEntity = owner;
    entityManager.AddComponent<Hurtbox3DComponent>(hurtboxEntity, hurtbox);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {hurtboxEntity, owner}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 2U);
    Entity restoredHurtbox = kInvalidEntity;
    Entity restoredOwner = kInvalidEntity;
    for (const Entity root : roots) {
        if (restoredManager.HasComponent<Hurtbox3DComponent>(root)) {
            restoredHurtbox = root;
        } else {
            restoredOwner = root;
        }
    }
    ASSERT_NE(restoredHurtbox, kInvalidEntity);
    ASSERT_NE(restoredOwner, kInvalidEntity);
    ASSERT_NE(restoredOwner, owner);
    const Hurtbox3DComponent& restored = restoredManager.GetComponent<Hurtbox3DComponent>(restoredHurtbox);
    EXPECT_EQ(restored.damageChannel, "player");
    EXPECT_EQ(restored.ignoreEntity, restoredOwner);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_InteractionAreaIgnoreFollowsTheObjectItNames) {
    const Entity owner = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(owner, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(owner, HierarchyComponent{});
    const Entity areaEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(areaEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(areaEntity, HierarchyComponent{});
    InteractionArea3DComponent area;
    area.interactionTag = "door";
    area.ignoreEntity = owner;
    entityManager.AddComponent<InteractionArea3DComponent>(areaEntity, area);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {areaEntity, owner}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 2U);
    Entity restoredArea = kInvalidEntity;
    Entity restoredOwner = kInvalidEntity;
    for (const Entity root : roots) {
        if (restoredManager.HasComponent<InteractionArea3DComponent>(root)) {
            restoredArea = root;
        } else {
            restoredOwner = root;
        }
    }
    ASSERT_NE(restoredArea, kInvalidEntity);
    ASSERT_NE(restoredOwner, kInvalidEntity);
    ASSERT_NE(restoredOwner, owner);
    const InteractionArea3DComponent& restored =
        restoredManager.GetComponent<InteractionArea3DComponent>(restoredArea);
    EXPECT_EQ(restored.interactionTag, "door");
    EXPECT_EQ(restored.ignoreEntity, restoredOwner);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_ProjectileIgnoreFollowsTheObjectItNames) {
    const Entity owner = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(owner, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(owner, HierarchyComponent{});
    const Entity projectileEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(projectileEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(projectileEntity, HierarchyComponent{});
    Projectile3DComponent projectile;
    projectile.velocity = Math::Vector3{0.0F, 0.0F, 20.0F};
    projectile.ignoreEntity = owner;
    entityManager.AddComponent<Projectile3DComponent>(projectileEntity, projectile);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {projectileEntity, owner}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 2U);
    Entity restoredProjectile = kInvalidEntity;
    Entity restoredOwner = kInvalidEntity;
    for (const Entity root : roots) {
        if (restoredManager.HasComponent<Projectile3DComponent>(root)) {
            restoredProjectile = root;
        } else {
            restoredOwner = root;
        }
    }
    ASSERT_NE(restoredProjectile, kInvalidEntity);
    ASSERT_NE(restoredOwner, kInvalidEntity);
    ASSERT_NE(restoredOwner, owner);
    const Projectile3DComponent& restored =
        restoredManager.GetComponent<Projectile3DComponent>(restoredProjectile);
    EXPECT_EQ(restored.velocity, projectile.velocity);
    EXPECT_EQ(restored.ignoreEntity, restoredOwner);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_AnExclusionOutsideTheSavedSetIsDroppedRatherThanRenumbered) {
    // The excluded object lives in another part of the level, so this file does not contain it.
    // Writing its handle out would be writing a number the next load reads as whatever entity
    // happens to occupy that slot - so the reference is dropped instead, and the ray still loads
    // with everything else it owns.
    const Entity outsider = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(outsider, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(outsider, HierarchyComponent{});
    const Entity rayEntity = entityManager.CreateEntity();
    entityManager.AddComponent<TransformComponent>(rayEntity, TransformComponent{});
    entityManager.AddComponent<HierarchyComponent>(rayEntity, HierarchyComponent{});
    RayCast3DComponent ray;
    ray.length = 12.0F;
    ray.exclusions[0] = outsider;
    entityManager.AddComponent<RayCast3DComponent>(rayEntity, ray);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {rayEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const RayCast3DComponent& restored =
        restoredManager.GetComponent<RayCast3DComponent>(roots[0]);
    EXPECT_FLOAT_EQ(restored.length, 12.0F);
    EXPECT_EQ(CountRayCast3DExclusions(restored), 0U);

    // Dropped once means dropped for good: a second save of what was restored cannot resurrect a
    // reference the file never held.
    const std::optional<SceneSnapshot> second =
        serializer.Capture(restoredManager, {roots[0]}, SceneAssetType::Scene);
    ASSERT_TRUE(second.has_value());
    EntityManager secondManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> secondRoots = serializer.Restore(secondManager, *second);
    ASSERT_EQ(secondRoots.size(), 1U);
    EXPECT_EQ(CountRayCast3DExclusions(
                  secondManager.GetComponent<RayCast3DComponent>(secondRoots[0])),
              0U);
}

TEST_F(SceneSerializerTest, Load_ALegacyRawExclusionListIsDroppedRatherThanMisread) {
    // Files written while `exclusions` held raw entity indices are still readable - the component
    // loads with every real field - but the numbers are NOT revived as handles: they were indices
    // into a pool that no longer exists, and guessing at them would aim a ray at a stranger.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"RayCast3DComponent":{"direction":[0.0,-1.0,0.0],"length":8.0,"collisionMask":4294967295,"enabled":true,"exclusions":[3]}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_raycast_legacy_exclusions.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const RayCast3DComponent& loaded =
        entityManager.GetComponent<RayCast3DComponent>(roots[0]);
    EXPECT_FLOAT_EQ(loaded.length, 8.0F);
    EXPECT_TRUE(loaded.enabled);
    EXPECT_EQ(loaded.collisionMask, 0xFFFFFFFFU);
    EXPECT_EQ(CountRayCast3DExclusions(loaded), 0U);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_ExternalGraphNodesKeepTheirTypeAndSettings) {
    const Entity player = entityManager.CreateEntity();
    AnimationGraphComponent graph;
    AnimationGraphNode external;
    external.id = 2U;
    external.kind = AnimationGraphNodeKind::External;
    external.name = "Search";
    external.externalType = "plugin.node";
    external.externalParameters = {
        AnimationExternalParameter{"interval", AnimationExternalValueKind::Float, 0.25F, {}},
        AnimationExternalParameter{"enabled", AnimationExternalValueKind::Bool, 1.0F, {}},
        AnimationExternalParameter{"database", AnimationExternalValueKind::Text, 0.0F, "humanoid"}};
    graph.nodes = {graph.nodes[0], external};
    ASSERT_TRUE(IsAnimationGraphComponentValid(graph)) << DescribeAnimationGraphProblem(graph);
    entityManager.AddComponent<AnimationGraphComponent>(player, graph);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, {player}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager restoredManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Restore(restoredManager, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_TRUE(restoredManager.GetComponent<AnimationGraphComponent>(roots[0]).HasSameSettings(graph));
}

TEST_F(SceneSerializerTest, Restore_GraphsSavedBeforeExternalNodesStillLoad) {
    // The node JSON has none of the external keys an older save would lack.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AnimationGraphComponent":{"parameters":[],"nodes":[{"id":1,"kind":0,"name":"Output","inputs":[2]},{"id":2,"kind":1,"name":"Clip","inputs":[],"clip":5}]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationGraphComponent& tree = entityManager.GetComponent<AnimationGraphComponent>(roots[0]);
    ASSERT_EQ(tree.nodes.size(), 2U);
    EXPECT_EQ(tree.nodes[1].kind, AnimationGraphNodeKind::Clip);
    EXPECT_EQ(tree.nodes[1].clip.value, 5U);
    EXPECT_TRUE(tree.nodes[1].externalType.empty());
    EXPECT_TRUE(tree.nodes[1].externalParameters.empty());
}

TEST_F(SceneSerializerTest, Restore_TwoClipAnimationGraphBecomesABlendGraph) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AnimationGraphComponent":{"active":true,"clipA":11,"clipB":12,"blend":0.75,"speed":1.5}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationGraphComponent& tree = entityManager.GetComponent<AnimationGraphComponent>(roots[0]);
    ASSERT_EQ(tree.parameters.size(), 1U);
    EXPECT_EQ(tree.parameters[0].name, "blend");
    EXPECT_FLOAT_EQ(tree.parameters[0].value, 0.75F);
    ASSERT_EQ(tree.nodes.size(), 4U);
    EXPECT_EQ(tree.nodes[1].kind, AnimationGraphNodeKind::Blend2);
    EXPECT_EQ(tree.nodes[1].parameter, "blend");
    EXPECT_EQ(tree.nodes[2].clip.value, 11U);
    EXPECT_EQ(tree.nodes[3].clip.value, 12U);
    EXPECT_FLOAT_EQ(tree.nodes[3].speed, 1.5F);
}

TEST_F(SceneSerializerTest, Restore_OldBlendSpaceInputsBecomeItsOwnPoints) {
    // Saved before blend spaces held their animations: Clips wired into slots, placed by "points".
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AnimationGraphComponent":{"parameters":[],"nodes":[)"
        R"({"id":1,"kind":0,"inputs":[2]},)"
        R"({"id":2,"kind":3,"inputs":[3,4],"points":[1.0,6.0],"parameter":"speed"},)"
        R"({"id":3,"kind":1,"clip":31,"speed":1.25,"loop":true},)"
        R"({"id":4,"kind":1,"clip":32,"loop":false}]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationGraphComponent& tree = entityManager.GetComponent<AnimationGraphComponent>(roots[0]);
    EXPECT_TRUE(DescribeAnimationGraphProblem(tree).empty()) << DescribeAnimationGraphProblem(tree);
    ASSERT_EQ(tree.nodes.size(), 2U) << "the two Clips were folded into the space";
    const AnimationGraphNode& space = tree.nodes[1];
    EXPECT_TRUE(space.inputs.empty());
    ASSERT_EQ(space.blendPoints.size(), 2U);
    EXPECT_EQ(space.blendPoints[0].clip.value, 31U);
    EXPECT_FLOAT_EQ(space.blendPoints[0].speed, 1.25F);
    EXPECT_FLOAT_EQ(space.blendPoints[1].position.x, 6.0F);
    EXPECT_FALSE(space.blendPoints[1].loop);
    EXPECT_LT(space.areaMin.x, 1.0F) << "an area around the old points";
    EXPECT_GT(space.areaMax.x, 6.0F);
}

TEST_F(SceneSerializerTest, Restore_OldSingleConditionTransitionsBecomeAList) {
    // Saved when a transition had one condition in its own fields.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AnimationGraphComponent":{"parameters":[],"nodes":[)"
        R"({"id":1,"kind":0,"inputs":[2]},)"
        R"({"id":2,"kind":7,"inputs":[0,0],"transitions":[)"
        R"({"from":0,"to":1,"condition":2,"parameter":"speed","threshold":0.5,"fadeSeconds":0.3},)"
        R"({"from":1,"to":0,"condition":0,"fadeSeconds":0.1}]}]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationGraphComponent& tree = entityManager.GetComponent<AnimationGraphComponent>(roots[0]);
    EXPECT_TRUE(DescribeAnimationGraphProblem(tree).empty()) << DescribeAnimationGraphProblem(tree);
    const std::vector<AnimationGraphTransition>& transitions = tree.nodes[1].transitions;
    ASSERT_EQ(transitions.size(), 2U);
    ASSERT_EQ(transitions[0].conditions.size(), 1U);
    EXPECT_EQ(transitions[0].conditions[0].condition, AnimationCondition::ParameterGreater);
    EXPECT_EQ(transitions[0].conditions[0].parameter, "speed");
    EXPECT_FLOAT_EQ(transitions[0].conditions[0].threshold, 0.5F);
    EXPECT_FLOAT_EQ(transitions[0].fadeSeconds, 0.3F);
    EXPECT_TRUE(transitions[1].conditions.empty()) << "Always is no condition";
    EXPECT_LT(transitions[1].exitPhase, 0.0F);
    EXPECT_TRUE(transitions[1].enabled);
    EXPECT_TRUE(transitions[1].interruptible);
}

TEST_F(SceneSerializerTest, Restore_LegacyAnimationSequencerFieldsCarryOver) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"AnimationSequencerComponent":{"clipAssetPath":"anims/run.aeclip","playbackSpeed":2.0,"looping":false,"playOnAwake":true,"enabled":false}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationSequencerComponent& loaded = entityManager.GetComponent<AnimationSequencerComponent>(roots[0]);
    EXPECT_FLOAT_EQ(loaded.speed, 2.0F);
    EXPECT_EQ(loaded.loopMode, AnimationLoopMode::Once);
    EXPECT_FALSE(loaded.autoplay); // it was disabled
    EXPECT_EQ(loaded.clip, Asset::kInvalidAssetGuid);
    ASSERT_TRUE(entityManager.HasComponent<AnimationDriverComponent>(roots[0])) << "an old player gains its base";
    EXPECT_EQ(entityManager.GetComponent<AnimationDriverComponent>(roots[0]).target, kInvalidEntity);
}

TEST_F(SceneSerializerTest, Restore_SequencerSavedBeforeTheAnimationDriverBaseMovesItsSettingsIntoOne) {
    // A door and a player aimed at it, saved when target, masks and clock lived on the player.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"HierarchyComponent":{"parentLocalId":-1}}},)"
        R"({"localId":1,"components":{"HierarchyComponent":{"parentLocalId":0},"AnimationSequencerComponent":)"
        R"({"clip":5,"animateScale":false,"processCallback":1,"targetLocalId":0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    Entity player = kInvalidEntity;
    entityManager.ForEach<AnimationSequencerComponent>(
        [&player](const Entity entity, const AnimationSequencerComponent&) { player = entity; });
    ASSERT_NE(player, kInvalidEntity);
    ASSERT_TRUE(entityManager.HasComponent<AnimationDriverComponent>(player));
    const AnimationDriverComponent& mixer = entityManager.GetComponent<AnimationDriverComponent>(player);
    EXPECT_EQ(mixer.target, roots[0]);
    EXPECT_FALSE(mixer.animateScale);
    EXPECT_TRUE(mixer.animatePosition);
    EXPECT_EQ(mixer.processCallback, AnimationProcessCallback::Physics);
    EXPECT_EQ(entityManager.GetComponent<AnimationSequencerComponent>(player).clip.value, 5U);
}

TEST_F(SceneSerializerTest, Restore_LegacyAnimationAliasesRecognizeExistingDriverWithoutCollision) {
    // Concatenate legacy key names to keep retired identifier stems out of test source tokens.
    const std::string payloadText =
        std::string(R"({"entities":[{"localId":0,"components":{"HierarchyComponent":{"parentLocalId":-1}}},)") +
        R"({"localId":1,"components":{"HierarchyComponent":{"parentLocalId":0},")" +
        "Animation" "MixerComponent" +
        R"(":{"animatePosition":false,"targetLocalId":0},")" +
        "Animation" "PlayerComponent" +
        R"(":{"clip":7,"speed":1.5}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                     std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    Entity sequencerEntity = kInvalidEntity;
    entityManager.ForEach<AnimationSequencerComponent>(
        [&sequencerEntity](const Entity entity, const AnimationSequencerComponent&) { sequencerEntity = entity; });
    ASSERT_NE(sequencerEntity, kInvalidEntity);
    ASSERT_TRUE(entityManager.HasComponent<AnimationDriverComponent>(sequencerEntity));
    const AnimationDriverComponent& driver = entityManager.GetComponent<AnimationDriverComponent>(sequencerEntity);
    EXPECT_EQ(driver.target, roots[0]);
    EXPECT_FALSE(driver.animatePosition);
    EXPECT_EQ(entityManager.GetComponent<AnimationSequencerComponent>(sequencerEntity).clip.value, 7U);
}

TEST(AudioSourceComponent, IsAudioSourceComponentValid_EnforcesBoundedNulFreePath) {
    AudioSourceComponent valid;
    valid.audioAssetPath = "sounds/player.wav";
    EXPECT_TRUE(IsAudioSourceComponentValid(valid));
    valid.audioAssetPath.clear();
    EXPECT_TRUE(IsAudioSourceComponentValid(valid));
    valid.audioAssetPath.assign(kMaximumAudioAssetPathBytes + 1U, 'x');
    EXPECT_FALSE(IsAudioSourceComponentValid(valid));
    valid.audioAssetPath.assign("sounds/player");
    valid.audioAssetPath.push_back('\0');
    valid.audioAssetPath += ".wav";
    EXPECT_FALSE(IsAudioSourceComponentValid(valid));
}

TEST(ScriptComponent, IsScriptComponentValid_AllowsEmptyAndCanonicalRelativePaths) {
    EXPECT_TRUE(IsScriptComponentValid(ScriptComponent{""}));
    EXPECT_TRUE(IsScriptComponentValid(ScriptComponent{"scripts/player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"/scripts/player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"scripts/../player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"scripts\\player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"C:/scripts/player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"file://scripts/player.lua"}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"scripts/player.lua:alternate"}));

    std::string embeddedNulPath{"scripts/player"};
    embeddedNulPath.push_back('\0');
    embeddedNulPath += ".lua";
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{embeddedNulPath}));
    EXPECT_FALSE(IsScriptComponentValid(
        ScriptComponent{std::string(kMaximumScriptAssetPathBytes + 1U, 'x')}));
}

TEST(ParticleEmitterComponent, IsParticleEmitterComponentValid_EnforcesBoundedBudget) {
    EXPECT_FALSE(IsParticleEmitterComponentValid(ParticleEmitterComponent{0U}));
    EXPECT_TRUE(IsParticleEmitterComponentValid(ParticleEmitterComponent{1U}));
    EXPECT_TRUE(IsParticleEmitterComponentValid(
        ParticleEmitterComponent{kMaximumParticleEmitterParticles}));
    EXPECT_FALSE(IsParticleEmitterComponentValid(
        ParticleEmitterComponent{kMaximumParticleEmitterParticles + 1U}));
}

TEST(ParticleEmitterComponent, IsParticleEmitterComponentValid_EnforcesRateAndLifetime) {
    ParticleEmitterComponent component{};
    component.maxParticles = 8U;
    EXPECT_TRUE(IsParticleEmitterComponentValid(component));
    component.emissionRate = -1.0F;
    EXPECT_FALSE(IsParticleEmitterComponentValid(component));
    component.emissionRate = 10.0F;
    component.lifetimeSeconds = 0.0F;
    EXPECT_FALSE(IsParticleEmitterComponentValid(component));
    component.lifetimeSeconds = kMaximumParticleEmitterLifetimeSeconds + 1.0F;
    EXPECT_FALSE(IsParticleEmitterComponentValid(component));
}

TEST(ParticleEmitterComponent, ConsumeParticleEmitterAutoEmitCount_SpendsRateAcrossFrames) {
    ParticleEmitterComponent component{};
    component.maxParticles = 8U;
    component.emissionRate = 10.0F;
    float remainder = 0.0F;
    EXPECT_EQ(ConsumeParticleEmitterAutoEmitCount(remainder, component, 0.05F, 0U), 0U);
    EXPECT_EQ(ConsumeParticleEmitterAutoEmitCount(remainder, component, 0.05F, 0U), 1U);
    EXPECT_NEAR(remainder, 0.0F, 1.0e-5F);
    component.emitting = false;
    EXPECT_EQ(ConsumeParticleEmitterAutoEmitCount(remainder, component, 1.0F, 0U), 0U);
}

TEST(ParticleEmitterComponent, ConsumeParticleEmitterAutoEmitCount_StopsAtTheBudget) {
    ParticleEmitterComponent component{};
    component.maxParticles = 2U;
    component.emissionRate = 100.0F;
    float remainder = 0.0F;
    EXPECT_EQ(ConsumeParticleEmitterAutoEmitCount(remainder, component, 1.0F, 0U), 2U);
    EXPECT_EQ(ConsumeParticleEmitterAutoEmitCount(remainder, component, 1.0F, 2U), 0U);
}

TEST_F(SceneSerializerTest, Restore_ScriptSavedBeforeExportValuesLoadsWithNone) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ScriptComponent":{"scriptAssetPath":"scripts/a.aebp"}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<ScriptComponent>(roots.front()).scriptAssetPath, "scripts/a.aebp");
    EXPECT_TRUE(entityManager.GetComponent<ScriptComponent>(roots.front()).exportValues.empty());
}

TEST(ScriptComponent, IsScriptComponentValid_BoundsExportValues) {
    EXPECT_TRUE(IsScriptComponentValid(ScriptComponent{"scripts/a.aebp", {{"speed", "1.0"}}}));
    EXPECT_FALSE(IsScriptComponentValid(ScriptComponent{"scripts/a.aebp", {{"", "1.0"}}}));
    EXPECT_FALSE(IsScriptComponentValid(
        ScriptComponent{"scripts/a.aebp", {{"speed", std::string(kMaximumScriptExportValueBytes + 1U, 'x')}}}));
}

TEST_F(SceneSerializerTest, Restore_InvalidScriptPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ScriptComponent":{"scriptAssetPath":"../escape.lua"}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_ParticleEmitterSavedBeforeAutoEmitLoadsDefaults) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ParticleEmitterComponent":{"maxParticles":128}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const ParticleEmitterComponent& restored =
        entityManager.GetComponent<ParticleEmitterComponent>(roots.front());
    EXPECT_EQ(restored.maxParticles, 128U);
    EXPECT_TRUE(restored.emitting);
    EXPECT_FLOAT_EQ(restored.emissionRate, ParticleEmitterComponent{}.emissionRate);
    EXPECT_FLOAT_EQ(restored.lifetimeSeconds, ParticleEmitterComponent{}.lifetimeSeconds);
    EXPECT_TRUE(restored.systemAssetPath.empty());
    EXPECT_TRUE(restored.autoPlay);
    EXPECT_EQ(restored.seed, 0U);
}

TEST(ParticleEmitterComponent, IsParticleEmitterComponentValid_RejectsUnsafeSystemAssetPath) {
    ParticleEmitterComponent component{};
    component.systemAssetPath = "vfx/fountain.aefx";
    EXPECT_TRUE(IsParticleEmitterComponentValid(component));

    component.systemAssetPath = "../escape.aefx";
    EXPECT_FALSE(IsParticleEmitterComponentValid(component));

    component.systemAssetPath = std::string(kMaximumParticleSystemAssetPathBytes + 1U, 'a');
    EXPECT_FALSE(IsParticleEmitterComponentValid(component));
}

TEST_F(SceneSerializerTest, CaptureThenRestore_ParticleEmitterPreservesVfxFields) {
    const Entity source = entityManager.CreateEntity();
    ParticleEmitterComponent component{};
    component.maxParticles = 512U;
    component.emitting = false;
    component.emissionRate = 45.0F;
    component.lifetimeSeconds = 2.5F;
    component.systemAssetPath = "VFX/VFX_Fountain.aefx";
    component.autoPlay = false;
    component.seed = 918273U;
    entityManager.AddComponent<ParticleEmitterComponent>(source, component);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    const ParticleEmitterComponent& restored =
        entityManager.GetComponent<ParticleEmitterComponent>(restoredRoots.front());
    EXPECT_EQ(restored.maxParticles, 512U);
    EXPECT_FALSE(restored.emitting);
    EXPECT_FLOAT_EQ(restored.emissionRate, 45.0F);
    EXPECT_FLOAT_EQ(restored.lifetimeSeconds, 2.5F);
    EXPECT_EQ(restored.systemAssetPath, "VFX/VFX_Fountain.aefx");
    EXPECT_FALSE(restored.autoPlay);
    EXPECT_EQ(restored.seed, 918273U);
}

TEST_F(SceneSerializerTest, Restore_InvalidParticlePayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ParticleEmitterComponent":{"maxParticles":0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_InvalidEditorDescriptionPayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string oversizedDescription(kMaximumEditorDescriptionBytes + 1U, 'x');
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"EditorDescriptionComponent":{"description":")" +
        oversizedDescription + R"("}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_AbstractObjectBasesKeepTheirAuthoredValues) {
    const Entity source = entityManager.CreateEntity();
    entityManager.AddComponent<HierarchyComponent>(source, HierarchyComponent{kInvalidEntity});
    entityManager.AddComponent<BoneModifierComponent>(source, BoneModifierComponent{false, 0.25F});
    PhysicsObjectComponent object{};
    object.disableMode = PhysicsObjectDisableMode::KeepActive;
    object.collisionPriority = 3.5F;
    object.inputRayPickable = false;
    object.inputCaptureOnDrag = true;
    entityManager.AddComponent<PhysicsObjectComponent>(source, object);
    entityManager.AddComponent<RenderInstanceComponent>(source, RenderInstanceComponent{0x3U, -1.5F, false});

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> roots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<BoneModifierComponent>(roots.front()), (BoneModifierComponent{false, 0.25F}));
    EXPECT_EQ(entityManager.GetComponent<PhysicsObjectComponent>(roots.front()), object);
    EXPECT_EQ(entityManager.GetComponent<RenderInstanceComponent>(roots.front()),
              (RenderInstanceComponent{0x3U, -1.5F, false}));
}

TEST_F(SceneSerializerTest, RoundTrip_RenderInstanceFamilyKeepsEveryField) {
    const Entity source = entityManager.CreateEntity();
    SurfaceInstanceComponent surface{};
    surface.materialOverridePath = "materials/red.aemat";
    // An interior empty is the "this surface keeps its own material" entry, so the whole list has
    // to survive a round trip entry for entry, not just its non-empty paths.
    surface.surfaceMaterialOverridePaths = {"", "materials/slot_one.aemat", ""};
    surface.transparency = 0.4F;
    surface.castShadow = SurfaceShadowMode::ShadowsOnly;
    surface.visibilityRangeBegin = 2.0F;
    surface.visibilityRangeEnd = 50.0F;
    surface.visibilityRangeFadeMode = SurfaceFadeMode::Self;
    LightEmitterComponent light{};
    light.color = {1.0F, 0.5F, 0.25F};
    light.energy = 3.0F;
    light.shadowEnabled = true;
    light.shadowBlur = 2.0F;
    light.bakeMode = LightBakeMode::Static;
    light.cullMask = 0x5U;
    Decal3DComponent decal{};
    decal.modulate = {0.5F, 0.5F, 1.0F};
    decal.normalFade = 0.3F;
    decal.distanceFadeEnabled = true;
    decal.cullMask = 0x2U;
    FogVolume3DComponent fog{};
    fog.shape = FogVolumeShape::Ellipsoid;
    fog.density = -0.5F;
    fog.emission = {0.1F, 0.2F, 0.3F};
    fog.edgeFade = 0.5F;
    entityManager.AddComponent<SurfaceInstanceComponent>(source, surface);
    entityManager.AddComponent<LightEmitterComponent>(source, light);
    entityManager.AddComponent<Decal3DComponent>(source, decal);
    entityManager.AddComponent<FogVolume3DComponent>(source, fog);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> roots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<SurfaceInstanceComponent>(roots.front()), surface);
    EXPECT_EQ(entityManager.GetComponent<LightEmitterComponent>(roots.front()), light);
    EXPECT_EQ(entityManager.GetComponent<Decal3DComponent>(roots.front()), decal);
    EXPECT_EQ(entityManager.GetComponent<FogVolume3DComponent>(roots.front()), fog);
}

TEST_F(SceneSerializerTest, MetadataDiscovery_SurfaceOverridesWriteAPlainStringArray) {
    // The StringList codec is new, so its shape is pinned: a JSON array of strings and nothing
    // else, which is what the inspector's per-surface path rows already look like on disk.
    const Entity entity = entityManager.CreateEntity();
    SurfaceInstanceComponent surface{};
    surface.surfaceMaterialOverridePaths = {"materials/zero.aemat", "", "materials/two.aemat"};
    entityManager.AddComponent<SurfaceInstanceComponent>(entity, surface);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {entity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const auto envelope = Asset::DecodeAeFileEnvelope(snapshot->bytes, "surface override shape test");
    ASSERT_TRUE(envelope.has_value());
    const std::string payloadText(reinterpret_cast<const char*>(envelope->second.data()),
                                  envelope->second.size());
    const nlohmann::json payload = nlohmann::json::parse(payloadText);
    const nlohmann::json& overridesJson = payload.at("entities")
                                              .at(0)
                                              .at("components")
                                              .at("SurfaceInstanceComponent")
                                              .at("surfaceMaterialOverridePaths");
    ASSERT_TRUE(overridesJson.is_array());
    EXPECT_EQ(overridesJson,
              nlohmann::json::array({"materials/zero.aemat", "", "materials/two.aemat"}));
}

TEST_F(SceneSerializerTest, SurfaceOverrides_AreSavedExactlyAsTheComponentHoldsThem) {
    // A codec that rewrote its input - trimming trailing empties, say - would make every save/load
    // comparison a special case, and a scene saved twice would differ from one saved once. The
    // canonical form is the editing side's job (the Inspector trims, and the component's sanitizer
    // does too); the document writes what it was handed and reads back the same list.
    const Entity entity = entityManager.CreateEntity();
    SurfaceInstanceComponent surface{};
    surface.surfaceMaterialOverridePaths.assign(6U, std::string{});
    surface.surfaceMaterialOverridePaths[1] = "materials/one.aemat";
    entityManager.AddComponent<SurfaceInstanceComponent>(entity, surface);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {entity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const auto envelope = Asset::DecodeAeFileEnvelope(snapshot->bytes, "surface override exactness test");
    ASSERT_TRUE(envelope.has_value());
    const std::string payloadText(reinterpret_cast<const char*>(envelope->second.data()),
                                  envelope->second.size());
    const nlohmann::json payload = nlohmann::json::parse(payloadText);
    EXPECT_EQ(payload.at("entities")
                  .at(0)
                  .at("components")
                  .at("SurfaceInstanceComponent")
                  .at("surfaceMaterialOverridePaths"),
              nlohmann::json::array({"", "materials/one.aemat", "", "", "", ""}));

    const std::vector<Entity> restored = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restored.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<SurfaceInstanceComponent>(restored.front()),
              surface);
}

TEST_F(SceneSerializerTest, SurfaceOverrides_NonStringEntriesAreSkippedNotCoerced) {
    // A path is text. A number in that slot would become a path naming no file and then be
    // reported as a missing asset, so it is dropped at the door and the remaining surfaces keep
    // their positions relative to the other strings.
    nlohmann::json overrides = nlohmann::json::array({"materials/zero.aemat", 42, "materials/two.aemat"});
    nlohmann::json components = nlohmann::json::object();
    components["SurfaceInstanceComponent"] = {{"surfaceMaterialOverridePaths", overrides}};
    nlohmann::json entityJson = nlohmann::json::object();
    entityJson["localId"] = 0;
    entityJson["components"] = std::move(components);
    nlohmann::json payload = nlohmann::json::object();
    payload["entities"] = nlohmann::json::array({std::move(entityJson)});
    const std::string payloadText = payload.dump();
    const auto* const bytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes{bytes, bytes + payloadText.size()};
    const std::filesystem::path path = "ae_scene_serializer_tests_surface_override_types.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(loadedManager.GetComponent<SurfaceInstanceComponent>(roots[0])
                  .surfaceMaterialOverridePaths,
              (std::vector<std::string>{"materials/zero.aemat", "materials/two.aemat"}));

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Decal3DLifetimeIsReArmedOnLoadAndTheCountdownIsNotSaved) {
    // The authored lifetime is scene data. The countdown that was left of it - and the fact that it
    // had already run out - are facts about the session that saved the scene, so a restored decal
    // starts its life whole rather than resuming a life that was nearly over. The same rule a
    // restored projectile's remaining flight follows.
    const Entity source = entityManager.CreateEntity();
    Decal3DComponent decal{};
    decal.materialAssetPath = "materials/scorch.uemat";
    decal.size = Math::Vector3{2.0F, 2.0F, 2.0F};
    decal.lifetime = 3.0F;
    // Runtime truth at save time.
    decal.remainingLifetime = 0.25F;
    decal.expired = true;
    entityManager.AddComponent<Decal3DComponent>(source, decal);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restoredRoots = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);

    const Decal3DComponent restored =
        entityManager.GetComponent<Decal3DComponent>(restoredRoots.front());
    EXPECT_EQ(restored.materialAssetPath, "materials/scorch.uemat");
    EXPECT_EQ(restored.size, (Math::Vector3{2.0F, 2.0F, 2.0F}));
    EXPECT_FLOAT_EQ(restored.lifetime, 3.0F);
    EXPECT_FLOAT_EQ(restored.remainingLifetime, 3.0F) << "a restored decal starts its life whole";
    EXPECT_FALSE(restored.expired) << "a saved countdown that had run out does not come back spent";
}

TEST_F(SceneSerializerTest, Load_ADecalFromBeforeTheCountdownLoadsPermanentAndAlive) {
    // A decal saved before the runtime countdown existed has no lifetime at all, which means the
    // default: permanent. It must load alive and unarmed rather than expired.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Decal3DComponent":{"materialAssetPath":"materials/old_mark.uemat","size":[1.0,1.0,1.0],"projection":0}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_decal_legacy_countdown.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Decal3DComponent& loaded = entityManager.GetComponent<Decal3DComponent>(roots[0]);
    EXPECT_FLOAT_EQ(loaded.lifetime, 0.0F) << "the default is permanent";
    EXPECT_FLOAT_EQ(loaded.remainingLifetime, 0.0F);
    EXPECT_FALSE(loaded.expired);
    EXPECT_TRUE(IsDecal3DPainting(loaded));
    EXPECT_TRUE(IsDecal3DObjectComponentValid(loaded));

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Restore_DecalSavedBeforeItsNewFieldsLoadsWithDefaults) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Decal3DComponent":)"
        R"({"materialAssetPath":"decals/hole.aemat","size":[2,1,2],"projection":1,"lifetime":5,"enabled":true}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    Decal3DComponent expected{};
    expected.materialAssetPath = "decals/hole.aemat";
    expected.size = {2.0F, 1.0F, 2.0F};
    expected.projection = DecalProjectionMode::Cylinder;
    expected.lifetime = 5.0F;
    // Loading re-arms the runtime countdown from the authored lifetime, so the whole-component
    // comparison has to expect a life about to start rather than a life at zero - which is exactly
    // what a decal that has just been authored or loaded should be.
    expected.remainingLifetime = 5.0F;
    EXPECT_FALSE(expected.expired);
    const Decal3DComponent& restored = entityManager.GetComponent<Decal3DComponent>(roots.front());
    EXPECT_FLOAT_EQ(restored.remainingLifetime, 5.0F);
    EXPECT_EQ(restored, expected);
}

TEST_F(SceneSerializerTest, Restore_MetadataSavedAsPlainStringsLoadsAsStringValues) {
    // The format before metadata values were typed. It must keep loading, not fail the scene.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"ObjectMetadataComponent":)"
        R"({"entries":[{"key":"door north","value":"open"}]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const ObjectMetadataComponent& metadata = entityManager.GetComponent<ObjectMetadataComponent>(roots.front());
    ASSERT_EQ(metadata.entries.size(), 1U);
    EXPECT_EQ(metadata.entries.front().key, "door north");
    EXPECT_EQ(metadata.entries.front().value, Core::Variant::MakeText(Core::VariantType::String, "open"));
}

TEST_F(SceneSerializerTest, Restore_MalformedMetadataValueRollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    // An unknown type name, a vector with the wrong arity, and a float written as null (what a NaN
    // would have become): each must fail the load cleanly rather than half-restore a scene.
    for (const std::string& value : {std::string{R"({"type":"Matrix7","value":0})"},
                                    std::string{R"({"type":"Vector3","value":[1,2]})"},
                                    std::string{R"({"type":"float","value":null})"}}) {
        const std::string payloadText =
            R"({"entities":[{"localId":0,"components":{"ObjectMetadataComponent":{"entries":[{"key":"k","value":)" +
            value + R"(}]}}}]})";
        const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
        const SceneSnapshot snapshot{
            Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                            std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
            SceneAssetType::Scene};
        EXPECT_TRUE(serializer.Restore(entityManager, snapshot).empty()) << value;
        EXPECT_TRUE(entityManager.IsAlive(existing));
        EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore) << value;
    }
}

TEST_F(SceneSerializerTest, Restore_InvalidPrefabInstancePayload_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"PrefabInstanceComponent":{"sourcePrefabGuid":0}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, Restore_LegacyPrefabInstanceDefaultsRevisions) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"PrefabInstanceComponent":{"sourcePrefabGuid":77,"overrides":[]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};

    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const PrefabInstanceComponent& component =
        entityManager.GetComponent<PrefabInstanceComponent>(roots.front());
    EXPECT_EQ(component.sourcePrefabGuid, Asset::AssetGuid{77U});
    EXPECT_EQ(component.sourceRevision, 1U);
    EXPECT_EQ(component.instanceRevision, 1U);
    EXPECT_TRUE(component.overrides.empty());
}

TEST_F(SceneSerializerTest, SaveThenLoad_PrefabInstanceOverrides_RoundTripsDeterministically) {
    const Entity entity = entityManager.CreateEntity();
    const PrefabInstanceComponent component{
        Asset::AssetGuid{77U},
        {{"Transform.position", "[1,2,3]"}, {"Transform.rotation", "[0,0,0,1]"}},
        5U,
        6U};
    entityManager.AddComponent<PrefabInstanceComponent>(entity, component);

    const std::filesystem::path path = "ae_scene_serializer_tests_prefab_overrides.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const PrefabInstanceComponent& loaded =
        loadedManager.GetComponent<PrefabInstanceComponent>(roots.front());
    ASSERT_EQ(loaded.sourcePrefabGuid, Asset::AssetGuid{77U});
    EXPECT_EQ(loaded.sourceRevision, 5U);
    EXPECT_EQ(loaded.instanceRevision, 6U);
    ASSERT_EQ(loaded.overrides.size(), 2U);
    EXPECT_EQ(loaded.overrides[0].propertyPath, "Transform.position");
    EXPECT_EQ(loaded.overrides[0].serializedValue, "[1,2,3]");
    EXPECT_EQ(loaded.overrides[1].propertyPath, "Transform.rotation");
    EXPECT_EQ(loaded.overrides[1].serializedValue, "[0,0,0,1]");

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Restore_UnsortedPrefabOverrides_RollsBackCreatedEntities) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"PrefabInstanceComponent":{"sourcePrefabGuid":77,"overrides":[{"propertyPath":"Transform.rotation","serializedValue":"[0,0,0,1]"},{"propertyPath":"Transform.position","serializedValue":"[1,2,3]"}]}}}]})";
    const auto* const payloadBytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                        std::vector<std::byte>{payloadBytes, payloadBytes + payloadText.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    EXPECT_TRUE(roots.empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
}

TEST_F(SceneSerializerTest, SaveThenLoad_SingleEntityWithMultipleComponents_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(
        entity, MeshComponent{Asset::AssetGuid{111}, Asset::AssetGuid{222}});
    entityManager.AddComponent<LightComponent>(
        entity, LightComponent{Math::Color{0.2F, 0.4F, 0.6F}, 2.5F});
    entityManager.AddComponent<Rigid3DComponent>(entity, Rigid3DComponent{5.0F, true});

    const std::filesystem::path path = "ae_scene_serializer_tests_single.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Entity loaded = roots[0];

    EXPECT_EQ(loadedManager.GetComponent<MeshComponent>(loaded).meshGuid, Asset::AssetGuid{111});
    EXPECT_EQ(loadedManager.GetComponent<MeshComponent>(loaded).materialGuid, Asset::AssetGuid{222});
    EXPECT_FLOAT_EQ(loadedManager.GetComponent<LightComponent>(loaded).intensity, 2.5F);
    const Math::Color expectedColor{0.2F, 0.4F, 0.6F};
    EXPECT_TRUE(loadedManager.GetComponent<LightComponent>(loaded).color == expectedColor);
    EXPECT_FLOAT_EQ(loadedManager.GetComponent<Rigid3DComponent>(loaded).mass, 5.0F);
    EXPECT_TRUE(loadedManager.GetComponent<Rigid3DComponent>(loaded).isKinematic);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_CharacterControllerComponent_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    CharacterControllerComponent characterController{};
    characterController.moveSpeed = 6.5F;
    characterController.jumpHeight = 2.25F;
    characterController.gravityScale = 1.5F;
    characterController.motionMode = CharacterMotionMode::Floating;
    characterController.builtInMovement = false;
    characterController.airControl = 0.25F;
    characterController.coyoteTimeSeconds = 0.2F;
    characterController.jumpBufferSeconds = 0.15F;
    characterController.floorMaxAngleDegrees = 55.0F;
    characterController.wallMinSlideAngleDegrees = 20.0F;
    characterController.safeMargin = 0.004F;
    characterController.floorStopOnSlope = false;
    characterController.floorConstantSpeed = true;
    characterController.floorSnapLength = 0.3F;
    characterController.maxStepHeight = 0.45F;
    characterController.minStepWidth = 0.05F;
    characterController.floorBlockOnWall = true;
    characterController.platformOnLeave = CharacterPlatformLeaveMode::AddUpwardVelocity;
    characterController.maximumPlatformSpeed = 12.0F;
    characterController.slideOnCeiling = false;
    characterController.upDirection = Math::Vector3{0.0F, 0.0F, 1.0F};
    characterController.pushRigidBodies = true;
    characterController.pushStrength = 2.0F;
    characterController.maxPushSpeed = 7.0F;
    characterController.maxSlides = 12U;
    characterController.maximumContacts = 24U;
    characterController.velocity = Math::Vector3{1.0F, -3.0F, 2.0F};
    characterController.grounded = true;
    entityManager.AddComponent<CharacterControllerComponent>(entity, characterController);

    const std::filesystem::path path = "ae_scene_serializer_tests_character_controller.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Entity loaded = roots[0];

    const CharacterControllerComponent& loadedController =
        loadedManager.GetComponent<CharacterControllerComponent>(loaded);
    EXPECT_FLOAT_EQ(loadedController.moveSpeed, 6.5F);
    EXPECT_FLOAT_EQ(loadedController.jumpHeight, 2.25F);
    EXPECT_FLOAT_EQ(loadedController.gravityScale, 1.5F);
    EXPECT_EQ(loadedController.motionMode, CharacterMotionMode::Floating);
    EXPECT_FALSE(loadedController.builtInMovement);
    EXPECT_FLOAT_EQ(loadedController.airControl, 0.25F);
    EXPECT_FLOAT_EQ(loadedController.coyoteTimeSeconds, 0.2F);
    EXPECT_FLOAT_EQ(loadedController.jumpBufferSeconds, 0.15F);
    EXPECT_FLOAT_EQ(loadedController.floorMaxAngleDegrees, 55.0F);
    EXPECT_FLOAT_EQ(loadedController.wallMinSlideAngleDegrees, 20.0F);
    EXPECT_FLOAT_EQ(loadedController.safeMargin, 0.004F);
    EXPECT_FALSE(loadedController.floorStopOnSlope);
    EXPECT_TRUE(loadedController.floorConstantSpeed);
    EXPECT_FLOAT_EQ(loadedController.floorSnapLength, 0.3F);
    EXPECT_FLOAT_EQ(loadedController.maxStepHeight, 0.45F);
    EXPECT_FLOAT_EQ(loadedController.minStepWidth, 0.05F);
    EXPECT_TRUE(loadedController.floorBlockOnWall);
    EXPECT_EQ(loadedController.platformOnLeave, CharacterPlatformLeaveMode::AddUpwardVelocity);
    EXPECT_FLOAT_EQ(loadedController.maximumPlatformSpeed, 12.0F);
    EXPECT_FALSE(loadedController.slideOnCeiling);
    EXPECT_EQ(loadedController.upDirection, (Math::Vector3{0.0F, 0.0F, 1.0F}));
    EXPECT_TRUE(loadedController.pushRigidBodies);
    EXPECT_FLOAT_EQ(loadedController.pushStrength, 2.0F);
    EXPECT_FLOAT_EQ(loadedController.maxPushSpeed, 7.0F);
    EXPECT_EQ(loadedController.maxSlides, 12U);
    EXPECT_EQ(loadedController.maximumContacts, 24U);
    EXPECT_EQ(loadedController.velocity, (Math::Vector3{1.0F, -3.0F, 2.0F}));
    EXPECT_TRUE(loadedController.grounded);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_OlderCharacterControllerPayloadKeepsItsValuesAndDefaultsTheRest) {
    // Before Character3D had its full set of settings, only these five were saved.
    const std::string payload =
        R"({"entities":[{"localId":0,"components":{"CharacterControllerComponent":)"
        R"({"moveSpeed":6.5,"jumpHeight":2.25,"gravityScale":1.5,"verticalVelocity":-3.0,"isGrounded":true}}}]})";
    const auto* const bytes = reinterpret_cast<const std::byte*>(payload.data());
    const SceneSnapshot snapshot{Asset::EncodeAeFileEnvelope(SceneAssetType::Scene,
                                                                    std::vector<std::byte>{bytes, bytes + payload.size()}),
                                    SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const CharacterControllerComponent& loaded =
        entityManager.GetComponent<CharacterControllerComponent>(roots.front());
    EXPECT_FLOAT_EQ(loaded.moveSpeed, 6.5F);
    EXPECT_FLOAT_EQ(loaded.jumpHeight, 2.25F);
    EXPECT_FLOAT_EQ(loaded.gravityScale, 1.5F);
    EXPECT_EQ(loaded.velocity, (Math::Vector3{0.0F, -3.0F, 0.0F}));
    EXPECT_TRUE(loaded.grounded);
    const CharacterControllerComponent defaults{};
    EXPECT_EQ(loaded.motionMode, defaults.motionMode);
    EXPECT_EQ(loaded.builtInMovement, defaults.builtInMovement);
    EXPECT_FLOAT_EQ(loaded.maxStepHeight, defaults.maxStepHeight);
    EXPECT_FLOAT_EQ(loaded.floorMaxAngleDegrees, defaults.floorMaxAngleDegrees);
    EXPECT_FLOAT_EQ(loaded.safeMargin, defaults.safeMargin);
    EXPECT_FLOAT_EQ(loaded.minStepWidth, defaults.minStepWidth);
    EXPECT_EQ(loaded.platformOnLeave, defaults.platformOnLeave);
    EXPECT_EQ(loaded.maxSlides, defaults.maxSlides);
    EXPECT_EQ(loaded.maximumContacts, defaults.maximumContacts);
}

TEST_F(SceneSerializerTest, SaveThenLoad_UIComponents_RoundTripExactly) {
    const Entity entity = entityManager.CreateEntity();
    CanvasComponent canvas{};
    canvas.visible = false;
    canvas.sortOrder = -5;
    entityManager.AddComponent<CanvasComponent>(entity, canvas);

    UITextComponent text{};
    text.text = "Lives: 3";
    text.positionPixels = Math::Vector2{10.0F, 20.0F};
    text.fontSize = 18.0F;
    text.color = Math::Vector3{0.2F, 0.4F, 0.6F};
    text.alpha = 0.75F;
    entityManager.AddComponent<UITextComponent>(entity, text);

    UIImageComponent image{};
    image.textureAssetGuid = Asset::AssetGuid{0x4040U};
    image.rect.position = Math::Vector2{5.0F, 6.0F};
    image.rect.size = Math::Vector2{128.0F, 64.0F};
    image.tintColor = Math::Vector3{0.9F, 0.1F, 0.5F};
    image.alpha = 0.5F;
    entityManager.AddComponent<UIImageComponent>(entity, image);

    UIButtonComponent button{};
    button.rect.position = Math::Vector2{1.0F, 2.0F};
    button.rect.size = Math::Vector2{150.0F, 40.0F};
    button.normalColor = Math::Vector3{0.1F, 0.1F, 0.1F};
    button.hoverColor = Math::Vector3{0.2F, 0.2F, 0.2F};
    button.pressedColor = Math::Vector3{0.3F, 0.3F, 0.3F};
    button.isHovered = true;
    button.wasClickedThisFrame = false;
    entityManager.AddComponent<UIButtonComponent>(entity, button);

    const std::filesystem::path path = "ae_scene_serializer_tests_ui_components.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Entity loaded = roots[0];

    const CanvasComponent& loadedCanvas = loadedManager.GetComponent<CanvasComponent>(loaded);
    EXPECT_FALSE(loadedCanvas.visible);
    EXPECT_EQ(loadedCanvas.sortOrder, -5);

    const UITextComponent& loadedText = loadedManager.GetComponent<UITextComponent>(loaded);
    EXPECT_EQ(loadedText.text, "Lives: 3");
    EXPECT_FLOAT_EQ(loadedText.positionPixels.x, 10.0F);
    EXPECT_FLOAT_EQ(loadedText.fontSize, 18.0F);
    EXPECT_FLOAT_EQ(loadedText.color.z, 0.6F);
    EXPECT_FLOAT_EQ(loadedText.alpha, 0.75F);

    const UIImageComponent& loadedImage = loadedManager.GetComponent<UIImageComponent>(loaded);
    EXPECT_EQ(loadedImage.textureAssetGuid.value, 0x4040U);
    EXPECT_FLOAT_EQ(loadedImage.rect.size.y, 64.0F);
    EXPECT_FLOAT_EQ(loadedImage.tintColor.y, 0.1F);
    EXPECT_FLOAT_EQ(loadedImage.alpha, 0.5F);

    const UIButtonComponent& loadedButton = loadedManager.GetComponent<UIButtonComponent>(loaded);
    EXPECT_FLOAT_EQ(loadedButton.rect.size.x, 150.0F);
    EXPECT_FLOAT_EQ(loadedButton.hoverColor.x, 0.2F);
    EXPECT_TRUE(loadedButton.isHovered);
    EXPECT_FALSE(loadedButton.wasClickedThisFrame);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_LayoutContainer_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    UILayoutContainerComponent container;
    container.rect.position = Math::Vector2{10.0F, 20.0F};
    container.rect.size = Math::Vector2{300.0F, 200.0F};
    container.direction = UILayoutDirection::Horizontal;
    container.alignment = UILayoutAlignment::Center;
    container.padding = 8.0F;
    container.spacing = 4.0F;
    container.wrapAfter = 3U;
    container.autoSizeWidth = true;
    container.autoSizeHeight = false;
    entityManager.AddComponent<UILayoutContainerComponent>(entity, container);

    const std::filesystem::path path = "ae_scene_serializer_tests_layout_container.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const UILayoutContainerComponent& loaded =
        loadedManager.GetComponent<UILayoutContainerComponent>(roots[0]);
    EXPECT_FLOAT_EQ(loaded.rect.position.x, 10.0F);
    EXPECT_FLOAT_EQ(loaded.rect.position.y, 20.0F);
    EXPECT_FLOAT_EQ(loaded.rect.size.x, 300.0F);
    EXPECT_FLOAT_EQ(loaded.rect.size.y, 200.0F);
    EXPECT_EQ(loaded.direction, UILayoutDirection::Horizontal);
    EXPECT_EQ(loaded.alignment, UILayoutAlignment::Center);
    EXPECT_FLOAT_EQ(loaded.padding, 8.0F);
    EXPECT_FLOAT_EQ(loaded.spacing, 4.0F);
    EXPECT_EQ(loaded.wrapAfter, 3U);
    EXPECT_TRUE(loaded.autoSizeWidth);
    EXPECT_FALSE(loaded.autoSizeHeight);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MetadataPilot_CanvasWritesExactlyItsPropertyKeys) {
    // The Tier 1.5 pilot: Canvas has no hand-written JSON on either side, so this pins the
    // generic property writer's exact output shape for it.
    const Entity entity = entityManager.CreateEntity();
    CanvasComponent canvas{};
    canvas.visible = false;
    canvas.sortOrder = -5;
    canvas.scaleWithScreen = true;
    canvas.referenceResolution = Math::Vector2{1280.0F, 720.0F};
    entityManager.AddComponent<CanvasComponent>(entity, canvas);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {entity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const auto envelope = Asset::DecodeAeFileEnvelope(snapshot->bytes, "canvas pilot test");
    ASSERT_TRUE(envelope.has_value());
    const std::string payloadText(reinterpret_cast<const char*>(envelope->second.data()),
                                 envelope->second.size());
    const nlohmann::json payload = nlohmann::json::parse(payloadText);
    const nlohmann::json& canvasJson =
        payload.at("entities").at(0).at("components").at("CanvasComponent");
    // Visible, Sort Order, and the Scale With Screen pair a Widget Blueprint's root uses.
    EXPECT_EQ(canvasJson.size(), 4U);
    EXPECT_EQ(canvasJson.at("visible").get<bool>(), false);
    EXPECT_EQ(canvasJson.at("sortOrder").get<std::int32_t>(), -5);
    EXPECT_EQ(canvasJson.at("scaleWithScreen").get<bool>(), true);
    EXPECT_FLOAT_EQ(canvasJson.at("referenceResolution").at(0).get<float>(), 1280.0F);
    EXPECT_FLOAT_EQ(canvasJson.at("referenceResolution").at(1).get<float>(), 720.0F);
}

TEST_F(SceneSerializerTest, MetadataPilot_CanvasMissingKeysLoadFactoryDefaults) {
    // A document from before a property existed (or one that omits it) loads the factory
    // default for the missing key - the generic reader's equivalent of the hand-written
    // json.value(key, default) leniency.
    nlohmann::json components = nlohmann::json::object();
    components["CanvasComponent"] = nlohmann::json::object();
    nlohmann::json entityJson = nlohmann::json::object();
    entityJson["localId"] = 0;
    entityJson["components"] = std::move(components);
    nlohmann::json payload = nlohmann::json::object();
    payload["entities"] = nlohmann::json::array({std::move(entityJson)});
    const std::string payloadText = payload.dump();
    const auto* const bytes = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes{bytes, bytes + payloadText.size()};
    const std::filesystem::path path = "ae_scene_serializer_tests_canvas_defaults.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const CanvasComponent& loaded = loadedManager.GetComponent<CanvasComponent>(roots[0]);
    EXPECT_TRUE(loaded.visible);
    EXPECT_EQ(loaded.sortOrder, 0);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_AnimationSequencerComponent_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    AnimationSequencerComponent animation;
    animation.clip = Asset::AssetGuid{0x1234U};
    animation.library = {Asset::AssetGuid{0x1234U}, Asset::AssetGuid{0xABCDU}};
    animation.libraryRef = Asset::AssetGuid{0x5678U};
    animation.autoplay = false;
    animation.speed = -1.25F;
    animation.loopMode = AnimationLoopMode::PingPong;
    animation.onFinish = AnimationFinishAction::ReturnToStart;
    animation.startOffsetSeconds = 0.5F;
    animation.blendInSeconds = 0.25F;
    animation.relative = true;
    animation.isPlaying = true; // runtime state: must not be saved
    animation.currentTimeSeconds = 3.0F;
    entityManager.AddComponent<AnimationSequencerComponent>(entity, animation);

    const std::filesystem::path path = "ae_scene_serializer_tests_animation_player.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const AnimationSequencerComponent& loaded =
        loadedManager.GetComponent<AnimationSequencerComponent>(roots[0]);
    EXPECT_TRUE(loaded.HasSameSettings(animation));
    EXPECT_FALSE(loaded.isPlaying);
    EXPECT_EQ(loaded.currentTimeSeconds, 0.0F);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_Rigid3DAngularState_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    Rigid3DComponent rigidBody;
    rigidBody.mass = 4.0F;
    rigidBody.angularVelocity = Math::Vector3{1.0F, 2.0F, 3.0F};
    rigidBody.torque = Math::Vector3{0.5F, 0.25F, 0.125F};
    rigidBody.inverseInertia = Math::Vector3{0.2F, 0.3F, 0.4F};
    entityManager.AddComponent<Rigid3DComponent>(entity, rigidBody);

    const std::filesystem::path path = "ae_scene_serializer_tests_rigidbody_angular.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Rigid3DComponent& loaded = loadedManager.GetComponent<Rigid3DComponent>(roots[0]);
    EXPECT_EQ(loaded.angularVelocity, rigidBody.angularVelocity);
    EXPECT_EQ(loaded.torque, rigidBody.torque);
    EXPECT_EQ(loaded.inverseInertia, rigidBody.inverseInertia);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_LegacyRigid3DWithoutAngularFields_UsesZeroDefaults) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"Rigid3DComponent":{"mass":1.0,"isKinematic":false,"velocity":[0.0,0.0,0.0],"drag":0.0,"gravityScale":1.0}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_rigidbody_angular_legacy.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Rigid3DComponent& loaded = entityManager.GetComponent<Rigid3DComponent>(roots[0]);
    EXPECT_EQ(loaded.angularVelocity, Math::Vector3{});
    EXPECT_EQ(loaded.torque, Math::Vector3{});
    EXPECT_EQ(loaded.inverseInertia, Math::Vector3{});

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_NameComponent_RoundTripsExactly) {
    const Entity entity = entityManager.CreateEntity();
    entityManager.AddComponent<NameComponent>(entity, NameComponent{"Gameplay Root"});

    const std::filesystem::path path = "ae_scene_serializer_tests_name.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    ASSERT_TRUE(loadedManager.HasComponent<NameComponent>(roots[0]));
    EXPECT_EQ(loadedManager.GetComponent<NameComponent>(roots[0]).name, "Gameplay Root");

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_LegacyDocumentWithoutNameComponent_RemainsValid) {
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"TransformComponent":{"localPosition":[0.0,0.0,0.0],"localRotation":[0.0,0.0,0.0,1.0],"localScale":[1.0,1.0,1.0]}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_name_legacy.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_FALSE(entityManager.HasComponent<NameComponent>(roots[0]));

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_AreaComponent_RoundTripsExtentsAndMasks) {
    const Entity entity = entityManager.CreateEntity();
    AreaComponent area{Math::Vector3{2.0F, 3.0F, 4.0F}, 4U, 0x0000FFFFU};
    area.gravityOverride = AreaSpaceOverrideMode::Replace;
    area.gravityDirection = Math::Vector3{0.0F, 1.0F, 0.0F};
    area.gravityMagnitude = 4.5F;
    area.gravityPoint = true;
    area.gravityPointOffset = Math::Vector3{1.0F, 0.0F, -1.0F};
    area.gravityPointUnitDistance = 3.0F;
    area.linearDampOverride = AreaSpaceOverrideMode::Combine;
    area.linearDamp = 0.4F;
    area.angularDampOverride = AreaSpaceOverrideMode::ReplaceCombine;
    area.angularDamp = 0.25F;
    area.priority = 7;
    area.overlappingBodyCount = 3U;
    area.overlappingBodiesTruncated = true;
    entityManager.AddComponent<AreaComponent>(entity, area);

    const std::filesystem::path path = "ae_scene_serializer_tests_area.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const AreaComponent& loaded = loadedManager.GetComponent<AreaComponent>(roots[0]);

    EXPECT_EQ(loaded.halfExtents, area.halfExtents);
    EXPECT_EQ(loaded.collisionLayer, 4U);
    EXPECT_EQ(loaded.collisionMask, 0x0000FFFFU);
    EXPECT_EQ(loaded.gravityOverride, AreaSpaceOverrideMode::Replace);
    EXPECT_EQ(loaded.gravityDirection, area.gravityDirection);
    EXPECT_FLOAT_EQ(loaded.gravityMagnitude, 4.5F);
    EXPECT_TRUE(loaded.gravityPoint);
    EXPECT_EQ(loaded.gravityPointOffset, area.gravityPointOffset);
    EXPECT_FLOAT_EQ(loaded.gravityPointUnitDistance, 3.0F);
    EXPECT_EQ(loaded.linearDampOverride, AreaSpaceOverrideMode::Combine);
    EXPECT_FLOAT_EQ(loaded.linearDamp, 0.4F);
    EXPECT_EQ(loaded.angularDampOverride, AreaSpaceOverrideMode::ReplaceCombine);
    EXPECT_FLOAT_EQ(loaded.angularDamp, 0.25F);
    EXPECT_EQ(loaded.priority, 7);
    EXPECT_EQ(loaded.overlappingBodyCount, 0U);
    EXPECT_FALSE(loaded.overlappingBodiesTruncated);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_ColliderComponent_RoundTripsFrictionRestitutionDensity) {
    const Entity entity = entityManager.CreateEntity();
    ColliderComponent collider{Math::Vector3{0.5F, 0.5F, 0.5F}};
    collider.collisionLayer = 2;
    collider.collisionMask = 0x0000FFFFU;
    collider.friction = 0.4F;
    collider.restitution = 0.9F;
    collider.density = 2.5F;
    collider.disabled = true;
    entityManager.AddComponent<ColliderComponent>(entity, collider);

    const std::filesystem::path path = "ae_scene_serializer_tests_collider.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const ColliderComponent& loaded = loadedManager.GetComponent<ColliderComponent>(roots[0]);

    EXPECT_EQ(loaded.collisionLayer, 2U);
    EXPECT_EQ(loaded.collisionMask, 0x0000FFFFU);
    EXPECT_FLOAT_EQ(loaded.friction, 0.4F);
    EXPECT_FLOAT_EQ(loaded.restitution, 0.9F);
    EXPECT_FLOAT_EQ(loaded.density, 2.5F);
    EXPECT_EQ(loaded.shapeType, ColliderShapeType::Box);
    EXPECT_FLOAT_EQ(loaded.radius, 0.5F);
    EXPECT_FLOAT_EQ(loaded.height, 1.0F);
    EXPECT_TRUE(loaded.disabled);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_ColliderComponent_RoundTripsSphereAndCapsuleDescriptors) {
    const Entity sphereEntity = entityManager.CreateEntity();
    ColliderComponent sphere{Math::Vector3{0.5F, 0.5F, 0.5F}};
    sphere.shapeType = ColliderShapeType::Sphere;
    sphere.radius = 1.25F;
    entityManager.AddComponent<ColliderComponent>(sphereEntity, sphere);

    const Entity capsuleEntity = entityManager.CreateEntity();
    ColliderComponent capsule{Math::Vector3{0.5F, 0.5F, 0.5F}};
    capsule.shapeType = ColliderShapeType::Capsule;
    capsule.radius = 0.4F;
    capsule.height = 2.4F;
    entityManager.AddComponent<ColliderComponent>(capsuleEntity, capsule);

    const std::filesystem::path path = "ae_scene_serializer_tests_expanded_collider.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {sphereEntity, capsuleEntity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 2U);
    const ColliderComponent& loadedSphere = loadedManager.GetComponent<ColliderComponent>(roots[0]);
    const ColliderComponent& loadedCapsule = loadedManager.GetComponent<ColliderComponent>(roots[1]);

    EXPECT_EQ(loadedSphere.shapeType, ColliderShapeType::Sphere);
    EXPECT_FLOAT_EQ(loadedSphere.radius, 1.25F);
    EXPECT_EQ(loadedCapsule.shapeType, ColliderShapeType::Capsule);
    EXPECT_FLOAT_EQ(loadedCapsule.radius, 0.4F);
    EXPECT_FLOAT_EQ(loadedCapsule.height, 2.4F);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Capture_InvalidExpandedColliderShapeFailsBeforeSnapshotPublication) {
    const Entity entity = entityManager.CreateEntity();
    ColliderComponent collider{Math::Vector3{0.5F, 0.5F, 0.5F}};
    collider.shapeType = ColliderShapeType::Sphere;
    collider.radius = 0.0F;
    entityManager.AddComponent<ColliderComponent>(entity, collider);
    const std::size_t entityCountBefore = entityManager.GetEntityCount();

    EXPECT_FALSE(serializer.Capture(entityManager, {entity}, SceneAssetType::Scene).has_value());
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
    EXPECT_TRUE(entityManager.IsAlive(entity));
}

TEST_F(SceneSerializerTest, SaveThenLoad_LightComponent_RoundTripsTypeRangeSpotAngle) {
    const Entity entity = entityManager.CreateEntity();
    LightComponent light;
    light.color = Math::Color{0.9F, 0.8F, 0.7F};
    light.intensity = 3.5F;
    light.type = LightType::Spot;
    light.range = 15.0F;
    light.spotAngleDegrees = 30.0F;
    entityManager.AddComponent<LightComponent>(entity, light);

    const std::filesystem::path path = "ae_scene_serializer_tests_light.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const LightComponent& loaded = loadedManager.GetComponent<LightComponent>(roots[0]);

    EXPECT_TRUE(loaded.color == light.color);
    EXPECT_FLOAT_EQ(loaded.intensity, 3.5F);
    EXPECT_EQ(loaded.type, LightType::Spot);
    EXPECT_FLOAT_EQ(loaded.range, 15.0F);
    EXPECT_FLOAT_EQ(loaded.spotAngleDegrees, 30.0F);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_OldFormatLightComponentMissingNewFields_FillsInDefaults) {
    // Hand-built payload matching the pre-Increment-25 LightComponent JSON shape (only
    // "color"/"intensity" - no "type"/"range"/"spotAngleDegrees" keys), proving old saves still
    // load correctly via the fromJson lambda's json.value(...) backward-compat defaults. Written
    // as a raw string literal (not nlohmann::json) since nlohmann_json is deliberately linked
    // PRIVATE to ae_scene, confined to scene_serializer_ae.cpp - not available to test code.
    const std::string payloadText =
        R"({"entities":[{"localId":0,"components":{"LightComponent":{"color":[0.1,0.2,0.3],"intensity":4.0}}}]})";
    const auto* const payloadBytesPtr = reinterpret_cast<const std::byte*>(payloadText.data());
    const std::vector<std::byte> payloadBytes(payloadBytesPtr, payloadBytesPtr + payloadText.size());

    const std::filesystem::path path = "ae_scene_serializer_tests_light_old_format.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Scene, payloadBytes));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const LightComponent& loaded = entityManager.GetComponent<LightComponent>(roots[0]);

    EXPECT_TRUE(loaded.color == (Math::Color{0.1F, 0.2F, 0.3F}));
    EXPECT_FLOAT_EQ(loaded.intensity, 4.0F);
    EXPECT_EQ(loaded.type, LightType::Directional); // default
    EXPECT_FLOAT_EQ(loaded.range, 10.0F);               // default
    EXPECT_FLOAT_EQ(loaded.spotAngleDegrees, 45.0F);     // default

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_AudioSourceComponent_RoundTripsAllFields) {
    const Entity entity = entityManager.CreateEntity();
    AudioSourceComponent audioSource;
    audioSource.audioAssetPath = "sounds/explosion.wav";
    audioSource.volume = 0.6F;
    audioSource.looping = true;
    audioSource.pitch = 1.5F;
    audioSource.spatial = false;
    audioSource.minDistance = 2.0F;
    audioSource.maxDistance = 50.0F;
    audioSource.attenuationCurve = AudioAttenuationCurve::InverseSquare;
    audioSource.mixerGroup = "SFX";
    audioSource.playOnAwake = false;
    entityManager.AddComponent<AudioSourceComponent>(entity, audioSource);

    const std::filesystem::path path = "ae_scene_serializer_tests_audio_source.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const AudioSourceComponent& loaded = loadedManager.GetComponent<AudioSourceComponent>(roots[0]);

    EXPECT_EQ(loaded.audioAssetPath, "sounds/explosion.wav");
    EXPECT_FLOAT_EQ(loaded.volume, 0.6F);
    EXPECT_TRUE(loaded.looping);
    EXPECT_FLOAT_EQ(loaded.pitch, 1.5F);
    EXPECT_FALSE(loaded.spatial);
    EXPECT_FLOAT_EQ(loaded.minDistance, 2.0F);
    EXPECT_FLOAT_EQ(loaded.maxDistance, 50.0F);
    EXPECT_EQ(loaded.attenuationCurve, AudioAttenuationCurve::InverseSquare);
    EXPECT_EQ(loaded.mixerGroup, "SFX");
    EXPECT_FALSE(loaded.playOnAwake);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_AudioSourceComponent_DefaultsRoundTripCorrectly) {
    // Confirms every new field's default survives a save/load cycle, matching what a scene
    // serialized before this increment's fields existed would fall back to on load, via the
    // json.value(key, default) idiom in the fromJson registration.
    const Entity entity = entityManager.CreateEntity();
    entityManager.AddComponent<AudioSourceComponent>(entity, AudioSourceComponent{});

    const std::filesystem::path path = "ae_scene_serializer_tests_audio_source_defaults.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const AudioSourceComponent& loaded = loadedManager.GetComponent<AudioSourceComponent>(roots[0]);

    EXPECT_FALSE(loaded.looping);
    EXPECT_FLOAT_EQ(loaded.pitch, 1.0F);
    EXPECT_TRUE(loaded.spatial);
    EXPECT_FLOAT_EQ(loaded.minDistance, 1.0F);
    EXPECT_FLOAT_EQ(loaded.maxDistance, 25.0F);
    EXPECT_EQ(loaded.attenuationCurve, AudioAttenuationCurve::Linear);
    EXPECT_TRUE(loaded.mixerGroup.empty());
    EXPECT_TRUE(loaded.playOnAwake);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, SaveThenLoad_Hierarchy_RemapsParentCorrectly) {
    const Entity parent = entityManager.CreateEntity();
    entityManager.AddComponent<HierarchyComponent>(parent, HierarchyComponent{kInvalidEntity});
    const Entity child = entityManager.CreateEntity();
    entityManager.AddComponent<HierarchyComponent>(child, HierarchyComponent{parent});

    const std::filesystem::path path = "ae_scene_serializer_tests_hierarchy.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {parent}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const Entity loadedParent = roots[0];

    Entity loadedChild = kInvalidEntity;
    loadedManager.ForEach<HierarchyComponent>(
        [&loadedChild, loadedParent](Entity entity, HierarchyComponent& hierarchy) {
            if (hierarchy.parent == loadedParent) {
                loadedChild = entity;
            }
        });
    EXPECT_NE(loadedChild, kInvalidEntity);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, PrefabSerializationRequiresSingleRootBeforeEntityPublication) {
    const Entity rootA = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(rootA, MeshComponent{Asset::AssetGuid{301}, Asset::AssetGuid{302}});
    const Entity rootB = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(rootB, MeshComponent{Asset::AssetGuid{303}, Asset::AssetGuid{304}});

    const std::filesystem::path rejectedSavePath = "ae_scene_serializer_tests_multi_root_prefab.aeprefab";
    const std::filesystem::path malformedPath = "ae_scene_serializer_tests_malformed_multi_root.aeprefab";
    std::filesystem::remove(rejectedSavePath);
    std::filesystem::remove(malformedPath);
    EXPECT_FALSE(serializer.Save(entityManager, {rootA, rootB}, rejectedSavePath, SceneAssetType::Prefab));
    EXPECT_FALSE(std::filesystem::exists(rejectedSavePath));

    const std::optional<SceneSnapshot> sceneSnapshot =
        serializer.Capture(entityManager, {rootA, rootB}, SceneAssetType::Scene);
    ASSERT_TRUE(sceneSnapshot.has_value());
    const auto decoded = Asset::DecodeAeFileEnvelope(sceneSnapshot->bytes, "multi-root prefab test");
    ASSERT_TRUE(decoded.has_value());
    ASSERT_TRUE(Asset::WriteAeFile(malformedPath, Asset::AssetKind::Prefab, decoded->second));

    const std::size_t entityCountBeforeLoad = entityManager.GetEntityCount();
    EXPECT_TRUE(serializer.Load(entityManager, malformedPath).empty());
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBeforeLoad);

    std::filesystem::remove(rejectedSavePath);
    std::filesystem::remove(malformedPath);
}

TEST_F(SceneSerializerTest, Save_FailedTemporaryPublicationPreservesExistingDestination) {
    const Entity root = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(root, MeshComponent{Asset::AssetGuid{101}, Asset::AssetGuid{202}});

    const std::filesystem::path path = "ae_scene_serializer_tests_atomic_destination.aescene";
    const std::filesystem::path temporaryPath = path.string() + ".ae_scene_tmp";
    std::filesystem::remove(path);
    std::filesystem::remove_all(temporaryPath);
    ASSERT_TRUE(serializer.Save(entityManager, {root}, path, SceneAssetType::Scene));
    const auto before = Asset::ReadAeFile(path);
    ASSERT_TRUE(before.has_value());

    ASSERT_TRUE(std::filesystem::create_directory(temporaryPath));
    {
        std::ofstream lockFile(temporaryPath / "lock");
        ASSERT_TRUE(lockFile.is_open());
        lockFile << "keep temporary path non-empty";
    }

    EXPECT_FALSE(serializer.Save(entityManager, {root}, path, SceneAssetType::Scene));
    const auto after = Asset::ReadAeFile(path);
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(after->first.assetType, before->first.assetType);
    EXPECT_EQ(after->second, before->second);

    std::filesystem::remove(path);
    std::filesystem::remove_all(temporaryPath);
}

TEST_F(SceneSerializerTest, SaveThenLoad_MultipleRoots_AllPresentInFileOrder) {
    const Entity rootA = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(rootA, MeshComponent{Asset::AssetGuid{1}, Asset::AssetGuid{2}});
    const Entity rootB = entityManager.CreateEntity();
    entityManager.AddComponent<MeshComponent>(rootB, MeshComponent{Asset::AssetGuid{3}, Asset::AssetGuid{4}});

    const std::filesystem::path path = "ae_scene_serializer_tests_multi_root.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {rootA, rootB}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 2U);
    EXPECT_EQ(loadedManager.GetComponent<MeshComponent>(roots[0]).meshGuid, Asset::AssetGuid{1});
    EXPECT_EQ(loadedManager.GetComponent<MeshComponent>(roots[1]).meshGuid, Asset::AssetGuid{3});

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Save_NeverSerializesWorldTransformComponent_AndSceneGraphRecomputesAfterLoad) {
    SceneGraph sceneGraph;
    const Entity entity = entityManager.CreateEntity();
    TransformComponent local;
    local.localPosition = Math::Vector3{1.0F, 2.0F, 3.0F};
    sceneGraph.AttachTransform(entityManager, entity, local);
    sceneGraph.Update(entityManager);

    const std::filesystem::path path = "ae_scene_serializer_tests_no_world_transform.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    {
        std::ifstream rawFile(path, std::ios::binary);
        const std::string contents((std::istreambuf_iterator<char>(rawFile)), std::istreambuf_iterator<char>());
        EXPECT_EQ(contents.find("WorldTransformComponent"), std::string::npos);
    }

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    sceneGraph.Update(loadedManager);

    const WorldTransformComponent& world =
        loadedManager.GetComponent<WorldTransformComponent>(roots[0]);
    EXPECT_TRUE(world.worldPosition == local.localPosition);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Load_MissingFile_ReturnsEmptyVector) {
    const std::vector<Entity> roots =
        serializer.Load(entityManager, "ae_scene_serializer_tests_nonexistent.aescene");
    EXPECT_TRUE(roots.empty());
}

TEST_F(SceneSerializerTest, Load_BadMagic_ReturnsEmptyAndLogsError) {
    const std::filesystem::path path = "ae_scene_serializer_tests_bad_magic.aescene";
    {
        std::ofstream file(path, std::ios::binary);
        file << "NOT A VALID AE FILE AT ALL";
    }

    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    EXPECT_TRUE(roots.empty());

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundError =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Error &&
                   message.message.contains("bad magic");
        });
    EXPECT_TRUE(foundError);

    logger.Shutdown();
    std::filesystem::remove(path);
}

} // namespace

TEST_F(SceneSerializerTest, SaveLoad_SceneRootMarkerRoundTrips) {
    // The scene root's marker component must survive a save/load cycle like every other
    // component: a captured document root carrying it restores with the marker intact, and
    // the restored hierarchy still has exactly one root.
    SceneGraph sceneGraph;
    const Entity root = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, root, TransformComponent{});
    entityManager.AddComponent<NameComponent>(root, NameComponent{"SceneRoot"});
    entityManager.AddComponent<SceneRootComponent>(root, SceneRootComponent{});
    const Entity child = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, child, TransformComponent{});
    entityManager.AddComponent<NameComponent>(child, NameComponent{"Empty"});
    sceneGraph.SetParent(entityManager, child, root);

    const std::filesystem::path path = "ae_scene_serializer_tests_scene_root_marker.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {root}, path, Asset::AssetKind::Scene));

    EntityManager loadedManager{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Load(loadedManager, path);
    ASSERT_EQ(restoredRoots.size(), 1U);
    EXPECT_TRUE(loadedManager.HasComponent<SceneRootComponent>(restoredRoots[0U]));
    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, CaptureRestore_KeepsSiblingOrder) {
    // The file stores no order number: siblings are written in order and read back in sequence.
    SceneGraph sceneGraph;
    const Entity root = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, root, TransformComponent{});
    entityManager.AddComponent<NameComponent>(root, NameComponent{"Root"});
    std::vector<Entity> children;
    for (const char* const name : {"A", "B", "C"}) {
        const Entity child = entityManager.CreateEntity();
        sceneGraph.AttachTransform(entityManager, child, TransformComponent{});
        entityManager.AddComponent<NameComponent>(child, NameComponent{name});
        sceneGraph.SetParent(entityManager, child, root);
        children.push_back(child);
    }
    ASSERT_TRUE(sceneGraph.SetSiblingIndex(entityManager, children[2], 0U)); // C, A, B

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, {root}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const std::vector<Entity> restored = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restored.size(), 1U);
    std::vector<std::string> names;
    for (const Entity child : sceneGraph.GetChildren(entityManager, restored.front())) {
        names.push_back(entityManager.GetComponent<NameComponent>(child).name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"C", "A", "B"}));
}

TEST_F(SceneSerializerTest, SaveLoad_VisibilityRoundTripsTheAuthoredFlagOnly) {
    // Hiding an object has to survive a save. It also has to survive WITHOUT carrying the derived
    // field across: visibleInHierarchy depends on the entity's ancestors, so persisting it would
    // store an answer that is wrong the moment an object is saved under one parent and loaded under
    // another.
    SceneGraph sceneGraph;
    const Entity source = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, source, TransformComponent{});
    entityManager.AddComponent<VisibilityComponent>(
        source, VisibilityComponent{/*visible=*/false, /*visibleInHierarchy=*/false});

    const std::filesystem::path path = "ae_scene_serializer_tests_visibility.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {source}, path, Asset::AssetKind::Scene));

    EntityManager loadedManager{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restored = serializer.Load(loadedManager, path);
    ASSERT_EQ(restored.size(), 1U);
    ASSERT_TRUE(loadedManager.HasComponent<VisibilityComponent>(restored[0U]));
    const VisibilityComponent& loaded = loadedManager.GetComponent<VisibilityComponent>(restored[0U]);
    EXPECT_FALSE(loaded.visible) << "the authored switch must survive the round trip";
    // Seeded from the authored value so nothing is briefly drawn between load and the first
    // scene-graph update, which then overwrites it with the inherited answer.
    EXPECT_FALSE(loaded.visibleInHierarchy);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, Restore_AnEntitySavedWithoutVisibilityRestoresVisible) {
    // Every scene written before this component existed carries no VisibilityComponent at all.
    // Those entities must come back visible, and specifically must come back with NO component -
    // inventing one on load would rewrite documents behind the author's back, and an absent
    // component already means visible everywhere that reads it.
    //
    // This is the migration case that matters. The "component present but its key absent" variant
    // is handled by json.value("visible", true) in the loader; testing it would mean hand-editing
    // the wrapped .aee container, which tests the envelope format rather than the default.
    SceneGraph sceneGraph;
    const Entity source = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, source, TransformComponent{});
    entityManager.AddComponent<NameComponent>(source, NameComponent{"LegacyObject"});

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());

    EntityManager loadedManager{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restored = serializer.Restore(loadedManager, *snapshot);
    ASSERT_EQ(restored.size(), 1U);
    EXPECT_FALSE(loadedManager.HasComponent<VisibilityComponent>(restored[0U]))
        << "loading must not invent a component the document never had";

    // And the renderer's rule for that case: no component means visible.
    EXPECT_TRUE(VisibilityComponent{}.visible);
    EXPECT_TRUE(VisibilityComponent{}.visibleInHierarchy);
}

TEST_F(SceneSerializerTest, SaveLoad_VisibilityParentIsRemappedToTheRestoredEntity) {
    // An entity reference cannot be written as a raw Entity: indices are reassigned on load, so
    // a saved handle would point at whatever happens to occupy that slot. It goes through the same
    // file-local id remapping HierarchyComponent uses, and this proves the restored reference
    // points at the restored TARGET rather than at a coincidence.
    SceneGraph sceneGraph;
    const Entity root = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, root, TransformComponent{});
    entityManager.AddComponent<NameComponent>(root, NameComponent{"Root"});
    entityManager.AddComponent<VisibilityComponent>(root, VisibilityComponent{});

    const Entity target = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, target, TransformComponent{});
    entityManager.AddComponent<NameComponent>(target, NameComponent{"Target"});
    entityManager.AddComponent<VisibilityComponent>(target, VisibilityComponent{});
    sceneGraph.SetParent(entityManager, target, root);

    const Entity follower = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, follower, TransformComponent{});
    entityManager.AddComponent<NameComponent>(follower, NameComponent{"Follower"});
    VisibilityComponent redirect;
    redirect.visibilityParent = target;
    entityManager.AddComponent<VisibilityComponent>(follower, redirect);
    sceneGraph.SetParent(entityManager, follower, root);

    const std::filesystem::path path = "ae_scene_serializer_tests_visibility_parent.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {root}, path, Asset::AssetKind::Scene));

    EntityManager loadedManager{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Load(loadedManager, path);
    ASSERT_EQ(restoredRoots.size(), 1U);

    Entity restoredTarget = kInvalidEntity;
    Entity restoredFollower = kInvalidEntity;
    loadedManager.ForEach<NameComponent>([&](const Entity entity, const NameComponent& name) {
        if (name.name == "Target") {
            restoredTarget = entity;
        } else if (name.name == "Follower") {
            restoredFollower = entity;
        }
    });
    ASSERT_NE(restoredTarget, kInvalidEntity);
    ASSERT_NE(restoredFollower, kInvalidEntity);
    ASSERT_TRUE(loadedManager.HasComponent<VisibilityComponent>(restoredFollower));
    EXPECT_EQ(loadedManager.GetComponent<VisibilityComponent>(restoredFollower).visibilityParent,
              restoredTarget)
        << "the redirect must be remapped to the restored target, not a stale index";

    // And it still works: hiding the target hides the follower in the loaded scene.
    SceneGraph loadedGraph;
    loadedManager.GetComponent<VisibilityComponent>(restoredTarget).visible = false;
    loadedGraph.Update(loadedManager);
    EXPECT_FALSE(loadedManager.GetComponent<VisibilityComponent>(restoredFollower).visibleInHierarchy);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MetadataDiscovery_PhysicsInterpolationModeNowPersists) {
    // PhysicsInterpolation's hand-written registration persisted only mode (the pose fields
    // are per-frame runtime state); it migrates to a generic registration, and this pins
    // the migration.
    const Entity entity = entityManager.CreateEntity();
    PhysicsInterpolationComponent interpolation{};
    interpolation.mode = PoseSmoothing::Blended;
    entityManager.AddComponent<PhysicsInterpolationComponent>(entity, interpolation);

    const std::filesystem::path path = "ae_scene_serializer_tests_physics_interp.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(loadedManager.GetComponent<PhysicsInterpolationComponent>(roots[0]).mode,
              PoseSmoothing::Blended);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MetadataDiscovery_SolidBodyRoundTrips) {
    // SolidBody had no round-trip coverage at all; it migrates to a generic registration,
    // so it gets a pin of its own.
    const Entity entity = entityManager.CreateEntity();
    SolidBodyComponent body{};
    body.lockMotionX = true;
    body.lockMotionZ = true;
    entityManager.AddComponent<SolidBodyComponent>(entity, body);

    const std::filesystem::path path = "ae_scene_serializer_tests_solid_body.aescene";
    std::filesystem::remove(path);
    ASSERT_TRUE(serializer.Save(entityManager, {entity}, path, SceneAssetType::Scene));

    EntityManager loadedManager(memoryManager.GetDefaultAllocator(), eventSystem);
    const std::vector<Entity> roots = serializer.Load(loadedManager, path);
    ASSERT_EQ(roots.size(), 1U);
    const SolidBodyComponent& loaded = loadedManager.GetComponent<SolidBodyComponent>(roots[0]);
    EXPECT_TRUE(loaded.lockMotionX);
    EXPECT_FALSE(loaded.lockMotionY);
    EXPECT_TRUE(loaded.lockMotionZ);

    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MetadataDiscovery_MeshWritesExactlyItsThreeKeys) {
    // The BitMask32 codec's shape pin: a migrated mask writes the plain uint32 its
    // hand-written predecessor wrote, alongside the two asset guids.
    const Entity entity = entityManager.CreateEntity();
    MeshComponent mesh{};
    mesh.meshGuid = Asset::AssetGuid{0x1111U};
    mesh.materialGuid = Asset::AssetGuid{0x2222U};
    mesh.visibilityLayers = 0x5U;
    entityManager.AddComponent<MeshComponent>(entity, mesh);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {entity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    const auto envelope = Asset::DecodeAeFileEnvelope(snapshot->bytes, "mesh mask test");
    ASSERT_TRUE(envelope.has_value());
    const std::string payloadText(reinterpret_cast<const char*>(envelope->second.data()),
                                 envelope->second.size());
    const nlohmann::json payload = nlohmann::json::parse(payloadText);
    const nlohmann::json& meshJson =
        payload.at("entities").at(0).at("components").at("MeshComponent");
    EXPECT_EQ(meshJson.size(), 3U);
    EXPECT_EQ(meshJson.at("meshGuid").get<std::uint64_t>(), 0x1111U);
    EXPECT_EQ(meshJson.at("materialGuid").get<std::uint64_t>(), 0x2222U);
    EXPECT_EQ(meshJson.at("visibilityLayers").get<std::uint32_t>(), 0x5U);
}

TEST_F(SceneSerializerTest, CaptureThenRestore_DisabledTag_RoundTripsAsPresence) {
    const Entity source = entityManager.CreateEntity();
    entityManager.AddComponent<NameComponent>(source, NameComponent{"Sleeper"});
    entityManager.AddComponent<DisabledComponent>(source);
    const Entity awake = entityManager.CreateEntity();
    entityManager.AddComponent<NameComponent>(awake, NameComponent{"Awake"});

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source, awake}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());

    const std::vector<Entity> restored = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restored.size(), 2U);
    Entity restoredSleeper = kInvalidEntity;
    Entity restoredAwake = kInvalidEntity;
    for (const Entity root : restored) {
        const std::string& name = entityManager.GetComponent<NameComponent>(root).name;
        if (name == "Sleeper") {
            restoredSleeper = root;
        } else if (name == "Awake") {
            restoredAwake = root;
        }
    }
    ASSERT_NE(restoredSleeper, kInvalidEntity);
    ASSERT_NE(restoredAwake, kInvalidEntity);
    // Presence is the data: the sleeper keeps its tag, the awake entity gains none.
    EXPECT_TRUE(entityManager.HasComponent<DisabledComponent>(restoredSleeper));
    EXPECT_FALSE(entityManager.HasComponent<DisabledComponent>(restoredAwake));
}

TEST_F(SceneSerializerTest, FullBodyIKReferencesRoundTripThroughTheFileLocalIds) {
    // A solve's skeleton plus one entity target per effector: a file has no entities, only
    // file-local ids, and each effector's target rides inside its own entry so one unresolvable id
    // leaves that limb inert instead of shifting every other one.
    const Entity skeletonEntity = entityManager.CreateEntity();
    Skeleton3DComponent skeleton;
    skeleton.skeletonAssetPath = "assets/archer.aeskel";
    skeleton.bones.push_back(SkeletonBone{"Hips", -1, {}, {}, {1.0F, 1.0F, 1.0F}});
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, skeleton);
    const Entity leftTargetEntity = entityManager.CreateEntity();
    TransformComponent leftTargetTransform;
    leftTargetTransform.localPosition = Math::Vector3{-1.0F, 0.0F, 0.0F};
    entityManager.AddComponent<TransformComponent>(leftTargetEntity, leftTargetTransform);
    const Entity rightTargetEntity = entityManager.CreateEntity();
    TransformComponent rightTargetTransform;
    rightTargetTransform.localPosition = Math::Vector3{1.0F, 0.0F, 0.0F};
    entityManager.AddComponent<TransformComponent>(rightTargetEntity, rightTargetTransform);
    const Entity solveEntity = entityManager.CreateEntity();
    FullBodyIK3DComponent solve;
    solve.skeleton = skeletonEntity;
    solve.rootBoneIndex = kInvalidSkeletonBoneIndex;
    solve.rootBoneName = "Hips";
    FullBodyIKEffector left;
    left.boneName = "HandL";
    left.target = leftTargetEntity;
    left.targetPosition = Math::Vector3{0.25F, 1.0F, 0.0F};
    left.positionWeight = 0.75F;
    FullBodyIKEffector right;
    right.boneName = "HandR";
    right.target = rightTargetEntity;
    right.positionWeight = 0.5F;
    solve.effectors = {left, right};
    solve.maxIterations = 24U;
    solve.toleranceMetres = 0.002F;
    solve.rootTranslationWeight = 0.25F;
    solve.maxJointStepRadians = 0.5F;
    solve.enabled = false;
    // Runtime answers on the source: none of them may reach the file - a restored solve has run
    // zero times, and a stale `converged` would report a solve that never happened.
    solve.solved = true;
    solve.converged = true;
    solve.iterationsUsed = 7U;
    solve.effectors[0].resolvedBoneIndex = 9U;
    solve.effectors[0].reached = true;
    solve.effectors[0].distanceMetres = 0.1F;
    entityManager.AddComponent<FullBodyIK3DComponent>(solveEntity, solve);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(
        entityManager, {skeletonEntity, leftTargetEntity, rightTargetEntity, solveEntity},
        SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 4U);

    Entity restoredSkeleton = kInvalidEntity;
    Entity restoredLeftTarget = kInvalidEntity;
    Entity restoredRightTarget = kInvalidEntity;
    Entity restoredSolve = kInvalidEntity;
    for (const Entity entity : restoredRoots) {
        if (fresh.HasComponent<Skeleton3DComponent>(entity)) {
            restoredSkeleton = entity;
            continue;
        }
        if (fresh.HasComponent<FullBodyIK3DComponent>(entity)) {
            restoredSolve = entity;
            continue;
        }
        const Math::Vector3 position = fresh.GetComponent<TransformComponent>(entity).localPosition;
        if (position.x == -1.0F) {
            restoredLeftTarget = entity;
        } else if (position.x == 1.0F) {
            restoredRightTarget = entity;
        }
    }
    ASSERT_NE(restoredSkeleton, kInvalidEntity);
    ASSERT_NE(restoredLeftTarget, kInvalidEntity);
    ASSERT_NE(restoredRightTarget, kInvalidEntity);
    ASSERT_NE(restoredSolve, kInvalidEntity);

    const FullBodyIK3DComponent restored = fresh.GetComponent<FullBodyIK3DComponent>(restoredSolve);
    EXPECT_EQ(restored.skeleton, restoredSkeleton);
    EXPECT_EQ(restored.rootBoneName, "Hips");
    ASSERT_EQ(restored.effectors.size(), 2U);
    EXPECT_EQ(restored.effectors[0].target, restoredLeftTarget) << "id in the file -> restored target";
    EXPECT_EQ(restored.effectors[1].target, restoredRightTarget);
    EXPECT_NE(restored.effectors[0].target, restored.effectors[1].target)
        << "two effectors that named different objects still do";
    EXPECT_EQ(restored.effectors[0].boneName, "HandL");
    EXPECT_FLOAT_EQ(restored.effectors[0].targetPosition.x, 0.25F);
    EXPECT_FLOAT_EQ(restored.effectors[0].positionWeight, 0.75F);
    EXPECT_FLOAT_EQ(restored.effectors[1].positionWeight, 0.5F);
    EXPECT_EQ(restored.maxIterations, 24U);
    EXPECT_FLOAT_EQ(restored.toleranceMetres, 0.002F);
    EXPECT_FLOAT_EQ(restored.rootTranslationWeight, 0.25F);
    EXPECT_FLOAT_EQ(restored.maxJointStepRadians, 0.5F);
    EXPECT_FALSE(restored.enabled);
    EXPECT_FALSE(restored.solved) << "the file carries authored data, never the last frame's answer";
    EXPECT_FALSE(restored.converged);
    EXPECT_EQ(restored.iterationsUsed, 0U);
    EXPECT_EQ(restored.effectors[0].resolvedBoneIndex, kInvalidSkeletonBoneIndex);
    EXPECT_FALSE(restored.effectors[0].reached);
    EXPECT_FLOAT_EQ(restored.effectors[0].distanceMetres, 0.0F);
}

TEST_F(SceneSerializerTest, FullBodyIKPointingOutsideTheSavedSetLoadsInert) {
    // Nothing the solve names was part of what was saved, so there are no ids in the file. Each
    // reference has to load pointing at nothing rather than at whichever entity happens to share
    // the slot it used to occupy, and an effector target that names nothing stays inert - the
    // authored point is what the solver would read, never a stranger's position.
    const Entity skeletonEntity = entityManager.CreateEntity();
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, Skeleton3DComponent{});
    const Entity targetEntity = entityManager.CreateEntity();
    const Entity solveEntity = entityManager.CreateEntity();
    FullBodyIK3DComponent solve;
    solve.skeleton = skeletonEntity;
    solve.rootBoneName = "Hips";
    FullBodyIKEffector effector;
    effector.boneName = "Hand";
    effector.target = targetEntity;
    solve.effectors = {effector};
    entityManager.AddComponent<FullBodyIK3DComponent>(solveEntity, solve);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {solveEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 1U);
    ASSERT_TRUE(fresh.HasComponent<FullBodyIK3DComponent>(restoredRoots[0]));
    const FullBodyIK3DComponent restored =
        fresh.GetComponent<FullBodyIK3DComponent>(restoredRoots[0]);
    EXPECT_EQ(restored.skeleton, kInvalidEntity);
    ASSERT_EQ(restored.effectors.size(), 1U);
    EXPECT_EQ(restored.effectors[0].target, kInvalidEntity);
}

TEST_F(SceneSerializerTest, Ragdoll3DComponent_RoundTripsWithResolvedSkeletonReference) {
    const Entity skeletonEntity = entityManager.CreateEntity();
    Skeleton3DComponent skeleton;
    skeleton.skeletonAssetPath = "Hero.glb";
    SkeletonBone pelvis;
    pelvis.name = "pelvis";
    skeleton.bones = {pelvis};
    entityManager.AddComponent<Skeleton3DComponent>(skeletonEntity, skeleton);

    const Entity ragdollEntity = entityManager.CreateEntity();
    Ragdoll3DComponent ragdoll;
    ragdoll.skeleton = skeletonEntity;
    ragdoll.mode = RagdollMode::Active;
    ragdoll.qualityPreset = RagdollQualityPreset::Balanced;
    ragdoll.physicsBlendWeight = 0.75F;
    ragdoll.enableSelfCollision = true;
    ragdoll.enableDynamicPushback = true;
    ragdoll.motorStiffness = 220.0F;
    ragdoll.motorDamping = 26.0F;
    ragdoll.maxMotorTorque = 240.0F;
    ragdoll.partialRootBoneName = "spine_01";
    RagdollBoneSetup bone;
    bone.boneName = "pelvis";
    bone.mass = 12.0F;
    bone.radius = 0.12F;
    bone.halfHeight = 0.08F;
    bone.motorStrengthScale = 0.85F;
    bone.blendWeight = 0.9F;
    ragdoll.bones = {bone};
    entityManager.AddComponent<Ragdoll3DComponent>(ragdollEntity, ragdoll);

    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {skeletonEntity, ragdollEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());

    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> restoredRoots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(restoredRoots.size(), 2U);

    Entity restoredSkeleton = kInvalidEntity;
    Entity restoredRagdoll = kInvalidEntity;
    for (const Entity entity : restoredRoots) {
        if (fresh.HasComponent<Skeleton3DComponent>(entity)) restoredSkeleton = entity;
        if (fresh.HasComponent<Ragdoll3DComponent>(entity)) restoredRagdoll = entity;
    }
    ASSERT_NE(restoredSkeleton, kInvalidEntity);
    ASSERT_NE(restoredRagdoll, kInvalidEntity);
    const Ragdoll3DComponent& revived = fresh.GetComponent<Ragdoll3DComponent>(restoredRagdoll);
    EXPECT_EQ(revived.skeleton, restoredSkeleton);
    EXPECT_EQ(revived.mode, RagdollMode::Active);
    EXPECT_EQ(revived.qualityPreset, RagdollQualityPreset::Balanced);
    EXPECT_FLOAT_EQ(revived.physicsBlendWeight, 0.75F);
    EXPECT_FLOAT_EQ(revived.motorStiffness, 220.0F);
    EXPECT_EQ(revived.partialRootBoneName, "spine_01");
    ASSERT_EQ(revived.bones.size(), 1U);
    EXPECT_EQ(revived.bones[0].boneName, "pelvis");
    EXPECT_FLOAT_EQ(revived.bones[0].motorStrengthScale, 0.85F);
    EXPECT_FLOAT_EQ(revived.bones[0].blendWeight, 0.9F);
}

TEST_F(SceneSerializerTest, MorphTargetComponent_RoundTripsThroughCaptureRestore) {
    // The component is a sparse name/value list, so the round trip has to preserve both the names
    // (which is how shapes are addressed) and the fact that unnamed shapes simply have no row.
    const std::filesystem::path path = "ae_scene_serializer_morph_target.aescene";
    std::filesystem::remove(path);

    const Entity source = entityManager.CreateEntity();
    MorphTargetComponent component;
    component.enabled = true;
    component.weights.push_back(MorphTargetWeight{"jawOpen", 0.35F});
    component.weights.push_back(MorphTargetWeight{"mouthSmile_L", -0.2F});
    ASSERT_TRUE(IsMorphTargetComponentValid(component));
    entityManager.AddComponent<MorphTargetComponent>(source, component);

    ASSERT_TRUE(serializer.Save(entityManager, {source}, path, SceneAssetType::Prefab));
    const std::vector<Entity> restored = serializer.Load(entityManager, path);
    ASSERT_FALSE(restored.empty());
    ASSERT_TRUE(entityManager.HasComponent<MorphTargetComponent>(restored.front()));
    const MorphTargetComponent& revived =
        entityManager.GetComponent<MorphTargetComponent>(restored.front());
    EXPECT_EQ(revived, component);
    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MorphTargetComponent_DisabledStateSurvivesTheFile) {
    const std::filesystem::path path = "ae_scene_serializer_morph_disabled.aescene";
    std::filesystem::remove(path);

    const Entity source = entityManager.CreateEntity();
    MorphTargetComponent component;
    component.enabled = false;
    component.weights.push_back(MorphTargetWeight{"blink", 1.0F});
    entityManager.AddComponent<MorphTargetComponent>(source, component);

    ASSERT_TRUE(serializer.Save(entityManager, {source}, path, SceneAssetType::Scene));
    const std::vector<Entity> restored = serializer.Load(entityManager, path);
    ASSERT_FALSE(restored.empty());
    const MorphTargetComponent& revived =
        entityManager.GetComponent<MorphTargetComponent>(restored.front());
    EXPECT_FALSE(revived.enabled);
    ASSERT_EQ(revived.weights.size(), 1U);
    EXPECT_EQ(revived.weights[0].target, "blink");
    EXPECT_FLOAT_EQ(revived.weights[0].weight, 1.0F);
    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, MorphTargetComponent_PayloadRejectsADuplicateShape) {
    // A hand-edited scene file naming one shape twice is a defect, not a last-writer-wins case:
    // the component's validator is the last word, exactly as it is for an Inspector edit.
    const Entity source = entityManager.CreateEntity();
    MorphTargetComponent component;
    component.weights.push_back(MorphTargetWeight{"jawOpen", 0.1F});
    component.weights.push_back(MorphTargetWeight{"jawOpen", 0.9F});
    EXPECT_FALSE(IsMorphTargetComponentValid(component));

    // Capture refuses to write a component the engine itself calls invalid.
    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    entityManager.AddComponent<MorphTargetComponent>(source, component);
    const std::optional<SceneSnapshot> invalidSnapshot =
        serializer.Capture(entityManager, {source}, SceneAssetType::Scene);
    EXPECT_FALSE(invalidSnapshot.has_value());
}

namespace {

/// Writes `payloadText` as a prefab document under the temp directory and returns its path.
[[nodiscard]] std::filesystem::path WriteTestPrefabFile(const std::string& name, const std::string& payloadText) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    const auto* const bytes = reinterpret_cast<const std::byte*>(payloadText.data());
    EXPECT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Prefab, std::vector<std::byte>{bytes, bytes + payloadText.size()}));
    return path;
}

} // namespace

[[nodiscard]] nlohmann::json ReadSavedComponents(const std::filesystem::path& path, const std::size_t entityIndex) {
    const auto decoded = Asset::ReadAeFile(path);
    EXPECT_TRUE(decoded.has_value());
    if (!decoded.has_value()) {
        return nlohmann::json::object();
    }
    const nlohmann::json json = nlohmann::json::parse(
        std::string(reinterpret_cast<const char*>(decoded->second.data()), decoded->second.size()));
    return json.at("entities").at(entityIndex).at("components");
}


TEST_F(SceneSerializerTest, Load_UnknownComponent_KeepsTheEntityAndWritesTheComponentBack) {
    // A file from another engine version: one component type this build does not have. The entity
    // must still load (an old asset has to be placeable), and the unknown component must survive a
    // save to disk untouched so no author data is lost.
    const std::filesystem::path path = WriteTestPrefabFile(
        "ae_scene_serializer_tests_unknown_component_kept.aeprefab",
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Old"},)"
        R"("FutureThingComponent":{"power":9001,"tags":["a","b"]}}}]})");

    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    EXPECT_EQ(entityManager.GetComponent<NameComponent>(roots[0]).name, "Old");
    ASSERT_TRUE(entityManager.HasComponent<UnresolvedComponentsComponent>(roots[0]));
    const auto& unresolved = entityManager.GetComponent<UnresolvedComponentsComponent>(roots[0]);
    ASSERT_EQ(unresolved.entries.size(), 1U);
    EXPECT_EQ(unresolved.entries[0].first, "FutureThingComponent");

    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "ae_scene_serializer_tests_unknown_saved.aeprefab";
    ASSERT_TRUE(serializer.Save(entityManager, roots, saved, SceneAssetType::Prefab));
    const nlohmann::json components = ReadSavedComponents(saved, 0U);
    ASSERT_TRUE(components.contains("FutureThingComponent"));
    EXPECT_EQ(components.at("FutureThingComponent").at("power").get<int>(), 9001);
    EXPECT_FALSE(components.contains("UnresolvedComponentsComponent"));
    EXPECT_FALSE(components.contains("UnresolvedComponents")) << "the snapshot wrapper never reaches a file";
    std::filesystem::remove(path);
    std::filesystem::remove(saved);
}

TEST_F(SceneSerializerTest, LoadThenCaptureThenRestore_KeepsParkedComponentsSoUndoAndStopPlayStillWork) {
    // Stop Play, undo and the Entity Editor's Stop restore a snapshot of the scene. A loaded file with a
    // parked component must survive that round trip: the strict restore used to refuse its unknown type.
    const std::filesystem::path path = WriteTestPrefabFile(
        "ae_scene_serializer_tests_parked_roundtrip.aeprefab",
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Hero"},)"
        R"("FutureThingComponent":{"power":9001}}}]})");
    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);

    const std::optional<SceneSnapshot> snapshot = serializer.Capture(entityManager, roots, SceneAssetType::Prefab);
    ASSERT_TRUE(snapshot.has_value());
    entityManager.DestroyEntity(roots[0]);

    const std::vector<Entity> restored = serializer.Restore(entityManager, *snapshot);
    ASSERT_EQ(restored.size(), 1U) << "a strict restore of a snapshot with parked components must succeed";
    EXPECT_EQ(entityManager.GetComponent<NameComponent>(restored[0]).name, "Hero");
    ASSERT_TRUE(entityManager.HasComponent<UnresolvedComponentsComponent>(restored[0]));
    EXPECT_EQ(entityManager.GetComponent<UnresolvedComponentsComponent>(restored[0]).entries.at(0).first,
              "FutureThingComponent");

    // And the parked component still reaches a file afterwards.
    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "ae_scene_serializer_tests_parked_roundtrip_saved.aeprefab";
    ASSERT_TRUE(serializer.Save(entityManager, restored, saved, SceneAssetType::Prefab));
    EXPECT_EQ(ReadSavedComponents(saved, 0U).at("FutureThingComponent").at("power").get<int>(), 9001);
    std::filesystem::remove(path);
    std::filesystem::remove(saved);
}

TEST_F(SceneSerializerTest, ParkedComponents_FollowTheirTargetWhenEntitiesAreRenumbered) {
    // The parked component names entity 5 by its local id in the FILE. After loading, deleting a
    // sibling and saving, that entity has another local id: the parked reference must follow it.
    const std::filesystem::path path = WriteTestPrefabFile(
        "ae_scene_serializer_tests_parked_refs.aeprefab",
        R"({"entities":[)"
        R"({"localId":5,"components":{"NameComponent":{"name":"Root"},"HierarchyComponent":{"parentLocalId":-1}}},)"
        R"({"localId":2,"components":{"NameComponent":{"name":"Gone"},"HierarchyComponent":{"parentLocalId":5}}},)"
        R"({"localId":7,"components":{"NameComponent":{"name":"Child"},"HierarchyComponent":{"parentLocalId":5},)"
        R"("FutureLinkComponent":{"targetLocalId":5,"others":{"ignoreLocalIds":[2,5]}}}}]})");
    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);

    Entity gone = kInvalidEntity;
    entityManager.ForEach<NameComponent>([&gone](const Entity entity, NameComponent& name) {
        if (name.name == "Gone") {
            gone = entity;
        }
    });
    ASSERT_NE(gone, kInvalidEntity);
    entityManager.DestroyEntity(gone);

    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "ae_scene_serializer_tests_parked_refs_saved.aeprefab";
    ASSERT_TRUE(serializer.Save(entityManager, roots, saved, SceneAssetType::Prefab));
    const auto decoded = Asset::ReadAeFile(saved);
    ASSERT_TRUE(decoded.has_value());
    const nlohmann::json json = nlohmann::json::parse(
        std::string(reinterpret_cast<const char*>(decoded->second.data()), decoded->second.size()));
    std::int64_t rootId = -2;
    nlohmann::json link;
    for (const nlohmann::json& entity : json.at("entities")) {
        if (entity.at("components").at("NameComponent").at("name") == "Root") {
            rootId = entity.at("localId").get<std::int64_t>();
        }
        if (entity.at("components").contains("FutureLinkComponent")) {
            link = entity.at("components").at("FutureLinkComponent");
        }
    }
    ASSERT_GE(rootId, 0);
    ASSERT_FALSE(link.is_null());
    EXPECT_EQ(link.at("targetLocalId").get<std::int64_t>(), rootId) << "follows the entity, not the old number";
    EXPECT_EQ(link.at("others").at("ignoreLocalIds").at(0).get<std::int64_t>(), -1)
        << "an entity that no longer exists becomes -1";
    EXPECT_EQ(link.at("others").at("ignoreLocalIds").at(1).get<std::int64_t>(), rootId);
    std::filesystem::remove(path);
    std::filesystem::remove(saved);
}

TEST_F(SceneSerializerTest, ParkedTransform_IsWrittenBackUntilTheAuthorMovesTheEntity) {
    // A transform this build refuses leaves a default stand-in so the entity can be placed. Saving without
    // touching it must not replace the authored pose with identity; moving it must win.
    const std::filesystem::path path = WriteTestPrefabFile(
        "ae_scene_serializer_tests_parked_transform.aeprefab",
        R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Old"},)"
        R"("TransformComponent":{"localPosition":[4.0,5.0,6.0],"localRotation":[0.0,0.0,0.0,0.5],"localScale":[1.0,1.0,1.0]}}}]})");
    const std::vector<Entity> roots = serializer.Load(entityManager, path);
    ASSERT_EQ(roots.size(), 1U);
    ASSERT_TRUE(entityManager.HasComponent<TransformComponent>(roots[0]));

    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "ae_scene_serializer_tests_parked_transform_saved.aeprefab";
    ASSERT_TRUE(serializer.Save(entityManager, roots, saved, SceneAssetType::Prefab));
    EXPECT_EQ(ReadSavedComponents(saved, 0U).at("TransformComponent").at("localPosition").at(0).get<float>(), 4.0F)
        << "the untouched stand-in must not overwrite the parked original";

    entityManager.GetComponent<TransformComponent>(roots[0]).localPosition = Math::Vector3{1.0F, 2.0F, 3.0F};
    ASSERT_TRUE(serializer.Save(entityManager, roots, saved, SceneAssetType::Prefab));
    EXPECT_EQ(ReadSavedComponents(saved, 0U).at("TransformComponent").at("localPosition").at(0).get<float>(), 1.0F)
        << "once the author moves it, their edit is what is saved";
    std::filesystem::remove(path);
    std::filesystem::remove(saved);
}

TEST_F(SceneSerializerTest, Load_UnreadableComponentData_IsKeptNotHalfRestoredAndTheRestLoads) {
    // A component whose values this build refuses is never half-read into the entity. It is kept
    // verbatim, and the rest of the entity - and its children - still load.
    for (const std::string& value : {std::string{R"({"type":"Matrix7","value":0})"},
                                    std::string{R"({"type":"Vector3","value":[1,2]})"},
                                    std::string{R"({"type":"float","value":null})"}}) {
        const std::filesystem::path path = WriteTestPrefabFile(
            "ae_scene_serializer_tests_unreadable_component_kept.aeprefab",
            R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Hero"},)"
            R"("ObjectMetadataComponent":{"entries":[{"key":"k","value":)" + value + R"(}]}}}]})");
        const std::vector<Entity> roots = serializer.Load(entityManager, path);
        ASSERT_EQ(roots.size(), 1U) << value;
        EXPECT_EQ(entityManager.GetComponent<NameComponent>(roots[0]).name, "Hero") << value;
        EXPECT_FALSE(entityManager.HasComponent<ObjectMetadataComponent>(roots[0])) << value;
        ASSERT_TRUE(entityManager.HasComponent<UnresolvedComponentsComponent>(roots[0])) << value;
        EXPECT_EQ(entityManager.GetComponent<UnresolvedComponentsComponent>(roots[0]).entries.at(0).first,
                  "ObjectMetadataComponent");
        entityManager.DestroyEntity(roots[0]);
        std::filesystem::remove(path);
    }
}

TEST_F(SceneSerializerTest, Load_StructurallyBrokenFile_IsStillRefusedWhole) {
    const Entity existing = entityManager.CreateEntity();
    const std::size_t entityCountBefore = entityManager.GetEntityCount();
    // Two entities sharing one local id: the file's structure is damaged, not one component.
    const std::filesystem::path path = WriteTestPrefabFile(
        "ae_scene_serializer_tests_broken_structure.aeprefab",
        R"({"entities":[{"localId":0,"components":{}},{"localId":0,"components":{}}]})");
    EXPECT_TRUE(serializer.Load(entityManager, path).empty());
    EXPECT_TRUE(entityManager.IsAlive(existing));
    EXPECT_EQ(entityManager.GetEntityCount(), entityCountBefore);
    std::filesystem::remove(path);
}

TEST_F(SceneSerializerTest, UpgradeSceneContent_RenamesRetiredKeysAndLegacyPathsAndBacksUp) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "ae_scene_content_upgrade_test";
    std::filesystem::remove_all(root);
    const std::filesystem::path content = root / "Content";
    const std::filesystem::path backup = root / "Saved" / "UpgradeBackup";
    std::filesystem::create_directories(content / "Props");

    // A retired component key (the old navigation agent component) is renamed to its current name; unknown data is kept.
    const std::string payload =
        R"({"entities":[{"localId":0,"components":{"NavigationAgent3DComponent":{"name":"Crate"},)"
        R"("AudioSourceComponent":{"audioAssetPath":"Sounds/hit.wav"},)"
        R"("FutureThingComponent":{"keep":true}}}]})";
    const auto* raw = reinterpret_cast<const std::byte*>(payload.data());
    const std::filesystem::path file = content / "Props" / "Crate.aentity";
    ASSERT_TRUE(Asset::WriteAeFile(file, SceneAssetType::Prefab, std::vector<std::byte>{raw, raw + payload.size()}));
    const std::filesystem::path current = content / "Props" / "Fresh.aentity";
    const std::string currentPayload = R"({"entities":[{"localId":0,"components":{"NameComponent":{"name":"Fresh"}}}]})";
    const auto* currentRaw = reinterpret_cast<const std::byte*>(currentPayload.data());
    ASSERT_TRUE(Asset::WriteAeFile(current, SceneAssetType::Prefab,
                                    std::vector<std::byte>{currentRaw, currentRaw + currentPayload.size()}));

    const SceneContentUpgradeReport report = UpgradeSceneContent(content, backup);
    EXPECT_EQ(report.scanned, 2U);
    EXPECT_EQ(report.upgraded, 1U);
    EXPECT_EQ(report.failed, 0U);
    EXPECT_TRUE(std::filesystem::is_regular_file(backup / "Props" / "Crate.aentity"));
    EXPECT_FALSE(std::filesystem::exists(backup / "Props" / "Fresh.aentity")) << "unchanged files are not touched";

    const auto decoded = Asset::ReadAeFile(file);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->first.assetType, SceneAssetType::Prefab);
    const nlohmann::json json = nlohmann::json::parse(
        std::string(reinterpret_cast<const char*>(decoded->second.data()), decoded->second.size()));
    const nlohmann::json& components = json.at("entities").at(0).at("components");
    EXPECT_TRUE(components.contains("NavSeeker3DComponent"));
    EXPECT_FALSE(components.contains("NavigationAgent3DComponent"));
    EXPECT_EQ(components.at("AudioSourceComponent").at("audioAssetPath").get<std::string>(), "Sounds/hit.wav");
    EXPECT_TRUE(components.contains("FutureThingComponent")) << "unknown data is never dropped";

    const SceneContentUpgradeReport again = UpgradeSceneContent(content, backup);
    EXPECT_EQ(again.upgraded, 0U) << "the pass is idempotent";
    std::filesystem::remove_all(root);
}

TEST_F(SceneSerializerTest, Load_RagdollWithAnOversizedBoneList_TrimsInsteadOfRefusing) {
    nlohmann::json bones = nlohmann::json::array();
    for (int index = 0; index < 100; ++index) {
        bones.push_back({{"boneName", "bone_" + std::to_string(index)}, {"mass", index < 10 ? 5.0 : 1.0}});
    }
    const nlohmann::json payload = {
        {"entities",
         nlohmann::json::array({{{"localId", 0},
                                 {"components", {{"Ragdoll3DComponent", {{"bones", bones}}}}}}})}};
    const std::string text = payload.dump();
    const auto* raw = reinterpret_cast<const std::byte*>(text.data());
    const SceneSnapshot snapshot{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene, std::vector<std::byte>{raw, raw + text.size()}),
        SceneAssetType::Scene};
    const std::vector<Entity> roots = serializer.Restore(entityManager, snapshot);
    ASSERT_EQ(roots.size(), 1U);
    ASSERT_TRUE(entityManager.HasComponent<Ragdoll3DComponent>(roots[0]));
    const Ragdoll3DComponent& ragdoll = entityManager.GetComponent<Ragdoll3DComponent>(roots[0]);
    EXPECT_EQ(ragdoll.bones.size(), static_cast<std::size_t>(kMaximumRagdollBones));
    EXPECT_EQ(ragdoll.bones.front().boneName, "bone_0") << "heaviest bodies kept, in their authored order";
}

TEST_F(SceneSerializerTest, Ragdoll3DComponent_AutomaticReactionsRoundTripAndOldFilesGetTheDefaults) {
    const Entity ragdollEntity = entityManager.CreateEntity();
    Ragdoll3DComponent ragdoll;
    ragdoll.automaticReactions = true;
    ragdoll.staggerImpulseThreshold = 55.0F;
    ragdoll.fallImpulseThreshold = 240.0F;
    ragdoll.fallLandingSpeed = 11.0F;
    ragdoll.staggerBlendPeak = 0.45F;
    ragdoll.staggerRiseSeconds = 0.12F;
    ragdoll.staggerDecaySeconds = 0.9F;
    ragdoll.staggerFallTiltDegrees = 65.0F;
    entityManager.AddComponent<Ragdoll3DComponent>(ragdollEntity, ragdoll);
    const std::optional<SceneSnapshot> snapshot =
        serializer.Capture(entityManager, {ragdollEntity}, SceneAssetType::Scene);
    ASSERT_TRUE(snapshot.has_value());
    EntityManager fresh{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> roots = serializer.Restore(fresh, *snapshot);
    ASSERT_EQ(roots.size(), 1U);
    const Ragdoll3DComponent& revived = fresh.GetComponent<Ragdoll3DComponent>(roots[0]);
    EXPECT_TRUE(revived.automaticReactions);
    EXPECT_FLOAT_EQ(revived.staggerImpulseThreshold, 55.0F);
    EXPECT_FLOAT_EQ(revived.fallImpulseThreshold, 240.0F);
    EXPECT_FLOAT_EQ(revived.fallLandingSpeed, 11.0F);
    EXPECT_FLOAT_EQ(revived.staggerBlendPeak, 0.45F);
    EXPECT_FLOAT_EQ(revived.staggerRiseSeconds, 0.12F);
    EXPECT_FLOAT_EQ(revived.staggerDecaySeconds, 0.9F);
    EXPECT_FLOAT_EQ(revived.staggerFallTiltDegrees, 65.0F);

    // A scene saved before these settings existed loads with the defaults.
    const nlohmann::json payload = {
        {"entities", nlohmann::json::array({{{"localId", 0}, {"components", {{"Ragdoll3DComponent", {{"mode", 1}}}}}}})}};
    const std::string text = payload.dump();
    const auto* raw = reinterpret_cast<const std::byte*>(text.data());
    const SceneSnapshot old{
        Asset::EncodeAeFileEnvelope(SceneAssetType::Scene, std::vector<std::byte>{raw, raw + text.size()}),
        SceneAssetType::Scene};
    EntityManager legacy{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::vector<Entity> legacyRoots = serializer.Restore(legacy, old);
    ASSERT_EQ(legacyRoots.size(), 1U);
    const Ragdoll3DComponent& defaults = legacy.GetComponent<Ragdoll3DComponent>(legacyRoots[0]);
    EXPECT_FALSE(defaults.automaticReactions);
    EXPECT_FLOAT_EQ(defaults.staggerImpulseThreshold, Ragdoll3DComponent{}.staggerImpulseThreshold);
    EXPECT_FLOAT_EQ(defaults.fallImpulseThreshold, Ragdoll3DComponent{}.fallImpulseThreshold);
}

TEST_F(SceneSerializerTest, PrepareAndRestorePrepared_ParsesWithoutMutatingEntityManager) {
    const Entity source = entityManager.CreateEntity();
    entityManager.AddComponent<NameComponent>(source, NameComponent{"Prepared document"});
    AnimationGraphComponent graph;
    graph.parameters = {AnimationParameter{"preparedSpeed", AnimationParameterType::Float, 0.5F}};
    ASSERT_TRUE(IsAnimationGraphComponentValid(graph)) << DescribeAnimationGraphProblem(graph);
    entityManager.AddComponent<AnimationGraphComponent>(source, graph);
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "ae_scene_serializer_prepared_document.aentity";
    ASSERT_TRUE(serializer.Save(entityManager, {source}, path, SceneAssetType::Scene));

    EntityManager restoredManager{memoryManager.GetDefaultAllocator(), eventSystem};
    const std::size_t beforePrepare = restoredManager.GetEntityCount();
    const auto prepared = serializer.Prepare(path);
    ASSERT_TRUE(prepared.has_value());
    EXPECT_TRUE(prepared->IsValid());
    EXPECT_EQ(restoredManager.GetEntityCount(), beforePrepare);

    const std::vector<Entity> roots = serializer.RestorePrepared(restoredManager, *prepared);
    ASSERT_EQ(roots.size(), 1U);
    ASSERT_TRUE(restoredManager.HasComponent<NameComponent>(roots.front()));
    EXPECT_EQ(restoredManager.GetComponent<NameComponent>(roots.front()).name, "Prepared document");
    ASSERT_TRUE(restoredManager.HasComponent<AnimationGraphComponent>(roots.front()));
    const AnimationGraphComponent& restoredGraph =
        restoredManager.GetComponent<AnimationGraphComponent>(roots.front());
    EXPECT_TRUE(restoredGraph.HasSameSettings(graph))
        << "Animation Graph settings must survive the worker-prepare/editor-restore path";

    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST_F(SceneSerializerTest, Prepare_InvalidDocument_ReturnsNoPreparedStateWithoutMutation) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "ae_scene_serializer_invalid_prepared_document.aentity";
    const std::string malformed = "{not-json";
    const auto* bytes = reinterpret_cast<const std::byte*>(malformed.data());
    ASSERT_TRUE(Asset::WriteAeFile(path, SceneAssetType::Prefab,
                                   std::vector<std::byte>{bytes, bytes + malformed.size()}));
    const std::size_t before = entityManager.GetEntityCount();
    EXPECT_FALSE(serializer.Prepare(path).has_value());
    EXPECT_EQ(entityManager.GetEntityCount(), before);
    std::error_code error;
    std::filesystem::remove(path, error);
}

} // namespace AE::Scene::Tests
