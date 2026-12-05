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

void EngineCore::SyncLevelStreamer3DObjects() {
    // Bookkeeping hygiene first: Play/Stop rebuilds every document handle, so a streamer entity
    // that no longer exists must drop its remembered roots AND its failure latch before anything
    // else looks at them - subsequent detection is always through IsAlive(), never blind
    // destruction of a possibly-recycled handle.
    for (auto it = m_levelStreamerLoadedRoots.begin(); it != m_levelStreamerLoadedRoots.end();) {
        if (!m_entityManager->IsAlive(it->first)) {
            it = m_levelStreamerLoadedRoots.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_levelStreamerLoadFailures.begin(); it != m_levelStreamerLoadFailures.end();) {
        if (!m_entityManager->IsAlive(it->first)) {
            it = m_levelStreamerLoadFailures.erase(it);
        } else {
            ++it;
        }
    }

    // Pass 1 (read-only): the viewer point cloud for this tick. The active camera is the common
    // convention (streaming follows the eye); every character controller is a Frostbite-style
    // listener source (split-screen clients each drag their own content in). Finite world poses
    // only - a degenerate camera/contoller pose simply stops being a viewer, it never poisons
    // the decision for everyone else.
    std::vector<Math::Vector3> viewerPositions;
    if (m_activeCamera != Scene::kInvalidEntity &&
        m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
        const Scene::WorldTransformComponent& cameraWorld =
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_activeCamera);
        viewerPositions.push_back(cameraWorld.worldPosition);
    }
    m_entityManager->ForEach<Scene::WorldTransformComponent,
                                Scene::CharacterControllerComponent>(
        [&viewerPositions](const Scene::Entity, const Scene::WorldTransformComponent& world,
                           const Scene::CharacterControllerComponent&) {
            viewerPositions.push_back(world.worldPosition);
        });

    // Pass 2 (read-only snapshot): the safe traversal. The verdict pass below can CREATE
    // entities (levelPath restores any component mix, including another streamer) and DESTROY
    // them (an unload), so iterating LevelStreamer3D components directly while mutating would
    // walk over an exploding candlebox: snapshot handles + world poses here, then close the
    // ForEach before any state moves.
    struct StreamerSnapshot final {
        Scene::Entity entity;
        Math::Vector3 worldPosition;
    };
    std::vector<StreamerSnapshot> streamers;
    m_entityManager->ForEach<Scene::WorldTransformComponent,
                                Scene::LevelStreamer3DComponent>(
        [&streamers](const Scene::Entity entity, const Scene::WorldTransformComponent& world,
                     const Scene::LevelStreamer3DComponent&) {
            if (world.dirty) {
                return; // a streamer whose world pose is out of date must never fake distance math
            }
            streamers.push_back(StreamerSnapshot{entity, world.worldPosition});
        });

    // Pass 3: the verdict per streamer, then the state change it orders. Load requests are
    // time-sliced by kMaximumLevelStreamer3DLoadsPerTick - over-budget requests simply remain
    // pending, and the same verdict re-issues next tick (Frostbite burst budgeting).
    std::size_t loadsIssuedThisTick = 0U;
    for (const StreamerSnapshot& snapshot : streamers) {
        if (!m_entityManager->IsAlive(snapshot.entity) ||
            !m_entityManager->HasComponent<Scene::LevelStreamer3DComponent>(snapshot.entity)) {
            continue; // died inside this very pass (unloaded as part of a parent streamer's subtree)
        }
        Scene::LevelStreamer3DComponent& streamer =
            m_entityManager->GetComponent<Scene::LevelStreamer3DComponent>(snapshot.entity);
        if (!Scene::IsLevelStreamer3DObjectComponentValid(streamer)) {
            continue; // an invalid authoring piece never decides anything
        }

        const Scene::LevelStreamer3DAction action =
            Scene::LevelStreamer3D::EvaluateAction(streamer, snapshot.worldPosition,
                                                         viewerPositions);
        if (action == Scene::LevelStreamer3DAction::RequestLoad) {
            if (m_levelStreamerLoadFailures.find(snapshot.entity) != m_levelStreamerLoadFailures.end()) {
                continue; // latched earlier failure: fail-closed, never a retry storm
            }
            if (loadsIssuedThisTick >= Scene::kMaximumLevelStreamer3DLoadsPerTick) {
                continue; // over budget: stay pending - the same verdict re-issues next tick
            }
            ++loadsIssuedThisTick;
            streamer.loadRequested = true; // set for the duration of the synchronous call
            const std::vector<Scene::Entity> freshRoots =
                m_sceneSerializer->Load(*m_entityManager, std::filesystem::path{streamer.levelPath});
            if (freshRoots.empty()) {
                streamer.loadRequested = false;
                streamer.loaded = false;
                m_levelStreamerLoadFailures.emplace(snapshot.entity, true);
                AE_ERROR("EngineCore: LevelStreamer3D could not load '{}' - latched off "
                          "until the session restarts (fail-closed, never retried)",
                          streamer.levelPath);
                continue;
            }
            m_levelStreamerLoadedRoots[snapshot.entity] = freshRoots;
            streamer.loaded = true;
            streamer.loadRequested = false;
            continue;
        }
        if (action == Scene::LevelStreamer3DAction::RequestUnload) {
            const auto roots = m_levelStreamerLoadedRoots.find(snapshot.entity);
            if (roots != m_levelStreamerLoadedRoots.end()) {
                // Destroy deepest-first so a parent's destruction never observes an already-
                // dead child handle; IsAlive() keeps possibly-recycled handles out of the way.
                const std::function<void(Scene::Entity)> destroySubtree =
                    [this, &destroySubtree](const Scene::Entity current) {
                        if (!m_entityManager->IsAlive(current)) {
                            return;
                        }
                        const std::vector<Scene::Entity> children =
                            m_sceneGraph->GetChildren(*m_entityManager, current);
                        for (const Scene::Entity child : children) {
                            destroySubtree(child);
                        }
                        m_entityManager->DestroyEntity(current);
                    };
                for (const Scene::Entity root : roots->second) {
                    destroySubtree(root);
                }
                m_levelStreamerLoadedRoots.erase(roots);
            }
            m_levelStreamerLoadFailures.erase(snapshot.entity); // unloaded: a future load may retry
            streamer.loaded = false;
            streamer.loadRequested = false;
            continue;
        }
        // LevelStreamer3DAction::None - the hysteresis band holds the line, nothing moves.
    }
}

void EngineCore::SyncReflectionProbe3DObjects() {
    // Pass 1 (read-only): the eye position for this tick. Reflections only exist for the camera.
    std::optional<Math::Vector3> cameraPosition;
    if (m_activeCamera != Scene::kInvalidEntity &&
        m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
        const Math::Vector3& position =
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_activeCamera)
                .worldPosition;
        if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)) {
            cameraPosition = position;
        }
    }

    // Pass 2 (read-only snapshot): snapshots BEFORE any mutation - the sync never creates or
    // destroys entities, but it DOES rewrite runtime fields on the components it walks, and a
    // ForEach-compatible snapshot pass keeps iterator safety explicit (streamer convention).
    struct ProbeSnapshot final {
        Scene::Entity entity;
        Math::Vector3 worldPosition;
        Math::Quaternion worldRotation;
    };
    std::vector<ProbeSnapshot> probes;
    m_entityManager->ForEach<Scene::WorldTransformComponent,
                                Scene::ReflectionProbe3DComponent>(
        [&probes](const Scene::Entity entity, const Scene::WorldTransformComponent& world,
                  const Scene::ReflectionProbe3DComponent&) {
            if (world.dirty) {
                return; // a stale world pose must never fake influence math
            }
            Math::Quaternion rotation{};
            if (!Math::TryNormalize(world.worldRotation, rotation)) {
                rotation = {}; // degenerate rotation falls back to identity
            }
            probes.push_back(ProbeSnapshot{entity, world.worldPosition, rotation});
        });

    // Pass 3: per probe, the influence weight on the eye plus the capture verdict. The local
    // offset undoes translation and then orientation with the conjugate (unit-quaternion
    // inverse) - the same pair editor code uses for world->local math.
    struct CaptureCandidate final {
        Scene::Entity entity;
        float cameraDistanceSquared = 0.0F;
    };
    std::vector<CaptureCandidate> candidates;
    for (const ProbeSnapshot& snapshot : probes) {
        Scene::ReflectionProbe3DComponent& probe =
            m_entityManager->GetComponent<Scene::ReflectionProbe3DComponent>(
                snapshot.entity);
        if (!Scene::IsReflectionProbe3DObjectComponentValid(probe)) {
            probe.cameraInfluenceWeight = 0.0F;
            continue; // invalid authoring never influences, never captures
        }

        Scene::ReflectionProbe3DCaptureFrame frame;
        frame.enabled = probe.enabled;
        frame.updateMode = probe.updateMode;
        frame.updateRequested = probe.updateRequested;
        frame.capturedOnce = probe.capturedOnce;
        float cameraDistanceSquared =
            std::numeric_limits<float>::max();
        if (cameraPosition.has_value()) {
            const Math::Vector3 offset = *cameraPosition - snapshot.worldPosition;
            // Pass 2 normalized the world rotation; the conjugate of a unit quaternion is its
            // inverse, so this undoes orientation with no re-normalization needed.
            const Math::Quaternion inverse{
                -snapshot.worldRotation.x, -snapshot.worldRotation.y, -snapshot.worldRotation.z,
                snapshot.worldRotation.w};
            const Math::Vector3 localPoint = Math::RotateVector(inverse, offset);
            frame.cameraInfluenceWeight = Scene::ResolveReflectionProbe3DInfluenceWeight(
                localPoint, Math::Vector3{probe.size.x * 0.5F, probe.size.y * 0.5F,
                                             probe.size.z * 0.5F});
            frame.hasCameraViewer = true;
            cameraDistanceSquared = Math::LengthSquared(offset);
        }
        probe.cameraInfluenceWeight = frame.hasCameraViewer ? frame.cameraInfluenceWeight : 0.0F;

        if (Scene::ResolveReflectionProbe3DCaptureAction(frame) ==
            Scene::ReflectionProbe3DCaptureAction::Capture) {
            candidates.push_back(CaptureCandidate{snapshot.entity, cameraDistanceSquared});
        }
    }

    // Budgeted service. naive nearest-first STARVES the far probe under continuous demand (with
    // more constant candidates than budget, the nearest always win), so the primary key is the
    // WAIT AGE first - the oldest waiter is served before anyone nearer - then camera distance,
    // then (index,generation). Deterministic across runs AND starvation-free, both measured.
    struct RankedCandidate final {
        Scene::Entity entity;
        float cameraDistanceSquared = 0.0F;
        std::uint32_t waitTicks = 0;
    };
    std::vector<RankedCandidate> ranked;
    ranked.reserve(candidates.size());
    for (const CaptureCandidate& candidate : candidates) {
        const Scene::ReflectionProbe3DComponent& waiting =
            m_entityManager->GetComponent<Scene::ReflectionProbe3DComponent>(
                candidate.entity);
        ranked.push_back(
            RankedCandidate{candidate.entity, candidate.cameraDistanceSquared, waiting.captureWaitTicks});
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const RankedCandidate& lhs, const RankedCandidate& rhs) {
                  if (lhs.waitTicks != rhs.waitTicks) {
                      return lhs.waitTicks > rhs.waitTicks;
                  }
                  if (lhs.cameraDistanceSquared != rhs.cameraDistanceSquared) {
                      return lhs.cameraDistanceSquared < rhs.cameraDistanceSquared;
                  }
                  if (lhs.entity.index != rhs.entity.index) {
                      return lhs.entity.index < rhs.entity.index;
                  }
                  return lhs.entity.generation < rhs.entity.generation;
              });
    // Nobody's capture request DIES on an over-budget tick: Once probes simply have not captured
    // once yet, EveryFrame probes re-decide next tick, and OnDemand keeps its latch set until
    // serviced - while captureWaitTicks makes their queue position increasingly undeniable.
    const std::size_t servicedCount =
        std::min(ranked.size(), Scene::kMaximumReflectionProbeCapturesPerTick);
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        Scene::ReflectionProbe3DComponent& probe =
            m_entityManager->GetComponent<Scene::ReflectionProbe3DComponent>(
                ranked[i].entity);
        if (i < servicedCount) {
            probe.capturedOnce = true;
            probe.updateRequested = false;
            ++probe.captureGeneration;
            probe.captureWaitTicks = 0;
        } else {
            ++probe.captureWaitTicks;
        }
    }
}

void EngineCore::SyncWorldPartition3DObjects() {
    // The viewer cloud is identical to the streamer's: the eye plus every character controller,
    // finite poses only. Rebuild it here instead of sharing scratch so the two syncs stay
    // symmetric with each other while remaining readable one after the other in LateUpdate.
    std::vector<Math::Vector3> viewerPositions;
    if (m_activeCamera != Scene::kInvalidEntity &&
        m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
        viewerPositions.push_back(
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_activeCamera)
                .worldPosition);
    }
    m_entityManager->ForEach<Scene::WorldTransformComponent,
                                Scene::CharacterControllerComponent>(
        [&viewerPositions](const Scene::Entity, const Scene::WorldTransformComponent& world,
                           const Scene::CharacterControllerComponent&) {
            viewerPositions.push_back(world.worldPosition);
        });

    std::vector<Scene::Entity> partitions;
    m_entityManager->ForEach<Scene::WorldPartition3DComponent>(
        [&partitions](const Scene::Entity entity, const Scene::WorldPartition3DComponent&) {
            partitions.push_back(entity);
        });

    for (const Scene::Entity partition : partitions) {
        // The whole partition is rebuilt every tick from its live subtree, so nothing can point
        // at a stale member: components are mutable only through this one place per tick.
        if (!m_entityManager->IsAlive(partition) ||
            !m_entityManager->HasComponent<Scene::WorldPartition3DComponent>(partition)) {
            continue; // Play/Stop mid-walk tore the world down under our feet - stay out of it
        }
        Scene::WorldPartition3DComponent& config =
            m_entityManager->GetComponent<Scene::WorldPartition3DComponent>(partition);
        if (!Scene::IsWorldPartition3DObjectComponentValid(config) ||
            !m_entityManager->HasComponent<Scene::WorldTransformComponent>(partition)) {
            continue; // an invalid partition configures nothing
        }
        const Math::Vector3 gridOrigin =
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(partition)
                .worldPosition;

        // Breadth-first member collection: all descendants that carry a drawable the vis-budget
        // can skip. Nested partitions stop the walk - a partition deep inside another's volume
        // self-manages, so only the closest owning partition ever stamps a membership it does
        // not understand.
        struct MemberSnapshot final {
            Scene::Entity entity;
            Math::Vector3 worldPosition;
            std::optional<Scene::WorldPartition3DCellId> cell;
        };
        std::vector<MemberSnapshot> members;
        std::vector<Scene::Entity> pending;
        pending.push_back(partition);
        while (!pending.empty()) {
            const Scene::Entity current = pending.back();
            pending.pop_back();
            if (!m_entityManager->IsAlive(current)) {
                continue; // the scene graph hands over handles; destruction can invalidate them
            }
            for (const Scene::Entity child :
                 m_sceneGraph->GetCachedChildren(*m_entityManager, current)) {
                if (!m_entityManager->IsAlive(child)) {
                    continue;
                }
                if (m_entityManager->HasComponent<Scene::WorldPartition3DComponent>(
                        child)) {
                    continue; // closest-ancestor-wins: the inner partition claims its subtree
                }
                if (Scene::CarriesWorldPartition3DDrawable(*m_entityManager, child) &&
                    m_entityManager->HasComponent<Scene::WorldTransformComponent>(child)) {
                    const Scene::WorldTransformComponent& world =
                        m_entityManager->GetComponent<Scene::WorldTransformComponent>(child);
                    members.push_back(MemberSnapshot{
                        child, world.worldPosition,
                        Scene::ResolveWorldPartition3DCellIdForPosition(
                            config, gridOrigin, world.worldPosition)});
                }
                pending.push_back(child);
            }
        }

        // Membership attachment is idempotent: the engine owns this runtime component on every
        // drawable descendant, attaches when absent, and re-stamps the owner when an entity has
        // moved between partitions between ticks. AddComponent mutates the ECS, but the member
        // list was snapshotted above, so nothing being iterated here can be invalidated.
        for (const MemberSnapshot& member : members) {
            if (!m_entityManager->HasComponent<Scene::WorldPartition3DMembershipComponent>(
                    member.entity)) {
                m_entityManager->AddComponent<Scene::WorldPartition3DMembershipComponent>(
                    member.entity, Scene::WorldPartition3DMembershipComponent{});
            }
            auto& membership =
                m_entityManager->GetComponent<Scene::WorldPartition3DMembershipComponent>(
                    member.entity);
            membership.partition = partition;
        }

        if (!config.enabled) {
            // A disabled partition willingly shows its whole subtree - fail-open instead of
            // leaving yesterday's fade behind. loadedCellCount reads 0, never a stale count.
            for (const MemberSnapshot& member : members) {
                auto& membership =
                    m_entityManager->GetComponent<Scene::WorldPartition3DMembershipComponent>(
                        member.entity);
                membership.live = true;
            }
            config.loadedCellCount = 0U;
            continue;
        }

        // Occupied cells: priority = nearest member's squared distance to the nearest viewer.
        // The first maximumLoadedCells stay drawn - this is a vis-budget, not a file load.
        std::vector<Scene::WorldPartition3DOccupiedCell> occupied;
        std::unordered_map<std::size_t, std::size_t> occupiedByLinearCell;
        occupiedByLinearCell.reserve(members.size());
        for (const MemberSnapshot& member : members) {
            if (!member.cell.has_value()) {
                continue; // outside the partitioned volume: unmanaged, always renders
            }
            const float memberDistSq =
                Scene::ResolveLevelStreamer3DNearestViewerDistanceSquared(
                    member.worldPosition, viewerPositions)
                    .value_or(std::numeric_limits<float>::max());
            const std::size_t linearIdx =
                Scene::ResolveWorldPartition3DCellLinearIndex(*member.cell, config.cellCounts);
            const auto [it, inserted] = occupiedByLinearCell.emplace(linearIdx, occupied.size());
            if (inserted) {
                occupied.push_back(Scene::WorldPartition3DOccupiedCell{*member.cell, memberDistSq});
            } else if (memberDistSq < occupied[it->second].nearestDistanceSquared) {
                occupied[it->second].nearestDistanceSquared = memberDistSq;
            }
        }
        Scene::SortWorldPartition3DOccupiedCells(occupied, config.cellCounts);
        const std::size_t liveCells = Scene::CountWorldPartition3DAdmittedCells(
            occupied.size(), config.maximumLoadedCells);
        std::unordered_set<std::size_t> admittedLinearCells;
        admittedLinearCells.reserve(liveCells);
        for (std::size_t cellIdx = 0U; cellIdx < liveCells; ++cellIdx) {
            admittedLinearCells.insert(
                Scene::ResolveWorldPartition3DCellLinearIndex(occupied[cellIdx].id, config.cellCounts));
        }
        // Admission wholly-cellular: every member of an admitted cell goes live together, and
        // every member outside it fades together. Unmanaged members never join the verdict.
        for (const MemberSnapshot& member : members) {
            const bool live =
                !member.cell.has_value() ||
                admittedLinearCells.contains(
                    Scene::ResolveWorldPartition3DCellLinearIndex(*member.cell, config.cellCounts));
            auto& membership =
                m_entityManager->GetComponent<Scene::WorldPartition3DMembershipComponent>(
                    member.entity);
            membership.live = live;
        }
        config.loadedCellCount = static_cast<std::uint32_t>(liveCells);
    }
}

void EngineCore::SyncVisibilityRegion3DObjects() {
    // The viewer cloud is identical to the streamer's and the world partition's: the eye plus
    // every character controller, finite poses only. Regions activate on ANY viewer inside.
    std::vector<Math::Vector3> viewerPositions;
    if (m_activeCamera != Scene::kInvalidEntity &&
        m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
        viewerPositions.push_back(
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_activeCamera)
                .worldPosition);
    }
    m_entityManager->ForEach<Scene::WorldTransformComponent,
                                Scene::CharacterControllerComponent>(
        [&viewerPositions](const Scene::Entity, const Scene::WorldTransformComponent& world,
                           const Scene::CharacterControllerComponent&) {
            viewerPositions.push_back(world.worldPosition);
        });

    struct RegionSnapshot final {
        Scene::Entity entity;
        Math::Vector3 origin;
    };
    std::vector<RegionSnapshot> regions;
    m_entityManager->ForEach<Scene::VisibilityRegion3DComponent>(
        [this, &regions](const Scene::Entity entity,
                         Scene::VisibilityRegion3DComponent&) {
            regions.push_back(RegionSnapshot{
                entity,
                m_entityManager->HasComponent<Scene::WorldTransformComponent>(entity)
                    ? m_entityManager->GetComponent<Scene::WorldTransformComponent>(entity)
                          .worldPosition
                    : Math::Vector3{}});
        });
    // NO early-out on an empty region list: Pass 1 must still sweep memberships so a region
    // destroyed THIS tick rebrands its orphan members (live + kInvalidEntity) instead of
    // leaving the stale fade binding forever.

    // active is recomputed for every region, ENABLED OR NOT: a disabled region stays dormant on
    // its members through Pass 1, but its flag still reads honestly for the inspector, and the
    // tick it is re-enabled the verdict is already fresh instead of one frame stale. No viewers
    // at all means fail-open-active: an empty play-in-editor world shows everything.
    for (const RegionSnapshot& region : regions) {
        auto& config =
            m_entityManager->GetComponent<Scene::VisibilityRegion3DComponent>(
                region.entity);
        config.active =
            viewerPositions.empty() ||
            Scene::ResolveVisibilityRegion3DAnyViewerInside(config, region.origin,
                                                               viewerPositions);
    }

    // Pass 1: sweep existing memberships. The snapshot doubles as iteration stability - the ECS
    // is not mutated here, but a by-value copy survives whatever a mid-draw Play/Stop does.
    struct MembershipSnapshot final {
        Scene::Entity entity;
        Scene::Entity region;
    };
    std::vector<MembershipSnapshot> members;
    m_entityManager->ForEach<Scene::VisibilityRegion3DMembershipComponent>(
        [&members](const Scene::Entity entity,
                   const Scene::VisibilityRegion3DMembershipComponent& membership) {
            members.push_back(MembershipSnapshot{entity, membership.region});
        });
    for (const MembershipSnapshot& member : members) {
        if (!m_entityManager->IsAlive(member.entity)) {
            continue; // the membership dies with its mesh
        }
        auto& membership =
            m_entityManager->GetComponent<Scene::VisibilityRegion3DMembershipComponent>(
                member.entity);
        const bool ownerAlive =
            member.region != Scene::kInvalidEntity &&
            m_entityManager->IsAlive(member.region) &&
            m_entityManager->HasComponent<Scene::VisibilityRegion3DComponent>(
                member.region);
        if (!ownerAlive) {
            // The owner is gone or disowned its component: rebrand so Pass 2 can rehome the mesh
            // THIS tick, and fail open exactly the way the renderer gate would anyway.
            membership.region = Scene::kInvalidEntity;
            membership.live = true;
            continue;
        }
        const Scene::VisibilityRegion3DComponent& ownerConfig =
            m_entityManager->GetComponent<Scene::VisibilityRegion3DComponent>(
                member.region);
        const Math::Vector3 ownerOrigin =
            m_entityManager->HasComponent<Scene::WorldTransformComponent>(member.region)
                ? m_entityManager->GetComponent<Scene::WorldTransformComponent>(member.region)
                      .worldPosition
                : Math::Vector3{};
        const bool stillManaged =
            ownerConfig.enabled && Scene::IsVisibilityRegion3DObjectComponentValid(ownerConfig) &&
            Scene::CarriesVisibilityRegion3DDrawable(*m_entityManager, member.entity) &&
            m_entityManager->HasComponent<Scene::WorldTransformComponent>(member.entity) &&
            Scene::ResolveVisibilityRegion3DLayerGate(
                ownerConfig.visibilityLayers,
                Scene::ResolveVisibilityRegion3DDrawableLayers(*m_entityManager, member.entity)) &&
            Scene::ResolveVisibilityRegion3DContainsPoint(
                ownerConfig, ownerOrigin,
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(member.entity)
                    .worldPosition);
        // Managed: the owner's current verdict. Released (walked out, layer gate closed,
        // disabled, mesh component removed): back to live THIS tick - no frame of stale dark.
        membership.live = !stillManaged || ownerConfig.active;
    }

    // Pass 2: discovery. An un-owned drawable (never stamped, or Pass 1 rebranded it to kInvalid
    // on a dead owner) inside an enabled region whose layer gate passes becomes its member. With
    // overlapping regions the drawable stamps the NEAREST one's center; ties resolve in the
    // iteration order the ECS hands regions over, which is ascending entity id - deterministic
    // for content that does not overlap rooms halfway.
    if (regions.empty()) {
        return;
    }
    std::vector<Scene::Entity> drawables;
    m_entityManager->ForEach<Scene::WorldTransformComponent>(
        [this, &drawables](const Scene::Entity entity, const Scene::WorldTransformComponent&) {
            if (!Scene::CarriesVisibilityRegion3DDrawable(*m_entityManager, entity)) {
                return;
            }
            const bool unowned =
                !m_entityManager->HasComponent<Scene::VisibilityRegion3DMembershipComponent>(
                    entity) ||
                m_entityManager
                        ->GetComponent<Scene::VisibilityRegion3DMembershipComponent>(entity)
                        .region == Scene::kInvalidEntity;
            if (unowned) {
                drawables.push_back(entity);
            }
        });
    for (const Scene::Entity drawable : drawables) {
        const Math::Vector3 position =
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(drawable)
                .worldPosition;
        const std::uint32_t meshLayers =
            Scene::ResolveVisibilityRegion3DDrawableLayers(*m_entityManager, drawable);
        float bestDistanceSquared = std::numeric_limits<float>::max();
        Scene::Entity bestRegion = Scene::kInvalidEntity;
        for (const RegionSnapshot& region : regions) {
            const Scene::VisibilityRegion3DComponent& config =
                m_entityManager->GetComponent<Scene::VisibilityRegion3DComponent>(
                    region.entity);
            if (!config.enabled || !Scene::IsVisibilityRegion3DObjectComponentValid(config) ||
                !Scene::ResolveVisibilityRegion3DLayerGate(config.visibilityLayers,
                                                              meshLayers) ||
                !Scene::ResolveVisibilityRegion3DContainsPoint(config, region.origin,
                                                                  position)) {
                continue;
            }
            const float dx = position.x - region.origin.x;
            const float dy = position.y - region.origin.y;
            const float dz = position.z - region.origin.z;
            const float distanceSquared = dx * dx + dy * dy + dz * dz;
            if (bestRegion == Scene::kInvalidEntity || distanceSquared < bestDistanceSquared) {
                bestDistanceSquared = distanceSquared;
                bestRegion = region.entity;
            }
        }
        if (bestRegion == Scene::kInvalidEntity) {
            continue; // outside every region: the drawable stays unmanaged and renders as ever
        }
        const bool activeNow =
            m_entityManager->GetComponent<Scene::VisibilityRegion3DComponent>(bestRegion)
                .active;
        if (!m_entityManager->HasComponent<Scene::VisibilityRegion3DMembershipComponent>(
                drawable)) {
            m_entityManager->AddComponent<Scene::VisibilityRegion3DMembershipComponent>(
                drawable, Scene::VisibilityRegion3DMembershipComponent{});
        }
        auto& membership =
            m_entityManager->GetComponent<Scene::VisibilityRegion3DMembershipComponent>(
                drawable);
        membership.region = bestRegion;
        membership.live = activeNow;
    }
}

void EngineCore::SyncAdaptiveRenderResolution() {
    if (!m_windowedRenderingActive || !m_presentationSurfaceReady || !m_renderDevice->IsUsable()) {
        return;
    }

    // An active editor viewport region means the render target should track that panel's own
    // pixel footprint - not the full window - so its aspect ratio, resolution, and downstream
    // adaptive-resolution scaling all match what will actually be displayed there (see
    // SetEditorViewportRegion()'s own doc comment). Absent one (every standalone runtime/test
    // path), this is exactly the previous full-window behavior.
    std::uint32_t drawableWidth =
        m_editorViewportRegion.has_value() ? static_cast<std::uint32_t>(m_editorViewportRegion->size.x)
                                              : m_windowManager->GetWidth();
    std::uint32_t drawableHeight =
        m_editorViewportRegion.has_value() ? static_cast<std::uint32_t>(m_editorViewportRegion->size.y)
                                               : m_windowManager->GetHeight();
    if (!m_editorViewportRegion.has_value() &&
        m_config.stretchMode == Platform::StretchMode::Viewport) {
        const Window::PresentationLayout layout =
            ComputeWindowPresentationLayout(m_config, drawableWidth, drawableHeight);
        if (layout.width > 0U && layout.height > 0U) {
            drawableWidth = layout.width;
            drawableHeight = layout.height;
            if (!layout.integerScaleAvailable && !m_integerScaleFallbackLogged) {
                AE_WARNING("EngineCore: integer-only viewport scaling cannot fit below the reference "
                            "resolution; using fractional aspect-preserving scaling until an integer scale is available");
                m_integerScaleFallbackLogged = true;
            }
        }
    }
    if (drawableWidth == 0U || drawableHeight == 0U) {
        return;
    }

    const Window::AdaptiveRenderResolution desiredResolution =
        Window::ComputeAdaptiveRenderResolution(drawableWidth, drawableHeight,
                                                    kAdaptiveRenderResolutionLimits,
                                                    m_currentRenderResolutionScale);
    if (desiredResolution.width == 0U || desiredResolution.height == 0U) {
        return;
    }
    if (!m_renderer3D->ResizeTargets(desiredResolution.width, desiredResolution.height) &&
        !m_adaptiveResizeFailureLogged) {
        AE_WARNING("EngineCore: adaptive render-target resize failed; retaining the previous target");
        m_adaptiveResizeFailureLogged = true;
    }
}

void EngineCore::SetProfilerCapture(ProfilerCapture* capture) noexcept {
    m_profilerCapture = capture;
}

ProfilerCapture* EngineCore::GetProfilerCapture() const noexcept {
    return ResolveProfilerCapture();
}

ProfilerCapture* EngineCore::ResolveProfilerCapture() const noexcept {
    return m_profilerCapture != nullptr ? m_profilerCapture : ProfilerCapture::GetGlobalCapture();
}

bool EngineCore::CanSubmitRenderOffMainThread(const Render::IRenderDevice& renderDevice,
                                              const bool multiThreadedRendering,
                                              const Threading::IThreadPool* threadPool) noexcept {
    if (!multiThreadedRendering || threadPool == nullptr) {
        return false;
    }
    // OpenGL contexts have strict thread affinity on the creating/current window thread.
    return renderDevice.GetBackendName() != "OpenGL";
}

EngineCore::FrameRenderPacket EngineCore::PrepareFrameRenderPacket() {
    FrameRenderPacket packet{};
    packet.frameNumber = m_frameStats.frameNumber;
    packet.activeCamera = m_activeCamera;
    packet.physicsInterpolationAlpha = m_pendingPhysicsInterpolationAlpha;
    packet.usableDevice = m_renderDevice != nullptr && m_renderDevice->IsUsable();
    packet.windowedRenderingActive = m_windowedRenderingActive;
    packet.presentationSurfaceReady = m_presentationSurfaceReady;
    packet.backgroundColor = m_config.backgroundColor;
    packet.editorViewportRegion = m_editorViewportRegion;
    packet.prepared = true;

    if (!packet.usableDevice || (packet.windowedRenderingActive && !packet.presentationSurfaceReady)) {
        m_vfxDrawList.Clear();
        return packet;
    }

    if (packet.activeCamera != Scene::kInvalidEntity) {
        if (m_vfxWorld != nullptr) {
            Math::Vector3 cameraPos{};
            Math::Vector3 cameraForward{0.0F, 0.0F, -1.0F};
            if (m_entityManager->IsAlive(packet.activeCamera) &&
                m_entityManager->HasComponent<Scene::WorldTransformComponent>(packet.activeCamera)) {
                const Scene::WorldTransformComponent& camWorld =
                    m_entityManager->GetComponent<Scene::WorldTransformComponent>(packet.activeCamera);
                cameraPos = camWorld.worldPosition;
                Math::Quaternion rot = camWorld.worldRotation;
                if (Math::TryNormalize(rot, rot)) {
                    cameraForward = Math::RotateVector(rot, Math::Vector3{0.0F, 0.0F, -1.0F});
                }
            }
            Render::ParticleRenderBridge::ExtractVfx(*m_vfxWorld, m_vfxDrawList, cameraPos, cameraForward);
            packet.hasVfx = true;
        } else {
            m_vfxDrawList.Clear();
        }
        packet.hasParticles = m_particleRuntime != nullptr && m_particleRuntime->GetInstanceCount() > 0U;
        std::optional<Render::ViewportRect> contentRegion = packet.editorViewportRegion;
        if (!contentRegion.has_value() && packet.windowedRenderingActive &&
            m_config.stretchMode == Platform::StretchMode::Viewport && m_windowManager != nullptr) {
            const Window::PresentationLayout layout = ComputeWindowPresentationLayout(
                m_config, m_windowManager->GetWidth(), m_windowManager->GetHeight());
            if (!layout.integerScaleAvailable && !m_integerScaleFallbackLogged) {
                AE_WARNING("EngineCore: integer-only viewport scaling cannot fit below the reference "
                           "resolution; using fractional aspect-preserving scaling until an integer scale is available");
                m_integerScaleFallbackLogged = true;
            }
            if (layout.width > 0U && layout.height > 0U &&
                (layout.x != 0U || layout.y != 0U || layout.width != m_windowManager->GetWidth() ||
                 layout.height != m_windowManager->GetHeight())) {
                contentRegion = Render::ViewportRect{
                    Math::Vector2i{static_cast<std::int32_t>(layout.x), static_cast<std::int32_t>(layout.y)},
                    Math::Vector2i{static_cast<std::int32_t>(layout.width),
                                   static_cast<std::int32_t>(layout.height)}};
            }
        }
        packet.contentRegion = contentRegion;
        packet.clearPresentationBars =
            contentRegion.has_value() && !packet.editorViewportRegion.has_value();
    } else {
        m_vfxDrawList.Clear();
    }

    packet.multiThreadedSubmission = CanSubmitRenderOffMainThread(
        *m_renderDevice, m_config.multiThreadedRendering, m_threadPool.get());
    return packet;
}

void EngineCore::ExecuteFrameRenderPacket(const FrameRenderPacket& packet) {
    if (!packet.usableDevice || (packet.windowedRenderingActive && !packet.presentationSurfaceReady)) {
        return;
    }
    // Compute first, graphics after: any dispatch enqueued on ComputeSystem this frame is
    // recorded into its OWN command buffer and submitted before the renderer opens a single
    // render pass.
    if (m_computeSystem->GetQueuedDispatchCount() > 0U) {
        std::unique_ptr<Render::ICommandBuffer> computeCommands = m_renderDevice->CreateCommandBuffer();
        if (computeCommands != nullptr) {
            const std::size_t recordedDispatches = m_computeSystem->ExecuteQueuedDispatches(*computeCommands);
            if (recordedDispatches > 0U) {
                m_renderDevice->Submit(std::move(computeCommands));
            }
        } else {
            // No buffer, no honest way to record: drop the queue loudly rather than carrying
            // stale work into a later frame where its resources may already be gone.
            AE_WARNING("EngineCore: render device returned no command buffer for {} queued "
                       "compute dispatch(es) - dropping them",
                       m_computeSystem->GetQueuedDispatchCount());
            m_computeSystem->ClearQueue();
        }
    }

    m_renderer3D->SetUIRuntime(&m_uiRuntime);
    m_renderer3D->SetPhysicsInterpolationAlpha(packet.physicsInterpolationAlpha);
    if (packet.activeCamera != Scene::kInvalidEntity) {
        m_renderer3D->SetVfxDrawList(packet.hasVfx ? &m_vfxDrawList : nullptr);
        if (packet.clearPresentationBars) {
            // Clear the bars before the scaled viewport writes its own region. These are two
            // ordered command submissions drained by the same Present() call.
            m_renderSystem->BeginFrame();
            Render::ICommandBuffer& clearCommands = m_renderSystem->GetFrameCommandBuffer();
            Render::RenderPassDesc clearDesc;
            clearDesc.colorAttachment = Render::kInvalidTextureHandle;
            clearDesc.depthAttachment = Render::kInvalidTextureHandle;
            clearDesc.colorLoadOp = Render::LoadOp::Clear;
            clearDesc.depthLoadOp = Render::LoadOp::DontCare;
            clearDesc.clearColor = packet.backgroundColor;
            clearCommands.BeginRenderPass(clearDesc);
            clearCommands.EndRenderPass();
            m_renderSystem->EndFrame();
        }
        if (packet.contentRegion.has_value()) {
            m_renderer3D->RenderFrameToRegion(*m_entityManager, packet.activeCamera, *packet.contentRegion,
                                              packet.hasParticles ? m_particleRuntime.get() : nullptr);
        } else if (packet.hasParticles) {
            m_renderer3D->RenderFrameWithParticleRuntime(*m_entityManager, packet.activeCamera, *m_particleRuntime);
        } else {
            m_renderer3D->RenderFrame(*m_entityManager, packet.activeCamera);
        }
    } else {
        AE_TRACE("Render (no-op)");
        if (packet.windowedRenderingActive) {
            // An empty editor/game window still needs a real presented frame. Clear the
            // backend's default framebuffer without creating a scene, camera, mesh, or light.
            // This keeps the no-scene state visible and preserves the empty-scene contract.
            // Confined to the editor viewport region (when set) so an empty-scene editor window
            // clears only its own 3D viewport panel, matching every other render path this frame.
            m_renderSystem->BeginFrame();
            Render::ICommandBuffer& commandBuffer = m_renderSystem->GetFrameCommandBuffer();
            Render::RenderPassDesc passDesc;
            passDesc.colorAttachment = Render::kInvalidTextureHandle;
            passDesc.depthAttachment = Render::kInvalidTextureHandle;
            passDesc.colorLoadOp = Render::LoadOp::Clear;
            passDesc.depthLoadOp = Render::LoadOp::DontCare;
            passDesc.clearColor = packet.backgroundColor;
            passDesc.viewportOverride = packet.editorViewportRegion;
            commandBuffer.BeginRenderPass(passDesc);
            commandBuffer.EndRenderPass();
            m_renderSystem->EndFrame();
        }
    }
}

void EngineCore::Render() {
    ProfilerCapture* const capture = ResolveProfilerCapture();
    ScopedDiagnosticSpan renderSpan(capture, DiagnosticCategory::Render,
                                    "EngineCore::Render", 0U, m_frameStats.frameNumber);
    if (!m_pendingRenderPacket.prepared || m_pendingRenderPacket.frameNumber != m_frameStats.frameNumber) {
        m_pendingRenderPacket = PrepareFrameRenderPacket();
    }
    const FrameRenderPacket& packet = m_pendingRenderPacket;
    if (!packet.usableDevice || (packet.windowedRenderingActive && !packet.presentationSurfaceReady)) {
        return;
    }

    if (packet.multiThreadedSubmission && m_threadPool != nullptr) {
        Threading::JobCounter renderCounter;
        m_threadPool->Submit(
            [this, &packet]() {
                ExecuteFrameRenderPacket(packet);
            },
            renderCounter);
        renderCounter.WaitAndHelp(*m_threadPool);
    } else {
        ExecuteFrameRenderPacket(packet);
    }

    if (packet.windowedRenderingActive && packet.presentationSurfaceReady) {
        if (m_postRenderCallback) {
            m_postRenderCallback();
        }
        m_renderDevice->Present();
    }
}


} // namespace AE::Core
