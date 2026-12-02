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

void EngineCore::SyncUIRuntime() {
    if (m_inputSystem == nullptr) {
        return;
    }

    UI::UICoordinateTransform uiTransform;
    std::uint32_t anchorFramebufferWidth = 0U;
    std::uint32_t anchorFramebufferHeight = 0U;
    float anchorContentScaleX = 1.0F;
    float anchorContentScaleY = 1.0F;
    if (m_windowedRenderingActive && m_windowManager != nullptr) {
        const std::uint32_t framebufferWidth = m_windowManager->GetWidth();
        const std::uint32_t framebufferHeight = m_windowManager->GetHeight();
        anchorFramebufferWidth = framebufferWidth;
        anchorFramebufferHeight = framebufferHeight;
        if (framebufferWidth > 0U && framebufferHeight > 0U) {
            float contentScaleX = 1.0F;
            float contentScaleY = 1.0F;
            m_windowManager->GetContentScale(contentScaleX, contentScaleY);
            if (!(contentScaleX > 0.0F) || !std::isfinite(contentScaleX)) {
                contentScaleX = 1.0F;
            }
            if (!(contentScaleY > 0.0F) || !std::isfinite(contentScaleY)) {
                contentScaleY = 1.0F;
            }
            anchorContentScaleX = contentScaleX;
            anchorContentScaleY = contentScaleY;

            std::optional<Render::ViewportRect> outputRegion = m_editorViewportRegion;
            Window::PresentationLayout viewportLayout;
            bool hasProjectViewportLayout = false;
            if (!outputRegion.has_value() && m_config.stretchMode == Platform::StretchMode::Viewport) {
                viewportLayout = ComputeWindowPresentationLayout(m_config, framebufferWidth, framebufferHeight);
                hasProjectViewportLayout = true;
                if (viewportLayout.width > 0U && viewportLayout.height > 0U &&
                    (viewportLayout.x != 0U || viewportLayout.y != 0U ||
                     viewportLayout.width != framebufferWidth || viewportLayout.height != framebufferHeight)) {
                    outputRegion = Render::ViewportRect{
                        Math::Vector2i{static_cast<std::int32_t>(viewportLayout.x),
                                          static_cast<std::int32_t>(viewportLayout.y)},
                        Math::Vector2i{static_cast<std::int32_t>(viewportLayout.width),
                                          static_cast<std::int32_t>(viewportLayout.height)}};
                }
            }

            std::uint32_t projectionWidth = 0U;
            std::uint32_t projectionHeight = 0U;
            if (outputRegion.has_value()) {
                projectionWidth = static_cast<std::uint32_t>(outputRegion->size.x);
                projectionHeight = static_cast<std::uint32_t>(outputRegion->size.y);
            } else {
                const std::uint32_t drawableWidth =
                    hasProjectViewportLayout && viewportLayout.width > 0U ? viewportLayout.width : framebufferWidth;
                const std::uint32_t drawableHeight =
                    hasProjectViewportLayout && viewportLayout.height > 0U ? viewportLayout.height : framebufferHeight;
                const Window::AdaptiveRenderResolution renderSize =
                    Window::ComputeAdaptiveRenderResolution(drawableWidth, drawableHeight,
                                                               kAdaptiveRenderResolutionLimits,
                                                               m_currentRenderResolutionScale);
                projectionWidth = renderSize.width;
                projectionHeight = renderSize.height;
            }

            if (projectionWidth > 0U && projectionHeight > 0U) {
                const float projectionScaleX = outputRegion.has_value()
                                                   ? 1.0F
                                                   : static_cast<float>(projectionWidth) /
                                                         static_cast<float>(framebufferWidth);
                const float projectionScaleY = outputRegion.has_value()
                                                   ? 1.0F
                                                   : static_cast<float>(projectionHeight) /
                                                         static_cast<float>(framebufferHeight);
                const float inputScaleX = contentScaleX * projectionScaleX;
                const float inputScaleY = contentScaleY * projectionScaleY;
                const float inputOffsetX =
                    outputRegion.has_value() ? static_cast<float>(outputRegion->position.x) : 0.0F;
                const float inputOffsetY =
                    outputRegion.has_value() ? static_cast<float>(outputRegion->position.y) : 0.0F;

                switch (m_config.stretchMode) {
                case Platform::StretchMode::Disabled:
                    uiTransform.scaleX = inputScaleX;
                    uiTransform.scaleY = inputScaleY;
                    uiTransform.inputScaleX = inputScaleX;
                    uiTransform.inputScaleY = inputScaleY;
                    uiTransform.inputOffsetX = inputOffsetX;
                    uiTransform.inputOffsetY = inputOffsetY;
                    break;
                case Platform::StretchMode::CanvasItems: {
                    const Window::PresentationLayout canvasLayout = Window::ComputePresentationLayout(
                        projectionWidth, projectionHeight, m_config.windowWidth, m_config.windowHeight,
                        m_config.aspectPolicy, m_config.integerOnlyScaling);
                    uiTransform.scaleX = static_cast<float>(canvasLayout.scaleX);
                    uiTransform.scaleY = static_cast<float>(canvasLayout.scaleY);
                    uiTransform.offsetX = static_cast<float>(canvasLayout.x);
                    uiTransform.offsetY = static_cast<float>(canvasLayout.y);
                    uiTransform.inputScaleX = inputScaleX;
                    uiTransform.inputScaleY = inputScaleY;
                    uiTransform.inputOffsetX = inputOffsetX;
                    uiTransform.inputOffsetY = inputOffsetY;
                    if (!canvasLayout.integerScaleAvailable && !m_integerScaleFallbackLogged) {
                        AE_WARNING("EngineCore: integer-only canvas scaling cannot fit below the reference "
                                    "resolution; using fractional aspect-preserving scaling");
                        m_integerScaleFallbackLogged = true;
                    }
                    break;
                }
                case Platform::StretchMode::Viewport:
                    if (outputRegion.has_value()) {
                        if (hasProjectViewportLayout && !m_editorViewportRegion.has_value()) {
                            uiTransform.scaleX = static_cast<float>(viewportLayout.scaleX);
                            uiTransform.scaleY = static_cast<float>(viewportLayout.scaleY);
                        } else {
                            const Window::PresentationLayout viewportCanvasLayout =
                                Window::ComputePresentationLayout(
                                    projectionWidth, projectionHeight, m_config.windowWidth, m_config.windowHeight,
                                    m_config.aspectPolicy, m_config.integerOnlyScaling);
                            uiTransform.scaleX = static_cast<float>(viewportCanvasLayout.scaleX);
                            uiTransform.scaleY = static_cast<float>(viewportCanvasLayout.scaleY);
                            uiTransform.offsetX = static_cast<float>(viewportCanvasLayout.x);
                            uiTransform.offsetY = static_cast<float>(viewportCanvasLayout.y);
                        }
                    } else if (hasProjectViewportLayout) {
                        uiTransform.scaleX = static_cast<float>(viewportLayout.scaleX) * projectionScaleX;
                        uiTransform.scaleY = static_cast<float>(viewportLayout.scaleY) * projectionScaleY;
                        uiTransform.offsetX = static_cast<float>(viewportLayout.x) * projectionScaleX;
                        uiTransform.offsetY = static_cast<float>(viewportLayout.y) * projectionScaleY;
                    }
                    uiTransform.inputScaleX = inputScaleX;
                    uiTransform.inputScaleY = inputScaleY;
                    uiTransform.inputOffsetX = inputOffsetX;
                    uiTransform.inputOffsetY = inputOffsetY;
                    break;
                }
            }
        }
    }
    // The authored-space size roots anchor against, from the same metrics as the transform so
    // the two can never disagree about which space is which: the reference resolution whenever a
    // stretch mode scales authored pixels onto the target (a shrunken editor viewport region
    // still resolves against the full design space), device points when stretching is off and
    // authored pixels are device pixels. Headless frames set nothing and keep the last size.
    if (anchorFramebufferWidth > 0U && anchorFramebufferHeight > 0U) {
        Math::Vector2 anchorViewport{};
        if (m_config.stretchMode == Platform::StretchMode::Disabled) {
            anchorViewport = Math::Vector2{static_cast<float>(anchorFramebufferWidth) / anchorContentScaleX,
                                              static_cast<float>(anchorFramebufferHeight) / anchorContentScaleY};
        } else {
            anchorViewport = Math::Vector2{static_cast<float>(m_config.windowWidth),
                                              static_cast<float>(m_config.windowHeight)};
        }
        m_uiRuntime.SetViewportSize(anchorViewport);
    }
    if (m_uiPointerOrigin.has_value()) {
        uiTransform.inputOffsetX = m_uiPointerOrigin->x * uiTransform.inputScaleX;
        uiTransform.inputOffsetY = m_uiPointerOrigin->y * uiTransform.inputScaleY;
    }
    // Scale With Screen: a canvas laid out for a reference resolution is fitted to the screen it is
    // shown on - the editor's view, the window, a phone - whole and centred, so what the Designer
    // showed is what any player sees.
    if (const std::optional<Math::Vector2> reference = ScaledCanvasReference()) {
        Math::Vector2 target{0.0F, 0.0F};
        if (m_uiViewportSize.has_value()) {
            target = *m_uiViewportSize;
        } else if (m_windowManager != nullptr) {
            float contentX = 1.0F;
            float contentY = 1.0F;
            m_windowManager->GetContentScale(contentX, contentY);
            target = Math::Vector2{static_cast<float>(m_windowManager->GetWidth()) / std::max(contentX, 0.01F),
                                      static_cast<float>(m_windowManager->GetHeight()) / std::max(contentY, 0.01F)};
        }
        if (target.x > 0.0F && target.y > 0.0F && reference->x > 0.0F && reference->y > 0.0F) {
            const float fit = std::min(target.x / reference->x, target.y / reference->y);
            uiTransform.scaleX = fit;
            uiTransform.scaleY = fit;
            uiTransform.offsetX = (target.x - reference->x * fit) * 0.5F;
            uiTransform.offsetY = (target.y - reference->y * fit) * 0.5F;
            m_uiRuntime.SetViewportSize(*reference);
        }
    }
    if (std::isfinite(m_config.runtimeUiScale) && m_config.runtimeUiScale > 0.0 &&
        std::abs(m_config.runtimeUiScale - 1.0) > 1.0e-4) {
        const float uiScale = static_cast<float>(std::clamp(m_config.runtimeUiScale, 0.25, 4.0));
        uiTransform.scaleX *= uiScale;
        uiTransform.scaleY *= uiScale;
        const Math::Vector2 currentViewport = m_uiRuntime.GetViewportSize();
        if (currentViewport.x > 0.0F && currentViewport.y > 0.0F) {
            m_uiRuntime.SetViewportSize(Math::Vector2{currentViewport.x / uiScale, currentViewport.y / uiScale});
        }
    }
    m_uiRuntime.SetCoordinateTransform(uiTransform);

    // Whether a text is translated is its resolved Auto Translate mode, asked of the scene graph so
    // a label with no component of its own follows the menu it sits in. An entity the scene graph
    // has not resolved yet takes the hierarchy default, Always.
    const UI::UITextLocalization localization{
        &m_localizationService, [this](const Scene::Entity entity) {
            const std::optional<Scene::ResolvedObjectModes> modes = m_sceneGraph->TryGetResolvedObjectModes(entity);
            return !modes.has_value() || modes->autoTranslate == Scene::LocalizeMode::Localized;
        }};
    // UI tweens run on the real frame clock, ungated by pause: a pause menu must fade in while
    // the simulation stands still.
    if (m_timer != nullptr) {
        m_uiRuntime.SetDeltaTime(static_cast<float>(m_timer->GetDeltaTime()));
    }
    {
        // The stage turns on the real frame clock, like UI tweens: a menu keeps turning while paused.
        const auto now = std::chrono::steady_clock::now();
        const float dt = m_uiView3DClock.time_since_epoch().count() == 0
                             ? 0.0F
                             : std::chrono::duration<float>(now - m_uiView3DClock).count();
        m_uiView3DClock = now;
        SyncUIView3DStages(dt);
    }
    m_uiRuntime.Tick(*m_entityManager, *m_inputSystem, localization);
}

std::optional<Math::Vector2> EngineCore::ScaledCanvasReference() {
    // The first shown top-level Canvas that scales with the screen decides the fit.
    std::optional<Math::Vector2> reference;
    m_entityManager->ForEach<Scene::CanvasComponent>([&](const Scene::Entity entity, const Scene::CanvasComponent& canvas) {
        if (reference.has_value() || !canvas.visible || !canvas.scaleWithScreen ||
            canvas.renderMode != Scene::CanvasRenderMode::ScreenSpaceOverlay) {
            return;
        }
        if (m_entityManager->HasComponent<Scene::HierarchyComponent>(entity)) {
            const Scene::Entity parent = m_entityManager->GetComponent<Scene::HierarchyComponent>(entity).parent;
            if (parent != Scene::kInvalidEntity && m_entityManager->IsAlive(parent) &&
                m_entityManager->HasComponent<Scene::CanvasComponent>(parent)) {
                return;   // a screen inside a widget: its widget's root decides
            }
        }
        reference = canvas.referenceResolution.x > 0.0F && canvas.referenceResolution.y > 0.0F ? canvas.referenceResolution
                                                                                              : DeviceScreenSize();
    });
    return reference;
}

Math::Vector2 EngineCore::DeviceScreenSize() {
    // The device's own screen (the primary monitor), read once.
    if (!m_deviceScreenSize.has_value()) {
        Math::Vector2 size{1920.0F, 1080.0F};
        if (m_windowManager != nullptr) {
            for (const Window::MonitorInfo& monitor : m_windowManager->EnumerateMonitors()) {
                if (monitor.width > 0U && monitor.height > 0U) {
                    size = Math::Vector2{static_cast<float>(monitor.width), static_cast<float>(monitor.height)};
                    if (monitor.isPrimary) {
                        break;
                    }
                }
            }
        }
        m_deviceScreenSize = size;
    }
    return *m_deviceScreenSize;
}

Scene::Entity EngineCore::FindWidgetStage(Scene::Entity widget) const {
    // The widget's root Canvas (the topmost Canvas above it), then its child named Stage.
    Scene::Entity root = Scene::kInvalidEntity;
    for (int depth = 0; depth < 256 && m_entityManager->IsAlive(widget); ++depth) {
        if (m_entityManager->HasComponent<Scene::CanvasComponent>(widget)) {
            root = widget;
        }
        if (!m_entityManager->HasComponent<Scene::HierarchyComponent>(widget)) {
            break;
        }
        const Scene::Entity parent = m_entityManager->GetComponent<Scene::HierarchyComponent>(widget).parent;
        if (parent == widget) {
            break;
        }
        widget = parent;
    }
    if (root == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }
    for (const Scene::Entity child : m_sceneGraph->GetCachedChildren(*m_entityManager, root)) {
        if (m_entityManager->HasComponent<Scene::NameComponent>(child) &&
            m_entityManager->GetComponent<Scene::NameComponent>(child).name == Scene::kWidgetStageName) {
            return child;
        }
    }
    return Scene::kInvalidEntity;
}

Scene::Entity EngineCore::FindNamedUnder(const Scene::Entity root, const std::string_view name) const {
    std::vector<Scene::Entity> open{root};
    for (std::size_t i = 0U; i < open.size() && i < 4096U; ++i) {
        const Scene::Entity entity = open[i];
        if (entity != root && m_entityManager->HasComponent<Scene::NameComponent>(entity) &&
            m_entityManager->GetComponent<Scene::NameComponent>(entity).name == name) {
            return entity;
        }
        const std::span<const Scene::Entity> children =
            m_sceneGraph->GetCachedChildren(*m_entityManager, entity);
        open.insert(open.end(), children.begin(), children.end());
    }
    return Scene::kInvalidEntity;
}

std::optional<std::pair<Math::Vector3, Math::Quaternion>> EngineCore::PoseUnder(Scene::Entity entity,
                                                                                           const Scene::Entity ancestor) const {
    // The entity's place in `ancestor`'s space: its local transforms composed up to it.
    Math::Vector3 position{0.0F, 0.0F, 0.0F};
    Math::Quaternion rotation{};
    for (int depth = 0; depth < 256; ++depth) {
        if (entity == ancestor) {
            return std::make_pair(position, rotation);
        }
        if (!m_entityManager->IsAlive(entity) || !m_entityManager->HasComponent<Scene::TransformComponent>(entity)) {
            return std::nullopt;
        }
        const Scene::TransformComponent& local = m_entityManager->GetComponent<Scene::TransformComponent>(entity);
        Math::Quaternion localRotation = local.localRotation;
        if (local.rotationEditMode == Scene::RotationEditMode::Euler) {
            static_cast<void>(Math::TryMakeEuler(local.localEulerRadians, localRotation));
        }
        const Math::Vector3 scaled{position.x * local.localScale.x, position.y * local.localScale.y, position.z * local.localScale.z};
        position = Math::RotateVector(localRotation, scaled) + local.localPosition;
        rotation = Math::Multiply(localRotation, rotation);
        if (!m_entityManager->HasComponent<Scene::HierarchyComponent>(entity)) {
            return std::nullopt;
        }
        entity = m_entityManager->GetComponent<Scene::HierarchyComponent>(entity).parent;
    }
    return std::nullopt;
}

void EngineCore::StripWidgetStage(const Scene::Entity stage) {
    std::vector<Scene::Entity> open{stage};
    for (std::size_t i = 0U; i < open.size() && i < 4096U; ++i) {
        const Scene::Entity entity = open[i];
        if (m_entityManager->HasComponent<Scene::CameraComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::CameraComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::ScriptComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::ScriptComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::Rigid3DComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::Rigid3DComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::CharacterControllerComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::CharacterControllerComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::DirectionalLight3DComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::DirectionalLight3DComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::WorldEnvironment3DComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::WorldEnvironment3DComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::LightComponent>(entity) &&
            m_entityManager->GetComponent<Scene::LightComponent>(entity).type == Scene::LightType::Directional) {
            // A sun would light the whole level: on a Stage, a light is local.
            Scene::LightComponent& light = m_entityManager->GetComponent<Scene::LightComponent>(entity);
            light.type = Scene::LightType::Point;
            light.range = std::max(light.range, 12.0F);
        }
        const std::span<const Scene::Entity> children =
            m_sceneGraph->GetCachedChildren(*m_entityManager, entity);
        open.insert(open.end(), children.begin(), children.end());
    }
}

void EngineCore::SyncUIView3DStages(const float deltaSeconds) {
    // Each 3D View's asset stands on a stage of its own, far below the level: made when the view
    // names it, remade when it names another (or the stage was taken away, as leaving Play does),
    // and turned by its spin every frame. Only what the picture needs is kept on it: its scripts,
    // bodies, controllers and cameras are taken off, so it neither falls nor plays nor takes the view.
    std::vector<Scene::Entity> views;
    m_entityManager->ForEach<Scene::UIView3DComponent>(
        [&views](const Scene::Entity entity, const Scene::UIView3DComponent&) { views.push_back(entity); });
    if (views.empty()) {
        return;
    }
    const std::function<void(Scene::Entity)> destroy = [this, &destroy](const Scene::Entity root) {
        if (!m_entityManager->IsAlive(root)) {
            return;
        }
        for (const Scene::Entity child : m_sceneGraph->GetChildren(*m_entityManager, root)) {
            destroy(child);
        }
        m_entityManager->DestroyEntity(root);
    };
    const std::function<void(Scene::Entity)> strip = [this, &strip](const Scene::Entity entity) {
        if (!m_entityManager->IsAlive(entity)) {
            return;
        }
        if (m_entityManager->HasComponent<Scene::ScriptComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::ScriptComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::CharacterControllerComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::CharacterControllerComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::Rigid3DComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::Rigid3DComponent>(entity);
        }
        if (m_entityManager->HasComponent<Scene::CameraComponent>(entity)) {
            m_entityManager->RemoveComponent<Scene::CameraComponent>(entity);
        }
        for (const Scene::Entity child : m_sceneGraph->GetCachedChildren(*m_entityManager, entity)) {
            strip(child);
        }
    };
    std::uint32_t nextSlot = 0U;
    for (const Scene::Entity entity : views) {
        Scene::UIView3DComponent& view = m_entityManager->GetComponent<Scene::UIView3DComponent>(entity);
        view.stageSlot = nextSlot++;
        const bool lost = view.stageRoot != Scene::kInvalidEntity && !m_entityManager->IsAlive(view.stageRoot);
        if (view.stagedAssetPath != view.assetPath || lost) {
            destroy(view.stageRoot);
            view.stageRoot = Scene::kInvalidEntity;
            view.stagedAssetPath = view.assetPath;
            if (!view.assetPath.empty() && m_sceneSerializer != nullptr) {
                if (std::optional<std::vector<std::byte>> bytes = m_fileSystem->ReadFile(view.assetPath)) {
                    const std::vector<Scene::Entity> roots = m_sceneSerializer->Restore(
                        *m_entityManager, Scene::SceneSnapshot{std::move(*bytes), Scene::SceneAssetType::Prefab});
                    if (roots.size() == 1U) {
                        view.stageRoot = roots.front();
                        strip(view.stageRoot);
                    }
                } else {
                    AE_ERROR("EngineCore: the 3D View's \"{}\" cannot be read", view.assetPath);
                }
            }
        }
        // The widget's own Stage (the Stage tab's world): it is what the view shows. A widget with
        // a 3D View but no Stage shows nothing, and says so once.
        const Math::Vector3 stagePosition = Scene::UIView3DStagePosition(view.stageSlot);
        const Scene::Entity stage = FindWidgetStage(entity);
        if (stage == Scene::kInvalidEntity && !view.missingStageReported) {
            view.missingStageReported = true;
            AE_WARNING("EngineCore: a 3D View has no Stage in its widget, so it shows nothing (open the widget in the Widget Editor)");
        }
        if (stage != view.widgetStage) {
            view.widgetStage = stage;
            view.stageCameraValid = false;
            if (stage != Scene::kInvalidEntity) {
                // Its camera is read once, relative to the Stage, and then taken off: it must
                // never become the game's camera. What would light or shade the whole level from
                // down there (a sun, an environment) is taken off too.
                const Scene::Entity camera = FindNamedUnder(stage, Scene::kWidgetStageCameraName);
                if (camera != Scene::kInvalidEntity) {
                    if (const std::optional<std::pair<Math::Vector3, Math::Quaternion>> pose = PoseUnder(camera, stage)) {
                        view.stageCameraLocalPosition = pose->first;
                        view.stageCameraLocalRotation = pose->second;
                        view.stageCameraValid = true;
                        if (m_entityManager->HasComponent<Scene::CameraComponent>(camera)) {
                            view.stageCameraFieldOfViewDegrees =
                                m_entityManager->GetComponent<Scene::CameraComponent>(camera).fieldOfViewDegrees;
                        }
                    }
                }
                StripWidgetStage(stage);
            }
        }
        if (m_entityManager->IsAlive(stage) && m_entityManager->HasComponent<Scene::TransformComponent>(stage)) {
            Scene::TransformComponent& stageTransform = m_entityManager->GetComponent<Scene::TransformComponent>(stage);
            if (!(stageTransform.localPosition == stagePosition)) {
                stageTransform.localPosition = stagePosition;
                if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(stage)) {
                    m_entityManager->GetComponent<Scene::WorldTransformComponent>(stage).dirty = true;
                }
            }
            view.stageCameraPosition = stagePosition + view.stageCameraLocalPosition;
            view.stageCameraRotation = view.stageCameraLocalRotation;
        } else {
            view.stageCameraValid = false;
        }
        if (!m_entityManager->IsAlive(view.stageRoot) ||
            !m_entityManager->HasComponent<Scene::TransformComponent>(view.stageRoot)) {
            continue;
        }
        if (std::isfinite(deltaSeconds) && deltaSeconds > 0.0F) {
            view.spinYawDegrees = std::fmod(view.spinYawDegrees + view.spinDegreesPerSecond * std::min(deltaSeconds, 0.1F), 360.0F);
        }
        // On the Stage the asset stands on its ModelSpot (and moves with it); alone, on the view's stage.
        const Scene::Entity spot =
            m_entityManager->IsAlive(stage) ? FindNamedUnder(stage, Scene::kWidgetModelSpotName) : Scene::kInvalidEntity;
        const Scene::Entity parent = m_entityManager->HasComponent<Scene::HierarchyComponent>(view.stageRoot)
                                            ? m_entityManager->GetComponent<Scene::HierarchyComponent>(view.stageRoot).parent
                                            : Scene::kInvalidEntity;
        if (spot != Scene::kInvalidEntity && parent != spot) {
            m_sceneGraph->SetParent(*m_entityManager, view.stageRoot, spot);
        } else if (spot == Scene::kInvalidEntity && parent != Scene::kInvalidEntity) {
            m_sceneGraph->SetParent(*m_entityManager, view.stageRoot, Scene::kInvalidEntity);
        }
        Scene::TransformComponent& transform = m_entityManager->GetComponent<Scene::TransformComponent>(view.stageRoot);
        transform.localPosition = spot != Scene::kInvalidEntity ? Math::Vector3{0.0F, 0.0F, 0.0F} : stagePosition;
        Math::Quaternion turn{};
        if (Math::TryMakeAxisAngle(Math::Vector3{0.0F, 1.0F, 0.0F},
                                      (view.yawDegrees + view.spinYawDegrees) * (Math::kPi / 180.0F), turn)) {
            transform.localRotation = turn;
            transform.rotationEditMode = Scene::RotationEditMode::Quaternion;
        }
        // Marked stale so the scene graph recomputes the world transform the renderer reads.
        if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(view.stageRoot)) {
            m_entityManager->GetComponent<Scene::WorldTransformComponent>(view.stageRoot).dirty = true;
        }
    }
}

namespace {

[[nodiscard]] bool IsBlueprintPath(const std::string_view path) noexcept {
    return Scene::Script::IsBlueprintPath(path);
}

} // namespace

void EngineCore::SyncScriptRuntime() {
    // Process mode decides which scripts run this frame, and priority decides their order.
    // Running - the default - stops while the simulation is paused; PausedOnly and Always are
    // how a pause menu keeps working over a stopped world.
    SyncBlueprints(m_simulationExecutionMode == SimulationExecutionMode::Paused);
}

std::optional<EngineCore::ScriptFile> EngineCore::LoadScriptFile(const std::string& path) const {
    const std::optional<std::vector<std::byte>> bytes = m_fileSystem->ReadFile(path);
    if (!bytes.has_value()) {
        return std::nullopt;
    }
    ScriptFile file;
    // FNV-1a over the file's bytes: the key a changed file is noticed by.
    file.hash = 0xcbf29ce484222325ULL;
    for (const std::byte byte : *bytes) {
        file.hash = (file.hash ^ static_cast<std::uint8_t>(byte)) * 0x100000001b3ULL;
    }
    const std::string stem = std::filesystem::path(path).stem().string();
    if (path.ends_with(".aebp")) {
        // A Blueprint Class: compiled straight from its graph.
        std::optional<Asset::BlueprintAsset> blueprint = Asset::DecodeBlueprintAsset(*bytes);
        if (!blueprint.has_value()) {
            return std::nullopt;
        }
        file.objectName = stem;
        file.objectKind = blueprint->parentKind;
        file.graph = std::move(blueprint);
        return file;
    }
    if (Asset::IsWidgetBlueprintPath(path)) {
        // A Widget Blueprint: its graph, run on the widget's Canvas.
        std::optional<Asset::BlueprintAsset> graph = Asset::ReadWidgetBlueprintGraph(*bytes);
        if (!graph.has_value()) {
            return std::nullopt;
        }
        file.objectName = stem;
        file.objectKind = graph->parentKind;
        file.graph = std::move(graph);
        return file;
    }
    return std::nullopt; // only Blueprints run
}

void EngineCore::ReconcileBlueprintInstances() {
    // Edits are picked up by re-reading every script in use a few times a second: a script whose
    // text changed is dropped (and so recompiled and restarted below), and a failed one is retried.
    // The files are small and few, so this is cheaper than wiring every writer to a notification.
#if !AE_SHIPPING
    if (m_config.hotReloadEnabled) {
        constexpr auto kRecheckInterval = std::chrono::milliseconds(500);
        if (const auto now = std::chrono::steady_clock::now(); now - m_blueprintLastRecheck >= kRecheckInterval) {
            m_blueprintLastRecheck = now;
            const auto readHash = [this](const std::string& path) -> std::optional<std::uint64_t> {
                const std::optional<ScriptFile> file = LoadScriptFile(path);
                return file.has_value() ? std::optional<std::uint64_t>{file->hash} : std::nullopt;
            };
            std::erase_if(m_blueprints, [&readHash](const auto& entry) {
                return readHash(entry.second.path) != std::optional<std::uint64_t>{entry.second.hash};
            });
            std::erase_if(m_blueprintFailedSources, [this, &readHash](const auto& entry) {
                if (readHash(entry.first) == entry.second) {
                    return false;
                }
                std::erase_if(m_scriptReconcileFailedEntities,
                              [&entry](const auto& failed) { return failed.second == entry.first; });
                return true;
            });
        }
    }
#endif

    // Drop instances whose object is gone, lost its script, or now points at another file.
    std::erase_if(m_blueprints, [this](const auto& entry) {
        const Scene::Entity entity = entry.first;
        return !m_entityManager->IsAlive(entity) ||
               !m_entityManager->HasComponent<Scene::ScriptComponent>(entity) ||
               m_entityManager->GetComponent<Scene::ScriptComponent>(entity).scriptAssetPath != entry.second.path ||
               m_entityManager->GetComponent<Scene::ScriptComponent>(entity).exportValues !=
                   entry.second.exportValues;
    });

    m_entityManager->ForEach<Scene::ScriptComponent>(
        [this](const Scene::Entity entity, const Scene::ScriptComponent& component) {
            if (!IsBlueprintPath(component.scriptAssetPath)) {
                // Only Blueprints run; say so once per object rather than run nothing silently.
                const auto reported = m_scriptReconcileFailedEntities.find(entity);
                if (!component.scriptAssetPath.empty() && (reported == m_scriptReconcileFailedEntities.end() ||
                                                           reported->second != component.scriptAssetPath)) {
                    m_scriptReconcileFailedEntities.insert_or_assign(entity, component.scriptAssetPath);
                    AE_WARNING("EngineCore: script \"{}\" is not a Blueprint (.aebp) and will not run",
                             component.scriptAssetPath);
                }
                return;
            }
            if (m_blueprints.contains(entity)) {
                return;
            }
            if (const auto failed = m_scriptReconcileFailedEntities.find(entity);
                failed != m_scriptReconcileFailedEntities.end()) {
                if (failed->second == component.scriptAssetPath) {
                    return;
                }
                m_scriptReconcileFailedEntities.erase(failed);
            }
            const auto fail = [&](const std::string& why) {
                m_scriptReconcileFailedEntities.insert_or_assign(entity, component.scriptAssetPath);
                AE_ERROR("EngineCore: script \"{}\": {}", component.scriptAssetPath, why);
            };
            const std::optional<ScriptFile> read = LoadScriptFile(component.scriptAssetPath);
            if (!read.has_value()) {
                fail("cannot be read");
                m_blueprintFailedSources.insert_or_assign(component.scriptAssetPath, std::nullopt);
                return;
            }
            const ScriptFile& file = *read;
            auto host = std::make_unique<BlueprintObjectHost>(
                *m_entityManager, m_inputSystem.get(), entity, m_audioSourceSystem.get(), m_audioSystem.get(),
                [this](const Scene::Entity other) { return FindBlueprintInstance(other); });
            host->SetWidgetFactory([this](const std::string& path) { return CreateWidget(path); });
            host->SetServices(&m_scriptServices);
            host->SetCursorHandler([this](const bool show) {
                // The editor frees or captures its own view's pointer; a game shows or hides the window's.
                if (m_mouseCursorHandler) {
                    m_mouseCursorHandler(show);
                } else if (m_windowManager != nullptr) {
                    m_windowManager->SetCursorVisible(show);
                }
            });
            // A graph's diagnostics name nodes: the position's `line` is the node's id.
            Asset::BlueprintCompilation direct =
                Asset::CompileBlueprintGraph(*file.graph, file.objectName, file.objectKind, *host);
            for (const auto& [node, problem] : direct.problems) {
                AE_WARNING("{}: node {}: {}", component.scriptAssetPath, node, problem);
            }
            Blueprint::CompileResult compiled = std::move(direct.result);
            if (!compiled.IsSuccess()) {
                for (const Blueprint::Diagnostic& diagnostic : compiled.diagnostics) {
                    AE_ERROR("{}: node {}: {}", component.scriptAssetPath, diagnostic.at.line, diagnostic.message);
                }
            }
            if (!compiled.IsSuccess()) {
                fail("did not compile");
                m_blueprintFailedSources.insert_or_assign(component.scriptAssetPath, file.hash);
                return;
            }
            BlueprintSlot slot;
            slot.path = component.scriptAssetPath;
            slot.hash = file.hash;
            slot.program = compiled.program;
            slot.instance = std::make_unique<Blueprint::BlueprintInstance>(compiled.program, *host);
            // The object's own values for the script's exports, before `ready` sees them. A value
            // for a field the script no longer exports, or of the wrong type, is skipped.
            slot.exportValues = component.exportValues;
            for (const Blueprint::FieldInfo& field : Blueprint::GetProgramFields(*compiled.program)) {
                const auto stored = component.exportValues.find(field.name);
                if (field.kind != Blueprint::FieldKind::Export || stored == component.exportValues.end()) {
                    continue;
                }
                if (const std::optional<Blueprint::Value> value = Blueprint::ParseValueText(stored->second, field.type)) {
                    static_cast<void>(slot.instance->SetField(field.name, *value));
                }
            }
            slot.host = std::move(host);
            m_blueprints.emplace(entity, std::move(slot));
        });
}

void EngineCore::SyncBlueprints(const bool simulationPaused) {
    if (!m_scriptServices.trace) {
        FillScriptServices();
    }
    // Last frame's shake comes off first, so scripts see (and move) the camera where it really is.
    if (m_cameraShakeTarget != Scene::kInvalidEntity) {
        if (m_entityManager->IsAlive(m_cameraShakeTarget) && m_entityManager->HasComponent<Scene::TransformComponent>(m_cameraShakeTarget)) {
            Scene::TransformComponent& transform = m_entityManager->GetComponent<Scene::TransformComponent>(m_cameraShakeTarget);
            transform.localPosition = transform.localPosition - m_cameraShakeOffset;
            if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_cameraShakeTarget)) {
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(m_cameraShakeTarget).dirty = true;
            }
        }
        m_cameraShakeTarget = Scene::kInvalidEntity;
        m_cameraShakeOffset = Math::Vector3{};
    }
    ReconcileBlueprintInstances();
    // Add Movement Input is per frame: what the scripts ask for now replaces last frame's.
    m_entityManager->ForEach<Scene::CharacterControllerComponent>(
        [](const Scene::Entity, Scene::CharacterControllerComponent& body) { body.scriptMove = Math::Vector3{}; });

    std::vector<Scene::Entity> order;
    order.reserve(m_blueprints.size());
    for (const auto& [entity, slot] : m_blueprints) {
        order.push_back(entity);
    }

    std::ranges::stable_sort(order, [this](const Scene::Entity a, const Scene::Entity b) {
        return ProcessSettings(*m_entityManager, a).priority < ProcessSettings(*m_entityManager, b).priority;
    });
    const double dt = m_timer ? static_cast<double>(m_timer->GetDeltaTime()) : 0.0;
    for (const Scene::Entity entity : order) {
        const auto it = m_blueprints.find(entity);
        if (it == m_blueprints.end() ||
            !Scene::IsTicking(ResolvedTickMode(*m_sceneGraph, entity), simulationPaused)) {
            continue;
        }
        Blueprint::BlueprintInstance& instance = *it->second.instance;
        if (!it->second.readyRaised) {
            it->second.readyRaised = true;
            static_cast<void>(instance.RaiseEvent("ready"));
        }
        const Blueprint::Value args[] = {dt};
        static_cast<void>(instance.RaiseEvent("tick", args));
        instance.Advance(dt);
    }

    // Collision transitions computed earlier this frame reach scripts now that every script has
    // ticked: raising during SyncCollisionLifecycle would drop frame-1 enters (slots do not
    // exist before the first tick). Exactly-once per Update - the report is recomputed every
    // Update, so there is nothing to clear and no stale double-raise while paused.
    for (const Physics::CollisionTransition& transition : m_collisionLifecycleReport.transitions) {
        RaiseContactScriptEvent(
            transition.pair.first, transition.pair.second,
            transition.kind == Physics::CollisionTransitionKind::Entered ? "collision_enter" : "collision_exit");
    }
    RaiseWidgetScriptEvents();
    FinishScriptFrame(dt, simulationPaused);
}

void EngineCore::ResetScriptGameState() {
    m_scriptGameTime = 0.0;
    m_scriptGameDelta = 0.0;
    m_pendingScriptEvents.clear();
    m_pendingScriptDestroys.clear();
    m_pendingLevel.reset();
    m_pendingQuit = false;
    m_cameraShakeRemaining = 0.0;
    m_scriptServices.gameData.clear();
    ClearScriptEffects();
}

void EngineCore::ClearScriptEffects() {
    if (m_vfxWorld != nullptr) {
        m_effectAttachments.KillAll(*m_vfxWorld);
    } else {
        m_effectAttachments.Clear();
    }
    m_montageNotifyEffects.Clear();
}

namespace {

/// A save slot's file: its name kept to letters, digits, '-' and '_'.
[[nodiscard]] std::string SaveSlotPath(const std::string& slot) {
    std::string clean;
    for (const char c : slot) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_') {
            clean.push_back(c);
        }
    }
    return clean.empty() ? std::string{} : "Saved/" + clean + ".aesave";
}

/// Game data as text: a header line, then one `key<TAB>value` line each, with `\`, tab and
/// newline escaped so any text round-trips.
[[nodiscard]] std::string EncodeGameData(const std::map<std::string, std::string>& data) {
    const auto escape = [](const std::string& text) {
        std::string out;
        for (const char c : text) {
            if (c == '\\') {
                out += "\\\\";
            } else if (c == '\t') {
                out += "\\t";
            } else if (c == '\n') {
                out += "\\n";
            } else {
                out.push_back(c);
            }
        }
        return out;
    };
    std::string out = "AESAVE 1\n";
    for (const auto& [key, value] : data) {
        out += escape(key) + "\t" + escape(value) + "\n";
    }
    return out;
}

[[nodiscard]] std::optional<std::map<std::string, std::string>> DecodeGameData(const std::string& text) {
    const auto unescape = [](const std::string& field) {
        std::string out;
        for (std::size_t i = 0U; i < field.size(); ++i) {
            if (field[i] == '\\' && i + 1U < field.size()) {
                const char next = field[++i];
                out.push_back(next == 't' ? '\t' : next == 'n' ? '\n' : next);
            } else {
                out.push_back(field[i]);
            }
        }
        return out;
    };
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != "AESAVE 1") {
        return std::nullopt;
    }
    std::map<std::string, std::string> data;
    while (std::getline(in, line)) {
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) {
            continue;
        }
        data[unescape(line.substr(0U, tab))] = unescape(line.substr(tab + 1U));
    }
    return data;
}

} // namespace

void EngineCore::FillScriptServices() {
    ScriptServices& s = m_scriptServices;
    const auto toEngine = [](const Blueprint::Vec3Value& v) {
        return Math::Vector3{static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
    };
    const auto toScript = [](const Math::Vector3& v) {
        return Blueprint::Vec3Value{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
    };
    s.trace = [this, toEngine, toScript](const Blueprint::Vec3Value& from, const Blueprint::Vec3Value& to, const double radius,
                                         const Scene::Entity ignore) {
        ScriptServices::TraceHit out;
        const Math::Vector3 a = toEngine(from);
        const Math::Vector3 b = toEngine(to);
        const Math::Vector3 d{b.x - a.x, b.y - a.y, b.z - a.z};
        const float length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (!(length > 1e-6F) || !std::isfinite(length)) {
            return out;
        }
        const Math::Ray ray{a, Math::Vector3{d.x / length, d.y / length, d.z / length}};
        if (radius > 0.0 && m_physicsQuerySystem != nullptr) {
            Physics::SphereCastQuery query;
            query.ray = ray;
            query.radius = static_cast<float>(radius);
            query.maxDistance = length;
            query.ignoreEntity = ignore;
            if (const std::optional<Physics::SphereCastHit> hit = m_physicsQuerySystem->SphereCast(*m_entityManager, query)) {
                out.hit = true;
                out.entity = hit->entity;
                out.point = toScript(hit->center);
                out.normal = toScript(hit->normal);
                out.distance = hit->distance;
            }
        } else if (m_raycastSystem != nullptr) {
            Physics::RaycastQuery query;
            query.ray = ray;
            query.maxDistance = length;
            query.ignoreEntity = ignore;
            if (const std::optional<Physics::RaycastHit> hit = m_raycastSystem->Raycast(*m_entityManager, query)) {
                out.hit = true;
                out.entity = hit->entity;
                out.point = toScript(hit->point);
                out.normal = toScript(hit->normal);
                out.distance = hit->distance;
            }
        }
        return out;
    };
    s.spawn = [this, toEngine](const std::string& path, const Blueprint::Vec3Value& position, const Blueprint::Vec3Value& rotation) {
        if (m_sceneSerializer == nullptr || path.empty()) {
            return Scene::kInvalidEntity;
        }
        std::optional<std::vector<std::byte>> bytes = m_fileSystem->ReadFile(path);
        if (!bytes.has_value()) {
            AE_ERROR("EngineCore: Spawn: \"{}\" cannot be read", path);
            return Scene::kInvalidEntity;
        }
        const std::vector<Scene::Entity> roots =
            m_sceneSerializer->Restore(*m_entityManager, Scene::SceneSnapshot{std::move(*bytes), Scene::SceneAssetType::Prefab});
        if (roots.size() != 1U) {
            std::vector<Scene::Entity> toDestroy = roots;
            for (std::size_t idx = 0U; idx < toDestroy.size(); ++idx) {
                for (const Scene::Entity child : m_sceneGraph->GetChildren(*m_entityManager, toDestroy[idx])) {
                    toDestroy.push_back(child);
                }
            }
            for (auto it = toDestroy.rbegin(); it != toDestroy.rend(); ++it) {
                if (m_entityManager->IsAlive(*it)) {
                    m_entityManager->DestroyEntity(*it);
                }
            }
            return Scene::kInvalidEntity;
        }
        const Scene::Entity root = roots.front();
        if (m_entityManager->HasComponent<Scene::TransformComponent>(root)) {
            Scene::TransformComponent& transform = m_entityManager->GetComponent<Scene::TransformComponent>(root);
            transform.localPosition = toEngine(position);
            const Math::Vector3 degrees = toEngine(rotation);
            constexpr float kRadians = 0.017453292F;
            Math::Quaternion turned{};
            if (Math::TryMakeEuler(Math::Vector3{degrees.x * kRadians, degrees.y * kRadians, degrees.z * kRadians}, turned)) {
                transform.localRotation = turned;
            }
            if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(root)) {
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(root).dirty = true;
            }
        }
        return root;
    };
    s.destroy = [this](const Scene::Entity entity) {
        if (m_entityManager->IsAlive(entity) && std::ranges::find(m_pendingScriptDestroys, entity) == m_pendingScriptDestroys.end()) {
            m_pendingScriptDestroys.push_back(entity);
        }
    };
    s.time = [this] { return m_scriptGameTime; };
    s.delta = [this] { return m_scriptGameDelta; };
    s.setParent = [this](const Scene::Entity child, const Scene::Entity parent) {
        if (m_sceneGraph == nullptr || !m_entityManager->IsAlive(child) || child == parent) {
            return false;
        }
        // Never under its own child: that would make a loop.
        for (Scene::Entity up = parent; up != Scene::kInvalidEntity && m_entityManager->IsAlive(up);) {
            if (up == child) {
                return false;
            }
            if (!m_entityManager->HasComponent<Scene::HierarchyComponent>(up)) {
                break;
            }
            const Scene::Entity next = m_entityManager->GetComponent<Scene::HierarchyComponent>(up).parent;
            if (next == up) {
                break;
            }
            up = next;
        }
        m_sceneGraph->SetParent(*m_entityManager, child, parent);
        return true;
    };
    s.timeScale = [this] { return static_cast<double>(m_simulationSpeedScale); };
    s.setTimeScale = [this](const double scale) { static_cast<void>(SetSimulationSpeedScale(std::clamp(static_cast<float>(scale), 0.1F, 32.0F))); };
    s.paused = [this] { return m_simulationExecutionMode == SimulationExecutionMode::Paused; };
    s.setPaused = [this](const bool paused) {
        static_cast<void>(SetSimulationExecutionMode(paused ? SimulationExecutionMode::Paused : SimulationExecutionMode::Running));
    };
    // Once this frame's scripts are done: the handler may tear the whole level down.
    s.quit = [this] { m_pendingQuit = true; };
    s.openLevel = [this](const std::string& path) {
        if (!m_openLevelHandler || path.empty() || !m_fileSystem->HasFile(path)) {
            return false;
        }
        m_pendingLevel = path;
        return true;
    };
    s.levelName = [this] { return m_currentLevelName.empty() ? m_editorPlaySceneName : m_currentLevelName; };
    s.emit = [this](const Scene::Entity target, const std::string& name, const std::string& payload) {
        // A runaway script that emits from its own handler is held to a sane number per frame.
        if (m_pendingScriptEvents.size() < 4096U) {
            m_pendingScriptEvents.emplace_back(target, name, payload);
        }
    };
    s.playSound = [this, toEngine](const std::string& path, const Blueprint::Vec3Value& position, const double volume, const bool spatial) {
        if (m_audioSourceSystem == nullptr || m_audioSystem == nullptr || m_sceneGraph == nullptr) {
            return false;
        }
        // A short-lived object of its own, removed once the sound is over.
        const Scene::Entity sound = m_entityManager->CreateEntity();
        Scene::TransformComponent transform;
        transform.localPosition = toEngine(position);
        m_sceneGraph->AttachTransform(*m_entityManager, sound, transform);
        // Its world position before the voice is made, which reads it once.
        m_sceneGraph->Update(*m_entityManager);
        Scene::AudioSourceComponent source;
        source.audioAssetPath = path;
        source.volume = static_cast<float>(std::min(volume, 4.0));
        source.spatial = spatial;
        source.playOnAwake = false;
        source.looping = false;
        m_entityManager->AddComponent<Scene::AudioSourceComponent>(sound, source);
        if (!m_audioSourceSystem->PlayEntity(sound, *m_entityManager, *m_audioSystem)) {
            m_entityManager->DestroyEntity(sound);
            return false;
        }
        m_oneShotSounds.push_back(sound);
        return true;
    };
    s.burstParticles = [this](const Scene::Entity emitter, const std::int64_t count) {
        if (!m_entityManager->IsAlive(emitter) || !m_entityManager->HasComponent<Scene::ParticleEmitterComponent>(emitter)) {
            return false;
        }
        // Owed particles: the emitter's next step lets them out (up to its own cap).
        m_particleEmitRemainder[emitter] += static_cast<float>(std::min<std::int64_t>(count, 10000));
        return true;
    };
    // Visual effects started by hand. The effect id a script holds is the VfxWorld's generational
    // handle packed into 64 bits, so an id of an effect that has ended never reaches another effect.
    const auto degreesToRotation = [toEngine](const Blueprint::Vec3Value& degrees) {
        constexpr float kRadians = 0.017453292F;
        const Math::Vector3 angles = toEngine(degrees);
        Math::Quaternion turned{};
        return Math::TryMakeEuler(Math::Vector3{angles.x * kRadians, angles.y * kRadians, angles.z * kRadians}, turned)
                   ? turned
                   : Math::Quaternion{};
    };
    const auto effectHandle = [](const std::int64_t id) { return VFX::VfxHandle::FromPackedInt64(id); };
    s.spawnEffect = [this, toEngine, degreesToRotation](const std::string& path, const Blueprint::Vec3Value& position,
                                                         const Blueprint::Vec3Value& rotation) -> std::int64_t {
        if (m_vfxWorld == nullptr) {
            return 0;
        }
        const VFX::VfxHandle handle =
            m_effectAttachments.SpawnAt(*m_vfxWorld, path, toEngine(position), degreesToRotation(rotation));
        return handle.IsValid() ? handle.ToPackedInt64() : 0;
    };
    s.spawnEffectAttached = [this, toEngine, degreesToRotation](const std::string& path, const Scene::Entity target,
                                                                const std::string& bone, const Blueprint::Vec3Value& offset,
                                                                const Blueprint::Vec3Value& rotation, const bool follow) -> std::int64_t {
        if (m_vfxWorld == nullptr || m_entityManager == nullptr) {
            return 0;
        }
        const VFX::VfxHandle handle = m_effectAttachments.SpawnAttached(
            *m_vfxWorld, *m_entityManager, path, target, bone, toEngine(offset), degreesToRotation(rotation), follow);
        return handle.IsValid() ? handle.ToPackedInt64() : 0;
    };
    s.stopEffect = [this, effectHandle](const std::int64_t id) { return m_vfxWorld != nullptr && m_vfxWorld->Stop(effectHandle(id)); };
    s.killEffect = [this, effectHandle](const std::int64_t id) { return m_vfxWorld != nullptr && m_vfxWorld->Kill(effectHandle(id)); };
    s.effectPlaying = [this, effectHandle](const std::int64_t id) { return m_vfxWorld != nullptr && m_vfxWorld->IsAlive(effectHandle(id)); };
    s.setEffectFloat = [this, effectHandle](const std::int64_t id, const std::string& name, const double value) {
        return m_vfxWorld != nullptr && m_vfxWorld->SetParameterFloat(effectHandle(id), name, static_cast<float>(value));
    };
    s.setEffectVector = [this, effectHandle, toEngine](const std::int64_t id, const std::string& name, const Blueprint::Vec3Value& value) {
        return m_vfxWorld != nullptr && m_vfxWorld->SetParameterVector(effectHandle(id), name, toEngine(value));
    };
    s.setEffectColor = [this, effectHandle, toEngine](const std::int64_t id, const std::string& name, const Blueprint::Vec3Value& rgb) {
        const Math::Vector3 c = toEngine(rgb);
        return m_vfxWorld != nullptr && m_vfxWorld->SetParameterColor(effectHandle(id), name, Math::Color{c.x, c.y, c.z}, 1.0F);
    };
    s.activateCamera = [this](const Scene::Entity camera) {
        if (!m_entityManager->IsAlive(camera) || !m_entityManager->HasComponent<Scene::CameraComponent>(camera)) {
            return false;
        }
        m_entityManager->ForEach<Scene::CameraComponent>(
            [camera](const Scene::Entity entity, Scene::CameraComponent& view) { view.current = entity == camera; });
        return true;
    };
    s.cameraShake = [this](const double strength, const double seconds) {
        // A stronger shake takes over; a weaker one never cuts a strong one short.
        if (strength >= m_cameraShakeStrength * (m_cameraShakeDuration > 0.0 ? m_cameraShakeRemaining / m_cameraShakeDuration : 0.0)) {
            m_cameraShakeStrength = strength;
            m_cameraShakeDuration = seconds;
            m_cameraShakeRemaining = seconds;
        }
    };
    const auto currentCamera = [this] {
        Scene::Entity found = Scene::kInvalidEntity;
        m_entityManager->ForEach<Scene::CameraComponent>([&found](const Scene::Entity entity, const Scene::CameraComponent& view) {
            if (found == Scene::kInvalidEntity && view.current) {
                found = entity;
            }
        });
        return found;
    };
    s.cameraForward = [this, currentCamera, toScript] {
        const Scene::Entity camera = currentCamera();
        if (camera == Scene::kInvalidEntity || !m_entityManager->HasComponent<Scene::WorldTransformComponent>(camera)) {
            return Blueprint::Vec3Value{0.0, 0.0, -1.0};
        }
        return toScript(Math::RotateVector(m_entityManager->GetComponent<Scene::WorldTransformComponent>(camera).worldRotation,
                                              Math::Vector3{0.0F, 0.0F, -1.0F}));
    };
    s.cameraLocation = [this, currentCamera, toScript] {
        const Scene::Entity camera = currentCamera();
        if (camera == Scene::kInvalidEntity || !m_entityManager->HasComponent<Scene::WorldTransformComponent>(camera)) {
            return Blueprint::Vec3Value{};
        }
        return toScript(m_entityManager->GetComponent<Scene::WorldTransformComponent>(camera).worldPosition);
    };
    s.playAnimation = [this](const Scene::Entity holder, const std::string& name) {
        if (!m_entityManager->IsAlive(holder) || !m_entityManager->HasComponent<Scene::AnimationSequencerComponent>(holder)) {
            return false;
        }
        Scene::AnimationSequencerComponent& player = m_entityManager->GetComponent<Scene::AnimationSequencerComponent>(holder);
        if (!name.empty()) {
            std::vector<Asset::AssetGuid> candidates = player.library;
            candidates.push_back(player.clip);
            Asset::AssetGuid chosen = Asset::kInvalidAssetGuid;
            for (const Asset::AssetGuid guid : candidates) {
                if (guid != Asset::kInvalidAssetGuid && m_assetDatabase != nullptr && m_assetDatabase->Resolve(guid).stem().string() == name) {
                    chosen = guid;
                    break;
                }
            }
            if (chosen == Asset::kInvalidAssetGuid) {
                AE_WARNING("EngineCore: Play Animation: no clip \"{}\" in the player's list", name);
                return false;
            }
            player.clip = chosen;
        }
        player.playRequested = true;
        return true;
    };
    s.saveSlot = [this](const std::string& slot) {
        const std::string path = SaveSlotPath(slot);
        if (path.empty()) {
            return false;
        }
        const std::string text = EncodeGameData(m_scriptServices.gameData);
        std::vector<std::byte> bytes(text.size());
        std::memcpy(bytes.data(), text.data(), text.size());
        return m_fileSystem->WriteFile(path, bytes);
    };
    s.loadSlot = [this](const std::string& slot) {
        const std::string path = SaveSlotPath(slot);
        const std::optional<std::vector<std::byte>> bytes = path.empty() ? std::nullopt : m_fileSystem->ReadFile(path);
        if (!bytes.has_value()) {
            return false;
        }
        std::optional<std::map<std::string, std::string>> data =
            DecodeGameData(std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
        if (!data.has_value()) {
            return false;
        }
        m_scriptServices.gameData = std::move(*data);
        return true;
    };
    s.slotExists = [this](const std::string& slot) {
        const std::string path = SaveSlotPath(slot);
        return !path.empty() && m_fileSystem->HasFile(path);
    };
    s.deleteSlot = [this](const std::string& slot) {
        const std::string path = SaveSlotPath(slot);
        const std::filesystem::path real = path.empty() ? std::filesystem::path{} : m_fileSystem->ResolveRealPath(path);
        std::error_code error;
        return !real.empty() && std::filesystem::remove(real, error);
    };
}

void EngineCore::FinishScriptFrame(const double dt, const bool simulationPaused) {
    m_scriptGameDelta = simulationPaused ? 0.0 : dt * static_cast<double>(m_simulationSpeedScale);
    m_scriptGameTime += m_scriptGameDelta;
    const auto instanceOf = [this](const Scene::Entity entity) -> Blueprint::BlueprintInstance* {
        const auto slot = m_blueprints.find(entity);
        return slot != m_blueprints.end() ? slot->second.instance.get() : nullptr;
    };
    // Timers run on game time, so a paused game's timers wait too.
    if (m_scriptGameDelta > 0.0) {
        std::vector<Scene::Entity> timed;
        for (const auto& [entity, slot] : m_blueprints) {
            if (slot.host != nullptr && slot.host->HasTimers()) {
                timed.push_back(entity);
            }
        }
        for (const Scene::Entity entity : timed) {
            const auto slot = m_blueprints.find(entity);
            if (slot == m_blueprints.end() || slot->second.host == nullptr) {
                continue;
            }
            for (const std::string& id : slot->second.host->AdvanceTimers(m_scriptGameDelta)) {
                if (Blueprint::BlueprintInstance* const instance = instanceOf(entity)) {
                    const Blueprint::Value args[] = {id};
                    static_cast<void>(instance->RaiseEvent("timer", args));
                }
            }
        }
    }
    // Messages, in the order they were sent; one sent from a handler here runs in the next pass.
    for (int pass = 0; pass < 8 && !m_pendingScriptEvents.empty(); ++pass) {
        std::vector<std::tuple<Scene::Entity, std::string, std::string>> events;
        std::swap(events, m_pendingScriptEvents);
        for (const auto& [target, name, payload] : events) {
            if (Blueprint::BlueprintInstance* const instance = instanceOf(target); instance != nullptr && m_entityManager->IsAlive(target)) {
                const Blueprint::Value args[] = {name, payload};
                static_cast<void>(instance->RaiseEvent("custom_event", args));
            }
        }
    }
    // Messages still waiting (sent by the last pass) run next frame.
    // Removals last: each removed object (and what is under it) hears `destroyed` first.
    for (int pass = 0; pass < 4 && !m_pendingScriptDestroys.empty(); ++pass) {
        std::vector<Scene::Entity> doomed;
        std::swap(doomed, m_pendingScriptDestroys);
        const std::function<void(Scene::Entity)> destroy = [this, &destroy, &instanceOf](const Scene::Entity root) {
            if (!m_entityManager->IsAlive(root)) {
                return;
            }
            for (const Scene::Entity child : m_sceneGraph->GetChildren(*m_entityManager, root)) {
                destroy(child);
            }
            if (Blueprint::BlueprintInstance* const instance = instanceOf(root)) {
                static_cast<void>(instance->RaiseEvent("destroyed"));
            }
            // The script goes with its object, before the object: no handler outlives what it drives.
            m_blueprints.erase(root);
            m_entityManager->DestroyEntity(root);
        };
        for (const Scene::Entity entity : doomed) {
            destroy(entity);
        }
    }
    // One-shot sounds that have finished go.
    std::erase_if(m_oneShotSounds, [this](const Scene::Entity sound) {
        if (!m_entityManager->IsAlive(sound)) {
            return true;
        }
        if (m_audioSourceSystem != nullptr && m_audioSystem != nullptr && m_audioSourceSystem->IsEntityPlaying(sound, *m_audioSystem)) {
            return false;
        }
        m_entityManager->DestroyEntity(sound);
        return true;
    });
    // The shake, put on the current camera until the start of the next frame.
    if (m_cameraShakeRemaining > 0.0 && m_cameraShakeDuration > 0.0) {
        Scene::Entity camera = Scene::kInvalidEntity;
        m_entityManager->ForEach<Scene::CameraComponent>([&camera](const Scene::Entity entity, const Scene::CameraComponent& view) {
            if (camera == Scene::kInvalidEntity && view.current) {
                camera = entity;
            }
        });
        if (camera != Scene::kInvalidEntity && m_entityManager->HasComponent<Scene::TransformComponent>(camera)) {
            static std::mt19937 random{std::random_device{}()};
            std::uniform_real_distribution<float> spread(-1.0F, 1.0F);
            const float amplitude = static_cast<float>(m_cameraShakeStrength * (m_cameraShakeRemaining / m_cameraShakeDuration));
            m_cameraShakeOffset = Math::Vector3{spread(random) * amplitude, spread(random) * amplitude, spread(random) * amplitude * 0.3F};
            m_cameraShakeTarget = camera;
            Scene::TransformComponent& transform = m_entityManager->GetComponent<Scene::TransformComponent>(camera);
            transform.localPosition = transform.localPosition + m_cameraShakeOffset;
            if (m_entityManager->HasComponent<Scene::WorldTransformComponent>(camera)) {
                m_entityManager->GetComponent<Scene::WorldTransformComponent>(camera).dirty = true;
            }
        }
        m_cameraShakeRemaining = std::max(0.0, m_cameraShakeRemaining - (m_scriptGameDelta > 0.0 ? m_scriptGameDelta : dt));
    }
    if (m_pendingQuit) {
        m_pendingQuit = false;
        m_pendingLevel.reset();
        if (m_quitGameHandler) {
            m_quitGameHandler();
        } else {
            RequestQuit();
        }
        return;
    }
    if (m_pendingLevel.has_value()) {
        const std::string level = std::move(*m_pendingLevel);
        m_pendingLevel.reset();
        // The level that is ending takes the effects its scripts started with it.
        ClearScriptEffects();
        if (m_openLevelHandler) {
            static_cast<void>(m_openLevelHandler(level));
        }
    }
}

Scene::Entity EngineCore::CreateWidget(const std::string& path) {
    if (!Asset::IsWidgetBlueprintPath(path) || m_sceneSerializer == nullptr) {
        AE_ERROR("EngineCore: \"{}\" is not a Widget Blueprint", path);
        return Scene::kInvalidEntity;
    }
    std::optional<std::vector<std::byte>> bytes = m_fileSystem->ReadFile(path);
    if (!bytes.has_value()) {
        AE_ERROR("EngineCore: Widget Blueprint \"{}\" cannot be read", path);
        return Scene::kInvalidEntity;
    }
    const std::vector<Scene::Entity> roots =
        m_sceneSerializer->Restore(*m_entityManager, Scene::SceneSnapshot{std::move(*bytes), Scene::SceneAssetType::Prefab});
    if (roots.size() != 1U) {
        std::vector<Scene::Entity> toDestroy = roots;
        for (std::size_t idx = 0U; idx < toDestroy.size(); ++idx) {
            for (const Scene::Entity child : m_sceneGraph->GetChildren(*m_entityManager, toDestroy[idx])) {
                toDestroy.push_back(child);
            }
        }
        for (auto it = toDestroy.rbegin(); it != toDestroy.rend(); ++it) {
            if (m_entityManager->IsAlive(*it)) {
                m_entityManager->DestroyEntity(*it);
            }
        }
        return Scene::kInvalidEntity;
    }
    const Scene::Entity root = roots.front();
    // Made hidden: Add to Viewport shows it. Its graph is the file itself.
    if (m_entityManager->HasComponent<Scene::CanvasComponent>(root)) {
        m_entityManager->GetComponent<Scene::CanvasComponent>(root).visible = false;
    }
    if (m_entityManager->HasComponent<Scene::ScriptComponent>(root)) {
        m_entityManager->GetComponent<Scene::ScriptComponent>(root).scriptAssetPath = path;
    }
    return root;
}

void EngineCore::RaiseWidgetScriptEvents() {
    // A widget that was used tells every scripted object above it (and itself): a Widget
    // Blueprint's graph sits on its root Canvas and hears each of its buttons by name.
    const auto raise = [this](Scene::Entity widget, const std::string_view event, const std::span<const Blueprint::Value> args) {
        for (int depth = 0; depth < 256 && m_entityManager->IsAlive(widget); ++depth) {
            if (const auto slot = m_blueprints.find(widget); slot != m_blueprints.end() && slot->second.instance != nullptr) {
                static_cast<void>(slot->second.instance->RaiseEvent(event, args));
            }
            if (!m_entityManager->HasComponent<Scene::HierarchyComponent>(widget)) {
                break;
            }
            const Scene::Entity parent = m_entityManager->GetComponent<Scene::HierarchyComponent>(widget).parent;
            if (parent == widget) {
                break;
            }
            widget = parent;
        }
    };
    const auto nameOf = [this](const Scene::Entity entity) {
        return m_entityManager->HasComponent<Scene::NameComponent>(entity)
                   ? m_entityManager->GetComponent<Scene::NameComponent>(entity).name
                   : std::string{};
    };
    std::vector<std::pair<Scene::Entity, std::string_view>> used;
    std::vector<std::pair<Scene::Entity, std::string>> committed;
    std::unordered_set<Scene::Entity> hovered;
    m_entityManager->ForEach<Scene::UIButtonComponent>([&used, &hovered, this](const Scene::Entity entity, const Scene::UIButtonComponent& button) {
        if (button.wasClickedThisFrame) {
            used.emplace_back(entity, "ui_clicked");
        }
        if (button.isHovered) {
            hovered.insert(entity);
            if (!m_hoveredButtons.contains(entity)) {
                used.emplace_back(entity, "ui_hovered");
            }
        }
    });
    for (const Scene::Entity entity : m_hoveredButtons) {
        if (!hovered.contains(entity) && m_entityManager->IsAlive(entity)) {
            used.emplace_back(entity, "ui_unhovered");
        }
    }
    m_hoveredButtons = std::move(hovered);
    m_entityManager->ForEach<Scene::UISliderComponent>([&used](const Scene::Entity entity, const Scene::UISliderComponent& slider) {
        if (slider.wasChangedThisFrame) {
            used.emplace_back(entity, "ui_changed");
        }
    });
    m_entityManager->ForEach<Scene::UICheckboxComponent>([&used](const Scene::Entity entity, const Scene::UICheckboxComponent& box) {
        if (box.wasToggledThisFrame) {
            used.emplace_back(entity, "ui_changed");
        }
    });
    m_entityManager->ForEach<Scene::UIDropdownComponent>([&used](const Scene::Entity entity, const Scene::UIDropdownComponent& box) {
        if (box.wasSelectionChangedThisFrame) {
            used.emplace_back(entity, "ui_changed");
        }
    });
    m_entityManager->ForEach<Scene::UITextInputComponent>([&committed](const Scene::Entity entity, const Scene::UITextInputComponent& field) {
        if (field.wasSubmittedThisFrame) {
            committed.emplace_back(entity, field.text);
        }
    });
    for (const auto& [entity, event] : used) {
        const Blueprint::Value args[] = {nameOf(entity)};
        raise(entity, event, args);
    }
    for (const auto& [entity, text] : committed) {
        const Blueprint::Value args[] = {nameOf(entity), text};
        raise(entity, "ui_committed", args);
    }
}

std::optional<std::size_t> EngineCore::WriteNativeBlueprints(const std::filesystem::path& directory) const {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    std::unordered_set<std::uint64_t> written;
    for (const auto& [entity, slot] : m_blueprints) {
        const std::uint64_t fingerprint = Blueprint::GetProgramFingerprint(*slot.program);
        if (!written.insert(fingerprint).second) {
            continue;
        }
        char suffix[24];
        std::snprintf(suffix, sizeof(suffix), "_%016llx", static_cast<unsigned long long>(fingerprint));
        const std::filesystem::path file =
            directory / (std::filesystem::path{slot.path}.stem().string() + suffix + ".native.cpp");
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << Blueprint::GenerateBlueprintNativeCpp(*slot.program, slot.path);
        if (!out) {
            AE_ERROR("EngineCore: could not write native script \"{}\"", file.generic_string());
            return std::nullopt;
        }
    }
    return written.size();
}

Blueprint::BlueprintInstance* EngineCore::FindBlueprintInstance(const Scene::Entity entity) noexcept {
    const auto it = m_blueprints.find(entity);
    return it == m_blueprints.end() ? nullptr : it->second.instance.get();
}


} // namespace AE::Core
