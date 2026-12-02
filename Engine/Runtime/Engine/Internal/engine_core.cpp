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

namespace {

[[nodiscard]] bool LoadCursorImage(const EngineConfig& config, std::vector<std::uint8_t>& outPixels,
                                      std::uint32_t& outWidth, std::uint32_t& outHeight) {
    outPixels.clear();
    outWidth = 0U;
    outHeight = 0U;
    if (config.cursorImagePath.empty()) {
        return true;
    }
    std::filesystem::path requestedPath = config.cursorImagePath;
    if (!requestedPath.is_absolute()) {
        if (config.projectContentRoot.empty()) {
            return false;
        }
        requestedPath = config.projectContentRoot / requestedPath;
    }

    std::error_code error;
    const std::filesystem::path resolvedPath = std::filesystem::canonical(requestedPath, error);
    if (error || !std::filesystem::is_regular_file(resolvedPath, error) || error) {
        return false;
    }
    if (!config.projectContentRoot.empty()) {
        const std::filesystem::path canonicalRoot = std::filesystem::canonical(config.projectContentRoot, error);
        if (error) {
            return false;
        }
        const std::filesystem::path relative = resolvedPath.lexically_relative(canonicalRoot);
        if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
            return false;
        }
    }
    std::string extension = resolvedPath.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    if (extension != ".png") {
        return false;
    }

    constexpr std::uintmax_t kMaximumCursorFileBytes = 64ULL * 1024ULL * 1024ULL;
    const std::uintmax_t fileSize = std::filesystem::file_size(resolvedPath, error);
    if (error || fileSize == 0U || fileSize > kMaximumCursorFileBytes) {
        return false;
    }
    std::ifstream input(resolvedPath, std::ios::binary);
    if (!input.is_open()) {
        return false;
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(fileSize));
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size()) || input.bad()) {
        return false;
    }
    const std::optional<Asset::PngMetadata> metadata = Asset::ParsePngMetadata(bytes);
    constexpr std::uint64_t kMaximumCursorDecodedBytes = 64ULL * 1024ULL * 1024ULL;
    if (!metadata || metadata->width == 0U || metadata->height == 0U || metadata->width > 8192U ||
        metadata->height > 8192U ||
        !Asset::ValidatePngRgba8PixelBudget(*metadata, kMaximumCursorDecodedBytes)) {
        return false;
    }
    Asset::PngRgba8Image image;
    if (!Asset::DecodePngRgba8Image(bytes, image)) {
        return false;
    }
    outWidth = image.width;
    outHeight = image.height;
    outPixels.reserve(image.pixels.size());
    for (const std::byte pixel : image.pixels) {
        outPixels.push_back(std::to_integer<std::uint8_t>(pixel));
    }
    return true;
}

} // namespace

EngineCore::EngineCore(EngineConfig config) : m_config(std::move(config)) {
    if (!RegisterEngineProjectSettings(m_projectSettings.GetRegistry())) {
        throw std::logic_error("Failed to register the engine's project settings.");
    }
}

EngineCore::~EngineCore() {
    if (m_state == EngineState::Running) {
        Shutdown();
    }
}

void EngineCore::TransitionState(EngineState newState) {
    AE_ASSERT(IsValidTransition(m_state, newState));
    m_state = newState;
}

void EngineCore::RegisterBuiltInAssetLoaders() {
    m_assetManager->RegisterLoader<Asset::MeshAsset>(&Asset::LoadMeshAsset,
        [](const Asset::MeshAsset& value) { return Asset::AssetResidentBytes(value); });
    // The source-aware reader, not the strict envelope one: a material's texture slot may name the
    // PNG the author picked as easily as a published .aetex, and a loader that only understands the
    // envelope turns the first case into the white fallback - a surface showing its flat colour
    // where its albedo map should be. Cook-time and pack tools keep the strict reader, because a
    // cooked project must reference published textures only.
    m_assetManager->RegisterLoader<Asset::TextureAsset>(&Asset::LoadTextureAssetSource,
        [](const Asset::TextureAsset& value) { return Asset::AssetResidentBytes(value); });
    m_assetManager->RegisterLoader<Asset::ShaderAsset>(&Asset::LoadShaderAsset,
        [](const Asset::ShaderAsset& value) { return Asset::AssetResidentBytes(value); });
    m_assetManager->RegisterLoader<Asset::MaterialAsset>(&Asset::LoadMaterialAsset,
        [](const Asset::MaterialAsset& value) { return Asset::AssetResidentBytes(value); });
    m_assetManager->RegisterLoader<Asset::AudioAsset>(&Asset::LoadAudioAsset,
        [](const Asset::AudioAsset& value) { return Asset::AssetResidentBytes(value); });
    m_assetManager->RegisterLoader<Asset::AnimationClipAsset>(&Asset::LoadAnimationClipAsset,
        [](const Asset::AnimationClipAsset& value) { return Asset::AssetResidentBytes(value); });
}

void EngineCore::Init() {
    TransitionState(EngineState::Initializing);

    // CommandLine first: it has no dependencies and parses the raw startup tokens. Registered
    // setting flags (including --headless) are converted to typed values after the settings schema
    // is ready, then resolved at the top of SettingsStack.
    m_commandLine = std::make_unique<CommandLine::CommandLine>(m_config.commandLineArgs);

    // Logger second: every later step below, and every other engine
    // system, may need to log or AE_ASSERT during its own setup. See
    // docs/CODING_STANDARDS.md for the full init/shutdown ordering
    // rationale.
    auto logger = std::make_unique<Debug::Logger>();
    logger->Init(m_config.minLogLevel);
    if (m_config.enableConsoleLogging) {
        logger->AddSink(std::make_unique<Debug::ConsoleSink>());
    }
    logger->AddSink(std::make_unique<Debug::FileSink>(m_config.logFilePath));
    m_logger = std::move(logger);

    AE_INFO("EngineCore: initializing AfterlightEngine {}", GetEngineVersion().ToString());

    UpgradeProjectContentIfNeeded();

    // Load the project and user stores before constructing any system that consumes the effective
    // EngineConfig fields. The application-supplied config remains the base; valid settings then
    // resolve project -> user -> active platform -> command line. The platform file is optional and
    // separate from user preferences; it is loaded only when present to avoid a warning on first run.
    if (!m_projectSettings.Load(m_config.projectSettingsFilePath)) {
        AE_WARNING("EngineCore: project settings \"{}\" could not be read; continuing without project overrides",
                    m_config.projectSettingsFilePath.string());
    }
    auto configManager = std::make_unique<Config::ConfigManager>();
    configManager->Load(m_config.settingsFilePath);
    m_configManager = std::move(configManager);

    const std::filesystem::path platformSettingsPath = GetPlatformSettingsFilePath(m_config);
    Config::ConfigManager platformSettings;
    std::error_code platformSettingsError;
    if (std::filesystem::exists(platformSettingsPath, platformSettingsError)) {
        static_cast<void>(platformSettings.Load(platformSettingsPath));
    } else if (platformSettingsError) {
        AE_WARNING("EngineCore: platform settings \"{}\" could not be checked: {}",
                    platformSettingsPath.string(), platformSettingsError.message());
    }

    Config::ConfigManager commandLineSettings;
    PopulateEngineCommandLineSettings(m_projectSettings.GetRegistry(), *m_commandLine, commandLineSettings);

    Config::SettingsStack settings(m_projectSettings.GetRegistry());
    if (!AttachEngineSettingsLayers(settings, m_projectSettings.GetStore(), *m_configManager, platformSettings,
                                       commandLineSettings)) {
        throw std::logic_error("Failed to attach engine settings layers.");
    }
    const std::filesystem::path initialLogFilePath = m_config.logFilePath;
    const std::filesystem::path callerShaderCachePath = m_config.shaderCachePath;
    const bool callerSuppliedSafeAbsoluteShaderCache =
        !callerShaderCachePath.empty() && callerShaderCachePath.is_absolute() &&
        callerShaderCachePath.native().find(std::filesystem::path::value_type{}) ==
            std::filesystem::path::string_type::npos &&
        std::ranges::none_of(callerShaderCachePath, [](const std::filesystem::path& component) {
            return component == std::filesystem::path("..");
        });
    ApplyEngineSettings(settings, m_config);
    if (m_config.logFilePath != initialLogFilePath && !m_config.logFilePath.empty()) {
        auto updatedLogger = std::make_unique<Debug::Logger>();
        updatedLogger->Init(m_config.minLogLevel);
        if (m_config.enableConsoleLogging) {
            updatedLogger->AddSink(std::make_unique<Debug::ConsoleSink>());
        }
        updatedLogger->AddSink(std::make_unique<Debug::FileSink>(m_config.logFilePath));
        m_logger = std::move(updatedLogger);
    }
    const bool acceptCallerAbsoluteShaderCache =
        callerSuppliedSafeAbsoluteShaderCache && m_config.shaderCachePath == callerShaderCachePath;
    if (!acceptCallerAbsoluteShaderCache && !IsSafeShaderCachePath(m_config.shaderCachePath)) {
        const std::filesystem::path defaultShaderCachePath = EngineConfig{}.shaderCachePath;
        AE_WARNING("EngineCore: shader-cache directory must be a non-empty relative path without parent "
                    "segments; using \"{}\"",
                    defaultShaderCachePath.string());
        m_config.shaderCachePath = defaultShaderCachePath;
    }
    switch (m_config.shaderCompilationMode) {
    case ShaderCompilationMode::SynchronousOnDemand:
    case ShaderCompilationMode::AsynchronousOnDemand:
        break;
    default:
        AE_WARNING("EngineCore: invalid shader compilation mode {}; using asynchronous on-demand",
                    static_cast<std::uint32_t>(m_config.shaderCompilationMode));
        m_config.shaderCompilationMode = ShaderCompilationMode::AsynchronousOnDemand;
        break;
    }
    switch (m_config.spatialUpscalingMethod) {
    case SpatialUpscalingMethod::Bilinear:
    case SpatialUpscalingMethod::Nearest:
        break;
    default:
        AE_WARNING("EngineCore: invalid spatial upscaling method {}; using bilinear",
                    static_cast<std::uint32_t>(m_config.spatialUpscalingMethod));
        m_config.spatialUpscalingMethod = SpatialUpscalingMethod::Bilinear;
        break;
    }
    switch (m_config.toneMappingMethod) {
    case ToneMappingMethod::LinearClamp:
    case ToneMappingMethod::Aces:
    case ToneMappingMethod::SoftFilmic:
        break;
    default:
        AE_WARNING("EngineCore: invalid tone-mapping method {}; using SoftFilmic",
                    static_cast<std::uint32_t>(m_config.toneMappingMethod));
        m_config.toneMappingMethod = ToneMappingMethod::SoftFilmic;
        break;
    }
    switch (m_config.postProcessAAMethod) {
    case PostProcessAAMethod::None:
    case PostProcessAAMethod::FastApproximate:
        break;
    default:
        AE_WARNING("EngineCore: invalid post-process AA method {}; disabling AA",
                    static_cast<std::uint32_t>(m_config.postProcessAAMethod));
        m_config.postProcessAAMethod = PostProcessAAMethod::None;
        break;
    }
    if (m_config.screenSpaceAAQuality > 2U) {
        AE_WARNING("EngineCore: screen-space AA quality {} is outside [0, 2]; clamping to 2",
                    m_config.screenSpaceAAQuality);
        m_config.screenSpaceAAQuality = 2U;
    }
    if (!std::isfinite(m_config.ssaoRadius) || m_config.ssaoRadius < 0.01F ||
        m_config.ssaoRadius > 10.0F) {
        AE_WARNING("EngineCore: SSAO radius {} is outside [0.01, 10]; using 0.5", m_config.ssaoRadius);
        m_config.ssaoRadius = 0.5F;
    }
    if (!std::isfinite(m_config.ssaoIntensity) || m_config.ssaoIntensity < 0.0F ||
        m_config.ssaoIntensity > 4.0F) {
        AE_WARNING("EngineCore: SSAO intensity {} is outside [0, 4]; using 1", m_config.ssaoIntensity);
        m_config.ssaoIntensity = 1.0F;
    }
    if (!std::isfinite(m_config.ssaoPower) || m_config.ssaoPower < 0.1F || m_config.ssaoPower > 4.0F) {
        AE_WARNING("EngineCore: SSAO power {} is outside [0.1, 4]; using 1", m_config.ssaoPower);
        m_config.ssaoPower = 1.0F;
    }
    if (m_config.ssaoQuality > 2U) {
        AE_WARNING("EngineCore: SSAO quality {} is outside [0, 2]; clamping to 2", m_config.ssaoQuality);
        m_config.ssaoQuality = 2U;
    }
    if (!std::isfinite(m_config.renderResolutionScale) ||
        m_config.renderResolutionScale < kMinimumRenderResolutionScale ||
        m_config.renderResolutionScale > kMaximumRenderResolutionScale) {
        AE_WARNING("EngineCore: invalid render-resolution scale {}; expected [{}, {}]; using 1.0",
                    m_config.renderResolutionScale, kMinimumRenderResolutionScale,
                    kMaximumRenderResolutionScale);
        m_config.renderResolutionScale = kMaximumRenderResolutionScale;
    }
    if (!std::isfinite(m_config.minimumRenderResolutionScale) ||
        m_config.minimumRenderResolutionScale < kMinimumRenderResolutionScale ||
        m_config.minimumRenderResolutionScale > kMaximumRenderResolutionScale) {
        AE_WARNING("EngineCore: invalid minimum render-resolution scale {}; using {}",
                    m_config.minimumRenderResolutionScale, kMinimumRenderResolutionScale);
        m_config.minimumRenderResolutionScale = kMinimumRenderResolutionScale;
    }
    if (m_config.minimumRenderResolutionScale > m_config.renderResolutionScale) {
        AE_WARNING("EngineCore: minimum render-resolution scale {} exceeds maximum {}; clamping minimum",
                    m_config.minimumRenderResolutionScale, m_config.renderResolutionScale);
        m_config.minimumRenderResolutionScale = m_config.renderResolutionScale;
    }
    if (!std::isfinite(m_config.renderResolutionTargetFrameTimeMilliseconds) ||
        m_config.renderResolutionTargetFrameTimeMilliseconds <
            kMinimumRenderResolutionTargetFrameTimeMilliseconds ||
        m_config.renderResolutionTargetFrameTimeMilliseconds >
            kMaximumRenderResolutionTargetFrameTimeMilliseconds) {
        AE_WARNING("EngineCore: invalid render-resolution target frame time {}; using {} ms",
                    m_config.renderResolutionTargetFrameTimeMilliseconds,
                    kDefaultRenderResolutionTargetFrameTimeMilliseconds);
        m_config.renderResolutionTargetFrameTimeMilliseconds =
            kDefaultRenderResolutionTargetFrameTimeMilliseconds;
    }
    const DynamicRenderResolutionSettings dynamicResolutionSettings{
        m_config.minimumRenderResolutionScale,
        m_config.renderResolutionScale,
        m_config.renderResolutionTargetFrameTimeMilliseconds};
    if (!m_dynamicRenderResolutionController.Configure(dynamicResolutionSettings)) {
        AE_WARNING("EngineCore: dynamic render-resolution policy is invalid; using configured fixed scale");
        m_config.dynamicRenderResolutionEnabled = false;
    }
    m_currentRenderResolutionScale = m_config.dynamicRenderResolutionEnabled
                                            ? m_dynamicRenderResolutionController.GetCurrentScale()
                                            : m_config.renderResolutionScale;
    if (m_config.windowTransparent) {
        m_config.backgroundColor[3] = 0.0F;
    }
    if (!m_config.cursorImagePath.empty() && m_config.cursorRgba8.empty()) {
        if (!LoadCursorImage(m_config, m_config.cursorRgba8, m_config.cursorImageWidth,
                                m_config.cursorImageHeight) ||
            m_config.cursorHotspotX >= m_config.cursorImageWidth ||
            m_config.cursorHotspotY >= m_config.cursorImageHeight) {
            AE_WARNING("EngineCore: configured cursor image could not be loaded or its hotspot is outside "
                        "the image; using the system cursor");
            m_config.cursorRgba8.clear();
            m_config.cursorImageWidth = 0U;
            m_config.cursorImageHeight = 0U;
            m_config.cursorHotspotX = 0U;
            m_config.cursorHotspotY = 0U;
        }
    }

    // MemoryManager third: the next most foundational service after
    // logging — nothing constructed here has a hard dependency on it yet,
    // but future systems will, mirroring the rationale for Logger's own
    // position.
    m_memoryManager = std::make_unique<Memory::MemoryManager>();

    // ThreadPool fourth: sits alongside Logger/MemoryManager as a
    // foundational service (matching the spec's own Part 7.1 ordering,
    // which lists ThreadPool before EventSystem/Timer) and after
    // Logger/MemoryManager since its workers may immediately want to log
    // or allocate once real jobs start flowing through it.
    m_threadPool = std::make_unique<Threading::ThreadPool>(m_config.threadPoolWorkerCount);

    // Timer fifth: Update()/LateUpdate() depend on it; nothing constructed
    // here depends on EventSystem existing yet.
    auto timer = std::make_unique<Utilities::Timer>();
    timer->Reset();
    timer->SetMaxDeltaTime(m_config.maxDeltaTimeSeconds);
    timer->SetFixedTimestep(m_config.fixedUpdateFps > 0.0 ? (1.0 / m_config.fixedUpdateFps) : 0.0);
    timer->SetMaxStepsPerTick(m_config.maxFixedStepsPerFrame);
    m_timer = std::move(timer);

    // EventSystem sixth: it is the piece most likely to gain future
    // dependents (systems subscribing during their own Init()), so it is
    // constructed after every other foundational service except
    // EntityManager/SceneGraph, once it is guaranteed nothing else in this
    // list still needs to be built.
    m_eventSystem = std::make_unique<Events::EventSystem>();

    // EntityManager seventh: needs MemoryManager (for chunk allocation) and
    // EventSystem (for entity lifecycle events), so it is built right after
    // both exist.
    m_entityManager = std::make_unique<Scene::EntityManager>(
        m_memoryManager->GetDefaultAllocator(), *m_eventSystem);

    // SceneGraph eighth: has no dependencies of its own; grouped
    // immediately after EntityManager for readability.
    m_sceneGraph = std::make_unique<Scene::SceneGraph>();

    // AssetDatabase ninth: needs only Logger, which already exists. Its
    // Load() call logs its outcome (missing/malformed/success) the same
    // way ConfigManager's does below.
    auto assetDatabase = std::make_unique<Asset::AssetDatabase>();
    const bool catalogLoaded = assetDatabase->Load(m_config.assetDatabaseFilePath);
    if (m_config.cookedAssetPaths && !catalogLoaded) throw std::runtime_error("Cooked asset catalog unavailable");
    if (m_config.cookedAssetPaths && !assetDatabase->RootPaths(m_config.projectRootDirectory))
        throw std::runtime_error("Invalid cooked asset catalog paths");
    if (catalogLoaded && !m_config.cookedAssetPaths &&
        assetDatabase->RelocateMovedContent(m_config.projectContentRoot) > 0U) {
        static_cast<void>(assetDatabase->Save());
    }
    m_assetDatabase = std::move(assetDatabase);

    // ProjectFileIndex tenth: holds only an explicit configured content-root
    // and a cached read-only editor snapshot. It never scans until an editor
    // caller requests Refresh(), and has no ownership of AssetDatabase.
    m_projectFileIndex = std::make_unique<Asset::ProjectFileIndex>(m_config.projectContentRoot);

    // DerivedArtifactCache eleventh: owns only project-local generated import metadata. It creates
    // its configured root lazily during a successful cache write and has no AssetDatabase ownership.
    m_derivedArtifactCache = std::make_unique<Asset::DerivedArtifactCache>(m_config.derivedArtifactCacheRoot);

    // ProjectChangeWatcher twelfth: interval-driven project-content observation stays separate
    // from the loaded-runtime HotReload poller. It owns no importer, worker, or index refresh policy.
    m_projectChangeWatcher = std::make_unique<Asset::ProjectChangeWatcher>(
        m_config.projectContentRoot, m_config.projectChangeWatchPollIntervalSeconds,
        m_config.projectChangeJournalCapacity);

    // SceneSerializer and PrefabSystem thirteenth/fourteenth: both stateless,
    // grouped immediately after AssetDatabase/ProjectFileIndex for readability.
    m_sceneSerializer = std::make_unique<Scene::SceneSerializer>();
    m_prefabSystem = std::make_unique<Scene::PrefabSystem>();

    // HotReload twelfth: needs only EventSystem. Constructed before
    // AssetManager (not after, as its Part 7.4 spec-listing order might
    // suggest) purely because AssetManager's constructor takes a
    // HotReload* — construction must stay strictly forward-dependency.
    m_hotReload = std::make_unique<Asset::HotReload>(*m_eventSystem, m_config.hotReloadPollIntervalSeconds);

    // AssetManager thirteenth: needs ThreadPool (to run loads) and
    // EventSystem (to publish AssetLoadCompletedEvent), and is always
    // given a real HotReload* (never null) — EngineConfig::
    // hotReloadEnabled only gates whether Update() calls Poll(), not
    // whether HotReload exists at all.
    auto assetManager = std::make_unique<Asset::AssetManager>(*m_threadPool, *m_eventSystem, m_hotReload.get());
    assetManager->SetResidentBudget(m_config.assetResidentBudgetBytes);
    m_assetManager = std::move(assetManager);
    RegisterBuiltInAssetLoaders();

    // AssetImporter fourteenth: retains the existing extension-selected synchronous import behavior.
    m_assetImporter = std::make_unique<Asset::AssetImporter>();
    Audio::RegisterWavImporter(*m_assetImporter);
    Audio::RegisterCompressedAudioImporters(*m_assetImporter);
    Asset::RegisterTtfImporter(*m_assetImporter);

    // Compose the schema-driven Data Table importers and typed loader onto the existing generic
    // services. Registration owns no service or loaded asset state, so EngineCore remains the
    // sole owner and the generic service boundaries remain unchanged.
    Asset::RegisterDataTablePipeline(*m_assetImporter, *m_assetManager);

    // AssetImportQueue fifteenth: calls the importer at most once per Update() and validates
    // metadata cache hits against source and destination byte fingerprints plus AssetDatabase.
    m_assetImportQueue = std::make_unique<Asset::AssetImportQueue>(
        *m_assetImporter, *m_assetDatabase, *m_derivedArtifactCache);

    // AssetBundle sixteenth: stateless and independent from the queue/cache.
    m_assetBundle = std::make_unique<Asset::AssetBundle>();

    // FileSystem seventeenth: needs AssetBundle, since its bundle-backed
    // mounts read entries through IAssetBundle.
    m_fileSystem = std::make_unique<Asset::FileSystem>(*m_assetBundle);

    Window::WindowDesc windowDesc;
    windowDesc.title = Window::FormatWindowTitle(
        m_config.windowTitleFormat, m_config.windowTitle, m_config.projectDisplayName, {},
        m_config.editorPlayMode, m_config.appendSceneNameInEditorPlayMode);
    windowDesc.icons.reserve(m_config.windowIcons.size());
    for (const Core::EngineApplicationIconImage& icon : m_config.windowIcons) {
        windowDesc.icons.push_back(Window::WindowIcon{icon.width, icon.height, icon.rgba8});
    }
    windowDesc.width = m_config.windowWidth;
    windowDesc.height = m_config.windowHeight;
    windowDesc.resizable = m_config.windowResizable;
    windowDesc.vsyncEnabled = m_config.vsyncEnabled;
    windowDesc.vsyncModeExplicit = m_config.vsyncModeExplicit;
    windowDesc.vsyncMode = m_config.vsyncMode;
    windowDesc.mode = m_config.windowMode;
    windowDesc.borderless = m_config.windowBorderless;
    windowDesc.alwaysOnTop = m_config.windowAlwaysOnTop;
    windowDesc.transparent = m_config.windowTransparent;
    windowDesc.minimumWidth = m_config.windowMinimumWidth;
    windowDesc.minimumHeight = m_config.windowMinimumHeight;
    windowDesc.maximumWidth = m_config.windowMaximumWidth;
    windowDesc.maximumHeight = m_config.windowMaximumHeight;
    windowDesc.initialPositionSpecified = m_config.windowPositionSpecified;
    windowDesc.initialPositionX = m_config.windowPositionX;
    windowDesc.initialPositionY = m_config.windowPositionY;
    windowDesc.monitorName = m_config.windowMonitorName;
    windowDesc.highDpiAware = m_config.highDpiAware;
    windowDesc.perMonitorScaling = m_config.perMonitorScaling;
    windowDesc.contentScaleOverride = m_config.contentScaleOverride;
    windowDesc.stretchMode = m_config.stretchMode;
    windowDesc.aspectPolicy = m_config.aspectPolicy;
    windowDesc.integerOnlyScaling = m_config.integerOnlyScaling;
    windowDesc.orientation = m_config.orientation;
    windowDesc.allowedOrientations = m_config.allowedOrientations;
    windowDesc.focusedFrameRateCap = m_config.focusedFrameRateCap;
    windowDesc.unfocusedFrameRateCap = m_config.unfocusedFrameRateCap;
    windowDesc.allowDisplaySleep = m_config.allowDisplaySleep;
    windowDesc.cursorImageWidth = m_config.cursorImageWidth;
    windowDesc.cursorImageHeight = m_config.cursorImageHeight;
    windowDesc.cursorRgba8 = m_config.cursorRgba8;
    windowDesc.cursorHotspotX = m_config.cursorHotspotX;
    windowDesc.cursorHotspotY = m_config.cursorHotspotY;
    windowDesc.cursorVisible = m_config.cursorVisible;
    windowDesc.cursorConfinedToWindow = m_config.cursorConfinedToWindow;
    windowDesc.glVersionMajor = m_config.windowGlVersionMajor;
    windowDesc.glVersionMinor = m_config.windowGlVersionMinor;

#if AE_HAS_DESKTOP_GL
    // WindowManager seventeenth: a real Window::WindowManager (owning the entire GLFW/GL
    // context lifecycle — init, create, activate, destroy, terminate) unless
    // EngineConfig::headless, in which case Window::NullWindowManager. A real window
    // that fails to create logs AE_FATAL and sets m_windowCreationFailed rather than aborting
    // Init() mid-construction — EngineState's transition table forbids jumping straight from
    // Initializing to ShuttingDown, so every remaining service below still finishes constructing
    // normally; Load() checks the flag afterward (see Load()'s doc comment). A window that exists
    // but cannot load the complete GL function table is handled separately below as a recoverable
    // backend-selection failure and falls back to NullRenderDevice.
    if (m_config.headless) {
        m_windowManager = std::make_unique<Window::NullWindowManager>(windowDesc);
    } else {
#if defined(__ANDROID__)
        if (m_config.nativeWindowHandle == nullptr) {
            AE_FATAL("EngineCore: Android window handle is required for a windowed run");
            m_windowManager = std::make_unique<Window::NullWindowManager>();
            m_windowCreationFailed = true;
        } else {
            m_windowManager = std::make_unique<Window::AndroidWindowManager>(
                *m_eventSystem, m_config.nativeWindowHandle, windowDesc);
        }
#else
        m_windowManager = std::make_unique<Window::WindowManager>(*m_eventSystem, windowDesc);
#endif
        if (!m_windowManager->IsValid()) {
            AE_FATAL("EngineCore: window creation failed - this run will not proceed past Load()");
            m_windowCreationFailed = true;
        }
    }
    m_windowedRenderingActive = !m_config.headless && m_windowManager->IsValid();

    // RenderDevice eighteenth: use the tested preference-to-fallback order when a real window
    // exists. A preferred backend is only a starting point; every plan terminates in Null so an
    // unavailable driver/device never prevents the engine from completing startup.
    if (m_windowedRenderingActive) {
        const RenderBackendAttemptOrder attemptOrder =
            ResolveRenderBackendAttemptOrder(m_config.renderBackendPreference);
        for (std::size_t attempt = 0U; attempt < attemptOrder.count && m_renderDevice == nullptr; ++attempt) {
            switch (attemptOrder.backends[attempt]) {
            case RenderBackendKind::Vulkan: {
                // Factory-probe create: nullptr (with reason logged) when the host lacks a loader,
                // an ICD, or the GLFW bridge's surface capability. IsUsable() remains a guard
                // against a future early-inert state.
                auto vulkanDevice = Render::VulkanRenderDevice::Create(
                    *m_windowManager, m_config.vulkanValidationLayersEnabled,
                    m_config.shaderCachePath / "vulkan_pipeline.cache");
                if (vulkanDevice != nullptr && vulkanDevice->IsUsable()) {
                    m_renderDevice = std::move(vulkanDevice);
                    AE_INFO("EngineCore: render backend = {}", m_renderDevice->GetBackendName());
                } else {
                    AE_WARNING("EngineCore: requested Vulkan backend is unavailable on this host; trying next backend");
                }
                break;
            }
            case RenderBackendKind::OpenGL: {
                auto glRenderDevice = std::make_unique<Render::GlRenderDevice>(*m_windowManager);
                if (glRenderDevice->IsUsable()) {
                    m_renderDevice = std::move(glRenderDevice);
                    AE_INFO("EngineCore: render backend = {}", m_renderDevice->GetBackendName());
                } else {
#if defined(__ANDROID__)
                    AE_WARNING("EngineCore: OpenGL ES backend is unavailable; trying the next backend");
#else
                    AE_WARNING("EngineCore: OpenGL backend is unavailable; trying the next backend");
#endif
                }
                break;
            }
            case RenderBackendKind::Null:
                m_windowedRenderingActive = false;
                m_renderDevice = std::make_unique<Render::NullRenderDevice>();
                break;
            }
        }
        if (m_renderDevice == nullptr) {
            // Defensive fallback if a future plan omits Null or contains no attempts.
            m_windowedRenderingActive = false;
            m_renderDevice = std::make_unique<Render::NullRenderDevice>();
        }
    } else {
        m_renderDevice = std::make_unique<Render::NullRenderDevice>();
    }
    m_presentationSurfaceReady = m_windowedRenderingActive;
#else
    // CPU-only builds still support a real headless EngineCore runtime. Keep the full settings
    // bootstrap and Null-backed systems available for servers/tests; a requested windowed run
    // degrades to the null backend rather than making EngineCore itself unbuildable.
    if (!m_config.headless) {
        AE_WARNING("EngineCore: desktop window/rendering support is unavailable in this build; using the null backend");
    }
    m_windowManager = std::make_unique<Window::NullWindowManager>(windowDesc);
    m_windowedRenderingActive = false;
    m_renderDevice = std::make_unique<Render::NullRenderDevice>();
    m_presentationSurfaceReady = false;
#endif

    // ShaderManager nineteenth: needs ThreadPool, EventSystem, RenderDevice, and FileSystem — all
    // already constructed by this point. Mounts EngineConfig::shaderSourceRealDirectory
    // under shaderSourceMountPrefix first, so the built-in .glsl files (and any #include
    // closure among them) resolve through the VFS and participate in hot-reload; a
    // missing/unreachable directory is not an error here either — every built-in also carries an
    // embedded string fallback (see Render::Shader::BuiltIn::kBasic3DSource) ShaderManager uses
    // automatically when the mount doesn't resolve. Works identically in headless mode (against
    // NullRenderDevice) and windowed mode (against GlRenderDevice).
    m_fileSystem->MountDirectory(m_config.shaderSourceMountPrefix, m_config.shaderSourceRealDirectory, 0);
    // The project itself, beneath everything else: without it no project-relative asset path -
    // an object's script above all - could be read at runtime, so scripts were saved but never ran.
    if (!m_config.projectRootDirectory.empty()) {
        m_fileSystem->MountDirectory("", m_config.projectRootDirectory, -100);
    }
    Render::Shader::ShaderManagerConfig shaderManagerConfig;
    shaderManagerConfig.cachePath = m_config.shaderCachePath;
    shaderManagerConfig.compileSynchronously =
        m_config.shaderCompilationMode == ShaderCompilationMode::SynchronousOnDemand;
    shaderManagerConfig.hotReloadEnabled = m_config.shaderHotReloadEnabled;
    shaderManagerConfig.hotReloadPollIntervalSeconds = m_config.shaderHotReloadPollIntervalSeconds;
#if AE_DEBUG
    shaderManagerConfig.injectDebugDefine = true;
#else
    shaderManagerConfig.injectDebugDefine = false;
#endif
    m_shaderManager = std::make_unique<Render::Shader::ShaderManager>(
        *m_threadPool, *m_eventSystem, *m_renderDevice, *m_fileSystem, shaderManagerConfig);

    // RenderSystem twentieth: needs RenderDevice, since it records and
    // submits command buffers through it.
    m_renderSystem = std::make_unique<Render::RenderSystem>(*m_renderDevice);

    // ComputeSystem: needs RenderDevice (it creates compute programs and records dispatches
    // through it). Constructed right after RenderSystem because Render() drains its queue into
    // the frame's own command buffer, before any render pass opens — the outside-pass-markers
    // contract IComputeSystem documents.
    m_computeSystem = std::make_unique<Render::ComputeSystem>(*m_renderDevice);

    // CameraSystem twenty-first: stateless, no dependencies of its own —
    // grouped with the rest of engine/render.
    m_cameraSystem = std::make_unique<Render::CameraSystem>();
    // MeshRenderer twenty-second: stateless, no dependencies of its own —
    // grouped with the rest of engine/render.
    m_meshRenderer = std::make_unique<Render::MeshRenderer>();

    // LightSystem twenty-third: stateless, no dependencies of its own — grouped with the rest
    // of engine/render, constructed right before Renderer3D since Renderer3D's constructor
    // needs it.
    m_lightSystem = std::make_unique<Render::LightSystem>();

    // Renderer3D twenty-fourth: needs RenderDevice, RenderSystem, MeshRenderer, CameraSystem,
    // LightSystem, ShaderManager (Increment 26 — compiles the built-in shadow-depth program),
    // AssetManager, AssetDatabase, EventSystem, EngineConfig::ambientColor, and
    // EngineConfig::shadowMapResolution/shadowMapHalfExtent/shadowMapNearPlane/
    // shadowMapFarPlane — every one of which already exists by this point (ShaderManager is
    // constructed twentieth, above). Its offscreen render target is fixed at
    // EngineConfig::renderTargetWidth/Height for this EngineCore's lifetime, entirely
    // independent of WindowManager/the real window size — Renderer3D never renders into the
    // window itself (see docs/CODING_STANDARDS.md's rendering-evolution roadmap for how these two
    // eventually connect).
    m_renderer3D = MakeRenderer3D(*m_meshRenderer, *m_cameraSystem, *m_lightSystem, *m_eventSystem);

    // CollisionSystem twenty-fifth: stateless, no dependencies of its own.
    m_collisionSystem = std::make_unique<Physics::CollisionSystem>();

    // PhysicsConstraintSystem twenty-sixth: EngineCore owns the bounded registry so constraints
    // added through EngineServices participate in the normal fixed-step runtime. It is constructed
    // before PhysicsSystem and reset after it, preventing the PhysicsSystem's non-owning attachment
    // from ever outliving the registry.
    m_physicsConstraintSystem = std::make_unique<Physics::PhysicsConstraintSystem>();

    // PhysicsSystem twenty-seventh: needs CollisionSystem and EngineConfig::gravity. Attach the
    // EngineCore-owned constraint registry before publishing the system through EngineServices.
    auto physicsSystem = std::make_unique<Physics::PhysicsSystem>(*m_collisionSystem, m_config.gravity);
    physicsSystem->SetConstraintSystem(m_physicsConstraintSystem.get());
    // Island-parallel contact resolution borrows the engine's pool, the same way the asset pipeline
    // and the particle runtime do. It changes how long a step takes, never what it computes: the
    // islands share no bodies, so their solve order cannot be observed in the result.
    physicsSystem->SetThreadPool(m_threadPool.get());
    const auto isSettingCustomized = [&settings](const std::string_view settingId) noexcept {
        const auto resolved = settings.Resolve(settingId);
        return resolved.has_value() && resolved->source != Config::SettingValueSource::EngineDefault;
    };
    const auto syncPhysicsSimulationSettings =
        [this](Physics::IPhysicsSystem& targetPhysics, const bool forceApplyAll) noexcept {
            const EngineConfig defaultConfig{};
            Physics::PhysicsSimulationSettings simSettings = targetPhysics.GetSimulationSettings();
            if (forceApplyAll || m_config.defaultLinearDamping != defaultConfig.defaultLinearDamping ||
                m_projectSettings.IsModified("physics.common.defaultLinearDamping")) {
                simSettings.defaultLinearDamping =
                    static_cast<float>(std::max(0.0, m_config.defaultLinearDamping));
            }
            if (forceApplyAll || m_config.defaultAngularDamping != defaultConfig.defaultAngularDamping ||
                m_projectSettings.IsModified("physics.common.defaultAngularDamping")) {
                simSettings.defaultAngularDamping =
                    static_cast<float>(std::max(0.0, m_config.defaultAngularDamping));
            }
            if (forceApplyAll || m_config.sleepThreshold != defaultConfig.sleepThreshold ||
                m_config.allowSleepingDefault != defaultConfig.allowSleepingDefault ||
                m_projectSettings.IsModified("physics.common.sleepThreshold") ||
                m_projectSettings.IsModified("physics.common.allowSleepingDefault")) {
                simSettings.sleepThreshold = static_cast<float>(std::max(0.0, m_config.sleepThreshold));
                simSettings.allowSleeping = m_config.allowSleepingDefault;
            }
            if (forceApplyAll || m_config.physicsPositionIterations != defaultConfig.physicsPositionIterations ||
                m_projectSettings.IsModified("physics.solver.positionIterations")) {
                simSettings.solverIterations =
                    static_cast<std::size_t>(std::max<std::int64_t>(1, m_config.physicsPositionIterations));
            }
            if (forceApplyAll || m_config.physicsPenetrationSlop != defaultConfig.physicsPenetrationSlop ||
                m_projectSettings.IsModified("physics.contacts.penetrationSlop")) {
                simSettings.penetrationSlop =
                    static_cast<float>(std::max(0.0, m_config.physicsPenetrationSlop));
            }
            if (forceApplyAll ||
                m_config.physicsMaxDepenetrationVelocity != defaultConfig.physicsMaxDepenetrationVelocity ||
                m_projectSettings.IsModified("physics.contacts.maxDepenetrationVelocity")) {
                simSettings.maxDepenetrationVelocity =
                    static_cast<float>(std::max(0.0, m_config.physicsMaxDepenetrationVelocity));
            }
            targetPhysics.SetGravity(m_config.gravity);
            targetPhysics.SetSimulationSettings(simSettings);
        };
    const bool anyPhysicsSettingCustomized =
        isSettingCustomized("physics.common.defaultLinearDamping") ||
        isSettingCustomized("physics.common.defaultAngularDamping") ||
        isSettingCustomized("physics.common.sleepThreshold") ||
        isSettingCustomized("physics.common.allowSleepingDefault") ||
        isSettingCustomized("physics.solver.positionIterations") ||
        isSettingCustomized("physics.contacts.penetrationSlop") ||
        isSettingCustomized("physics.contacts.maxDepenetrationVelocity");
    syncPhysicsSimulationSettings(*physicsSystem, anyPhysicsSettingCustomized);
    {
        Physics::PhysicsSimulationSettings simSettings = physicsSystem->GetSimulationSettings();
        // On by default here, off by default in the struct: the engine always owns a pool, and a
        // tool that constructs a PhysicsSystem directly usually does not. The step falls back to
        // single-threaded execution on its own when the pool has one worker or the scene is small.
        simSettings.parallelStepping.enabled = true;
        physicsSystem->SetSimulationSettings(simSettings);
    }
    m_physicsSystem = std::move(physicsSystem);

    // PhysicsQuerySystem twenty-eighth: stateless façade over existing shape-cast, overlap, and
    // caller-owned character-controller authorities. It borrows CollisionSystem only for controller
    // commands and owns no ECS or scene state.
    m_physicsQuerySystem = std::make_unique<Physics::PhysicsQuerySystem>(*m_collisionSystem);

    // RaycastSystem twenty-ninth: stateless, no dependencies of its own.
    m_raycastSystem = std::make_unique<Physics::RaycastSystem>();

    // ParticleRuntime fifteenth: owns only bounded authored-emitter runtime state; ECS remains
    // authoritative and EngineCore reconciles it before simulation/render extraction.
    m_particleRuntime = std::make_unique<Scene::ParticleRuntime>();
    m_vfxWorld = std::make_unique<VFX::VfxWorld>();
    if (!m_config.projectRootDirectory.empty()) {
        m_vfxWorld->SetProjectRoot(m_config.projectRootDirectory);
    }

    // NavigationRuntime: owns the baked navmesh per region entity and one steering state per agent
    // entity. Nothing else in the engine keeps a navmesh, so a rebuild is this object's business.
    m_navigationRuntime = std::make_unique<Navigation::NavigationRuntime>();
    {
        Navigation::NavigationRuntimeConfig navRuntimeConfig{};
        navRuntimeConfig.globalAvoidanceEnabled = m_config.navAvoidanceEnabled;
        navRuntimeConfig.maxAvoidanceNeighbors =
            static_cast<std::size_t>(std::max<std::int64_t>(1, m_config.navMaxNeighbors));
        navRuntimeConfig.maxNeighborDistanceMetres =
            static_cast<float>(std::max(0.1, m_config.navNeighborDistance));
        m_navigationRuntime->SetRuntimeConfig(navRuntimeConfig);
    }

    // GamepadInputSystem thirtieth: owns only bounded injectable current/previous snapshots.
    m_gamepadInputSystem = std::make_unique<Input::GamepadInputSystem>(
        static_cast<float>(m_config.inputGamepadDeadzoneInner));

    // MobileInputSystem thirty-first: owns only bounded injectable touch/gyroscope snapshots.
    m_mobileInputSystem = std::make_unique<Input::MobileInputSystem>();

    // MobileGestureSystem thirty-second: borrows MobileInput snapshots and retains only its
    // bounded recognizer state/latest copied report.
    m_mobileGestureSystem = std::make_unique<Input::MobileGestureSystem>(*m_mobileInputSystem);

    // InputSystem thirty-third: needs EventSystem and the already-composed gamepad snapshot service
    // to queue action events and evaluate keyboard/mouse/gamepad bindings.
    m_inputSystem = std::make_unique<Input::InputSystem>(*m_eventSystem, m_gamepadInputSystem.get());
    // The project's actions, so gameplay asks for "jump" and the project decides what jump is.
    if (!m_inputMap.Load(m_config.inputMapFilePath)) {
        AE_WARNING("EngineCore: input map \"{}\" could not be read; no project actions are registered",
                    m_config.inputMapFilePath.string());
    }
    Gameplay::RegisterDefaultGameplayActions(*m_inputSystem);
    m_inputMap.Apply(*m_inputSystem);
    m_windowManager->AttachInputSystem(m_inputSystem.get());
    m_windowManager->AttachGamepadInputSystem(m_gamepadInputSystem.get());

    // AudioDevice twenty-ninth: no dependencies of its own. Lightweight UI hosts (Hub/Setup) opt
    // into skipAudio to avoid opening an unused OS audio stream; otherwise prefers miniaudio
    // and falls back to NullAudioDevice when no audio output exists.
    if (m_config.skipAudio) {
        m_audioDevice = std::make_unique<Audio::NullAudioDevice>();
    } else {
        Audio::MiniaudioAudioDevice::Options audioDeviceOptions{};
        if (m_config.audioSampleRate >= 8000 && m_config.audioSampleRate <= 192000) {
            audioDeviceOptions.outputSampleRate = static_cast<std::uint32_t>(m_config.audioSampleRate);
        }
        if (auto miniaudioDevice = Audio::MiniaudioAudioDevice::Create(audioDeviceOptions)) {
            m_audioDevice = std::move(miniaudioDevice);
        } else {
            AE_WARNING("EngineCore: no usable audio output device - falling back to NullAudioDevice "
                        "(all audio playback will be silent but functional)");
            m_audioDevice = std::make_unique<Audio::NullAudioDevice>();
        }
    }

    // AudioSystem thirtieth: needs AudioDevice (it pushes computed gain/position through it).
    m_audioSystem = std::make_unique<Audio::AudioSystem>(*m_audioDevice);
    // Bus filters and reverb delays are built for the project's rate; without this they would assume
    // the 48 kHz default and every cutoff would be off by the ratio between the two.
    static_cast<void>(m_audioSystem->SetMixerSampleRate(
        static_cast<float>(m_config.audioSampleRate)));
    const auto syncAudioBusVolume = [this](const std::string_view busName, const double volume,
                                              const bool configured) noexcept {
        if (!configured || m_audioSystem == nullptr) {
            return;
        }
        // The mixer's ceiling is 1: a value above it must still register the bus at full volume
        // instead of failing validation and silently leaving every source on Master.
        const float clampedVolume = static_cast<float>(std::clamp(volume, 0.0, 1.0));
        if (!m_audioSystem->SetMixerGroupVolume(busName, clampedVolume)) {
            static_cast<void>(m_audioSystem->RegisterMixerGroup(busName, clampedVolume, 1.0F));
        }
    };
    {
        syncAudioBusVolume("Master", m_config.audioMasterVolume, true);
        syncAudioBusVolume("Music", m_config.audioMusicVolume, true);
        syncAudioBusVolume("SFX", m_config.audioSfxVolume, true);
        syncAudioBusVolume("Voice", m_config.audioVoiceVolume, true);
    }

    // Physics-driven occlusion: the audio system declares what a blocker looks like and this
    // adapter answers with the raycast system, which was constructed before audio for exactly this
    // kind of wiring. With no provider installed the mixer is unchanged, so this is opt-in by
    // construction rather than by configuration.
    m_audioOcclusion = std::make_unique<Core::RaycastAudioOcclusion>(*m_entityManager, *m_raycastSystem);
    m_audioSystem->SetOcclusionProvider(m_audioOcclusion.get());

    // AudioSourceSystem thirty-first: stateful but takes no constructor dependencies —
    // EntityManager and AudioSystem are passed to Sync() per call, like
    // MeshRenderer::ExtractRenderQueue().
    m_audioSourceSystem = std::make_unique<Audio::AudioSourceSystem>();

    if (const auto fallbackLocale = Localization::TryParseLocale(m_config.localisationFallbackLocale)) {
        m_localizationService.SetFallbackLocale(*fallbackLocale);
    }
    if (const auto defaultLocale = Localization::TryParseLocale(m_config.localisationDefaultLocale)) {
        m_localizationService.SetActiveLocale(*defaultLocale);
    }

    // Subscribe live project settings observers so runtime edits to Physics, Audio, Navigation,
    // Input, and Localisation in m_projectSettings immediately propagate into the active subsystems.
    m_projectSettingsSubscriptions.clear();
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Physics",
            [this, syncPhysicsSimulationSettings](const Config::SettingChangedEvent& event) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (m_physicsSystem != nullptr) {
                    syncPhysicsSimulationSettings(*m_physicsSystem, true);
                }
                if (m_timer != nullptr) {
                    if (event.id == EngineProjectSettingId::kPhysicsTicksPerSecond) {
                        m_timer->SetFixedTimestep(
                            m_config.fixedUpdateFps > 0.0 ? (1.0 / m_config.fixedUpdateFps) : 0.0);
                    } else if (event.id == EngineProjectSettingId::kPhysicsMaxFrameTime) {
                        m_timer->SetMaxDeltaTime(m_config.maxDeltaTimeSeconds);
                    } else if (event.id == EngineProjectSettingId::kPhysicsMaxStepsPerFrame) {
                        m_timer->SetMaxStepsPerTick(m_config.maxFixedStepsPerFrame);
                    }
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Audio",
            [this, syncAudioBusVolume](const Config::SettingChangedEvent& event) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (event.id == "audio.buses.masterVolume") {
                    syncAudioBusVolume("Master", m_config.audioMasterVolume, true);
                } else if (event.id == "audio.buses.musicVolume") {
                    syncAudioBusVolume("Music", m_config.audioMusicVolume, true);
                } else if (event.id == "audio.buses.sfxVolume") {
                    syncAudioBusVolume("SFX", m_config.audioSfxVolume, true);
                } else if (event.id == "audio.buses.voiceVolume") {
                    syncAudioBusVolume("Voice", m_config.audioVoiceVolume, true);
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Navigation",
            [this](const Config::SettingChangedEvent&) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (m_navigationRuntime != nullptr) {
                    Navigation::NavigationRuntimeConfig navRuntimeConfig =
                        m_navigationRuntime->GetRuntimeConfig();
                    navRuntimeConfig.globalAvoidanceEnabled = m_config.navAvoidanceEnabled;
                    navRuntimeConfig.maxAvoidanceNeighbors =
                        static_cast<std::size_t>(std::max<std::int64_t>(1, m_config.navMaxNeighbors));
                    navRuntimeConfig.maxNeighborDistanceMetres =
                        static_cast<float>(std::max(0.1, m_config.navNeighborDistance));
                    m_navigationRuntime->SetRuntimeConfig(navRuntimeConfig);
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Input",
            [this](const Config::SettingChangedEvent&) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (m_gamepadInputSystem != nullptr) {
                    m_gamepadInputSystem->SetDeadZone(
                        static_cast<float>(m_config.inputGamepadDeadzoneInner));
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Localisation",
            [this](const Config::SettingChangedEvent& event) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (event.id == "localisation.fallbackLocale") {
                    if (const auto fallbackLocale =
                            Localization::TryParseLocale(m_config.localisationFallbackLocale)) {
                        m_localizationService.SetFallbackLocale(*fallbackLocale);
                    }
                } else if (event.id == "localisation.defaultLocale") {
                    if (const auto defaultLocale =
                            Localization::TryParseLocale(m_config.localisationDefaultLocale)) {
                        m_localizationService.SetActiveLocale(*defaultLocale);
                    }
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }
    if (const auto sub = m_projectSettings.SubscribeToCategory(
            "Quality",
            [this](const Config::SettingChangedEvent& event) {
                ApplyEngineProjectSettings(m_projectSettings, m_config);
                if (m_renderer3D != nullptr && event.id == "quality.activePreset") {
                    m_renderer3D->SetScalabilityMode(
                        static_cast<std::int32_t>(m_config.activeQualityTier));
                }
            });
        sub.IsValid()) {
        m_projectSettingsSubscriptions.push_back(sub);
    }

    // SaveGameSystem thirty-second: needs SceneSerializer (composed by reference) and
    // EngineConfig::saveDirectoryPath.
    m_saveGameSystem = std::make_unique<Save::SaveGameSystem>(*m_sceneSerializer, m_config.saveDirectoryPath);

    // CheckpointManager thirty-third: needs SaveGameSystem (composed by reference) and
    // EngineConfig::autoSaveIntervalSeconds. Preserve the canonical engine version in
    // checkpoint metadata; the checkpoint manager overlays playtime for each save.
    const Version engineVersion = GetEngineVersion();
    Save::GameStateMetadata checkpointMetadata;
    checkpointMetadata.engineVersionMajor = engineVersion.major;
    checkpointMetadata.engineVersionMinor = engineVersion.minor;
    checkpointMetadata.engineVersionPatch = engineVersion.patch;
    checkpointMetadata.engineVersionBuild = engineVersion.build;
    m_checkpointManager = std::make_unique<Save::CheckpointManager>(
        *m_saveGameSystem, m_config.autoSaveIntervalSeconds, checkpointMetadata);

    m_services.emplace(*m_logger, *m_timer, *m_eventSystem, *m_memoryManager, *m_threadPool,
                                                 *m_commandLine, *m_configManager, m_projectSettings, m_inputMap, *m_entityManager, *m_sceneGraph,
                         *m_assetDatabase, *m_projectFileIndex, *m_derivedArtifactCache, *m_projectChangeWatcher,
                         *m_sceneSerializer,
                         *m_prefabSystem, *m_particleRuntime, *m_hotReload, *m_assetManager, *m_assetImporter, *m_assetImportQueue,
                         *m_assetBundle, *m_fileSystem,

                        *m_renderDevice, *m_shaderManager, *m_renderSystem, *m_computeSystem, *m_cameraSystem,
                        *m_meshRenderer, *m_lightSystem, *m_renderer3D, *m_collisionSystem, *m_physicsSystem,
                        *m_physicsQuerySystem, *m_raycastSystem, *m_physicsConstraintSystem, *m_inputSystem,
                        *m_gamepadInputSystem, *m_mobileInputSystem, *m_mobileGestureSystem,
                        *m_audioDevice, *m_audioSystem,
                        *m_audioSourceSystem, *m_saveGameSystem, *m_checkpointManager,
                        *m_windowManager);
    m_services->SetVfxWorld(m_vfxWorld.get());
    InitPlugins();

    TransitionState(EngineState::Running);
    AE_INFO("EngineCore: initialized");
}

void EngineCore::InitPlugins() {
    // Plugins are native libraries found in two folders: the engine's and the project's. The ones the
    // project switched off are listed and left alone; the rest are loaded once, here.
    m_pluginManager = std::make_unique<Plugins::PluginManager>();
    m_services->SetPluginManager(m_pluginManager.get());
    const std::filesystem::path projectPlugins =
        m_config.projectRootDirectory.empty() ? std::filesystem::path{} : m_config.projectRootDirectory / "Plugins";
    if (!projectPlugins.empty()) {
        m_pluginManager->SetSettingsFile(projectPlugins / "plugins.json");
        m_pluginManager->SetDisabledIds(Plugins::PluginManager::ReadDisabledIds(projectPlugins / "plugins.json"));
        m_pluginManager->SetEnabledIds(Plugins::PluginManager::ReadEnabledIds(projectPlugins / "plugins.json"));
    }
    const std::string_view platform = Plugins::PluginManager::CurrentPlatform();
    if (!m_config.enginePluginsDirectory.empty()) {
        m_pluginManager->Discover(m_config.enginePluginsDirectory, "engine", platform);
    }
    // The same folder is never read twice (a project that sits beside the executable).
    std::error_code sameError;
    const bool sameFolder = !m_config.enginePluginsDirectory.empty() && !projectPlugins.empty() &&
                            std::filesystem::equivalent(m_config.enginePluginsDirectory, projectPlugins, sameError);
    if (!projectPlugins.empty() && !sameFolder) {
        m_pluginManager->Discover(projectPlugins, "project", platform);
    }
    m_pluginManager->LoadAll();
    for (const Plugins::PluginInfo& plugin : m_pluginManager->Plugins()) {
        if (plugin.state == Plugins::PluginState::Loaded) {
            AE_INFO("EngineCore: plugin {} {}.{}.{} loaded", plugin.id, plugin.version.major, plugin.version.minor, plugin.version.patch);
        } else if (plugin.state == Plugins::PluginState::Failed || plugin.state == Plugins::PluginState::NoLibrary) {
            AE_WARNING("EngineCore: plugin {} is not loaded: {}", plugin.id, plugin.reason);
        }
    }
}

bool EngineCore::Load() {
    if (m_windowCreationFailed) {
        AE_FATAL("EngineCore: Load() aborting - window/GL context creation failed during Init()");
        return false;
    }
    AE_INFO("EngineCore: Load() - nothing to load this increment");
    return true;
}

void EngineCore::BeginFrame() {
    m_frameStartTime = std::chrono::steady_clock::now();
    if (m_memoryManager != nullptr) {
        m_memoryManager->BeginFrame();
    }
    m_timer->Tick();
    ++m_frameStats.frameNumber;
    m_frameStats.deltaTimeSeconds = m_timer->GetDeltaTime();
    m_frameStats.totalTimeSeconds = m_timer->GetTotalTime();
    AE_TRACE("BeginFrame {}", m_frameStats.frameNumber);
}

void EngineCore::Update() {
    ProfilerCapture* const capture = ResolveProfilerCapture();
    ScopedDiagnosticSpan updateSpan(capture, DiagnosticCategory::Cpu,
                                    "EngineCore::Update", 0U, m_frameStats.frameNumber);
    m_windowManager->PollEvents();
    if (!m_windowedRenderingActive) {
        m_presentationSurfaceReady = false;
    } else {
        const std::uint32_t drawableWidth = m_windowManager->GetWidth();
        const std::uint32_t drawableHeight = m_windowManager->GetHeight();
        m_presentationSurfaceReady = drawableWidth > 0U && drawableHeight > 0U;
        if (!m_presentationSurfaceReady) {
            // A minimized desktop window or an Android lifecycle pause reports a 0x0 surface.
            // Keep the engine and graphics backend alive so rendering resumes when the surface returns.
            m_presentationSurfaceReady = m_windowManager->TryRecoverSurface();
        }
        if ((!m_presentationSurfaceReady && !m_windowedRenderingActive) ||
            (m_presentationSurfaceReady && !m_renderDevice->IsUsable())) {
            m_windowedRenderingActive = false;
            m_presentationSurfaceReady = false;
            if (!m_graphicsBackendLossLogged) {
                AE_WARNING("EngineCore: graphics backend became unusable; rendering is disabled for this run");
                m_graphicsBackendLossLogged = true;
            }
        }
    }
    SyncAdaptiveRenderResolution();
    m_gamepadInputSystem->Update();
    m_mobileInputSystem->Update();
    m_mobileGestureSystem->Update(static_cast<float>(m_timer->GetDeltaTime()));
    m_inputSystem->Update();
    if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
        const Gameplay::GameplayInput gameplayInput = Gameplay::CollectGameplayInput(*m_inputSystem);
        Scene::MaintainPlayerPossession(*m_entityManager);
        Scene::RouteGameplayInput(*m_entityManager, gameplayInput);
        const Scene::PossessionLifecycleReport possessionReport =
            m_possessionLifecycleTracker.Update(*m_entityManager);
        for (const Scene::PossessionTransition& transition : possessionReport.transitions) {
            if (transition.kind == Scene::PossessionTransitionKind::Possessed) {
                m_eventSystem->QueueEvent(
                    Gameplay::PawnPossessedEvent{transition.controller, transition.pawn});
                // The queued event is for game code; the engine's own flagged follow cameras
                // consume the same transition inline, with no subscription round-trip.
                Scene::RetargetPossessionFollowers(*m_entityManager, transition.controller,
                                                      transition.pawn);
            } else {
                m_eventSystem->QueueEvent(
                    Gameplay::PawnUnpossessedEvent{transition.controller, transition.pawn});
                Scene::ReleasePossessionFollowers(*m_entityManager, transition.controller,
                                                     transition.pawn);
            }
        }
        const Scene::Entity player = Scene::ResolvePossessedPlayer(*m_entityManager);
        if (player != Scene::kInvalidEntity &&
            m_entityManager->HasComponent<Scene::PlayerComponent>(player) &&
            m_entityManager->HasComponent<Scene::TransformComponent>(player)) {
            Scene::PlayerComponent& playerState =
                m_entityManager->GetComponent<Scene::PlayerComponent>(player);
            Scene::TransformComponent body =
                m_entityManager->GetComponent<Scene::TransformComponent>(player);
            const Scene::Entity lookTarget = Scene::FindPlayerLookTarget(*m_entityManager, player);
            Scene::TransformComponent lookTransform{};
            Scene::TransformComponent* lookPointer = nullptr;
            if (lookTarget != Scene::kInvalidEntity &&
                m_entityManager->HasComponent<Scene::TransformComponent>(lookTarget)) {
                lookTransform = m_entityManager->GetComponent<Scene::TransformComponent>(lookTarget);
                lookPointer = &lookTransform;
            }
            Scene::ApplyPlayerLook(playerState, body, lookPointer, gameplayInput.lookPointer,
                                      gameplayInput.lookStick,
                                      static_cast<float>(m_timer->GetDeltaTime()),
                                      Scene::IsThirdPersonLookTarget(*m_entityManager, lookTarget));
            m_sceneGraph->SetLocalTransform(*m_entityManager, player, body);
            if (lookPointer != nullptr) {
                m_sceneGraph->SetLocalTransform(*m_entityManager, lookTarget, lookTransform);
            }
        }
    }
    if (m_config.quitOnLastWindowClosed && m_windowManager->IsCloseRequested()) {
        RequestQuit();
    }

    Utilities::FixedStepResult fixedStep{};
    if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
        fixedStep = m_timer->AdvanceFixedStep();
        if (m_simulationSpeedScale != 1.0F) {
            m_simulationStepCarry +=
                static_cast<double>(fixedStep.stepsToRun) * static_cast<double>(m_simulationSpeedScale);
            const int scaledSteps = static_cast<int>(std::floor(m_simulationStepCarry + 1.0e-6));
            m_simulationStepCarry = std::max(0.0, m_simulationStepCarry - static_cast<double>(scaledSteps));
            fixedStep.stepsToRun = std::clamp(scaledSteps, 0, 32);
        } else {
            m_simulationStepCarry = 0.0;
        }
    } else {
        m_simulationStepCarry = 0.0;
        m_timer->DiscardFixedStepAccumulator();
        if (m_singleSimulationStepPending) {
            fixedStep.stepsToRun = 1;
            m_singleSimulationStepPending = false;
        }
    }
    AE_TRACE("Update: {} fixed step(s), alpha={}", fixedStep.stepsToRun, fixedStep.alpha);
    m_eventSystem->DispatchQueued();
    ReconcileBlueprintInstances();

    const float fixedDeltaTimeSeconds =
        m_config.fixedUpdateFps > 0.0 ? static_cast<float>(1.0 / m_config.fixedUpdateFps) : 0.0F;
    // ---- Simulation pass: only while the simulation clock runs -------------------------------
    // Every one of these integrates over time - gravity, contacts, buoyancy, spring joints, the
    // character controller's sweep - so every one of them is a fixed step or none at all. Frozen
    // here means a body authored in mid-air stays authored in mid-air, which is the whole reason
    // an editor can be used to place one.
    if (fixedStep.stepsToRun > 0) {
        ScopedDiagnosticSpan physicsSpan(capture, DiagnosticCategory::Cpu,
                                         "Physics::FixedStep", 0U, m_frameStats.frameNumber);
        for (int step = 0; step < fixedStep.stepsToRun; ++step) {
            static_cast<void>(Scene::UpdateJoint3DObjects(
                *m_entityManager, *m_sceneGraph, fixedDeltaTimeSeconds));
            static_cast<void>(Scene::UpdateVehicle3DObjects(
                *m_entityManager, fixedDeltaTimeSeconds));
            static_cast<void>(Scene::UpdatePhysicalBone3DObjects(
                *m_entityManager, m_config.gravity, fixedDeltaTimeSeconds));
            static_cast<void>(Scene::UpdateSoftBody3DObjects(
                *m_entityManager, m_config.gravity, fixedDeltaTimeSeconds));
            m_physicsSystem->Step(*m_entityManager, *m_sceneGraph, fixedDeltaTimeSeconds);
            SyncKinematic3DObjects(fixedDeltaTimeSeconds);
            SyncCharacterControllers(fixedDeltaTimeSeconds);
            {
                ScopedDiagnosticSpan animSpan(capture, DiagnosticCategory::Animation,
                                              "Animation::Sync", 0U, m_frameStats.frameNumber);
                SyncAnimation(fixedDeltaTimeSeconds, /*physicsStep=*/true);
            }
            SyncProjectile3DObjects(fixedDeltaTimeSeconds);
            SyncSpringArm3DObjects(fixedDeltaTimeSeconds);
            SyncNavigation(fixedDeltaTimeSeconds);
        }
    }

    // ---- Authoring pass: every frame, simulated or not ----------------------------------------
    // Animation evaluation is not simulation. Posing a skeleton, blending a clip, solving an IK
    // target and skinning the mesh are all functions of the values the author just typed, and an
    // editor that stops computing them the moment the simulation is paused has taken away the
    // authoring tools in the name of stopping gravity. This call used to sit inside the Running
    // check below, next to the AI and gameplay syncs it has nothing to do with, so pausing froze
    // the pose: an IK target could be dragged with no result, and a character being edited could
    // not be posed at all. It runs unconditionally now, on the frame clock, and the pose is the
    // one thing in this function that survives a pause.
    const float frameSimScale =
        (m_simulationExecutionMode == SimulationExecutionMode::Running) ? m_simulationSpeedScale : 1.0F;
    {
        ScopedDiagnosticSpan animSpan(capture, DiagnosticCategory::Animation,
                                      "Animation::Sync", 0U, m_frameStats.frameNumber);
        SyncAnimation(static_cast<float>(m_timer->GetDeltaTime()) * frameSimScale, /*physicsStep=*/false);
    }

    if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
        const float scaledFrameDelta = static_cast<float>(m_timer->GetDeltaTime()) * m_simulationSpeedScale;
        SyncGameplayAttributes(scaledFrameDelta);
        SyncCinematic(scaledFrameDelta);
        SyncPerception(scaledFrameDelta);
        SyncAiBrains(scaledFrameDelta);
    }
    // Ragdolls finalize the skeleton pose before bone attachments & spring bones sample it, so
    // weapons/helmets attached to a simulated limb stay glued in the exact same frame.
    SyncRagdoll3DObjects();
    SyncBoneAttachment3DObjects();
    SyncCameraFollow();
    {
        ScopedDiagnosticSpan sceneGraphSpan(capture, DiagnosticCategory::ECS,
                                            "SceneGraph::Update", 0U, m_frameStats.frameNumber);
        m_sceneGraph->Update(*m_entityManager);
    }
    // The fraction of a fixed step already elapsed, handed to the renderer so it can draw between
    // the last two simulated poses instead of snapping to the newest one. Measured on a 144 Hz
    // display against 60 Hz physics: 58% of frames previously received no new pose at all, and
    // per-frame movement jumped between 0 and 16.7 cm at 10 m/s. This is the value that fixes it,
    // and it has been computed every frame since the timer was written - only ever logged.
    m_pendingPhysicsInterpolationAlpha =
        m_config.physicsInterpolationDefault ? static_cast<float>(fixedStep.alpha) : 1.0F;
    m_renderer3D->SetPhysicsInterpolationAlpha(m_pendingPhysicsInterpolationAlpha);
    SyncParticleRuntime();
    SyncVfxRuntime();
    SyncUIRuntime();
    // Decals age on the SIMULATED clock - the fixed step times the steps that actually ran - so a
    // frame that ran no step does not shorten a decal's life, and a paused simulation freezes it.
    SyncDecal3DObjects(fixedDeltaTimeSeconds * static_cast<float>(fixedStep.stepsToRun));
    SyncCollisionLifecycle();
    SyncRayCast3DObjects();
    SyncHitbox3DObjects();
    SyncInteractionArea3DObjects();
    if (m_simulationExecutionMode == SimulationExecutionMode::Running) {
        const Gameplay::GameplayInput gameplayInput = Gameplay::CollectGameplayInput(*m_inputSystem);
        if (gameplayInput.interactPressed) {
            const Scene::Entity player = Scene::ResolvePossessedPlayer(*m_entityManager);
            const Scene::Entity area = Scene::FindFocusedInteractionArea(*m_entityManager);
            if (player != Scene::kInvalidEntity && area != Scene::kInvalidEntity &&
                m_entityManager->HasComponent<Scene::InteractionArea3DComponent>(area) &&
                Scene::InteractionArea3D::HasInteractor(
                    m_entityManager->GetComponent<Scene::InteractionArea3DComponent>(area), player)) {
                m_eventSystem->QueueEvent(Gameplay::InteractRequestedEvent{player, area});
            }
        }
    }
    SyncLevelStreamer3DObjects();
    SyncReflectionProbe3DObjects();
    SyncWorldPartition3DObjects();
    SyncVisibilityRegion3DObjects();
    {
        std::optional<Math::Frustum> activeFrustum{};
        if (m_activeCamera != Scene::kInvalidEntity &&
            m_entityManager->IsAlive(m_activeCamera) &&
            m_entityManager->HasComponent<Scene::CameraComponent>(m_activeCamera) &&
            m_entityManager->HasComponent<Scene::WorldTransformComponent>(m_activeCamera)) {
            activeFrustum = Math::Frustum::FromViewProjection(
                Scene::Camera3D::BuildViewProjectionMatrix(
                    m_entityManager->GetComponent<Scene::CameraComponent>(m_activeCamera),
                    m_entityManager->GetComponent<Scene::WorldTransformComponent>(
                        m_activeCamera)));
        }
        static_cast<void>(Scene::UpdateVisibleOnScreenNotifier3DObjects(
            *m_entityManager, activeFrustum.has_value() ? &(*activeFrustum) : nullptr));
    }
    SyncScriptRuntime();

    if (m_config.hotReloadEnabled) {
        m_hotReload->Poll(*m_assetManager, *m_assetDatabase, m_timer->GetDeltaTime());
    }

    // Increment 61: portable project-content change detection is distinct from the loaded-asset
    // hot reloader. It can only journal changes and mark matching derived metadata stale; it never
    // refreshes the editor index, enqueues imports, or mutates authoring state automatically.
    static_cast<void>(m_projectChangeWatcher->Poll(m_timer->GetDeltaTime(), *m_assetDatabase,
                                                       *m_derivedArtifactCache));
    m_assetManager->CollectGarbage();

    // Increment 60: one deterministic, main-thread import job at most per engine Update().
    // Queues only progress after callers explicitly enqueue/retry; no file watcher or background
    // import worker is introduced by this maintenance seam.
    static_cast<void>(m_assetImportQueue->Tick());

    if (m_renderDevice->IsUsable()) {
        m_shaderManager->Update(m_timer->GetDeltaTime());
    }

    if (!m_transientSimulationSessionActive) {
        m_checkpointManager->Update(
            m_timer->GetDeltaTime(), *m_entityManager,
            m_sceneGraph->GetChildren(*m_entityManager, Scene::kInvalidEntity));
    }
}

void EngineCore::LateUpdate() {
    ProfilerCapture* const capture = ResolveProfilerCapture();
    ScopedDiagnosticSpan lateUpdateSpan(capture, DiagnosticCategory::Cpu,
                                        "EngineCore::LateUpdate", 0U, m_frameStats.frameNumber);
    if (m_frameStats.deltaTimeSeconds > 0.0) {
        const double instantaneousFps = 1.0 / m_frameStats.deltaTimeSeconds;
        constexpr double kFpsSmoothingFactor = 0.1;
        m_frameStats.fps = (m_frameStats.fps <= 0.0)
                                ? instantaneousFps
                                : (m_frameStats.fps * (1.0 - kFpsSmoothingFactor) +
                                   instantaneousFps * kFpsSmoothingFactor);
    }
    AE_TRACE("LateUpdate: fps={}", m_frameStats.fps);

    PublishAreaOverlapLifecycleEvents();

    {
        ScopedDiagnosticSpan audioSpan(capture, DiagnosticCategory::Audio,
                                       "Audio::Update", 0U, m_frameStats.frameNumber);
        Scene::ResolvedAudioListener3DPose listenerPose{};
        if (Scene::AudioListener3D::TryResolveActiveListenerPose(
                *m_entityManager, m_activeCamera, listenerPose)) {
            m_audioSystem->SetListenerPosition(listenerPose.position);
            m_audioSystem->SetListenerOrientation(listenerPose.forward, listenerPose.up);
        }
        m_audioSourceSystem->Sync(*m_entityManager, *m_audioSystem);
        m_audioSystem->Update(static_cast<float>(m_frameStats.deltaTimeSeconds));
    }

    m_pendingRenderPacket = PrepareFrameRenderPacket();
}

void EngineCore::EndFrame() {
    ProfilerCapture* const capture = ResolveProfilerCapture();
    ScopedDiagnosticSpan endFrameSpan(capture, DiagnosticCategory::Cpu,
                                      "EngineCore::EndFrame", 0U, m_frameStats.frameNumber);
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    m_frameStats.frameTimeSeconds = std::chrono::duration<double>(now - m_frameStartTime).count();
    if (m_config.dynamicRenderResolutionEnabled && m_windowedRenderingActive &&
        m_presentationSurfaceReady &&
        m_dynamicRenderResolutionController.ObserveFrameTime(m_frameStats.frameTimeSeconds)) {
        m_currentRenderResolutionScale =
            m_dynamicRenderResolutionController.GetCurrentScale();
        AE_INFO("EngineCore: dynamic 3D render scale adjusted to {} (smoothed frame time {} ms, target {} ms)",
                 m_currentRenderResolutionScale,
                 m_dynamicRenderResolutionController.GetSmoothedFrameTimeMilliseconds(),
                 m_config.renderResolutionTargetFrameTimeMilliseconds);
    }
    if (capture != nullptr && capture->IsActive()) {
        DiagnosticRuntimeSnapshot snapshot{};
        snapshot.frameNumber = m_frameStats.frameNumber;
        if (m_memoryManager != nullptr) {
            snapshot.activeAllocationCount = m_memoryManager->GetActiveAllocationCount();
            snapshot.activeBytes = m_memoryManager->GetActiveBytes();
            snapshot.peakBytes = m_memoryManager->GetPeakBytes();
            const auto endNs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
            capture->EmitCounterFast(
                DiagnosticCategory::Memory, "FrameArenaBytes", endNs,
                static_cast<double>(m_memoryManager->GetFrameArenaAllocatedBytes()), 0U,
                m_frameStats.frameNumber);
            capture->EmitCounterFast(
                DiagnosticCategory::Memory, "FrameArenaPeakBytes", endNs,
                static_cast<double>(m_memoryManager->GetFrameArenaPeakBytes()), 0U,
                m_frameStats.frameNumber);
        }
        if (m_threadPool != nullptr) {
            snapshot.workerCount = m_threadPool->GetWorkerCount();
            snapshot.pendingTaskCount = m_threadPool->GetPendingJobCount();
            snapshot.activeWorkerCount = m_threadPool->GetActiveWorkerCount();
            snapshot.stolenJobCount = m_threadPool->GetStolenJobCount();
        }
        if (m_entityManager != nullptr) {
            snapshot.ecsSystemCount = static_cast<std::uint64_t>(m_entityManager->GetEntityCount());
        }
        if (m_renderer3D != nullptr) {
            const Render::Renderer3DFrameDiagnostics renderDiag = m_renderer3D->GetLastFrameDiagnostics();
            if (renderDiag.gpuTimedPassesCount > 0U) {
                snapshot.renderPassCount = static_cast<std::uint64_t>(renderDiag.gpuTimedPassesCount);
            } else {
                std::uint64_t passCount = 0U;
                passCount += renderDiag.mainPassRecorded ? 1U : 0U;
                passCount += renderDiag.toneMappingPassRecorded ? 1U : 0U;
                passCount += renderDiag.ssaoPassRecorded ? 1U : 0U;
                passCount += renderDiag.bloomPassRecorded ? 1U : 0U;
                passCount += renderDiag.contactShadowPassRecorded ? 1U : 0U;
                passCount += renderDiag.volumetricFogPassRecorded ? 1U : 0U;
                passCount += renderDiag.ssrPassRecorded ? 1U : 0U;
                passCount += renderDiag.wboitPassRecorded ? 1U : 0U;
                passCount += renderDiag.vfxPassRecorded ? 1U : 0U;
                passCount += static_cast<std::uint64_t>(renderDiag.shadowAtlasPassesRecorded);
                snapshot.renderPassCount = passCount;
            }
        }
        capture->SetRuntimeSnapshotFast(snapshot);
    }
    AE_TRACE("EndFrame {}: delta={} total={} fps={} frameTime={}", m_frameStats.frameNumber,
              m_frameStats.deltaTimeSeconds, m_frameStats.totalTimeSeconds, m_frameStats.fps,
              m_frameStats.frameTimeSeconds);
}

void EngineCore::TickFrame() {
    AE_ASSERT(m_state == EngineState::Running);
    const bool windowedRenderingActive = m_windowedRenderingActive && m_windowManager != nullptr;
    const bool focused = windowedRenderingActive && (m_windowManager->IsFocused() || (m_focusProvider && m_focusProvider()));
    const std::uint32_t frameRateCap = SelectFrameRateCap(
        windowedRenderingActive, focused, m_config.focusedFrameRateCap,
        m_config.unfocusedFrameRateCap);
    auto now = std::chrono::steady_clock::now();
    const FramePacingDecision pacingDecision = ComputeFramePacingDecision(
        frameRateCap, m_lastFrameRateCap, m_nextFrameDeadline, now);
    if (pacingDecision.frameRateCap == 0U) {
        m_nextFrameDeadline.reset();
        m_lastFrameRateCap = 0U;
    } else {
        if (pacingDecision.sleepUntil.has_value()) {
            // The OS wakes a sleeper late (a millisecond or more, far more on some systems): sleep to
            // just short of the deadline, then yield the last stretch, so frames come evenly spaced
            // instead of jittering around the cap - uneven frames read as stutter even at a high rate.
            constexpr auto kSpinMargin = std::chrono::microseconds(1500);
            const auto deadline = *pacingDecision.sleepUntil;
            if (deadline - now > kSpinMargin) {
                std::this_thread::sleep_until(deadline - kSpinMargin);
            }
            while (std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            now = std::chrono::steady_clock::now();
        }
        m_nextFrameDeadline = AdvanceFrameDeadline(
            m_nextFrameDeadline, m_lastFrameRateCap, pacingDecision, now);
        m_lastFrameRateCap = pacingDecision.frameRateCap;
    }
    BeginFrame();
    ProfilerCapture* const capture = ResolveProfilerCapture();
    ScopedDiagnosticSpan tickSpan(capture, DiagnosticCategory::Cpu,
                                  "EngineCore::TickFrame", 0U, m_frameStats.frameNumber);
    const bool traceFrames = FrameTrace::Instance().IsEnabled();
    const std::chrono::steady_clock::time_point updateBegin =
        traceFrames ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    Update();
    const std::chrono::steady_clock::time_point lateUpdateBegin =
        traceFrames ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    LateUpdate();
    const std::chrono::steady_clock::time_point renderBegin =
        traceFrames ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    Render();
    const std::chrono::steady_clock::time_point renderEnd =
        traceFrames ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    EndFrame();
    if (traceFrames) {
        const auto secondsBetween = [](const std::chrono::steady_clock::time_point from,
                                       const std::chrono::steady_clock::time_point to) {
            return std::chrono::duration<double>(to - from).count();
        };
        FrameTrace::Instance().Record(m_frameStats.frameNumber, m_frameStats.frameTimeSeconds,
                                      m_frameStats.deltaTimeSeconds,
                                      secondsBetween(updateBegin, lateUpdateBegin),
                                      secondsBetween(lateUpdateBegin, renderBegin),
                                      secondsBetween(renderBegin, renderEnd));
    }
}

int EngineCore::Run(int frameCount) {
    AE_ASSERT(frameCount >= 0);
    try {
        Init();
        if (!Load()) {
            Shutdown();
            return 1;
        }
        for (int frameIndex = 0; frameIndex < frameCount && !m_quitRequested; ++frameIndex) {
            TickFrame();
        }
        Shutdown();
        return 0;
    } catch (const std::exception& exception) {
        AE_FATAL("EngineCore: Run() caught an unhandled exception - shutting down: {}", exception.what());
    } catch (...) {
        AE_FATAL("EngineCore: Run() caught an unhandled non-std::exception - shutting down");
    }

    // Reached only via one of the catches above. Shutdown() tears down every subsystem Init()
    // constructed, in reverse order, and is only safe to call once m_state has actually reached
    // Running (IsValidTransition() only allows Running -> ShuttingDown) - an exception thrown
    // partway through Init() itself leaves m_state at Initializing, where subsystems Init() had
    // not yet reached are still the null/empty state their declarations default-initialize them
    // to, so Shutdown()'s unconditional dereferences (e.g. m_eventSystem->Clear()) would
    // themselves crash. In that case teardown is left to EngineCore's own destructor, which
    // runs normally once this function returns and `this` goes out of scope in the caller, and
    // whose RAII members already know how to unwind whatever subset of construction completed.
    if (m_state == EngineState::Running) {
        try {
            Shutdown();
        } catch (const std::exception& exception) {
            AE_FATAL("EngineCore: Shutdown() itself threw while recovering from the exception above: {}",
                       exception.what());
        } catch (...) {
            AE_FATAL("EngineCore: Shutdown() itself threw a non-std::exception while recovering from "
                       "the exception above");
        }
    }
    return kUnhandledExceptionExitCode;
}

void EngineCore::RequestQuit() noexcept {
    m_quitRequested = true;
}

bool EngineCore::SetApplicationBackgroundColor(const std::array<float, 4U>& color) noexcept {
    for (const float channel : color) {
        if (!std::isfinite(channel) || channel < 0.0F || channel > 1.0F) {
            return false;
        }
    }
    m_config.backgroundColor = color;
    if (m_renderer3D != nullptr) {
        m_renderer3D->SetSceneClearColor(color);
    }
    return true;
}

std::size_t EngineCore::GetActiveScriptInstanceCount() const noexcept {
    return m_blueprints.size();
}

void EngineCore::Shutdown() {
    TransitionState(EngineState::ShuttingDown);
    m_simulationExecutionMode = SimulationExecutionMode::Running;
    m_singleSimulationStepPending = false;
    m_transientSimulationSessionActive = false;
    m_simulationSpeedScale = 1.0F;
    m_simulationStepCarry = 0.0;
    m_pendingPhysicsInterpolationAlpha = 1.0F;
    m_pendingRenderPacket = {};
    AE_INFO("EngineCore: shutting down");
    // The plugins go first: nothing they registered may outlive the engine systems they borrowed.
    if (m_services.has_value()) {
        m_services->SetPluginManager(nullptr);
    }
    m_pluginManager.reset();

    // Exact reverse of Init()'s construction order: CheckpointManager,
    // then SaveGameSystem, then AudioSourceSystem, then AudioSystem, then AudioDevice, then
    // InputSystem, then MobileGestureSystem, then MobileInputSystem, then GamepadInputSystem, then
    // RaycastSystem, then PhysicsSystem, then CollisionSystem, then Renderer3D, then LightSystem, then MeshRenderer, then CameraSystem, then RenderSystem, then ShaderManager, then RenderDevice
    // (destroying the demo triangle's shader program and vertex buffer first, if windowed rendering
    // was active), then WindowManager,
    // then FileSystem, then AssetBundle, then AssetImporter, then
    // AssetManager (its destructor blocks until every in-flight load job
    // finishes), then HotReload, then PrefabSystem, then SceneSerializer,
    // then AssetDatabase, then SceneGraph, then EntityManager, then
    // EventSystem, then Timer, then ThreadPool, then MemoryManager, then
    // ConfigManager (loaded early so its settings can override project values),
    // then Logger, then CommandLine. The final log message is emitted before the
    // logger itself is torn down, so it is guaranteed to be recorded.
    for (const Config::SettingsObserverSubscription& sub : m_projectSettingsSubscriptions) {
        static_cast<void>(m_projectSettings.Unsubscribe(sub));
    }
    m_projectSettingsSubscriptions.clear();
    m_blueprintFailedSources.clear();
    m_blueprints.clear(); // hosts point into the entity manager, so they go first
    m_vfxEntityInstances.clear();
    m_effectAttachments.Clear();
    m_montageNotifyEffects.Clear();
    m_vfxDrawList.Clear();
    m_services.reset();
    m_checkpointManager.reset();
    m_saveGameSystem.reset();
    m_audioSourceSystem.reset();
    // The provider is borrowed by the audio system, so it goes after the system that holds it.
    m_audioSystem.reset();
    m_audioOcclusion.reset();
    m_audioDevice.reset();
    m_inputSystem.reset();
    m_mobileGestureSystem.reset();
    m_mobileInputSystem.reset();
    m_gamepadInputSystem.reset();
    m_navigationRuntime.reset();
    m_vfxWorld.reset();
    m_particleRuntime.reset();
    m_particleEmitRemainder.clear();
    m_raycastSystem.reset();
    m_physicsQuerySystem.reset();
    m_physicsSystem.reset();
    m_physicsConstraintSystem.reset();
    m_collisionSystem.reset();
    m_areaOverlapLifecycleTracker.Reset();
    m_hitboxStrikeLifecycleTracker.Reset();
    m_pendingLagShots.clear();
    m_renderer3D.reset();
    m_lightSystem.reset();
    m_meshRenderer.reset();
    m_cameraSystem.reset();
    m_renderSystem.reset();

    m_shaderManager.reset();
    m_renderDevice.reset();

    // WindowManager right after RenderDevice — every GL object RenderDevice owned is already
    // destroyed above, so it's safe for WindowManager's destructor to tear down the GL context
    // (and, for the real backend, terminate GLFW) now.
    m_windowManager.reset();

    m_fileSystem.reset();
    m_assetBundle.reset();
    m_assetImportQueue.reset();
    m_assetImporter.reset();
    m_animationClips.clear(); // the handles release into the manager, so they go first
    m_assetManager.reset();
    m_hotReload.reset();
    m_prefabSystem.reset();
    m_sceneSerializer.reset();
    m_projectFileIndex.reset();
    m_projectChangeWatcher.reset();
    m_derivedArtifactCache.reset();
    m_assetDatabase.reset();
    m_sceneGraph.reset();

    // EntityManager's destructor frees every remaining live entity's
    // component memory — this must happen before MemoryManager's leak
    // report below, or a perfectly correct program would show false-
    // positive leaks for every still-alive entity at shutdown.
    m_entityManager.reset();

    m_eventSystem->Clear();
    m_eventSystem.reset();
    m_timer.reset();

    // ThreadPool's destructor blocks until every worker has drained its
    // queue and joined — no jobs are silently dropped on shutdown.
    m_threadPool.reset();

    // Leak report must run while the logger is still alive; the debug-only
    // assertion turns a leak into an immediate development-time failure
    // without ever affecting Release builds.
    m_memoryManager->LogLeakReport();
#if AE_DEBUG
    AE_ASSERT(m_memoryManager->GetActiveAllocationCount() == 0);
#endif
    m_memoryManager.reset();
    m_configManager.reset();

    static_cast<void>(FrameTrace::Instance().Flush());

    AE_INFO("EngineCore: shutdown complete");
    m_logger->Shutdown();
    m_logger.reset();
    m_commandLine.reset();

    TransitionState(EngineState::Shutdown);
}

EngineState EngineCore::GetState() const noexcept {
    return m_state;
}

const FrameStats& EngineCore::GetFrameStats() const noexcept {
    return m_frameStats;
}

Scene::ParticleRuntimeSnapshot EngineCore::GetParticleRuntimeSnapshot() const {
    return m_particleRuntime != nullptr ? m_particleRuntime->GetSnapshot() : Scene::ParticleRuntimeSnapshot{};
}

VFX::VfxWorld& EngineCore::GetVfxWorld() noexcept {
    AE_ASSERT(m_vfxWorld != nullptr);
    return *m_vfxWorld;
}

const VFX::VfxWorld& EngineCore::GetVfxWorld() const noexcept {
    AE_ASSERT(m_vfxWorld != nullptr);
    return *m_vfxWorld;
}

bool EngineCore::SetSimulationExecutionMode(const SimulationExecutionMode mode) noexcept {
    if (m_state != EngineState::Running) {
        return false;
    }
    m_simulationExecutionMode = mode;
    if (mode == SimulationExecutionMode::Running) {
        m_singleSimulationStepPending = false;
    }
    return true;
}

SimulationExecutionMode EngineCore::GetSimulationExecutionMode() const noexcept {
    return m_simulationExecutionMode;
}

bool EngineCore::RequestSingleSimulationStep() noexcept {
    if (m_state != EngineState::Running || m_simulationExecutionMode != SimulationExecutionMode::Paused ||
        m_singleSimulationStepPending) {
        return false;
    }
    m_singleSimulationStepPending = true;
    return true;
}

bool EngineCore::SetTransientSimulationSessionActive(const bool active) noexcept {
    if (m_state != EngineState::Running) {
        return false;
    }
    if (active && !m_transientSimulationSessionActive) {
        // Play starts: a fresh clock, no messages from last time, the game data empty.
        ResetScriptGameState();
    }
    if (!active && m_transientSimulationSessionActive) {
        // Play ends: nothing a script started keeps playing in the editor.
        ClearScriptEffects();
    }
    m_transientSimulationSessionActive = active;
    return true;
}

bool EngineCore::IsTransientSimulationSessionActive() const noexcept {
    return m_transientSimulationSessionActive;
}

bool EngineCore::SetEditorPlaySceneName(const std::string_view sceneName) noexcept {
    if (m_state != EngineState::Running || sceneName.size() > Window::kMaximumWindowTitleBytes ||
        sceneName.find('\0') != std::string_view::npos) {
        return false;
    }
    const bool previousEditorPlayMode = m_config.editorPlayMode;
    try {
        std::string candidateSceneName{sceneName};
        m_config.editorPlayMode = !candidateSceneName.empty();
        const std::string title = Window::FormatWindowTitle(
            m_config.windowTitleFormat, m_config.windowTitle, m_config.projectDisplayName,
            candidateSceneName, m_config.editorPlayMode, m_config.appendSceneNameInEditorPlayMode);
        m_editorPlaySceneName = std::move(candidateSceneName);
        if (m_windowManager != nullptr) {
            m_windowManager->SetWindowTitle(title);
        }
        return true;
    } catch (...) {
        m_config.editorPlayMode = previousEditorPlayMode;
        return false;
    }
}

bool EngineCore::SetSimulationSpeedScale(const float speedScale) noexcept {
    if (m_state != EngineState::Running || !std::isfinite(speedScale) || speedScale < 0.1F || speedScale > 32.0F) {
        return false;
    }
    m_simulationSpeedScale = speedScale;
    return true;
}

float EngineCore::GetSimulationSpeedScale() const noexcept {
    return m_simulationSpeedScale;
}

void EngineCore::SetActiveCamera(Scene::Entity cameraEntity) noexcept {
    m_activeCamera = cameraEntity;
}

Scene::Entity EngineCore::GetActiveCamera() const noexcept {
    return m_activeCamera;
}

void EngineCore::SetEditorViewportRegion(std::optional<Render::ViewportRect> region) noexcept {
    // ViewportRect is a signed rect now (Math::RectInt); the old four-uint32 struct made a
    // negative region unrepresentable, so clamp one here to keep that invariant for the
    // projection/drawable-size readers rather than letting a cast wrap it.
    if (region.has_value()) {
        region->position = Math::Max(region->position, Math::Vector2i{0, 0});
        region->size = Math::Max(region->size, Math::Vector2i{0, 0});
    }
    m_editorViewportRegion = region;
}

void EngineCore::SetPostRenderCallback(std::function<void()> callback) {
    m_postRenderCallback = std::move(callback);
}

EngineServices& EngineCore::GetServices() {
    AE_ASSERT(m_services.has_value());
    return m_services.value(); // throws std::bad_optional_access in Release if called before Init()
}

Version EngineCore::GetEngineVersion() noexcept {
    return Version{0, 5, 8, 0};
}


void ApplyEngineConfigToRenderer3D(const EngineConfig& config, Render::IRenderer3D& renderer) {
    renderer.SetSceneClearColor(config.backgroundColor);
    Render::PostProcessSettings postProcessSettings;
    postProcessSettings.nearestUpscalingEnabled =
        config.spatialUpscalingMethod == SpatialUpscalingMethod::Nearest;
    postProcessSettings.acesToneMappingEnabled = config.toneMappingMethod != ToneMappingMethod::LinearClamp;
    postProcessSettings.toneMappingMethod = static_cast<std::uint32_t>(config.toneMappingMethod);
    postProcessSettings.sharpeningAmount = config.sharpeningAmount;
    postProcessSettings.ditheringEnabled = config.ditheringEnabled;
    postProcessSettings.fastApproximateAAEnabled =
        config.postProcessAAMethod == PostProcessAAMethod::FastApproximate;
    postProcessSettings.fastApproximateAAQuality = config.screenSpaceAAQuality;
    postProcessSettings.ssaoEnabled = config.ssaoEnabled;
    postProcessSettings.ssaoRadius = config.ssaoRadius;
    postProcessSettings.ssaoIntensity = config.ssaoIntensity;
    postProcessSettings.ssaoPower = config.ssaoPower;
    postProcessSettings.ssaoQuality = config.ssaoQuality;
    postProcessSettings.ssaoBlurEnabled = config.ssaoBlurEnabled;
    // Contact shadows: the enable/length/steps settings predate the pass that consumes them, so
    // this is where they finally reach a renderer.
    postProcessSettings.contactShadowsEnabled = config.contactShadowsEnabled;
    postProcessSettings.contactShadowLengthMeters = static_cast<float>(config.contactShadowsLength);
    postProcessSettings.contactShadowThicknessMeters = static_cast<float>(config.contactShadowsThickness);
    postProcessSettings.contactShadowStrength = static_cast<float>(config.contactShadowsStrength);
    postProcessSettings.contactShadowStepCount =
        static_cast<std::uint32_t>(std::max<std::int64_t>(config.contactShadowsStepCount, 0));
    postProcessSettings.ssrEnabled = config.ssrEnabled;
    postProcessSettings.ssrMaxSteps = static_cast<std::uint32_t>(std::max<std::int64_t>(config.ssrMaxSteps, 1));
    postProcessSettings.ssrDepthTolerance = static_cast<float>(config.ssrDepthTolerance);
    postProcessSettings.ssrFadeIn = static_cast<float>(config.ssrFadeIn);
    postProcessSettings.ssrFadeOut = static_cast<float>(config.ssrFadeOut);
    renderer.SetPostProcessSettings(postProcessSettings);
    renderer.SetShadowBiasDefaults(config.shadowBiasDefault, config.shadowNormalBiasDefault);
    // The project's "Point/Spot Cube Resolution" is the requested atlas tile edge. Spot shadows use
    // it as the tile size; point lights will use the same number for their six faces once their
    // atlas path exists, so one authored setting keeps meaning one thing.
    renderer.SetShadowAtlasTileResolution(
        static_cast<std::uint32_t>(std::max<std::int64_t>(config.pointSpotShadowResolution, 0)));
    Render::CullingSettings cullingSettings;
    cullingSettings.frustumCullingEnabled = config.frustumCullingMode == FrustumCullingMode::Enabled;
    cullingSettings.gpuOcclusionCullingEnabled = config.gpuOcclusionCullingEnabled;
    renderer.SetCullingSettings(cullingSettings);
    Render::SamplerWrap materialWrap = Render::SamplerWrap::Repeat;
    if (config.defaultTextureRepeatMode == 0) {
        materialWrap = Render::SamplerWrap::ClampToEdge;
    } else if (config.defaultTextureRepeatMode == 2) {
        materialWrap = Render::SamplerWrap::MirroredRepeat;
    }
    renderer.SetMaterialSamplerWrap(
        materialWrap,
        static_cast<float>(std::clamp<std::int64_t>(config.defaultAnisotropyLevel, 1, 16)));
    if (config.requestedRendererProfile != Platform::RendererProfile::ForwardPlus ||
        renderer.GetRendererProfileResolution().requested != config.requestedRendererProfile) {
        renderer.SetRendererProfile(config.requestedRendererProfile);
    }
    if (config.activeQualityTier != EngineConfig{}.activeQualityTier) {
        renderer.SetScalabilityMode(static_cast<std::int32_t>(config.activeQualityTier));
    }
}

namespace {

/// Lightweight zero-cost renderer installed when EngineConfig::skip3dRenderer is true (Hub,
/// Setup): satisfies EngineServices's non-null IRenderer3D contract without compiling 3D
/// shaders or allocating shadow/HDR/post-process render targets.
class NoOpRenderer3D final : public Render::IRenderer3D {
public:
    void RenderFrame(Scene::IEntityManager& /*entityManager*/, Scene::Entity /*cameraEntity*/) override {}
    [[nodiscard]] bool ResizeTargets(const std::uint32_t /*width*/, const std::uint32_t /*height*/) override {
        return true;
    }
    void SetPhysicsInterpolationAlpha(const float /*alpha*/) noexcept override {}
    [[nodiscard]] Render::Renderer3DFrameDiagnostics GetLastFrameDiagnostics() const noexcept override {
        return {};
    }
};

} // namespace

std::unique_ptr<Render::IRenderer3D> EngineCore::MakeRenderer3D(Render::IMeshRenderer& meshRenderer,
                                                                  Render::ICameraSystem& cameraSystem,
                                                                  Render::ILightSystem& lightSystem,
                                                                  Events::IEventSystem& eventSystem) {
    if (m_config.skip3dRenderer) {
        return std::make_unique<NoOpRenderer3D>();
    }
    std::unique_ptr<Render::IRenderer3D> renderer = std::make_unique<Render::Renderer3D>(
        *m_renderDevice, *m_renderSystem, meshRenderer, cameraSystem, lightSystem, *m_shaderManager,
        *m_assetManager, *m_assetDatabase, eventSystem, m_config.renderTargetWidth, m_config.renderTargetHeight,
        m_config.ambientColor, m_config.shadowMapResolution, m_config.shadowMapHalfExtent,
        m_config.shadowMapNearPlane, m_config.shadowMapFarPlane, m_config.shadowFrustumPadding,
        m_config.shadowCascadeSplitLambda, m_config.shadowCascadeBlendRatio, m_config.shadowPcfKernelRadius);
    ApplyEngineConfigToRenderer3D(m_config, *renderer);
    return renderer;
}


namespace {

/// The engine's DocumentScene: owns the scene half, borrows the rest from the engine.
class OwnedDocumentScene final : public DocumentScene {
public:
    OwnedDocumentScene(Memory::IAllocator& allocator, std::unique_ptr<Events::EventSystem> events)
        : m_events(std::move(events)), m_entities(allocator, *m_events) {}

    void Bind(const EngineServices& engineServices, std::unique_ptr<Render::IRenderer3D> renderer) {
        m_renderer = std::move(renderer);
        m_services.emplace(engineServices.WithScene(m_entities, m_graph, m_cameraSystem, m_meshRenderer,
                                                       m_lightSystem, *m_renderer));
    }
    [[nodiscard]] Render::IMeshRenderer& MeshRenderer() noexcept { return m_meshRenderer; }
    [[nodiscard]] Render::ICameraSystem& CameraSystem() noexcept { return m_cameraSystem; }
    [[nodiscard]] Render::ILightSystem& LightSystem() noexcept { return m_lightSystem; }
    [[nodiscard]] Events::IEventSystem& Events() noexcept { return *m_events; }

    ~OwnedDocumentScene() override {
        m_services.reset();
        m_renderer.reset();
    }

    [[nodiscard]] EngineServices& GetServices() noexcept override { return *m_services; }

private:
    std::unique_ptr<Events::EventSystem> m_events;
    Scene::EntityManager m_entities;
    Scene::SceneGraph m_graph;
    Render::MeshRenderer m_meshRenderer;
    Render::CameraSystem m_cameraSystem;
    Render::LightSystem m_lightSystem;
    std::unique_ptr<Render::IRenderer3D> m_renderer;
    std::optional<EngineServices> m_services;
};

} // namespace

std::unique_ptr<DocumentScene> EngineCore::CreateDocumentScene() {
    if (!m_services.has_value()) {
        return nullptr;
    }
    auto scene = std::make_unique<OwnedDocumentScene>(m_memoryManager->GetDefaultAllocator(),
                                                         std::make_unique<Events::EventSystem>());
    scene->Bind(*m_services, MakeRenderer3D(scene->MeshRenderer(), scene->CameraSystem(),
                                                  scene->LightSystem(), scene->Events()));
    return scene;
}

} // namespace AE::Core
