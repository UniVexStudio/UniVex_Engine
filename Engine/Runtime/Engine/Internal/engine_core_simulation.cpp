#include "asset_resident_size.h"
//                                      AE
//                                AfterlightEngine
//
// AfterlightEngine (AE) — Proprietary Game Engine
// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// Unauthorized copying, modification, distribution, or use of this code
// in whole or in part is strictly prohibited without express written
// permission from Westward Studio.
// Violators will be prosecuted to the fullest extent of the law.


#include "engine_core.h"

#include "blueprint_asset.h"
#include "blueprint_graph_lowering.h"
#include "blueprint_nodes.h"
#include "widget_blueprint_asset.h"

#include "raycast_audio_occlusion.h"

#include "frame_pacing.h"
#include "frame_trace.h"
#include "job_counter.h"
#include "profiler_diagnostics.h"
#include "render_backend_selection.h"
#include "png_metadata.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <tuple>
#include <exception>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

#include "asset_bundle.h"
#include "asset_database.h"
#include "asset_importer.h"
#include "ttf_importer.h"
#include "asset_import_queue.h"
#include "asset_manager.h"
#include "animation_clip_asset.h"
#include "audio_asset.h"
#include "data_table_pipeline.h"
#include "derived_artifact_cache.h"
#include "file_system.h"
#include "hot_reload.h"
#include "material_asset.h"
#include "mesh_asset.h"
#include "project_file_index.h"
#include "project_change_watcher.h"
#include "shader_asset.h"
#include "texture_asset.h"
#include "audio_source_system.h"
#include "audio_system.h"
#include "miniaudio_audio_device.h"
#include "null_audio_device.h"
#include "wav_importer.h"
#include "compressed_audio_importer.h"
#include "command_line.h"
#include "config_manager.h"
#include "engine_project_settings.h"
#include "shader_cache_path_policy.h"
#include "blueprint_codegen.h"
#include "blueprint_compiler.h"
#include "engine_assert.h"
#include "log_sink.h"
#include "logger.h"
#include "logging_macros.h"
#include "event_system.h"
#include "gamepad_input_system.h"
#include "input_system.h"
#include "ai_events.h"
#include "perception.h"
#include "utility_ai.h"
#include "attribute_events.h"
#include "gameplay_tags.h"
#include "cinematic_events.h"
#include "cinematic.h"
#include "gameplay_attributes.h"
#include "gameplay_input.h"
#include "status_effects.h"
#include "health_events.h"
#include "interact_requested_event.h"
#include "trigger_events.h"
#include "trigger_volume.h"
#include "camera_follow.h"
#include "pawn.h"
#include "pawn_events.h"
#include "mobile_gesture_system.h"
#include "mobile_input_system.h"
#include "area_3d_runtime.h"
#include "i_raycast_system.h"
#include "raycast_query.h"
#include "i_physics_query_system.h"
#include "shape_cast_system.h"
#include "raycast_hit.h"
#include "area_overlap_events.h"
#include "matrix4x4.h"
#include "quaternion.h"
#include "memory_manager.h"
#include "animation_driver_component.h"
#include "animation_graph_component.h"
#include "animation_sequencer_component.h"
#include "camera_component.h"
#include "audio_source_component.h"
#include "hierarchy_component.h"
#include "canvas_component.h"
#include "ui_view_3d_component.h"
#include "light_component.h"
#include "world_environment_3d.h"
#include "directional_light_3d.h"
#include "scalar.h"
#include "quaternion.h"
#include "ui_button_component.h"
#include "ui_checkbox_component.h"
#include "ui_dropdown_component.h"
#include "ui_slider_component.h"
#include "ui_text_input_component.h"
#include "name_component.h"
#include "mesh_component.h"
#include "process_component.h"
#include "abstract_animation_objects_3d.h"
#include "animation_sequencer.h"
#include "audio_listener_3d.h"
#include "camera_3d.h"
#include "csg_shape_3d.h"
#include "grid_map_3d.h"
#include "two_bone_ik_3d.h"
#include "full_body_ik_3d.h"
#include "skeleton_3d.h"
#include "animation_graph.h"
#include "motion_montage.h"
#include "motion_montage_editing.h"
#include "montage_sequencer_component.h"
#include "decal_3d_events.h"
#include "decal_3d.h"
#include "nav_mesh_volume_3d.h"
#include "nav_seeker_3d.h"
#include "hitbox_3d.h"
#include "hurtbox_3d.h"
#include "interaction_area_3d.h"
#include "joint_3d.h"
#include "label_3d.h"
#include "health.h"
#include "multi_mesh_instance_3d.h"
#include "nav_obstacle_3d.h"
#include "physical_bone_3d.h"
#include "player_3d.h"
#include "character_3d.h"
#include "kinematic_3d.h"
#include "level_streamer_3d.h"
#include "particle_emitter_3d.h"
#include "path_3d.h"
#include "path_follow_3d.h"
#include "projectile_3d.h"
#include "reflection_probe_3d.h"
#include "remote_transform_3d.h"
#include "ray_cast_3d.h"
#include "shape_cast_3d.h"
#include "soft_body_3d.h"
#include "script.h"
#include "smart_object_3d.h"
#include "spring_arm_3d.h"
#include "spring_bone_simulator_3d.h"
#include "ragdoll_3d.h"
#include "scene_content_upgrade.h"
#include "sprite_3d.h"
#include "state_tree_3d.h"
#include "vehicle_3d.h"
#include "visibility_region_3d.h"
#include "visible_on_screen_notifier_3d.h"
#include "world_partition_3d.h"
#include "gi_probes_3d.h"
#include "xr_objects_3d.h"
#include "ui_extended_containers.h"
#include "ui_extended_controls.h"
#include "shape_narrow_phase.h"
#include "character_body_motion.h"
#include "character_controller.h"
#include "character_world_query.h"
#include "interaction_area.h"
#include "kinematic_body.h"
#include "projectile_3d_step.h"
#include "ray_cast_3d_step.h"
#include "hitbox_strike_events.h"
#include "hitbox_strike.h"
#include "hitbox_strike_lifecycle_tracker.h"
#include "spring_arm.h"
#include "collision_system.h"
#include "physics_system.h"
#include "raycast_system.h"
#include "platform.h"
#include "camera_system.h"
#include "compute_system.h"
#if AE_HAS_DESKTOP_GL
#include "gl_render_device.h"
#endif
#include "vulkan_render_device.h"
#include "light_system.h"
#include "mesh_renderer.h"
#include "null_render_device.h"
#include "render_system.h"
#include "renderer_3d.h"
#include "shader_manager.h"
#include "checkpoint_manager.h"
#include "save_game_system.h"
#include "character_controller_component.h"
#include "montage_library_asset.h"
#include "collider_component.h"
#include "particle_emitter_component.h"
#include "particle_render_bridge.h"
#include "rigid_3d_component.h"
#include "solid_body_component.h"
#include "script_component.h"
#include "transform_component.h"
#include "world_transform_component.h"
#include "entity_manager.h"
#include "bone_attachment_pass.h"
#include "two_bone_ik_pass.h"
#include "full_body_ik_pass.h"
#include "prefab_system.h"
#include "scene_graph.h"
#include "scene_serializer.h"
#include "thread_pool.h"
#include "timer.h"
#include "adaptive_render_resolution.h"
#include "null_window_manager.h"
#include "presentation_layout.h"
#include "window_title_format.h"
#if defined(__ANDROID__)
#include "android_surface_size.h"
#include "android_window_manager.h"
#elif AE_HAS_DESKTOP_GL
#include "window_manager.h"
#endif

#include "engine_core_internal.h"

namespace AE::Core {

using namespace Internal;

void EngineCore::SyncDecal3DObjects(const float simulatedDeltaSeconds) {
    // One pass, one edge per decal that runs out. The component keeps the flag (so the renderer
    // skips it before touching any geometry) and the event is queued once, because
    // AdvanceDecal3DLifetime reports the crossing rather than the state - a decal that is
    // already expired returns false forever after, so a listener cannot see the same expiry twice.
    m_entityManager->ForEach<Scene::Decal3DComponent>(
        [this, simulatedDeltaSeconds](const Scene::Entity entity, Scene::Decal3DComponent& decal) {
            // The walk hands out the live component, so the countdown is written in place: no
            // second lookup that could disagree with what the walk just decided to visit.
            if (Scene::AdvanceDecal3DLifetime(decal, simulatedDeltaSeconds)) {
                m_eventSystem->QueueEvent(Scene::Decal3DExpiredEvent{entity, decal.materialAssetPath});
            }
        });
}

void EngineCore::SyncParticleRuntime() {
    if (m_particleRuntime == nullptr) {
        return;
    }

    std::vector<Scene::Entity> authoredEmitters;
    std::unordered_set<Scene::Entity> authoredEmitterSet;
    const bool simulationPaused = m_simulationExecutionMode == SimulationExecutionMode::Paused;
    const Scene::ParticleRuntimeSnapshot initialSnapshot = m_particleRuntime->GetSnapshot();
    std::unordered_map<Scene::Entity, std::uint32_t> existingBudgets;
    existingBudgets.reserve(initialSnapshot.instances.size());
    for (const Scene::ParticleRuntimeInstanceSnapshot& instance : initialSnapshot.instances) {
        existingBudgets.emplace(instance.entity, instance.maxParticles);
    }
    m_entityManager->ForEach<Scene::ParticleEmitterComponent>(
        [this, &authoredEmitters, &authoredEmitterSet, &existingBudgets, simulationPaused](
            const Scene::Entity entity, const Scene::ParticleEmitterComponent& component) {
            if (!component.systemAssetPath.empty()) {
                return;
            }
            authoredEmitters.push_back(entity);
            authoredEmitterSet.insert(entity);
            const auto existingIt = existingBudgets.find(entity);
            const bool exists = existingIt != existingBudgets.end();
            const bool budgetMatches = exists && existingIt->second == component.maxParticles;
            if (!exists) {
                static_cast<void>(m_particleRuntime->AttachDetailed(entity, component));
            } else if (!budgetMatches) {
                static_cast<void>(m_particleRuntime->DetachDetailed(entity));
                m_particleEmitRemainder.erase(entity);
                static_cast<void>(m_particleRuntime->AttachDetailed(entity, component));
            }
            // Same rule as scripts: a Running emitter freezes mid-flight while the simulation is
            // paused, rather than continuing to integrate behind a paused game.
            static_cast<void>(m_particleRuntime->SetEnabledDetailed(
                entity, Scene::IsTicking(ResolvedTickMode(*m_sceneGraph, entity), simulationPaused)));
            // Thread Group: only an emitter resolved to Sub Thread is simulated on a worker. The
            // default is Main Thread, so nothing leaves the main thread unless an author put it
            // there - and a Main Thread ancestor keeps its whole subtree here.
            const std::optional<Scene::ResolvedObjectModes> modes = m_sceneGraph->TryGetResolvedObjectModes(entity);
            static_cast<void>(m_particleRuntime->SetWorkerEligibleDetailed(
                entity, modes.has_value() && modes->threadGroup == Scene::ThreadGroupMode::SubThread));
        });

    for (const Scene::ParticleRuntimeInstanceSnapshot& instance : initialSnapshot.instances) {
        if (!m_entityManager->IsAlive(instance.entity) || !authoredEmitterSet.contains(instance.entity)) {
            static_cast<void>(m_particleRuntime->DetachDetailed(instance.entity));
            m_particleEmitRemainder.erase(instance.entity);
        }
    }

    const float deltaSeconds = static_cast<float>(m_timer->GetDeltaTime());
    if (deltaSeconds > 0.0F) {
        if (!authoredEmitters.empty()) {
            const Scene::ParticleRuntimeSnapshot emitSnapshot = m_particleRuntime->GetSnapshot();
            std::unordered_map<Scene::Entity, const Scene::ParticleRuntimeInstanceSnapshot*> emitMap;
            emitMap.reserve(emitSnapshot.instances.size());
            for (const Scene::ParticleRuntimeInstanceSnapshot& instance : emitSnapshot.instances) {
                emitMap.emplace(instance.entity, &instance);
            }
            for (const Scene::Entity entity : authoredEmitters) {
                if (!m_entityManager->IsAlive(entity) ||
                    !m_entityManager->HasComponent<Scene::ParticleEmitterComponent>(entity)) {
                    m_particleEmitRemainder.erase(entity);
                    continue;
                }
                const Scene::ParticleEmitterComponent& component =
                    m_entityManager->GetComponent<Scene::ParticleEmitterComponent>(entity);
                if (!Scene::IsParticleEmitterComponentValid(component)) {
                    m_particleEmitRemainder.erase(entity);
                    continue;
                }
                const bool ticking =
                    Scene::IsTicking(ResolvedTickMode(*m_sceneGraph, entity), simulationPaused);
                if (!ticking || !Scene::ParticleEmitter3D::IsEmitting(component)) {
                    m_particleEmitRemainder.erase(entity);
                    continue;
                }
                if (!m_entityManager->HasComponent<Scene::WorldTransformComponent>(entity)) {
                    m_particleEmitRemainder.erase(entity);
                    continue;
                }
                const Scene::WorldTransformComponent& worldTransform =
                    m_entityManager->GetComponent<Scene::WorldTransformComponent>(entity);
                if (worldTransform.dirty || !Math::IsFinite(worldTransform.worldPosition)) {
                    continue;
                }

                const auto instIt = emitMap.find(entity);
                if (instIt == emitMap.end() || !instIt->second->enabled) {
                    m_particleEmitRemainder.erase(entity);
                    continue;
                }
                const std::uint32_t liveParticles = instIt->second->liveParticles;

                const std::uint32_t count = Scene::ParticleEmitter3D::AccumulateSpawnCount(
                    component, deltaSeconds, m_particleEmitRemainder[entity], liveParticles);
                if (count == 0U) {
                    continue;
                }
                static_cast<void>(m_particleRuntime->EmitDetailed(
                    entity, Scene::ParticleEmission{count, worldTransform.worldPosition, Math::Vector3{},
                                                       component.lifetimeSeconds}));
            }
        }
        static_cast<void>(m_particleRuntime->SimulateDetailed(deltaSeconds, m_config.gravity, m_threadPool.get()));
    }
}

void EngineCore::SyncVfxRuntime() {
    if (m_vfxWorld == nullptr) {
        return;
    }

    if (!m_config.projectRootDirectory.empty() &&
        m_vfxWorld->GetProjectRoot() != m_config.projectRootDirectory) {
        m_vfxWorld->SetProjectRoot(m_config.projectRootDirectory);
    }

    const bool simulationPaused = m_simulationExecutionMode == SimulationExecutionMode::Paused;
    const float rawDeltaSeconds = m_timer != nullptr ? static_cast<float>(m_timer->GetDeltaTime()) : 0.0F;
    const float scaledDeltaSeconds =
        simulationPaused ? 0.0F : std::max(0.0F, rawDeltaSeconds * m_simulationSpeedScale);

    std::unordered_set<Scene::Entity> activeVfxEntities;
    m_entityManager->ForEach<Scene::ParticleEmitterComponent>(
        [this, &activeVfxEntities, scaledDeltaSeconds](const Scene::Entity entity,
                                                       const Scene::ParticleEmitterComponent& component) {
            if (component.systemAssetPath.empty() || !Scene::IsParticleEmitterComponentValid(component)) {
                return;
            }
            activeVfxEntities.insert(entity);

            VfxEntityInstanceState& state = m_vfxEntityInstances[entity];
            VFX::VfxOwner owner{};
            owner.qualityLevel = m_vfxWorld->GetQualityLevel();
            if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(entity)) {
                const Scene::WorldTransformComponent& world =
                    m_entityManager->GetComponent<Scene::WorldTransformComponent>(entity);
                if (!world.dirty && Math::IsFinite(world.worldPosition)) {
                    owner.position = world.worldPosition;
                    Math::Quaternion rot = world.worldRotation;
                    if (!Math::TryNormalize(rot, rot)) {
                        rot = Math::Quaternion{};
                    }
                    owner.rotation = rot;
                    if (state.hasLastWorldPosition && scaledDeltaSeconds > 1e-6F) {
                        owner.velocity =
                            (world.worldPosition - state.lastWorldPosition) * (1.0F / scaledDeltaSeconds);
                    }
                    state.lastWorldPosition = world.worldPosition;
                    state.hasLastWorldPosition = true;
                }
            }

            const bool assetOrSeedChanged =
                state.systemAssetPath != component.systemAssetPath || state.seed != component.seed;
            if (assetOrSeedChanged && state.handle.IsValid()) {
                static_cast<void>(m_vfxWorld->Kill(state.handle));
                state.handle = VFX::kInvalidVfxHandle;
                state.wasEmitting = false;
            }
            state.systemAssetPath = component.systemAssetPath;
            state.seed = component.seed;

            const bool shouldEmit = component.emitting && component.autoPlay;
            const std::uint64_t attachKey =
                (static_cast<std::uint64_t>(entity.generation) << 32ULL) |
                static_cast<std::uint64_t>(entity.index);

            if (shouldEmit) {
                if (!state.handle.IsValid() || !m_vfxWorld->IsAlive(state.handle) || !state.wasEmitting) {
                    if (state.handle.IsValid() && m_vfxWorld->IsAlive(state.handle)) {
                        static_cast<void>(m_vfxWorld->Kill(state.handle));
                    }
                    state.handle =
                        m_vfxWorld->Spawn(component.systemAssetPath, owner, attachKey, component.seed);
                } else {
                    static_cast<void>(m_vfxWorld->SetOwner(state.handle, owner));
                }
                state.wasEmitting = true;
            } else {
                if (state.handle.IsValid() && m_vfxWorld->IsAlive(state.handle)) {
                    if (state.wasEmitting) {
                        static_cast<void>(m_vfxWorld->Stop(state.handle));
                    }
                    if (m_vfxWorld->IsAlive(state.handle)) {
                        static_cast<void>(m_vfxWorld->SetOwner(state.handle, owner));
                    }
                }
                state.wasEmitting = false;
            }
        });

    for (auto it = m_vfxEntityInstances.begin(); it != m_vfxEntityInstances.end();) {
        if (!activeVfxEntities.contains(it->first)) {
            if (it->second.handle.IsValid()) {
                static_cast<void>(m_vfxWorld->Kill(it->second.handle));
            }
            it = m_vfxEntityInstances.erase(it);
        } else {
            ++it;
        }
    }

    if (m_config.hotReloadEnabled) {
        static_cast<void>(m_vfxWorld->PollHotReload());
    }

    // Effects a script started on an object or a bone move with it before this frame's step.
    m_effectAttachments.Update(*m_vfxWorld, *m_entityManager, scaledDeltaSeconds);

    if (!simulationPaused && scaledDeltaSeconds > 0.0F) {
        VFX::VfxFrameView frameView{};
        if (m_activeCamera != Scene::kInvalidEntity &&
            m_entityManager->IsAlive(m_activeCamera) &&
            m_entityManager->HasComponent<Scene::CameraComponent>(m_activeCamera) &&
            m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
            const Scene::CameraComponent& camComp =
                m_entityManager->GetComponent<Scene::CameraComponent>(m_activeCamera);
            const Scene::WorldTransformComponent& camWorld =
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_activeCamera);
            if (!camWorld.dirty && Math::IsFinite(camWorld.worldPosition)) {
                frameView.hasCamera = true;
                frameView.cameraPosition = camWorld.worldPosition;
                frameView.frustum = Math::Frustum::FromViewProjection(
                    Scene::Camera3D::BuildViewProjectionMatrix(camComp, camWorld));
            }
        }
        m_vfxWorld->Tick(scaledDeltaSeconds, frameView);
    }
}

void EngineCore::SyncAnimation(const float deltaSeconds, const bool physicsStep) {
    if (!(deltaSeconds >= 0.0F)) {
        return;
    }
    // Clamping per-frame animation step delta prevents the playhead from leaping across
    // multiple frames or producing sudden frame pops whenever an OS hitch occurs.
    const float animDeltaSeconds = physicsStep ? deltaSeconds : std::min(deltaSeconds, 0.066F);
    const Scene::AnimationClipResolver clipFor = [this](const Asset::AssetGuid guid)
        -> const Asset::AnimationClipAsset* {
        if (guid == Asset::kInvalidAssetGuid) {
            return nullptr;
        }
        auto it = m_animationClips.find(guid.value);
        if (it == m_animationClips.end()) {
            it = m_animationClips
                     .emplace(guid.value, m_assetManager->Load<Asset::AnimationClipAsset>(guid, *m_assetDatabase))
                     .first;
        }
        return it->second.TryGet();
    };
    // The object an animation moves: its target when that is a live object with a transform, otherwise
    // its parent when that has one. A pure Object parent (the scene root) gives nothing to move.
    const auto resolveTarget = [this](const Scene::Entity self,
                                      const Scene::Entity target) -> Scene::TransformComponent* {
        Scene::Entity chosen = target;
        if (chosen == Scene::kInvalidEntity || !m_entityManager->IsAlive(chosen)) {
            chosen = m_entityManager->HasComponent<Scene::HierarchyComponent>(self)
                         ? m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent
                         : Scene::kInvalidEntity;
        }
        if (chosen == Scene::kInvalidEntity || chosen == self || !m_entityManager->IsAlive(chosen) ||
            !m_entityManager->HasComponent<Scene::TransformComponent>(chosen)) {
            return nullptr;
        }
        if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(chosen)) {
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(chosen).dirty = true;
        }
        return &m_entityManager->GetComponent<Scene::TransformComponent>(chosen);
    };
    const auto resolveSkeleton = [this](const Scene::Entity self,
                                        const Scene::Entity target) -> Scene::Entity {
        Scene::Entity root = target;
        if (root == Scene::kInvalidEntity || !m_entityManager->IsAlive(root)) {
            root = m_entityManager->HasComponent<Scene::HierarchyComponent>(self)
                       ? m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent
                       : Scene::kInvalidEntity;
        }
        if (root == Scene::kInvalidEntity || !m_entityManager->IsAlive(root)) {
            return Scene::kInvalidEntity;
        }
        // Breadth first, so the skeleton nearest the target wins.
        std::vector<Scene::Entity> queue{root};
        for (std::size_t next = 0U; next < queue.size() && next < 4096U; ++next) {
            const Scene::Entity candidate = queue[next];
            if (m_entityManager->HasComponent<Scene::Skeleton3DComponent>(candidate)) {
                return candidate;
            }
            const std::span<const Scene::Entity> children =
                m_sceneGraph->GetCachedChildren(*m_entityManager, candidate);
            queue.insert(queue.end(), children.begin(), children.end());
        }
        return Scene::kInvalidEntity;
    };
    // A clip's tracks for other objects: each object under the animated one (or that object
    // itself) whose name matches, posed in its own local space.
    const auto poseObjectTracks = [this](const Scene::Entity self, const Scene::Entity target,
                                         const Asset::AnimationClipAsset& clip, const double timeSeconds) {
        if (clip.objects.empty()) {
            return;
        }
        Scene::Entity root = target;
        if (root == Scene::kInvalidEntity || !m_entityManager->IsAlive(root)) {
            root = m_entityManager->HasComponent<Scene::HierarchyComponent>(self)
                       ? m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent
                       : Scene::kInvalidEntity;
        }
        if (root == Scene::kInvalidEntity || !m_entityManager->IsAlive(root)) {
            return;
        }
        std::vector<Scene::Entity> queue{root};
        for (std::size_t next = 0U; next < queue.size() && next < 4096U; ++next) {
            const Scene::Entity candidate = queue[next];
            if (candidate != self && m_entityManager->HasComponent<Scene::NameComponent>(candidate) &&
                m_entityManager->HasComponent<Scene::TransformComponent>(candidate)) {
                const std::string& name = m_entityManager->GetComponent<Scene::NameComponent>(candidate).name;
                for (const Asset::AnimationAssetBoneTrack& track : clip.objects) {
                    if (track.bone == name && !track.samples.empty()) {
                        Scene::WriteAnimatedPose(Scene::SampleAnimationTrack(track.samples, timeSeconds), true, true, true,
                                                    m_entityManager->GetComponent<Scene::TransformComponent>(candidate));
                        if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(candidate)) {
                            m_entityManager->GetComponent<Scene::WorldTransformComponent>(candidate).dirty = true;
                        }
                        break;
                    }
                }
            }
            const std::span<const Scene::Entity> children =
                m_sceneGraph->GetCachedChildren(*m_entityManager, candidate);
            queue.insert(queue.end(), children.begin(), children.end());
        }
    };
    // Root motion is measured in the skeleton's space; the target moves in its parent's. Both go
    // through world space, composed from the local transforms up the hierarchy so a transform
    // edited this frame (not yet propagated to the world transform) still counts.
    // A Character3D is driven by velocity, so collisions still apply.
    struct Frame {
        Math::Quaternion rotation{};
        Math::Vector3 scale{1.0F, 1.0F, 1.0F};
    };
    const auto worldFrameOf = [this](Scene::Entity entity) {
        Frame frame;
        for (int depth = 0; depth < 1024 && entity != Scene::kInvalidEntity && m_entityManager->IsAlive(entity);
             ++depth) {
            if (m_entityManager->HasComponent<Scene::TransformComponent>(entity)) {
                const auto& local = m_entityManager->GetComponent<Scene::TransformComponent>(entity);
                frame.rotation = Math::Multiply(local.localRotation, frame.rotation);
                frame.scale = Math::Vector3{frame.scale.x * local.localScale.x, frame.scale.y * local.localScale.y,
                                               frame.scale.z * local.localScale.z};
            }
            entity = m_entityManager->HasComponent<Scene::HierarchyComponent>(entity)
                         ? m_entityManager->GetComponent<Scene::HierarchyComponent>(entity).parent
                         : Scene::kInvalidEntity;
        }
        return frame;
    };
    const auto applyRootMotion = [this, &resolveTarget, &worldFrameOf](
                                     const Scene::Entity self, const Scene::Entity target,
                                     const Scene::Entity skeletonEntity, const Math::Vector3& delta,
                                     const float stepSeconds) {
        // Root motion drives gameplay movement only while the simulation runs, and a zero step must
        // not overwrite a controller's velocity (knockback, script movement).
        if (m_simulationExecutionMode != SimulationExecutionMode::Running ||
            Math::LengthSquared(delta) <= 1.0e-10F) {
            return;
        }
        const Frame skeletonFrame = worldFrameOf(skeletonEntity);
        const Math::Vector3 world = Math::RotateVector(
            skeletonFrame.rotation, Math::Vector3{delta.x * skeletonFrame.scale.x, delta.y * skeletonFrame.scale.y,
                                                     delta.z * skeletonFrame.scale.z});
        Scene::TransformComponent* const moved = resolveTarget(self, target);
        if (moved == nullptr) {
            return;
        }
        Scene::Entity movedEntity = target;
        if (movedEntity == Scene::kInvalidEntity || !m_entityManager->IsAlive(movedEntity)) {
            movedEntity = m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent;
        }
        if (m_entityManager->HasComponent<Scene::CharacterControllerComponent>(movedEntity)) {
            if (stepSeconds > 0.0F) {
                auto& body = m_entityManager->GetComponent<Scene::CharacterControllerComponent>(movedEntity);
                body.velocity.x = world.x / stepSeconds;
                body.velocity.z = world.z / stepSeconds;
            }
            return;
        }
        const Scene::Entity parent = m_entityManager->HasComponent<Scene::HierarchyComponent>(movedEntity)
                                            ? m_entityManager->GetComponent<Scene::HierarchyComponent>(movedEntity).parent
                                            : Scene::kInvalidEntity;
        const Frame parentFrame = worldFrameOf(parent);
        Math::Quaternion inverse{};
        if (!Math::TryInverse(parentFrame.rotation, inverse)) {
            inverse = Math::Quaternion{};
        }
        const Math::Vector3 unrotated = Math::RotateVector(inverse, world);
        const auto safe = [](const float value) { return std::abs(value) > 1.0e-6F ? value : 1.0F; };
        const Math::Vector3 local{unrotated.x / safe(parentFrame.scale.x), unrotated.y / safe(parentFrame.scale.y),
                                     unrotated.z / safe(parentFrame.scale.z)};
        moved->localPosition = moved->localPosition + local;
    };
    // The skeletons this pass poses, in the order they were posed. TwoBoneIK3D runs at the end of
    // this function and only touches these: its result is a rotation blended over the pose the
    // drivers wrote, so solving a skeleton the drivers did not write this pass would blend the same
    // solve over its own previous result and let a limb creep toward the target instead of reaching
    // it. Which skeletons were posed is exactly what the drivers just decided.
    std::vector<Scene::Entity> posedSkeletons;
    std::unordered_set<Scene::Entity> posedSkeletonSet;
    // A player or tree loaded without its mixer (an older save) runs with the mixer's defaults.
    const auto mixerOf = [this](const Scene::Entity entity) {
        return Scene::ResolveAnimationDriver(*m_entityManager, entity);
    };
    const Scene::AnimationProcessCallback callback =
        physicsStep ? Scene::AnimationProcessCallback::Physics : Scene::AnimationProcessCallback::Frame;
    // Clip events the playhead passed go to the player's script and to its target's.
    // An event is gameplay, not authoring: it exists to run the author's code at a specific frame
    // of a clip. The pose above evaluates while the editor is paused, so the playhead still moves
    // through the clip - but raising the event then would run gameplay side effects (spawn,
    // damage, sound) from an editor that is explicitly not simulating. Gate the events, not the
    // pose.
    const auto raiseAnimationEvents = [this](const Scene::Entity self, Scene::Entity target,
                                             const std::vector<std::string>& events) {
        if (events.empty() || m_simulationExecutionMode != SimulationExecutionMode::Running) {
            return;
        }
        if (target == Scene::kInvalidEntity || !m_entityManager->IsAlive(target)) {
            target = m_entityManager->HasComponent<Scene::HierarchyComponent>(self)
                         ? m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent
                         : Scene::kInvalidEntity;
        }
        for (const Scene::Entity listener : {self, target}) {
            const auto slot = m_blueprints.find(listener);
            if (listener == Scene::kInvalidEntity || slot == m_blueprints.end() || slot->second.instance == nullptr) {
                continue;
            }
            for (const std::string& name : events) {
                const Blueprint::Value args[] = {Blueprint::Value{name}};
                static_cast<void>(slot->second.instance->RaiseEvent("animation_event", args));
            }
        }
    };

    // Montages, first half: a script asks through the MontageSequencer (montage.play / jump_to / stop);
    // the request is carried out here, where the montage files are, and the montage steps once a
    // frame. Its pose goes to the character's AnimationGraph when the graph has a Slot node for it
    // (the graph lays it where the slot is); otherwise it is blended over the whole body after the
    // drivers below (an attack over the walk).
    struct MontageFrame final {
        Scene::Entity player = Scene::kInvalidEntity;
        Scene::Entity skeleton = Scene::kInvalidEntity;
        std::vector<Scene::SkeletonBonePose> pose;
        float weight = 0.0F;
        bool viaSlot = false;
        bool ended = false;
    };
    std::vector<MontageFrame> montageFrames;
    std::unordered_map<Scene::Entity, std::vector<Scene::Entity>> slotGraphsBySkeleton;
    if (!physicsStep) {
        m_entityManager->ForEach<Scene::AnimationGraphComponent>(
            [&](const Scene::Entity graphEntity, Scene::AnimationGraphComponent& graph) {
                graph.slotPoses.clear();
                const bool hasAnySlot = std::any_of(
                    graph.nodes.begin(), graph.nodes.end(), [](const Scene::AnimationGraphNode& node) {
                        return node.kind == Scene::AnimationGraphNodeKind::Slot;
                    });
                if (!hasAnySlot) {
                    return;
                }
                const Scene::Entity graphSkeleton =
                    resolveSkeleton(graphEntity, mixerOf(graphEntity).target);
                if (graphSkeleton != Scene::kInvalidEntity) {
                    slotGraphsBySkeleton[graphSkeleton].push_back(graphEntity);
                }
            });
        const auto montageFor = [this](const Asset::AssetGuid guid) -> const Asset::MotionMontageAsset* {
            if (guid == Asset::kInvalidAssetGuid || !m_assetDatabase) {
                return nullptr;
            }
            MontageCacheEntry& entry = m_animationMontages[guid.value];
            const std::filesystem::path path = m_assetDatabase->Resolve(guid);
            std::error_code error;
            const std::filesystem::file_time_type written = std::filesystem::last_write_time(path, error);
            if (path.empty() || error) {
                return entry.montage.has_value() ? &*entry.montage : nullptr;
            }
            if (path != entry.path || written != entry.written) {
                entry.path = path;
                entry.written = written;
                Asset::MotionMontageAsset loaded;
                if (Asset::LoadMotionMontageAsset(path, loaded)) {
                    entry.montage = std::move(loaded);
                } else {
                    entry.montage.reset();
                }
            }
            return entry.montage.has_value() ? &*entry.montage : nullptr;
        };
        const auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(),
                           [](const unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return text;
        };
        // A montage event reaches the MontageSequencer's script and the script of the object it is under.
        const auto raiseMontageEvent = [this](const Scene::Entity self, const char* event, const std::string& name) {
            if (m_simulationExecutionMode != SimulationExecutionMode::Running) {
                return;
            }
            const Scene::Entity parent = m_entityManager->HasComponent<Scene::HierarchyComponent>(self)
                                                ? m_entityManager->GetComponent<Scene::HierarchyComponent>(self).parent
                                                : Scene::kInvalidEntity;
            for (const Scene::Entity listener : {self, parent}) {
                const auto slot = m_blueprints.find(listener);
                if (listener == Scene::kInvalidEntity || slot == m_blueprints.end() || slot->second.instance == nullptr) {
                    continue;
                }
                const Blueprint::Value args[] = {Blueprint::Value{name}};
                static_cast<void>(slot->second.instance->RaiseEvent(event, args));
            }
        };
        // What a notify's action reaches in the engine: an effect on the right bone, a sound heard from
        // it, the view's shake. `skeletonEntity` is the skeleton the montage poses, where a bone is looked up.
        const auto effectHostFor = [this](const Scene::Entity player, const Scene::Entity skeletonEntity) {
            MontageNotifyEffects::Host host;
            const auto targetOf = [player, skeletonEntity](const Asset::MontageNotifyAction& action) {
                return !action.bone.empty() && skeletonEntity != Scene::kInvalidEntity ? skeletonEntity : player;
            };
            host.startEffect = [this, targetOf](const Asset::MontageNotifyAction& action) -> std::int64_t {
                if (m_vfxWorld == nullptr) {
                    return 0;
                }
                constexpr float kRadians = 0.017453292F;
                Math::Quaternion turned{};
                if (!Math::TryMakeEuler(Math::Vector3{action.rotationDegrees.x * kRadians, action.rotationDegrees.y * kRadians,
                                                      action.rotationDegrees.z * kRadians},
                                        turned)) {
                    turned = Math::Quaternion{};
                }
                const VFX::VfxHandle handle = m_effectAttachments.SpawnAttached(
                    *m_vfxWorld, *m_entityManager, action.asset, targetOf(action), action.bone, action.offset, turned, action.follow);
                return handle.IsValid() ? handle.ToPackedInt64() : 0;
            };
            host.stopEffect = [this](const std::int64_t effect) {
                if (m_vfxWorld != nullptr) {
                    static_cast<void>(m_vfxWorld->Stop(VFX::VfxHandle::FromPackedInt64(effect)));
                }
            };
            host.playSound = [this, player, targetOf](const Asset::MontageNotifyAction& action) {
                if (!m_scriptServices.playSound) {
                    return;
                }
                Math::Vector3 place{};
                Scene::EffectAnchor anchor{};
                Scene::ObjectWorldFrame frame{};
                if (Scene::TryFindEffectAnchor(*m_entityManager, targetOf(action), action.bone, anchor) &&
                    Scene::TryResolveEffectAnchorFrame(*m_entityManager, anchor, action.offset, Math::Quaternion{}, frame)) {
                    place = frame.position;
                } else if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(player)) {
                    place = m_entityManager->GetComponent<Scene::WorldTransformComponent>(player).worldPosition;
                }
                m_scriptServices.playSound(action.asset,
                                           Blueprint::Vec3Value{static_cast<double>(place.x), static_cast<double>(place.y),
                                                                static_cast<double>(place.z)},
                                           static_cast<double>(action.volume), true);
            };
            host.shakeCamera = [this](const Asset::MontageNotifyAction& action) {
                if (m_scriptServices.cameraShake) {
                    m_scriptServices.cameraShake(static_cast<double>(action.shakeStrength), static_cast<double>(action.shakeSeconds));
                }
            };
            return host;
        };
        for (const Scene::Entity entity :
             CollectFixedStepOrder<Scene::MontageSequencerComponent>(*m_entityManager, *m_sceneGraph)) {
            Scene::MontageSequencerComponent& player = m_entityManager->GetComponent<Scene::MontageSequencerComponent>(entity);
            std::vector<Scene::MontageEvent> events;
            if (player.request != Scene::MontageRequest::None) {
                const Scene::MontageRequest request = player.request;
                player.request = Scene::MontageRequest::None;
                if (request == Scene::MontageRequest::Play) {
                    const std::string wanted = lower(player.requestMontage);
                    // Its slots, then its linked library's montages (by the library's name or the file's).
                    std::vector<std::pair<Asset::AssetGuid, std::string>> offered;
                    for (std::size_t i = 0U; i < 8U; ++i) {
                        offered.emplace_back(player.MontageAt(i), std::string{});
                    }
                    if (player.libraryRef != Asset::AssetGuid{}) {
                        Asset::MontageLibraryAsset library;
                        const std::filesystem::path libraryPath = m_assetDatabase->Resolve(player.libraryRef);
                        if (!libraryPath.empty() && Asset::LoadMontageLibraryAsset(libraryPath, library)) {
                            for (const Asset::MontageLibraryEntry& entry : library.entries) {
                                offered.emplace_back(entry.montage, entry.name);
                            }
                        }
                    }
                    for (const auto& [guid, libraryName] : offered) {
                        const Asset::MotionMontageAsset* const montage = montageFor(guid);
                        if (montage == nullptr || (lower(m_assetDatabase->Resolve(guid).stem().string()) != wanted &&
                                                   lower(libraryName) != wanted)) {
                            continue;
                        }
                        if (player.IsPlaying() && player.playing != guid) {
                            player.playback = Scene::MontagePlayback{};   // another montage takes over
                        }
                        if (Scene::StartMontage(*montage, player.playback, player.requestSection)) {
                            // A restart closes no notify state: what the old run held stops here.
                            m_montageNotifyEffects.StopStates(entity, effectHostFor(entity, Scene::kInvalidEntity));
                            player.playing = guid;
                            player.playingName = m_assetDatabase->Resolve(guid).stem().string();
                        }
                        break;
                    }
                } else if (const Asset::MotionMontageAsset* const montage = montageFor(player.playing)) {
                    if (request == Scene::MontageRequest::JumpTo) {
                        static_cast<void>(Scene::JumpToMontageSection(*montage, player.playback, player.requestSection));
                    } else {
                        Scene::StopMontage(*montage, player.playback, events);
                    }
                }
            }
            const Asset::MotionMontageAsset* const montage = montageFor(player.playing);
            const Scene::Entity skeletonEntity = resolveSkeleton(entity, Scene::kInvalidEntity);
            if (montage != nullptr && player.IsPlaying()) {
                Scene::StepMontage(*montage, player.playback, animDeltaSeconds, events);
                player.curveValues.clear();
                for (const Asset::MontageCurve& curve : montage->curves) {
                    player.curveValues.emplace_back(curve.name,
                                                    Asset::EvaluateMontageCurve(*montage, curve.name, player.playback.time));
                }
                if (skeletonEntity != Scene::kInvalidEntity) {
                    MontageFrame frame;
                    frame.player = entity;
                    frame.skeleton = skeletonEntity;
                    frame.weight = player.playback.weight;
                    frame.pose = Scene::PoseMontage(*montage, player.playback.time, clipFor,
                                                       m_entityManager->GetComponent<Scene::Skeleton3DComponent>(skeletonEntity));
                    // A graph posing the same skeleton with a Slot node for this montage's slot takes it.
                    if (const auto slotGraphsIt = slotGraphsBySkeleton.find(skeletonEntity);
                        slotGraphsIt != slotGraphsBySkeleton.end() && !frame.pose.empty()) {
                        for (const Scene::Entity graphEntity : slotGraphsIt->second) {
                            if (frame.viaSlot) {
                                break;
                            }
                            Scene::AnimationGraphComponent& graph =
                                m_entityManager->GetComponent<Scene::AnimationGraphComponent>(graphEntity);
                            // A graph linked to another MontageSequencer leaves this one's montages alone.
                            if (graph.montageSequencer != Scene::kInvalidEntity &&
                                graph.montageSequencer != entity &&
                                m_entityManager->IsAlive(graph.montageSequencer)) {
                                continue;
                            }
                            const bool hasSlot = std::any_of(graph.nodes.begin(), graph.nodes.end(),
                                                             [&](const Scene::AnimationGraphNode& node) {
                                return node.kind == Scene::AnimationGraphNodeKind::Slot &&
                                       (node.parameter.empty() ? std::string("DefaultSlot") : node.parameter) == montage->slot;
                            });
                            if (!hasSlot) {
                                continue;
                            }
                            Scene::AnimationGraphSlotPose slot;
                            slot.slot = montage->slot;
                            slot.weight = frame.weight;
                            for (const Scene::SkeletonBonePose& bone : frame.pose) {
                                slot.bones.push_back(Scene::AnimationGraphSlotBone{bone.position, bone.rotation, bone.scale});
                            }
                            graph.slotPoses.push_back(std::move(slot));
                            frame.viaSlot = true;
                        }
                    }
                    montageFrames.push_back(std::move(frame));
                }
            }
            const std::string endedPlayingName = player.playingName;
            for (const Scene::MontageEvent& event : events) {
                switch (event.kind) {
                    case Scene::MontageEvent::Kind::Notify: raiseMontageEvent(entity, "montage_notify", event.name); break;
                    case Scene::MontageEvent::Kind::NotifyBegin: raiseMontageEvent(entity, "montage_notify_begin", event.name); break;
                    case Scene::MontageEvent::Kind::NotifyEnd: raiseMontageEvent(entity, "montage_notify_end", event.name); break;
                    case Scene::MontageEvent::Kind::Ended: raiseMontageEvent(entity, "montage_ended", endedPlayingName); break;
                }
            }
            if (!m_entityManager->IsAlive(entity) ||
                !m_entityManager->HasComponent<Scene::MontageSequencerComponent>(entity)) {
                continue;
            }
            Scene::MontageSequencerComponent& livePlayer =
                m_entityManager->GetComponent<Scene::MontageSequencerComponent>(entity);
            {
                const MontageNotifyEffects::Host effectHost = effectHostFor(entity, skeletonEntity);
                if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
                    m_montageNotifyEffects.Run(entity, events, effectHost);
                }
                // The pose an effect belongs to is going (blending out, stopped): the effect goes with it.
                if (!livePlayer.IsPlaying() || livePlayer.playback.phase == Scene::MontagePhase::BlendOut) {
                    m_montageNotifyEffects.StopStates(entity, effectHost);
                }
            }
            if (!livePlayer.IsPlaying() && livePlayer.playing != Asset::kInvalidAssetGuid) {
                // Ended: an undriven skeleton goes back to its rest pose (after the drivers, below).
                if (skeletonEntity != Scene::kInvalidEntity && m_entityManager->IsAlive(skeletonEntity)) {
                    MontageFrame frame;
                    frame.player = entity;
                    frame.skeleton = skeletonEntity;
                    frame.ended = true;
                    montageFrames.push_back(std::move(frame));
                }
                livePlayer.playing = Asset::kInvalidAssetGuid;
                livePlayer.playingName.clear();
                livePlayer.curveValues.clear();
            }
        }
        // A character that is gone takes the effects that rode it with it.
        m_montageNotifyEffects.Prune([this](const Scene::Entity player) {
            return m_entityManager->IsAlive(player) && m_entityManager->HasComponent<Scene::MontageSequencerComponent>(player);
        });
    }

    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::AnimationSequencerComponent>(*m_entityManager, *m_sceneGraph)) {
        if (!m_entityManager->IsAlive(entity) ||
            !m_entityManager->HasComponent<Scene::AnimationSequencerComponent>(entity)) {
            continue;
        }
        Scene::AnimationSequencerComponent& player =
            m_entityManager->GetComponent<Scene::AnimationSequencerComponent>(entity);
        const Scene::AnimationDriverComponent mixer = mixerOf(entity);
        if (!Scene::IsAnimationDriverRunningOnClock(mixer, callback)) {
            continue;
        }
        const Asset::AnimationClipAsset* const clip = clipFor(player.clip);
        if (clip == nullptr) {
            continue; // not set, still loading, or failed - the player waits
        }
        // A skeletal clip poses a skeleton: the target when it is one, else the first Skeleton3D
        // under it (a character's AnimationSequencer targets the character; its skeleton is inside).
        if (clip->IsSkeletal()) {
            const Scene::Entity skeletonEntity = resolveSkeleton(entity, mixer.target);
            if (skeletonEntity == Scene::kInvalidEntity) {
                continue;
            }
            Scene::Skeleton3DComponent& skeleton =
                m_entityManager->GetComponent<Scene::Skeleton3DComponent>(skeletonEntity);
            if (player.playRequested) {
                // A script's Play Animation: from the start, through the mixer's transition.
                player.playRequested = false;
                Scene::PlayAnimationSequencer(player, Scene::TransformComponent{}, clip->durationSeconds);
            } else if (!player.hasStartPose && player.autoplay &&
                m_simulationExecutionMode == SimulationExecutionMode::Running) {
                Scene::PlayAnimationSequencer(player, Scene::TransformComponent{}, clip->durationSeconds);
            } else if (player.isPlaying && player.playingClip != player.clip) {
                // Switched mid-play (a script, a state change): the new clip takes over from the
                // pose that is there, through the mixer's transition.
                Scene::PlayAnimationSequencer(player, Scene::TransformComponent{}, clip->durationSeconds);
            }
            const bool posed = Scene::StepSkeletalAnimationSequencer(player, *clip, animDeltaSeconds * mixer.speedScale,
                                                                     skeleton, mixer);
            if (posed) {
                if (posedSkeletonSet.insert(skeletonEntity).second) {
                    posedSkeletons.push_back(skeletonEntity);
                }
                poseObjectTracks(entity, mixer.target, *clip, static_cast<double>(player.currentTimeSeconds));
            }
            const std::vector<std::string> firedEvents = player.firedEvents;
            const Math::Vector3 rootMotionDelta = player.rootMotionDelta;
            raiseAnimationEvents(entity, mixer.target, firedEvents);
            if (posed && mixer.rootMotion == Scene::AnimationRootMotionMode::ApplyToTarget &&
                m_entityManager->IsAlive(entity) && m_entityManager->IsAlive(skeletonEntity)) {
                applyRootMotion(entity, mixer.target, skeletonEntity, rootMotionDelta, animDeltaSeconds);
            }
            continue;
        }
        // Resolved before playback starts, so a player with nothing to move never "plays".
        Scene::TransformComponent* const target = resolveTarget(entity, mixer.target);
        if (target == nullptr) {
            continue;
        }
        if (player.playRequested) {
            player.playRequested = false;
            Scene::PlayAnimationSequencer(player, *target, clip->durationSeconds);
        } else if (!player.hasStartPose && player.autoplay &&
            m_simulationExecutionMode == SimulationExecutionMode::Running) {
            Scene::PlayAnimationSequencer(player, *target, clip->durationSeconds);
        }
        if (Scene::StepAnimationSequencer(player, *clip, animDeltaSeconds * mixer.speedScale, *target, mixer)) {
            poseObjectTracks(entity, mixer.target, *clip, static_cast<double>(player.currentTimeSeconds));
        }
        const std::vector<std::string> firedEvents = player.firedEvents;
        raiseAnimationEvents(entity, mixer.target, firedEvents);
    }

    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::AnimationGraphComponent>(*m_entityManager, *m_sceneGraph)) {
        if (!m_entityManager->IsAlive(entity) ||
            !m_entityManager->HasComponent<Scene::AnimationGraphComponent>(entity)) {
            continue;
        }
        const Scene::AnimationDriverComponent mixer = mixerOf(entity);
        if (mixer.processCallback != callback) {
            continue;
        }
        Scene::AnimationGraphComponent& tree = m_entityManager->GetComponent<Scene::AnimationGraphComponent>(entity);
        // Parameters fed from the character: the Character Controller on the tree's target or an
        // object above the tree (the character it sits in), searched up.
        if (std::any_of(tree.parameters.begin(), tree.parameters.end(), [](const Scene::AnimationParameter& p) {
                return p.source != Scene::AnimationParameterSource::Script;
            })) {
            const auto findCharacter = [this](Scene::Entity from) {
                for (int depth = 0; depth < 32 && from != Scene::kInvalidEntity && m_entityManager->IsAlive(from); ++depth) {
                    if (m_entityManager->HasComponent<Scene::CharacterControllerComponent>(from)) {
                        return from;
                    }
                    from = m_entityManager->HasComponent<Scene::HierarchyComponent>(from)
                               ? m_entityManager->GetComponent<Scene::HierarchyComponent>(from).parent
                               : Scene::kInvalidEntity;
                }
                return Scene::kInvalidEntity;
            };
            Scene::Entity character = findCharacter(mixer.target);
            if (character == Scene::kInvalidEntity) {
                character = findCharacter(entity);
            }
            if (character != Scene::kInvalidEntity) {
                const auto& controller = m_entityManager->GetComponent<Scene::CharacterControllerComponent>(character);
                const Math::Quaternion facing = m_entityManager->HasComponent<Scene::TransformComponent>(character)
                                                       ? m_entityManager->GetComponent<Scene::TransformComponent>(character).localRotation
                                                       : Math::Quaternion{};
                static_cast<void>(Scene::WriteCharacterAnimationParameters(tree, controller.realVelocity, controller.upDirection, facing,
                                                                             controller.grounded));
            }
        }
        // A character's tree poses its skeleton, bone by bone; with no skeleton under the target it
        // animates the target object itself.
        const Scene::Entity skeletonEntity = resolveSkeleton(entity, mixer.target);
        if (skeletonEntity != Scene::kInvalidEntity) {
            Scene::Skeleton3DComponent& skeleton =
                m_entityManager->GetComponent<Scene::Skeleton3DComponent>(skeletonEntity);
            const bool posed = Scene::StepSkeletalAnimationGraph(tree, clipFor, animDeltaSeconds * mixer.speedScale,
                                                                   skeleton, mixer);
            if (posed && posedSkeletonSet.insert(skeletonEntity).second) {
                posedSkeletons.push_back(skeletonEntity);
            }
            const std::vector<std::string> firedEvents = tree.firedEvents;
            const Math::Vector3 rootMotionDelta = tree.rootMotionDelta;
            raiseAnimationEvents(entity, mixer.target, firedEvents);
            if (posed && mixer.rootMotion == Scene::AnimationRootMotionMode::ApplyToTarget &&
                m_entityManager->IsAlive(entity) && m_entityManager->IsAlive(skeletonEntity)) {
                applyRootMotion(entity, mixer.target, skeletonEntity, rootMotionDelta, animDeltaSeconds);
            }
            continue;
        }
        Scene::TransformComponent* const target = resolveTarget(entity, mixer.target);
        if (target != nullptr) {
            static_cast<void>(
                Scene::StepAnimationGraph(tree, clipFor, animDeltaSeconds * mixer.speedScale, *target, mixer));
            const std::vector<std::string> firedEvents = tree.firedEvents;
            raiseAnimationEvents(entity, mixer.target, firedEvents);
        }
    }

    // Montages, second half: a montage no Slot node took is blended over the whole body, over what
    // the drivers posed (or the rest pose when nothing did).
    for (const MontageFrame& frame : montageFrames) {
        if (frame.viaSlot || !m_entityManager->IsAlive(frame.skeleton) ||
            !m_entityManager->HasComponent<Scene::Skeleton3DComponent>(frame.skeleton)) {
            continue;
        }
        Scene::Skeleton3DComponent& skeleton = m_entityManager->GetComponent<Scene::Skeleton3DComponent>(frame.skeleton);
        const bool driven = posedSkeletonSet.contains(frame.skeleton);
        if (frame.ended) {
            if (!driven) {
                skeleton.pose.clear();
            }
            continue;
        }
        if (!driven) {
            skeleton.pose.clear();
        }
        if (Scene::BlendBonePoses(skeleton, frame.pose, frame.weight) && !driven) {
            if (posedSkeletonSet.insert(frame.skeleton).second) {
                posedSkeletons.push_back(frame.skeleton);
            }
        }
    }

    // Bone modifiers correct the pose the drivers just wrote, in the same pass that wrote it: IK
    // pulls a limb onto the target its animation cannot know about (a foot on uneven ground, a hand
    // on a moving prop), and it has to happen before the attachment pass puts anything in that hand.
    // The report is discarded on purpose - a refused chain recorded why in its own runtime fields.
    //
    // IK is authoring too. A skeleton no clip animates - a rig being edited, a prop with no player - is not
    // "posed" by any driver, and the IK passes used to skip it: the limb only followed its target in the game,
    // where a clip was running, and could not be set up in the editor at all. Such a skeleton is now solved from
    // the pose the author left (see AuthoredIkPose), on the frame clock, with nothing about gravity or the
    // simulation involved.
    std::vector<Scene::Entity> authoredSkeletons;
    std::unordered_set<Scene::Entity> authoredSkeletonSet;
    if (!physicsStep) {
        const auto consider = [&](const Scene::Entity skeletonEntity) {
            if (!m_entityManager->IsAlive(skeletonEntity) ||
                !m_entityManager->HasComponent<Scene::Skeleton3DComponent>(skeletonEntity) ||
                posedSkeletonSet.contains(skeletonEntity) ||
                authoredSkeletonSet.contains(skeletonEntity)) {
                return;
            }
            Scene::Skeleton3DComponent& skeleton = m_entityManager->GetComponent<Scene::Skeleton3DComponent>(skeletonEntity);
            if (!skeleton.enabled || skeleton.bones.empty()) {
                return;
            }
            const auto samePose = [](const std::vector<Scene::SkeletonBonePose>& left,
                                     const std::vector<Scene::SkeletonBonePose>& right) {
                if (left.size() != right.size()) {
                    return false;
                }
                for (std::size_t index = 0U; index < left.size(); ++index) {
                    const Scene::SkeletonBonePose& a = left[index];
                    const Scene::SkeletonBonePose& b = right[index];
                    if (a.position.x != b.position.x || a.position.y != b.position.y || a.position.z != b.position.z ||
                        a.rotation.x != b.rotation.x || a.rotation.y != b.rotation.y || a.rotation.z != b.rotation.z ||
                        a.rotation.w != b.rotation.w || a.scale.x != b.scale.x || a.scale.y != b.scale.y ||
                        a.scale.z != b.scale.z) {
                        return false;
                    }
                }
                return true;
            };
            AuthoredIkPose& entry = m_authoredIkPoses[skeletonEntity];
            if (samePose(skeleton.pose, entry.written)) {
                skeleton.pose = entry.base;
            } else {
                entry.base = skeleton.pose;
            }
            authoredSkeletonSet.insert(skeletonEntity);
            authoredSkeletons.push_back(skeletonEntity);
        };
        m_entityManager->ForEach<Scene::TwoBoneIK3DComponent>(
            [&consider](const Scene::Entity, const Scene::TwoBoneIK3DComponent& chain) { consider(chain.skeleton); });
        m_entityManager->ForEach<Scene::FullBodyIK3DComponent>(
            [&consider](const Scene::Entity, const Scene::FullBodyIK3DComponent& solve) { consider(solve.skeleton); });
        for (auto it = m_authoredIkPoses.begin(); it != m_authoredIkPoses.end();) {
            it = !authoredSkeletonSet.contains(it->first) ? m_authoredIkPoses.erase(it) : std::next(it);
        }
        posedSkeletons.insert(posedSkeletons.end(), authoredSkeletons.begin(), authoredSkeletons.end());
    }
    static_cast<void>(Scene::SyncTwoBoneIK3DObjects(*m_entityManager, *m_sceneGraph, posedSkeletons));
    // The whole-body solve runs after the limb chains: the chains have planted what they were asked
    // to, and this reconciles those placements with every other pull in one pose. Its report is
    // discarded for the same reason - a refused solve recorded why in its own runtime fields.
    static_cast<void>(Scene::SyncFullBodyIK3DObjects(*m_entityManager, *m_sceneGraph, posedSkeletons));
    for (const Scene::Entity skeletonEntity : authoredSkeletons) {
        m_authoredIkPoses[skeletonEntity].written =
            m_entityManager->GetComponent<Scene::Skeleton3DComponent>(skeletonEntity).pose;
    }

    if (!physicsStep && m_animationClips.size() > 64U) {
        // Drop clips nothing references any more, so an unused clip does not stay loaded indefinitely.
        std::unordered_set<std::uint64_t> referenced;
        m_entityManager->ForEach<Scene::AnimationSequencerComponent>(
            [&referenced](const Scene::Entity, const Scene::AnimationSequencerComponent& player) {
                if (player.clip != Asset::kInvalidAssetGuid) {
                    referenced.insert(player.clip.value);
                }
                if (player.playingClip != Asset::kInvalidAssetGuid) {
                    referenced.insert(player.playingClip.value);
                }
                for (const Asset::AssetGuid& libClip : player.library) {
                    if (libClip != Asset::kInvalidAssetGuid) {
                        referenced.insert(libClip.value);
                    }
                }
            });
        m_entityManager->ForEach<Scene::AnimationGraphComponent>(
            [&referenced, this](const Scene::Entity, const Scene::AnimationGraphComponent& tree) {
                for (const Scene::AnimationGraphNode& node : tree.nodes) {
                    if (node.clip != Asset::kInvalidAssetGuid) {
                        referenced.insert(node.clip.value);
                    }
                    for (const Scene::AnimationBlendPoint& point : node.blendPoints) {
                        if (point.clip != Asset::kInvalidAssetGuid) {
                            referenced.insert(point.clip.value);
                        }
                    }
                }
                if (tree.sequencer != Scene::kInvalidEntity && m_entityManager->IsAlive(tree.sequencer) &&
                    m_entityManager->HasComponent<Scene::AnimationSequencerComponent>(tree.sequencer)) {
                    const auto& seq = m_entityManager->GetComponent<Scene::AnimationSequencerComponent>(tree.sequencer);
                    if (seq.clip != Asset::kInvalidAssetGuid) {
                        referenced.insert(seq.clip.value);
                    }
                    for (const Asset::AssetGuid& libClip : seq.library) {
                        if (libClip != Asset::kInvalidAssetGuid) {
                            referenced.insert(libClip.value);
                        }
                    }
                }
            });
        m_entityManager->ForEach<Scene::MontageSequencerComponent>(
            [&referenced, this](const Scene::Entity, const Scene::MontageSequencerComponent& player) {
                const auto markMontage = [&referenced, this](const Asset::AssetGuid guid) {
                    if (guid == Asset::kInvalidAssetGuid) {
                        return;
                    }
                    const auto it = m_animationMontages.find(guid.value);
                    if (it == m_animationMontages.end() || !it->second.montage.has_value()) {
                        return;
                    }
                    for (const Asset::MontageSegment& segment : it->second.montage->segments) {
                        if (segment.clip != Asset::kInvalidAssetGuid) {
                            referenced.insert(segment.clip.value);
                        }
                    }
                };
                markMontage(player.playing);
                for (std::size_t i = 0U; i < 8U; ++i) {
                    markMontage(player.MontageAt(i));
                }
            });
        std::erase_if(m_animationClips, [&referenced](const auto& entry) { return !referenced.contains(entry.first); });
    }
}

void EngineCore::SyncBoneAttachment3DObjects() {
    // The resolution rules live with the scene they act on (Scene::SyncBoneAttachment3DObjects).
    // What this seam is for is the ORDER: called after the animation step that posed the skeleton and
    // before the graph propagates world transforms, so an attachment lands on the bone in the frame
    // the pose arrives instead of a frame behind its own animation. The report is discarded on
    // purpose - an attachment that could not resolve recorded why in its own runtime fields, which is
    // what the Inspector reads and what a test can pin.
    static_cast<void>(Scene::SyncBoneAttachment3DObjects(*m_entityManager, *m_sceneGraph));
    static_cast<void>(Scene::UpdateSpringBoneSimulator3DObjects(
        *m_entityManager, static_cast<float>(m_frameStats.deltaTimeSeconds)));
}

void EngineCore::UpgradeProjectContentIfNeeded() {
    // Bump when UpgradeSceneContent learns a new rewrite: every project then runs it once more.
    // The engine version alone is not enough - fix builds of one version can add rewrites.
    constexpr int kContentUpgradeRevision = 1;
    const std::filesystem::path& projectRoot = m_config.projectRootDirectory;
    if (m_config.cookedAssetPaths) {
        return; // a shipped install is read-only content; only an authoring project is upgraded
    }
    if (projectRoot.empty() || projectRoot == std::filesystem::path{"."}) {
        return; // no project (tests, tools): nothing to upgrade and nowhere to keep a backup
    }
    std::error_code error;
    if (!std::filesystem::is_directory(m_config.projectContentRoot, error)) {
        return;
    }
    const std::filesystem::path marker = projectRoot / "Saved" / "ContentUpgrade.revision";
    {
        std::ifstream in(marker);
        int stored = 0;
        if (in >> stored && stored >= kContentUpgradeRevision) {
            return;
        }
    }
    const std::filesystem::path backupRoot =
        projectRoot / "Saved" / "UpgradeBackup" / ("revision-" + std::to_string(kContentUpgradeRevision));
    const Scene::SceneContentUpgradeReport report =
        Scene::UpgradeSceneContent(m_config.projectContentRoot, backupRoot);
    if (report.failed > 0U) {
        // Leave the marker unwritten so the next open tries the files that failed again.
        return;
    }
    std::filesystem::create_directories(marker.parent_path(), error);
    std::ofstream out(marker, std::ios::trunc);
    out << kContentUpgradeRevision << '\n';
}

void EngineCore::SyncRagdoll3DObjects() {
    // Normal ragdoll simulation runs only in Running mode (scaled by m_simulationSpeedScale), so ragdolls never
    // collapse in Edit mode or while paused; ragdolls marked `editorPreviewSimulating` still step for the live
    // editor preview.
    const float rawDt = static_cast<float>(m_frameStats.deltaTimeSeconds);
    if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
        static_cast<void>(Scene::UpdateRagdoll3DObjects(
            *m_entityManager, rawDt * m_simulationSpeedScale, /*editorPreviewOnly=*/false));
    } else {
        // An Edit-mode preview in a level with nothing to land on would fall out of view at once.
        // The Entity Editor already gives its preview a studio floor at Y=0; a level gets the same
        // floor only when it has no collider of its own, so authored ground always wins.
        bool hasPreview = false;
        m_entityManager->ForEach<Scene::Ragdoll3DComponent>(
            [&hasPreview](const Scene::Entity, const Scene::Ragdoll3DComponent& ragdoll) {
                hasPreview = hasPreview || ragdoll.editorPreviewSimulating;
            });
        if (!hasPreview) {
            return;
        }
        // A character's own capsule is not ground: a level holding a Character3D would otherwise
        // never get the preview floor.
        bool hasWorldCollider = false;
        m_entityManager->ForEach<Scene::ColliderComponent>(
            [this, &hasWorldCollider](const Scene::Entity entity, const Scene::ColliderComponent&) {
                if (!m_entityManager->HasComponent<Scene::CharacterControllerComponent>(entity)) {
                    hasWorldCollider = true;
                }
            });
        const std::optional<float> previewFloor =
            hasWorldCollider ? std::nullopt : std::optional<float>{0.0F};
        static_cast<void>(Scene::UpdateRagdoll3DObjects(
            *m_entityManager, rawDt, /*editorPreviewOnly=*/true, previewFloor));
    }
}

void EngineCore::SyncCameraFollow() {
    // The skip rules live with the cameras they act on (Scene::UpdateCameraFollow). What this
    // seam is for is the ORDER: after every mover has stepped and before the graph propagates
    // world transforms, so the follow reads the freshest target pose available and the camera's
    // own world transform is current for this frame's render.
    Scene::UpdateCameraFollow(*m_entityManager);
    static_cast<void>(Scene::UpdatePathFollow3DObjects(
        *m_entityManager, static_cast<float>(m_frameStats.deltaTimeSeconds)));
    static_cast<void>(Scene::UpdateSprite3DObjects(
        *m_entityManager, static_cast<float>(m_frameStats.deltaTimeSeconds)));
    static_cast<void>(Scene::UpdateXRObjects3D(*m_entityManager));
    static_cast<void>(Scene::UpdateUIExtendedObjects(
        *m_entityManager, static_cast<float>(m_frameStats.deltaTimeSeconds)));
    static_cast<void>(Scene::UpdateRemoteTransform3DObjects(*m_entityManager));
}

void EngineCore::SyncKinematic3DObjects(const float fixedDeltaTimeSeconds) {
    if (fixedDeltaTimeSeconds <= 0.0F) {
        return;
    }

    // Platforms move before the characters that ride them. A character measures how far its platform
    // travelled since the last step, so the platform's move for this step has to already be in the
    // world when the character asks - otherwise the rider follows one step behind, forever.
    //
    // Collected and ordered rather than iterated in place: two platforms can shove the same crate,
    // and the order they meet it in changes the outcome, so physicsPriority is how an author decides
    // that instead of archetype storage order deciding it for them.
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::Kinematic3DComponent>(*m_entityManager, *m_sceneGraph)) {
        // One call takes the body from its authored target velocity to moved-and-written-back: the
        // easing, the swept move through the world, the push into whatever it walked into, and the
        // velocity it actually ended up with. A body the mover refuses stays exactly where it is.
        static_cast<void>(Physics::StepKinematicBody(*m_entityManager, *m_sceneGraph, *m_collisionSystem,
                                                        entity, fixedDeltaTimeSeconds));
    }
}

void EngineCore::SyncCharacterControllers(const float fixedDeltaTimeSeconds) {
    // Possession is timeless: fill before resolving so a single editor step drives the player
    // even when no variable frame ran Maintain first.
    Scene::MaintainPlayerPossession(*m_entityManager);
    if (fixedDeltaTimeSeconds <= 0.0F) {
        return;
    }

    // Motion comes from possession, not the keyboard: unpossessed bodies stand still, and the
    // resolver below is where each character's pawn input becomes its step's intent.
    // Collected and ordered rather than iterated in place: two characters can push the same body,
    // and the order they meet it in changes the outcome, so physicsPriority is how an author
    // decides that instead of archetype storage order deciding it for them.
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::CharacterControllerComponent>(*m_entityManager, *m_sceneGraph)) {
        const Physics::CharacterMotionInput motion =
            Scene::ResolveCharacterMotion(*m_entityManager, entity);
        // One call takes the body from intent to moved-and-written-back: built-in movement (or,
        // with that off, the velocity a script set), gravity, the move through the world with its
        // step-up, floor snap and platform carry, and the state the next step reads. The bridge
        // refuses a body it cannot step rather than half-moving it, so a refusal is simply a body
        // that stays where it is.
        const Physics::Character3DStepResult report = Physics::StepCharacter3D(
            *m_entityManager, *m_sceneGraph, *m_collisionSystem, entity, motion, m_config.gravity.y,
            fixedDeltaTimeSeconds);
        // A script's jump is one press: the step that saw it took it.
        if (m_entityManager->HasComponent<Scene::CharacterControllerComponent>(entity)) {
            m_entityManager->GetComponent<Scene::CharacterControllerComponent>(entity).scriptJump = false;
        }
        if (!report.stepped) {
            continue;
        }

        // Pushing is the one thing a character does to *other* bodies, so it stays out of the mover
        // and off the read-only world seam: the contacts the move reported are handed to the rigid
        // bodies that were in the way.
        const Scene::CharacterControllerComponent& settings =
            m_entityManager->GetComponent<Scene::CharacterControllerComponent>(entity);
        if (settings.pushRigidBodies) {
            static_cast<void>(Physics::PushBodiesFromCharacterMove(
                *m_entityManager, report.motion.collisions,
                Physics::CharacterDynamicPushPolicy{true, settings.pushStrength, settings.maxPushSpeed,
                                                       fixedDeltaTimeSeconds}));
        }
    }
}

void EngineCore::SyncProjectile3DObjects(const float fixedDeltaTimeSeconds) {
    if (fixedDeltaTimeSeconds <= 0.0F) {
        return;
    }

    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::Projectile3DComponent>(*m_entityManager, *m_sceneGraph)) {
        // One step is one answer: the seam integrates, sweeps the sphere the projectile actually
        // is, resolves the contact through the authored policy and writes the result back. The
        // engine core's job is what happens next - telling the rest of the game that it hit
        // something.
        const Physics::Projectile3DStepResult result =
            Physics::StepProjectile3D(*m_entityManager, *m_sceneGraph, entity, fixedDeltaTimeSeconds);
        if (!result.hasHit) {
            continue;
        }
        // The engine decided the motion; gameplay decides what it means. The contact is queued
        // with its evidence - what was hit, where, how hard, and whether the projectile survived
        // it - on the same bus the area-overlap transitions use.
        m_eventSystem->QueueEvent(Physics::Projectile3DHitEvent{
            entity, result.hitEntity, result.hitPosition, result.hitNormal, result.impactSpeed,
            result.appliedPolicy, result.stoppedOnHit, result.bounceCount});
    }
}

void EngineCore::SyncCollisionLifecycle() {
    const std::vector<Physics::CollisionPair> pairs = m_collisionSystem->DetectCollisions(*m_entityManager);
    m_collisionLifecycleReport = m_collisionLifecycleTracker.Update(pairs);
}

void EngineCore::RaiseContactScriptEvent(const Scene::Entity first, const Scene::Entity second,
                                               const std::string_view event) {
    const Scene::Entity listeners[] = {first, second};
    const Scene::Entity others[] = {second, first};
    for (std::size_t i = 0U; i < 2U; ++i) {
        if (listeners[i] == Scene::kInvalidEntity || !m_entityManager->IsAlive(listeners[i])) {
            continue;
        }
        const auto slot = m_blueprints.find(listeners[i]);
        if (slot == m_blueprints.end() || slot->second.instance == nullptr) {
            continue;
        }
        const bool otherNamed = others[i] != Scene::kInvalidEntity && m_entityManager->IsAlive(others[i]) &&
                                m_entityManager->HasComponent<Scene::NameComponent>(others[i]);
        const Blueprint::Value args[] = {Blueprint::Value{
            otherNamed ? m_entityManager->GetComponent<Scene::NameComponent>(others[i]).name
                       : std::string{}}};
        static_cast<void>(slot->second.instance->RaiseEvent(event, args));
    }
}

void EngineCore::SyncRayCast3DObjects() {
    m_entityManager->ForEach<Scene::RayCast3DComponent>(
        [this](const Scene::Entity entity, Scene::RayCast3DComponent&) {
            static_cast<void>(Physics::StepRayCast3D(*m_entityManager, *m_raycastSystem, entity));
        });
    static_cast<void>(Scene::UpdateShapeCast3DObjects(*m_entityManager));
}

void EngineCore::SyncSpringArm3DObjects(const float fixedDeltaTimeSeconds) {
    // Collected and ordered rather than iterated in place, for the same reason the other movers
    // are: two arms on one rig have an order, and Process physicsPriority is how an author decides
    // it instead of archetype storage order deciding it for them.
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::SpringArm3DComponent>(*m_entityManager, *m_sceneGraph)) {
        // One call takes the arm from its authored state to cast-and-committed: the ray along its
        // own axis, the target length under the margin, the motion law (retraction snaps, extension
        // springs, a disabled arm hands its length back), and every direct child riding the delta.
        // An arm the step refuses keeps the length it had.
        static_cast<void>(Physics::StepSpringArm3D(*m_entityManager, *m_sceneGraph, *m_raycastSystem,
                                                      entity, fixedDeltaTimeSeconds));
    }
}

void EngineCore::SyncNavigation(const float fixedDeltaTimeSeconds) {
    if (m_navigationRuntime == nullptr) {
        return;
    }
    // The listing is this function's job because the ORDER is a frame decision: agents are movers,
    // so they are gathered and sorted by Process physicsPriority exactly like the character,
    // kinematic and spring-arm steps above, and the same tick-mode gates apply.
    const std::vector<Scene::Entity> agents =
        CollectFixedStepOrder<Scene::NavSeeker3DComponent>(*m_entityManager, *m_sceneGraph);
    const Navigation::NavigationSyncReport report =
        m_navigationRuntime->Sync(*m_entityManager, *m_raycastSystem, agents, fixedDeltaTimeSeconds);
    static_cast<void>(Scene::ApplyNavigationObstacles3DToAgents(*m_entityManager));
    // A bake is hundreds of rays, so it is worth a log line: a region that re-rasterizes every frame
    // (a moving volume, or a request nobody clears) is otherwise only visible as a frame-time cliff.
    if (report.bakes > 0U) {
        AE_TRACE("Navigation: {} region mesh(es) baked, {} refused, {} agent(s) stepped, {} without a mesh",
                  report.bakes, report.bakeRefusals, report.agents, report.agentsWithoutMesh);
    }
}

void EngineCore::SyncPerception(const float deltaSeconds) {
    std::vector<Scene::HeardNoise> sharedNoises;
    for (const Scene::Entity emitter :
         CollectFixedStepOrder<Scene::NoiseEmitterComponent>(*m_entityManager, *m_sceneGraph)) {
        auto& noise = m_entityManager->GetComponent<Scene::NoiseEmitterComponent>(emitter);
        Scene::DecayNoiseEmitter(noise, deltaSeconds);
        if (noise.loudness > 0.0F &&
            m_entityManager->HasComponent<Scene::WorldTransformComponent>(emitter)) {
            sharedNoises.push_back(Scene::HeardNoise{
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(emitter)
                    .worldPosition,
                noise.loudness});
        }
    }

    const std::vector<Scene::Entity> sensors =
        CollectFixedStepOrder<Scene::PerceptionComponent>(*m_entityManager, *m_sceneGraph);
    if (sensors.empty()) {
        return;
    }

    struct TaggedSightCandidate final {
        Scene::Entity entity = Scene::kInvalidEntity;
        Math::Vector3 worldPosition{};
    };
    std::vector<TaggedSightCandidate> taggedCandidates;
    for (const Scene::Entity tagged :
         CollectFixedStepOrder<Scene::GameplayTagComponent>(*m_entityManager, *m_sceneGraph)) {
        if (!m_entityManager->HasComponent<Scene::WorldTransformComponent>(tagged)) {
            continue;
        }
        taggedCandidates.push_back(TaggedSightCandidate{
            tagged,
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(tagged).worldPosition});
    }

    const std::unique_ptr<Physics::IRaycastQuerySession> raycastSession =
        m_raycastSystem->CreateQuerySession(*m_entityManager);
    std::vector<Scene::SightTarget> targets;
    targets.reserve(taggedCandidates.size());

    for (const Scene::Entity entity : sensors) {
        if (!m_entityManager->HasComponent<Scene::BlackboardComponent>(entity) ||
            !m_entityManager->HasComponent<Scene::WorldTransformComponent>(entity)) {
            continue; // nowhere to record, or nowhere to stand: sensing needs both
        }
        const Scene::PerceptionComponent& sensor =
            m_entityManager->GetComponent<Scene::PerceptionComponent>(entity);
        const Scene::WorldTransformComponent& sensorWorld =
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(entity);
        targets.clear();
        for (const TaggedSightCandidate& candidate : taggedCandidates) {
            if (candidate.entity == entity ||
                !Scene::HasGameplayTag(
                    m_entityManager->GetComponent<Scene::GameplayTagComponent>(candidate.entity),
                    sensor.watchedTag)) {
                continue;
            }
            targets.push_back(Scene::SightTarget{candidate.entity, candidate.worldPosition});
        }
        const Math::Vector3 forward = Math::RotateVector(
            sensorWorld.worldRotation, Math::Vector3{0.0F, 0.0F, -1.0F});
        const Scene::SightOcclusionQuery occluded =
            [&raycastSession, entity](const Math::Vector3& from, const Math::Vector3& to,
                                      const Scene::Entity target) {
                const Math::Vector3 delta = to - from;
                const float distance =
                    std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
                Physics::RaycastQuery query;
                query.ray.origin = from;
                query.ray.direction = delta * (1.0F / distance);
                query.maxDistance = distance;
                query.ignoreEntity = entity;
                query.excludedEntities = std::span<const Scene::Entity>(&target, 1);
                return raycastSession->Raycast(query).has_value();
            };
        const Scene::SightResult sight = Scene::SenseSight(
            sensorWorld.worldPosition, forward, sensor, targets, occluded);
        const Scene::HearingResult hearing = Scene::SenseHearing(
            sensorWorld.worldPosition, sensor.hearingRadiusMetres, sharedNoises);
        Scene::WritePerceptionResults(
            m_entityManager->GetComponent<Scene::BlackboardComponent>(entity),
            sensor.watchedTag, sight, hearing);
    }
}

void EngineCore::SyncAiBrains(const float deltaSeconds) {
    static_cast<void>(Scene::UpdateSmartObjectAndWorldQuery3D(*m_entityManager, deltaSeconds));
    static_cast<void>(Scene::UpdateStateTree3DObjects(*m_entityManager, deltaSeconds));
    const Scene::BlackboardComponent empty;
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::AiBrainComponent>(*m_entityManager, *m_sceneGraph)) {
        Scene::AiBrainComponent& brain =
            m_entityManager->GetComponent<Scene::AiBrainComponent>(entity);
        const Scene::BlackboardComponent& board =
            m_entityManager->HasComponent<Scene::BlackboardComponent>(entity)
                ? m_entityManager->GetComponent<Scene::BlackboardComponent>(entity)
                : empty;
        const Scene::AiActionSelection selection = Scene::SelectAiAction(brain, board);
        brain.currentScore = selection.score;
        if (selection.changed) {
            brain.currentAction = selection.actionId;
            m_eventSystem->QueueEvent(
                Ai::AiActionSelected{entity, selection.actionId, selection.score});
        }
    }
}

void EngineCore::SyncCinematic(const float deltaSeconds) {
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::CinematicComponent>(*m_entityManager, *m_sceneGraph)) {
        Scene::CinematicComponent& cinematic =
            m_entityManager->GetComponent<Scene::CinematicComponent>(entity);
        // One-shots outlive the shot that fired them, so the sweep runs whether playing or not.
        for (auto voice = cinematic.liveOneShots.begin(); voice != cinematic.liveOneShots.end();) {
            const Audio::VoiceHandle handle{*voice};
            if (m_audioSystem->GetSourceState(handle) == Audio::VoicePlaybackState::Stopped) {
                m_audioSystem->DestroySource(handle);
                voice = cinematic.liveOneShots.erase(voice);
            } else {
                ++voice;
            }
        }
        const auto triggerAnimations = [this](const std::vector<Scene::CinematicAnimationCue>& cues) {
            for (const Scene::CinematicAnimationCue& cue : cues) {
                if (!m_entityManager->IsAlive(cue.target) ||
                    !m_entityManager->HasComponent<Scene::AnimationSequencerComponent>(cue.target)) {
                    continue;
                }
                Scene::AnimationSequencerComponent& player =
                    m_entityManager->GetComponent<Scene::AnimationSequencerComponent>(cue.target);
                if (cue.clip != Asset::kInvalidAssetGuid) {
                    player.clip = cue.clip;
                }
                // Same load-and-wait rule as SyncAnimation's clipFor: an unready clip skips.
                const Asset::AnimationClipAsset* clip = nullptr;
                if (player.clip != Asset::kInvalidAssetGuid) {
                    auto cached = m_animationClips.find(player.clip.value);
                    if (cached == m_animationClips.end()) {
                        cached = m_animationClips
                                     .emplace(player.clip.value,
                                              m_assetManager->Load<Asset::AnimationClipAsset>(
                                                  player.clip, *m_assetDatabase))
                                     .first;
                    }
                    clip = cached->second.TryGet();
                }
                if (clip == nullptr) {
                    continue;
                }
                const Scene::TransformComponent targetNow =
                    m_entityManager->HasComponent<Scene::TransformComponent>(cue.target)
                        ? m_entityManager->GetComponent<Scene::TransformComponent>(cue.target)
                        : Scene::TransformComponent{};
                Scene::PlayAnimationSequencer(player, targetNow, clip->durationSeconds);
            }
        };
        const auto fireAudio = [this, &cinematic](const std::vector<Scene::CinematicAudioCue>& cues) {
            for (const Scene::CinematicAudioCue& cue : cues) {
                if (cinematic.liveOneShots.size() >= Scene::kMaximumCinematicLiveOneShots) {
                    break; // dense loops must not pile up voices without bound
                }
                Audio::AudioSourceDesc desc;
                desc.audioAssetPath = cue.audioAssetPath;
                desc.volume = cue.volume;
                desc.spatial = cue.spatial;
                desc.minDistance = cue.minDistance;
                desc.maxDistance = cue.maxDistance;
                const Audio::VoiceHandle voice = m_audioSystem->CreateSource(desc);
                if (voice == Audio::kInvalidVoiceHandle) {
                    continue;
                }
                if (cue.spatial) {
                    m_audioSystem->SetSourcePosition(voice, cue.position);
                }
                if (!m_audioSystem->Play(voice)) {
                    m_audioSystem->DestroySource(voice);
                    continue;
                }
                cinematic.liveOneShots.push_back(voice.value);
            }
        };
        if (cinematic.autoplay && !cinematic.isPlaying && !cinematic.finished) {
            const Scene::CinematicPlayResult opened = Scene::PlayCinematic(cinematic);
            for (const std::string& eventId : opened.firedEventIds) {
                m_eventSystem->QueueEvent(Gameplay::CinematicEventFired{entity, eventId, 0.0});
            }
            triggerAnimations(opened.animationCues);
            fireAudio(opened.audioCues);
        }
        const Scene::CinematicStepResult result = Scene::StepCinematic(cinematic, deltaSeconds);
        for (const std::string& eventId : result.firedEventIds) {
            m_eventSystem->QueueEvent(
                Gameplay::CinematicEventFired{entity, eventId, cinematic.currentTimeSeconds});
        }
        triggerAnimations(result.firedAnimationCues);
        fireAudio(result.firedAudioCues);
        if (result.activeCamera != Scene::kInvalidEntity) {
            SetActiveCamera(result.activeCamera);
        }
        if (result.cameraPose.has_value() && result.activeCamera != Scene::kInvalidEntity &&
            m_entityManager->HasComponent<Scene::TransformComponent>(result.activeCamera)) {
            // The move track poses the live shot's camera; the graph propagates it to the world
            // transform Render reads, later this same frame.
            Scene::WriteCinematicCameraPose(
                *result.cameraPose,
                m_entityManager->GetComponent<Scene::TransformComponent>(result.activeCamera));
        }
    }
}

void EngineCore::SyncGameplayAttributes(const float deltaSeconds) {
    for (const Scene::Entity entity :
         CollectFixedStepOrder<Scene::GameplayAttributesComponent>(*m_entityManager, *m_sceneGraph)) {
        Scene::GameplayAttributesComponent& attributes =
            m_entityManager->GetComponent<Scene::GameplayAttributesComponent>(entity);
        Scene::StatusEffectsComponent* status = nullptr;
        if (m_entityManager->HasComponent<Scene::StatusEffectsComponent>(entity)) {
            status = &m_entityManager->GetComponent<Scene::StatusEffectsComponent>(entity);
        }
        const std::vector<Scene::GameplayAttributeTickResult> results =
            Scene::TickGameplayAttributes(attributes, status, deltaSeconds);
        Scene::HealthComponent* health = nullptr;
        if (m_entityManager->HasComponent<Scene::HealthComponent>(entity)) {
            health = &m_entityManager->GetComponent<Scene::HealthComponent>(entity);
        }
        for (const Scene::GameplayAttributeTickResult& result : results) {
            if (result.attributeId == Scene::kReservedHealthAttributeId) {
                // The tick computes health-bound effects but never applies them - it cannot see
                // hit points. Damage lands here through the strike applier and restorative
                // magnitudes through the heal applier, each with its own event.
                if (health != nullptr && result.amount > 0.0F) {
                    const Scene::HealthDamageResult damage =
                        Scene::ApplyHealthDamage(*health, result.amount);
                    if (damage.applied) {
                        m_eventSystem->QueueEvent(Gameplay::HealthDamagedEvent{
                            entity, Scene::kInvalidEntity, Scene::kInvalidEntity, damage.amount,
                            damage.remaining});
                        if (damage.depleted) {
                            m_eventSystem->QueueEvent(Gameplay::HealthDepletedEvent{entity});
                        }
                    }
                }
                if (health != nullptr && result.amount < 0.0F) {
                    const Scene::HealthDamageResult heal =
                        Scene::ApplyHealthHeal(*health, -result.amount);
                    if (heal.applied) {
                        m_eventSystem->QueueEvent(Gameplay::HealthHealedEvent{
                            entity, result.effectId, heal.amount, heal.remaining});
                    }
                }
                continue;
            }
            if (!result.applied) {
                continue;
            }
            if (!result.effectId.empty()) {
                m_eventSystem->QueueEvent(Gameplay::AttributeDamagedEvent{
                    entity, result.attributeId, result.amount, result.remaining});
            }
            if (result.depleted) {
                m_eventSystem->QueueEvent(
                    Gameplay::AttributeDepletedEvent{entity, result.attributeId});
            }
        }
    }
}

void EngineCore::SubmitLagShot(Physics::LagShotReport report) {
    m_pendingLagShots.push_back(std::move(report));
}

Physics::LagTick EngineCore::GetLagTick() const noexcept {
    return m_lagTick;
}

Physics::HitboxLagCompensator& EngineCore::GetLagCompensator() noexcept {
    return m_hitboxLagCompensator;
}

const Physics::HitboxLagCompensator& EngineCore::GetLagCompensator() const noexcept {
    return m_hitboxLagCompensator;
}

void EngineCore::SyncHitbox3DObjects() {
    // Lag history records first, while the scene graph's poses are settled: one snapshot per
    // frame under a 1-based engine tick (prediction ticks map to these app-side - the engine
    // owns the numbering, the server owns the mapping). Recording is side-effect-free, so a
    // game that never resolves lag shots pays only the snapshot.
    ++m_lagTick;
    static_cast<void>(m_hitboxLagCompensator.Record(m_lagTick, *m_entityManager));

    // The scan itself is Physics::SyncHitboxes3D(): the hurtbox snapshot, every fail-closed
    // gate, the symmetric layer/mask acceptance, the damage-channel equality, the exact
    // oriented-box overlap and the bounded per-hitbox strike list. The tick owns WHEN this runs,
    // not what the rules are - and the rules are what needed to be testable on their own.
    Physics::Hitbox3DSyncReport report = Physics::SyncHitboxes3D(*m_entityManager);

    // Submitted lag shots merge here - BEFORE the tracker diffs, never as a second update -
    // so a rewound pair that was already active stays silent instead of exiting every live
    // strike. An empty inbox leaves the report exactly the live scan.
    for (const Physics::LagShotReport& pending : m_pendingLagShots) {
        report.strikes.insert(report.strikes.end(), pending.pairs.begin(), pending.pairs.end());
    }
    m_pendingLagShots.clear();

    // The per-hitbox strike list says "I am touching these right now". What a consequence cares
    // about is the edge - this hit started, this hit ended - so the report is diffed against the
    // previous tick's, and the transitions become the typed events gameplay subscribes to. Damage,
    // knockback and i-frames stay gameplay's: the engine resolves the pairing and says so once.
    const Physics::Hitbox3DStrikeLifecycleReport lifecycle =
        m_hitboxStrikeLifecycleTracker.Update(report);
    for (const Physics::Hitbox3DStrikeTransition& transition : lifecycle.transitions) {
        if (transition.kind == Physics::Hitbox3DStrikeTransitionKind::Entered) {
            m_eventSystem->QueueEvent(Physics::Hitbox3DStrikeEnteredEvent{transition.strike});
            const Scene::HealthDamageResult damage =
                Scene::ApplyHitboxStrikeToHealth(*m_entityManager, transition.strike.hurtbox);
            if (damage.applied) {
                m_eventSystem->QueueEvent(Gameplay::HealthDamagedEvent{
                    damage.entity, transition.strike.hitbox, transition.strike.hurtbox, damage.amount,
                    damage.remaining});
                if (damage.depleted) {
                    m_eventSystem->QueueEvent(Gameplay::HealthDepletedEvent{damage.entity});
                }
            }
        } else {
            m_eventSystem->QueueEvent(Physics::Hitbox3DStrikeExitedEvent{transition.strike});
        }
    }
}

void EngineCore::SyncInteractionArea3DObjects() {
    // The whole per-frame contract lives in Physics::SyncInteractionAreas(): the interactor
    // snapshot (character controllers with a valid collider and a world pose), the per-area
    // refresh behind every fail-closed gate, the symmetric layer/mask acceptance, the exact
    // oriented-box overlap, the bounded candidate list and its overflow flag, and the single
    // deterministic focus. It is a seam rather than more code here because the tick owns WHEN this
    // runs, not what it means - and because the interaction rules are exactly what needed to be
    // testable without standing up an EngineCore.
    static_cast<void>(Physics::SyncInteractionAreas(*m_entityManager));
}

void EngineCore::PublishAreaOverlapLifecycleEvents() {
    const Physics::AreaOverlapQueryResult snapshot =
        Physics::AreaOverlapSystem::Query(*m_entityManager);
    static_cast<void>(Physics::ApplyArea3DOccupancy(*m_entityManager, snapshot));
    const Physics::AreaOverlapLifecycleReport report =
        m_areaOverlapLifecycleTracker.Update(snapshot);

    for (const Physics::AreaOverlapTransition& transition : report.transitions) {
        if (transition.kind == Physics::AreaOverlapTransitionKind::Entered) {
            m_eventSystem->QueueEvent(Physics::AreaOverlapEnteredEvent{transition.pair});
        } else {
            m_eventSystem->QueueEvent(Physics::AreaOverlapExitedEvent{transition.pair});
        }
        // LateUpdate runs after scripts ticked, so slots exist even on frame 1 - no drain needed.
        RaiseContactScriptEvent(
            transition.pair.area, transition.pair.other,
            transition.kind == Physics::AreaOverlapTransitionKind::Entered ? "overlap_enter" : "overlap_exit");
    }

    // Triggers author what the edges MEAN: one-shot, every-enter and while-occupied fire
    // policies with cooldowns and an explicit re-arm, evaluated against the same snapshot and
    // transitions above. A zero first-frame delta freezes trigger clocks but never drops edges.
    const std::vector<Scene::TriggerFiredResult> triggerFires = Scene::UpdateTriggerVolumes(
        *m_entityManager, snapshot, report.transitions, static_cast<float>(m_frameStats.deltaTimeSeconds));
    for (const Scene::TriggerFiredResult& fired : triggerFires) {
        m_eventSystem->QueueEvent(
            Gameplay::TriggerFiredEvent{fired.trigger, fired.interactor, fired.firedCount});
    }
}


} // namespace AE::Core
