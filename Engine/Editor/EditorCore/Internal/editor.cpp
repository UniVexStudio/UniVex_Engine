// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "montage_sequencer_component.h"
#include "glfw_window_handle.h"
#include "shell/editor_shell.h"
#include "shell/widget/editor_widget_icons.h"
#include "logging_macros.h"
#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "asset_import_queue.h"
#include "montage_library_asset.h"
#include "fbx_mesh_converter.h"
#include "gltf_metadata.h"
#include "editor.h"
#include "editor_entity_thumbnail.h"
#include "model_animations.h"

#include "animation_graph_editing.h"
#include "editor_settings.h"
#include "editor_settings_binding.h"
#include "editor_render_stats.h"
#include "trs.h"

#include "editor_entity_label.h"
#include "editor_text_search.h"
#include <algorithm>
#if defined(__ANDROID__) || defined(__GLIBC__)
#include <malloc.h>
#endif
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <GLFW/glfw3.h>

#include "bmp_metadata.h"
#include "jpeg_metadata.h"
#include "mesh_asset.h"
#include "matrix4x4.h"
#include "retarget_humanoid.h"
#include "skeleton_asset.h"
#include "mesh_skinning.h"
#include "material_asset.h"
#include "material_graph_asset.h"
#include "shader_asset.h"
#include "png_metadata.h"
#include "tga_metadata.h"
#include "texture_asset.h"
#include "ae_file_envelope.h"
#include "i_config_manager.h"
#include "raycast_query.h"
#include "render_resource_descs.h"
#include "editor_project_package.h"
#include "area_component.h"
#include "camera_component.h"
#include "character_controller_component.h"
#include "collider_component.h"
#include "unresolved_components_component.h"
#include "all_objects_3d.h"
#include "preview_lighting.h"
#include "all_objects_canvas.h"
#include "scene_object_type.h"
#include "spawn_point_query.h"
#include "editor_content_catalogue.h"
#include "engine_project_settings.h"
#include "key_code.h"
#include "scene_folder.h"
#include "scene_root.h"
#include "hierarchy_component.h"
#include "light_component.h"
#include "editor_internal_entity_component.h"
#include "name_component.h"
#include "primitive_mesh_component.h"
#include "prefab_instance_component.h"
#include "script_component.h"
#include "ui_button_component.h"
#include "canvas_component.h"
#include "ui_text_component.h"
#include "widget_blueprint_asset.h"
#include "blueprint_asset.h"
#include "visibility_component.h"
#include "world_transform_component.h"

#include "editor_internal.h"

namespace AE::Editor {

using namespace Internal;

Editor::Editor(Core::EngineServices& services, std::filesystem::path activeScenePath,
                     const std::size_t historyCapacity, Core::ISimulationControl* const simulationControl)
    : m_services(&services),
      m_levelServices(&services),
      m_loadingManager(std::make_unique<EditorLoadingManager>(services.GetThreadPool())),
      m_simulationControl(simulationControl),
      m_activeScenePath(std::move(activeScenePath)),
      m_historyCapacity(std::max<std::size_t>(std::size_t{1U}, historyCapacity)) {
    m_thumbnailLoadingSession = m_loadingManager->CreateSession();
    m_timeline.loadSession = m_loadingManager->CreateSession();
    m_animGraph.loadSession = m_loadingManager->CreateSession();
    if (!RegisterEditorSettings(m_settingsRegistry)) {
        throw std::logic_error("Failed to register the editor settings.");
    }
    RegisterEditorCommands();
}

Editor::~Editor() {
    Shutdown();
    StopBackgroundModelImportWorker();
}

void Editor::SetPrismUiEnabled(const bool enabled, std::filesystem::path assetDir) {
    m_prismUiRequested = enabled;
    m_prismAssetDir = std::move(assetDir);
}

void Editor::SetProjectFilePath(std::filesystem::path projectFile) {
    m_projectFilePath = std::move(projectFile);
}

void Editor::SetRendererProfile(const Platform::RendererProfile profile) {
    m_services->GetRenderer3D().SetRendererProfile(profile);
    if (m_projectFilePath.empty()) {
        return;
    }
    const Platform::EditorProjectPackageLoadResult loaded =
        Platform::EditorProjectPackageCodec::Load(m_projectFilePath);
    if (!loaded.IsAccepted()) {
        AE_WARNING("Editor: could not load {} to persist renderer profile: {}",
                    m_projectFilePath.string(), loaded.result.message);
        return;
    }
    if (loaded.package->rendererProfile == profile) {
        return;
    }
    Platform::EditorProjectPackage updated = *loaded.package;
    updated.rendererProfile = profile;
    updated.revision = loaded.package->revision + 1U;
    const Platform::EditorProjectPackageResult saved =
        Platform::EditorProjectPackageCodec::ApplyUpdate(
            m_projectFilePath, loaded.package->revision, updated);
    if (!saved.IsAccepted()) {
        AE_WARNING("Editor: could not persist renderer profile to {}: {}",
                    m_projectFilePath.string(), saved.message);
    }
}

Render::RendererProfileResolution Editor::GetRendererProfileResolution() const noexcept {
    return m_services->GetRenderer3D().GetRendererProfileResolution();
}

void Editor::SetSafeAreaCallback(std::function<std::array<float, 4>()> callback) {
    m_safeAreaCallback = std::move(callback);
}

std::array<float, 4> Editor::SafeAreaInsets() const {
    return m_safeAreaCallback ? m_safeAreaCallback() : std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F};
}

bool Editor::SavePrismScreenshot(const std::filesystem::path& path) {
    return m_levelShell != nullptr && m_levelShell->SaveScreenshot(path);
}

bool Editor::SaveEntityEditorScreenshot(const std::filesystem::path& path) {
    return m_levelShell != nullptr && m_levelShell->SaveEntityEditorScreenshot(path);
}

bool Editor::SaveMaterialGraphScreenshot(const std::filesystem::path& path) {
    return m_levelShell != nullptr && m_levelShell->SaveMaterialGraphScreenshot(path);
}

void Editor::Init() {
    if (m_state != EditorState::Uninitialized) {
        return;
    }

    Window::IWindowManager& windowManager = m_services->GetWindowManager();
    // Initialize the editor's UI assets and thumbnail renderers before constructing the PRISM
    // shell so any panel/preview built during startup sees a ready GL renderer.
    if (windowManager.IsValid() && windowManager.GetNativeWindowHandle() != nullptr) {
        static_cast<void>(m_uiAssets.Initialize());
        m_meshThumbnailRenderer.Initialize();
        m_materialThumbnailRenderer.Initialize();
        m_uiInitialized = true;
    }
    if (m_prismUiRequested && windowManager.IsValid() && windowManager.GetNativeWindowHandle() != nullptr) {
        // The level editor is PRISM's.
        auto shell = std::make_unique<EditorShell>(*this);
        if (shell->Initialize(Window::GlfwWindowFromNativeHandle(windowManager.GetNativeWindowHandle()),
                                 m_prismAssetDir)) {
            m_levelShell = std::move(shell);
        } else {
            AE_ERROR("Editor: the PRISM editor UI could not start (assets: {})", m_prismAssetDir.string());
        }
    }

    m_state = EditorState::Running;
    LoadSessionSettings();
    LoadSharedShelves();
    // An editor opens frozen. Physics is not a preview of the editor - it is the thing the author
    // is trying to author around, and a level that starts shuffling under gravity the moment it is
    // opened cannot be placed in: a Rigid3D spawned above the ground is on the floor before the
    // next frame, with no snapshot to put it back and no undo entry that owns a simulation-driven
    // transform. Other engines reach the same place from the other direction - its physics ticks with a
    // zero delta in edit mode, so nothing integrates - and this is that answer stated plainly.
    // Play sets Running (EnterPlayMode) and stopping Play restores this frozen state
    // (StopPlayMode), so the only way simulation runs is when the author asked for it.
    if (m_simulationControl != nullptr) {
        static_cast<void>(m_simulationControl->SetSimulationExecutionMode(
            Core::SimulationExecutionMode::Paused));
    }
    // A document always has exactly one scene root - the structural anchor at the top of the
    // hierarchy. A fresh editor start is an empty document with just the root.
    static_cast<void>(EnsureDocumentSceneRoot());
    static_cast<void>(EnsureDocumentLayout());
    ClearHistory();
    m_sceneDirty = false;
}

void Editor::Tick() {
    if (m_state != EditorState::Running) {
        return;
    }

    static_cast<void>(m_loadingManager->Update());
    // Texture uploads and off-screen thumbnail renders can each stall the frame. Drain at most
    // one completed thumbnail GPU task per tick; CPU decoding and asset reads remain parallel.
    if (!m_thumbnailGpuWorkQueue.empty()) {
        std::function<void()> work = std::move(m_thumbnailGpuWorkQueue.front());
        m_thumbnailGpuWorkQueue.pop_front();
        if (work) work();
    }
    CompletePendingEntityOpen();
    CompletePendingEntityRevert();
    TickExternalContentWatcher();

    const Asset::ProjectChangeSnapshot changeSnapshot = m_services->GetProjectChangeWatcher().GetSnapshot();
    const bool firstProjectIndexRefresh = !m_projectFileSnapshotInitialized;
    const bool newProjectChangeBaseline = changeSnapshot.latestSequence > m_projectFileLastObservedChangeSequence;
    const bool pendingRescanRetry = changeSnapshot.rescanRequired && !m_projectFileRefreshAttemptedForRescan;
    if (firstProjectIndexRefresh || newProjectChangeBaseline || pendingRescanRetry) {
        m_projectFileLastObservedChangeSequence = changeSnapshot.latestSequence;
        RefreshProjectFileIndex();
    }
    PollModelImportJobs();
    // In interactive PRISM sessions, animation extraction runs one-by-one on the background worker;
    // headless/test sessions drain any directly queued clips synchronously here.
    if (!m_pendingModelAnimations.empty()) {
        ProcessPendingModelAnimationImports(m_startupLoading ? 0.12 : 0.025);
    }
    if (m_animLibraryAddQueue.has_value()) {
        static_cast<void>(PollAnimationLibraryAddQueue(1U, 0.004));
    }
    if (m_startupLoading) {
        UpdateStartupLoading();
    }

    PruneSelection();
    if (m_hierarchyRenameEntity != Scene::kInvalidEntity &&
        (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection() ||
         !IsDocumentEntity(m_hierarchyRenameEntity) || m_hierarchyRenameEntity != m_selectedEntity)) {
        CancelHierarchyRename();
    }

    if (m_extendedPreferences.autosaveEnabled && m_sceneDirty && !m_activeScenePath.empty() &&
        m_playModeState == EditorPlayModeState::Edit && IsAuthoringCommandAllowed()) {
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - m_lastAutosaveTime).count();
        if (elapsed >= m_extendedPreferences.autosaveIntervalSeconds) {
            m_lastAutosaveTime = now;
            static_cast<void>(SaveScene());
        }
    }
}

bool Editor::EnterPlayMode() {
    // The document is an entity while the Entity Editor is open; the scene plays, not it.
    if (m_entityDocumentActive) {
        return false;
    }
    // A colour still being picked belongs to the document being played; finish it first.
    static_cast<void>(CommitComponentPropertyPreview());
    if (m_state != EditorState::Running || m_playModeState != EditorPlayModeState::Edit ||
        m_simulationControl == nullptr || !IsAuthoringCommandAllowed()) {
        return false;
    }

    // Saved before the snapshot, so the saved file and the state Play restores are the same.
    if (m_playSaveSceneFirst && m_sceneDirty && !m_activeScenePath.empty()) {
        static_cast<void>(SaveScene());
    }
    const std::vector<Scene::Entity> roots = GetDocumentRoots();
    PlayModeSession session{};
    session.capturedEmptyDocument = roots.empty();
    if (!session.capturedEmptyDocument) {
        const std::optional<Scene::SceneSnapshot> snapshot =
            m_services->GetSceneSerializer().Capture(
                m_services->GetEntityManager(), roots, Asset::AssetKind::Scene);
        if (!snapshot.has_value()) {
            return false;
        }
        session.documentSnapshot = *snapshot;
    }
    session.dirtyBefore = m_sceneDirty;
    session.selectionBefore = CaptureSelectionPaths(roots);

    if (!m_simulationControl->SetTransientSimulationSessionActive(true)) {
        return false;
    }
    if (!m_simulationControl->SetSimulationExecutionMode(Core::SimulationExecutionMode::Running)) {
        static_cast<void>(m_simulationControl->SetTransientSimulationSessionActive(false));
        return false;
    }

    m_playModeSession = std::move(session);
    m_playModeState = EditorPlayModeState::Playing;
    static_cast<void>(m_simulationControl->SetEditorPlaySceneName(m_activeScenePath.stem().string()));
    // Play-entry spawn resolution, inside the snapshot's protection and never allowed to fail
    // entering Play itself: a scene with no player or no enabled spawn point simply plays from
    // the authored poses.
    static_cast<void>(ApplyPlayEntrySpawn());
    m_workspaceBeforePlayMode = m_activeWorkspace;
    if (m_playSwitchToGame) {
        m_activeWorkspace = EditorWorkspace::Game;
        SetGameMouseCaptured(true);
    }
    if (m_playPauseOnStart) {
        static_cast<void>(PausePlayMode());
    }
    BeginEditorPlayBootSplash();
    return true;
}

void Editor::BeginEditorPlayBootSplash() {
    m_playBootSplashActive = false;
    m_playBootSplashSkipRequested = false;
    m_playBootSplashFadeSeconds = 0.25;
    m_playBootSplashMinimumSeconds = 1.0;
    m_playBootSplashSkippable = true;
    m_playBootSplashBackground = {0.05F, 0.05F, 0.05F, 1.0F};
    m_playBootSplashImagePath.clear();
    m_playBootSplashImageDimensions = Math::Vector2{};
    if (m_services == nullptr) {
        return;
    }

    try {
        const Config::SettingsDocument& settings = m_services->GetProjectSettings();
        const auto readValue = [&settings](const std::string_view id) {
            return settings.GetValue(id);
        };
        const std::optional<Config::SettingValue> skipValue =
            readValue(Core::EngineProjectSettingId::kSkipBootSplashInEditorPlayMode);
        const bool* const skipInEditor =
            skipValue.has_value() ? std::get_if<bool>(&*skipValue) : nullptr;
        if (skipInEditor == nullptr || *skipInEditor) {
            return;
        }

        const std::optional<Config::SettingValue> fadeValue =
            readValue(Core::EngineProjectSettingId::kBootSplashFadeSeconds);
        if (fadeValue.has_value()) {
            if (const double* const seconds = std::get_if<double>(&*fadeValue); seconds != nullptr &&
                std::isfinite(*seconds) && *seconds >= 0.0 && *seconds <= 60.0) {
                m_playBootSplashFadeSeconds = *seconds;
            }
        }
        const std::optional<Config::SettingValue> minimumValue =
            readValue(Core::EngineProjectSettingId::kBootSplashMinimumDisplaySeconds);
        if (minimumValue.has_value()) {
            if (const double* const seconds = std::get_if<double>(&*minimumValue); seconds != nullptr &&
                std::isfinite(*seconds) && *seconds >= 0.0 && *seconds <= 600.0) {
                m_playBootSplashMinimumSeconds = *seconds;
            }
        }
        const std::optional<Config::SettingValue> skippableValue =
            readValue(Core::EngineProjectSettingId::kBootSplashSkippable);
        if (skippableValue.has_value()) {
            if (const bool* const skippable = std::get_if<bool>(&*skippableValue); skippable != nullptr) {
                m_playBootSplashSkippable = *skippable;
            }
        }
        const std::optional<Config::SettingValue> backgroundValue =
            readValue(Core::EngineProjectSettingId::kBootBackgroundColor);
        if (backgroundValue.has_value()) {
            if (const Config::SettingColor* const color =
                    std::get_if<Config::SettingColor>(&*backgroundValue);
                color != nullptr) {
                m_playBootSplashBackground = {color->r, color->g, color->b, color->a};
            }
        }
        const std::optional<Config::SettingValue> imageValue =
            readValue(Core::EngineProjectSettingId::kBootSplashImage);
        if (imageValue.has_value()) {
            if (const std::string* const imagePath = std::get_if<std::string>(&*imageValue);
                imagePath != nullptr && !imagePath->empty()) {
                const std::filesystem::path relativeImage{*imagePath};
                const bool unsafePath = relativeImage.is_absolute() || relativeImage.has_root_name() ||
                                        relativeImage.has_root_directory() ||
                                        std::any_of(relativeImage.begin(), relativeImage.end(),
                                                    [](const std::filesystem::path& component) {
                                                        return component == "..";
                                                    });
                if (!unsafePath) {
                    m_playBootSplashImagePath = relativeImage.lexically_normal();
                }
            }
        }
        if (!m_playBootSplashImagePath.empty()) {
            const std::filesystem::path contentRoot =
                m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
            const std::filesystem::path absoluteImage = contentRoot / m_playBootSplashImagePath;
            std::error_code pathError;
            const std::filesystem::path canonicalRoot = std::filesystem::canonical(contentRoot, pathError);
            const std::filesystem::path canonicalImage = pathError
                                                             ? std::filesystem::path{}
                                                             : std::filesystem::canonical(absoluteImage, pathError);
            const bool regularFile = !pathError && std::filesystem::is_regular_file(canonicalImage, pathError) &&
                                     !pathError;
            const std::filesystem::path relativeCanonical =
                regularFile ? canonicalImage.lexically_relative(canonicalRoot) : std::filesystem::path{};
            const bool insideContentRoot = regularFile && !relativeCanonical.empty() &&
                                           !relativeCanonical.is_absolute() &&
                                           *relativeCanonical.begin() != "..";
            if (!insideContentRoot) {
                m_playBootSplashImagePath.clear();
            } else {
                Asset::TextureAsset importedTexture;
                std::uint32_t width = 0U;
                std::uint32_t height = 0U;
                std::vector<std::byte> pixels;
                std::string extension = absoluteImage.extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(),
                               [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
                bool imageRead = false;
                if (extension == ".aetex") {
                    imageRead = Asset::LoadTextureAsset(canonicalImage, importedTexture);
                    if (imageRead) {
                        width = importedTexture.width;
                        height = importedTexture.height;
                    }
                } else {
                    imageRead = DecodeRawImageThumbnailPixels(canonicalImage, width, height, pixels);
                }
                if (imageRead && width > 0U && height > 0U) {
                    m_playBootSplashImageDimensions = Math::Vector2{static_cast<float>(width),
                                                                        static_cast<float>(height)};
                } else {
                    m_playBootSplashImagePath.clear();
                }
            }
        }
        m_playBootSplashStart = std::chrono::steady_clock::now();
        m_playBootSplashActive = true;
    } catch (...) {
        // Boot presentation is optional and must never roll back an otherwise-valid Play session.
        m_playBootSplashActive = false;
        m_playBootSplashImagePath.clear();
    }
}

bool Editor::ApplyPlayEntrySpawn() {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();

    Scene::MaintainPlayerPossession(entityManager);
    Scene::Entity player = Scene::ResolvePossessedPlayer(entityManager);
    // The default player is only for a level with no character: a placed character is the player, so
    // Play never adds a second one next to it (that extra entity showed in the Outliner until Stop).
    if (player == Scene::kInvalidEntity && Scene::ShouldSpawnDefaultPlayer(entityManager)) {
        const std::string relative = GetDefaultPlayerEntity();
        if (!relative.empty()) {
            const std::filesystem::path absolute =
                m_services->GetProjectFileIndex().GetSnapshot().contentRoot /
                std::filesystem::path{relative};
            std::error_code error;
            if (std::filesystem::is_regular_file(absolute, error)) {
                const Asset::AssetGuid guid = m_services->GetAssetDatabase().Register(absolute);
                if (guid != Asset::kInvalidAssetGuid) {
                    static_cast<void>(m_services->GetPrefabSystem().Instantiate(
                        entityManager, sceneGraph, m_services->GetAssetDatabase(), guid,
                        GetDocumentSceneRoot()));
                    sceneGraph.Update(entityManager);
                    Scene::MaintainPlayerPossession(entityManager);
                    player = Scene::ResolvePossessedPlayer(entityManager);
                }
            }
        }
    }
    if (player == Scene::kInvalidEntity) {
        player = Scene::ResolvePlayCharacter(entityManager);
        if (player != Scene::kInvalidEntity) {
            if (!entityManager.HasComponent<Scene::PlayerComponent>(player)) {
                entityManager.AddComponent<Scene::PlayerComponent>(player, Scene::PlayerComponent{});
            }
            if (!entityManager.HasComponent<Scene::PawnComponent>(player)) {
                entityManager.AddComponent<Scene::PawnComponent>(player, Scene::PawnComponent{});
            }
            if (!entityManager.HasComponent<Scene::ControllerComponent>(player)) {
                Scene::ControllerComponent possession{};
                possession.kind = Scene::ControllerKind::Player;
                entityManager.AddComponent<Scene::ControllerComponent>(player, possession);
            }
            static_cast<void>(Scene::PossessController(entityManager, player, player));
        }
    }
    if (player == Scene::kInvalidEntity) {
        return false;
    }
    // A body with no shape has nothing to stand on: the character step lets it fall through the
    // level, and the play view - which follows the player - falls with it. The authored scene stays
    // the author's (a shape is a Collider3D they add), so the player gets the standard capsule for
    // this session only; Stop restores the snapshot taken before Play, which never had it.
    if (Scene::ResolveCharacterShapeEntity(entityManager, sceneGraph, player) == Scene::kInvalidEntity) {
        entityManager.AddComponent<Scene::ColliderComponent>(player,
                                                             Scene::Character3DObjectDefinition::MakeDefaultCollider());
        m_contentStatusMessage =
            "Player has no Collider3D; using a temporary capsule while playing. Add a Collider3D to keep one.";
    }
    Scene::MakePlayerCameraCurrent(entityManager, player);

    // The candidates come from the shared spawn query - enabled, valid, world-posed, in stable
    // content order - rather than from a second copy of those rules living here. The tag is left
    // empty (a scene's play entry takes the first live spawn point whatever it is called), and
    // consumption is deliberately NOT asked for: a one-shot point is only spent once the player
    // has actually been moved, below, so a refused teleport leaves its checkpoint intact.
    const Scene::SpawnPoint3DQueryResults spawns =
        Scene::QuerySpawnPoints(entityManager, Scene::SpawnPoint3DQuery{});
    if (!spawns.HasAny()) {
        return false;
    }
    const Scene::SpawnPoint3DQueryResult& spawnPoint = spawns.results[0];
    const std::optional<Scene::SpawnPoint3DPose> spawnPose{spawnPoint.pose};

    // World-space spawn pose -> the player's LOCAL pose under its own parent, via the sweep's
    // exact inverse. A root-level player passes identity TRS and the pose falls straight
    // through.
    const auto& playerHierarchy = entityManager.GetComponent<Scene::HierarchyComponent>(player);
    Math::Vector3 parentPosition{};
    Math::Quaternion parentRotation{};
    Math::Vector3 parentScale{1.0F, 1.0F, 1.0F};
    const bool hasParent = playerHierarchy.parent != Scene::kInvalidEntity;
    if (hasParent &&
        entityManager.HasComponent<Scene::WorldTransformComponent>(playerHierarchy.parent)) {
        const Scene::WorldTransformComponent& parentWorld =
            entityManager.GetComponent<Scene::WorldTransformComponent>(playerHierarchy.parent);
        parentPosition = parentWorld.worldPosition;
        parentRotation = parentWorld.worldRotation;
        parentScale = parentWorld.worldScale;
    }
    const std::optional<Scene::SpawnPoint3DPose> playerLocalPose =
        Scene::ResolveSpawnPointPlayerLocal(*spawnPose, parentPosition, parentRotation, parentScale);
    if (!playerLocalPose.has_value()) {
        return false;
    }

    Scene::TransformComponent playerTransform =
        entityManager.GetComponent<Scene::TransformComponent>(player);
    playerTransform.localPosition = playerLocalPose->position;
    playerTransform.localRotation = playerLocalPose->rotation;
    // The documented rule for a simulation write that sets rotation directly: the quaternion is
    // now the truth, so the authored (and now stale) Euler cache must stop replaying.
    playerTransform.rotationEditMode = Scene::RotationEditMode::Quaternion;
    m_services->GetSceneGraph().SetLocalTransform(entityManager, player, playerTransform);

    // The teleport succeeded, so a one-shot point is spent now - never before.
    static_cast<void>(Scene::ConsumeSpawnPoint(entityManager, spawnPoint.entity));
    return true;
}

bool Editor::PausePlayMode() {
    if (m_state != EditorState::Running || m_playModeState != EditorPlayModeState::Playing ||
        m_simulationControl == nullptr ||
        !m_simulationControl->SetSimulationExecutionMode(Core::SimulationExecutionMode::Paused)) {
        return false;
    }
    SetGameMouseCaptured(false);
    m_playModeState = EditorPlayModeState::Paused;
    return true;
}

bool Editor::ResumePlayMode() {
    if (m_state != EditorState::Running || m_playModeState != EditorPlayModeState::Paused ||
        m_simulationControl == nullptr ||
        !m_simulationControl->SetSimulationExecutionMode(Core::SimulationExecutionMode::Running)) {
        return false;
    }
    m_playModeState = EditorPlayModeState::Playing;
    if (m_activeWorkspace == EditorWorkspace::Game) {
        SetGameMouseCaptured(true);
    }
    return true;
}

bool Editor::StepPlayMode() {
    return m_state == EditorState::Running && m_playModeState == EditorPlayModeState::Paused &&
           m_simulationControl != nullptr && m_simulationControl->RequestSingleSimulationStep();
}

bool Editor::StopPlayMode() {
    if (m_state != EditorState::Running || m_playModeState == EditorPlayModeState::Edit ||
        !m_playModeSession.has_value() || m_simulationControl == nullptr ||
        !m_simulationControl->SetSimulationExecutionMode(Core::SimulationExecutionMode::Paused)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::vector<Scene::Entity> transientRoots = GetDocumentRoots();
    std::optional<Scene::SceneSnapshot> transientSnapshot;
    if (!transientRoots.empty()) {
        transientSnapshot = m_services->GetSceneSerializer().Capture(
            entityManager, transientRoots, Asset::AssetKind::Scene);
        if (!transientSnapshot.has_value()) {
            return false;
        }
    }

    const PlayModeSession& session = *m_playModeSession;
    ClearDocumentScene();
    std::vector<Scene::Entity> restoredRoots;
    if (!session.capturedEmptyDocument) {
        restoredRoots = m_services->GetSceneSerializer().Restore(entityManager, session.documentSnapshot);
        if (restoredRoots.empty()) {
            ClearDocumentScene();
            if (transientSnapshot.has_value()) {
                static_cast<void>(m_services->GetSceneSerializer().Restore(entityManager, *transientSnapshot));
            }
            return false;
        }
    }

    RestoreSelection(ResolveSelectionPaths(session.selectionBefore, restoredRoots));
    m_sceneDirty = session.dirtyBefore;
    // Back to frozen, not back to Running. The simulation clock is the author's switch: Play turns
    // it on, and everything that is not Play leaves it off. This used to restore Running, so
    // pressing Stop left a live physics world running in an editor that had just told the author
    // it was done simulating - the restored snapshot would begin drifting again the next frame.
    if (!m_simulationControl->SetSimulationExecutionMode(Core::SimulationExecutionMode::Paused) ||
        !m_simulationControl->SetTransientSimulationSessionActive(false)) {
        return false;
    }

    m_playModeSession.reset();
    m_playModeState = EditorPlayModeState::Edit;
    m_playFastForwardEnabled = false;
    static_cast<void>(m_simulationControl->SetSimulationSpeedScale(1.0F));
    SetGameMouseCaptured(false);
    static_cast<void>(m_simulationControl->SetEditorPlaySceneName({}));
    m_playBootSplashActive = false;
    if (m_activeWorkspace == EditorWorkspace::Game) {
        m_activeWorkspace = m_workspaceBeforePlayMode;
    }
    return true;
}

EditorPlayModeState Editor::GetPlayModeState() const noexcept {
    return m_playModeState;
}

bool Editor::SetPlayFastForward(const bool enabled) noexcept {
    if (m_simulationControl == nullptr) {
        return false;
    }
    m_playFastForwardEnabled = enabled;
    const float targetScale = enabled ? m_playFastForwardMultiplier : 1.0F;
    static_cast<void>(m_simulationControl->SetSimulationSpeedScale(targetScale));
    return true;
}

void Editor::SetPlayFastForwardMultiplier(const float multiplier) noexcept {
    m_playFastForwardMultiplier = std::clamp(multiplier, 1.5F, 16.0F);
    if (m_playFastForwardEnabled && m_simulationControl != nullptr) {
        static_cast<void>(m_simulationControl->SetSimulationSpeedScale(m_playFastForwardMultiplier));
    }
}

void Editor::SetGameMouseCaptured(const bool captured) {
    if (m_gameMouseCaptured == captured) {
        return;
    }
    m_gameMouseCaptured = captured;
    AE_INFO("Editor: {}", captured ? "the game holds the mouse (Esc releases it)" : "the mouse is the editor's again");
    if (m_services == nullptr) {
        return;
    }
    Window::IWindowManager& windowManager = m_services->GetWindowManager();
    if (!windowManager.IsValid()) {
        return;
    }
    auto* const nativeWindow = Window::GlfwWindowFromNativeHandle(windowManager.GetNativeWindowHandle());
    if (nativeWindow == nullptr) {
        return;
    }
    if (captured) {
        glfwSetInputMode(nativeWindow, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        // A quick Escape is kept until the editor looks, so letting go of the mouse never misses it.
        glfwSetInputMode(nativeWindow, GLFW_STICKY_KEYS, GLFW_TRUE);
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(nativeWindow, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
        }
    } else {
        glfwSetInputMode(nativeWindow, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(nativeWindow, GLFW_RAW_MOUSE_MOTION, GLFW_FALSE);
        }
    }
}

bool Editor::IsAnyEditorWindowFocused() const {
    return m_levelShell != nullptr && m_levelShell->IsAnyWindowFocused();
}

void Editor::SetViewportFlying(const bool flying) {
    if (m_viewportFlying == flying) {
        return;
    }
    m_viewportFlying = flying;
    // A game already holding the mouse keeps it: flying only hides the editor's own pointer.
    if (m_gameMouseCaptured || m_services == nullptr) {
        return;
    }
    Window::IWindowManager& windowManager = m_services->GetWindowManager();
    auto* const nativeWindow = windowManager.IsValid() ? Window::GlfwWindowFromNativeHandle(windowManager.GetNativeWindowHandle()) : nullptr;
    if (nativeWindow == nullptr) {
        return;
    }
    // Hidden and held where it was: the mouse can turn the view as far as it likes without
    // leaving the viewport, and the pointer comes back where it went away.
    glfwSetInputMode(nativeWindow, GLFW_CURSOR, flying ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(nativeWindow, GLFW_RAW_MOUSE_MOTION, flying ? GLFW_TRUE : GLFW_FALSE);
    }
}

bool Editor::SaveScene() {
    // While the Entity Editor is open the document is the entity: saving writes the entity.
    if (m_entityDocumentActive) {
        return SaveEntityEditor();
    }
    if (!IsAuthoringCommandAllowed() || m_activeScenePath.empty()) {
        return false;
    }

    const std::vector<Scene::Entity> roots = GetDocumentRoots();
    const bool saved = m_services->GetSceneSerializer().Save(
        m_services->GetEntityManager(), roots, m_activeScenePath, Asset::AssetKind::Scene);
    if (saved) {
        m_sceneDirty = false;
    }
    return saved;
}

std::size_t Editor::SaveAll() {
    std::size_t saved = 0U;
    std::vector<std::string> failed;
    if (m_sceneDirty && (!m_activeScenePath.empty() || m_entityDocumentActive)) {
        if (SaveScene()) {
            ++saved;
        } else {
            failed.emplace_back(m_entityDocumentActive ? GetEntityEditorAssetPath().filename().string()
                                                       : m_activeScenePath.filename().string());
        }
    }
    // The other document (the open entity while the level is active, or the level from the entity).
    if (m_entityEditSession.has_value() && m_otherDocument.sceneDirty) {
        const bool otherIsEntity = !m_entityDocumentActive;
        const bool ok = otherIsEntity ? SaveEntityEditor() : [this] {
            // Leave the entity's scope for the level's save.
            SwapDocumentState();
            m_entityDocumentActive = false;
            const bool levelSaved = !m_activeScenePath.empty() && SaveScene();
            m_entityDocumentActive = true;
            SwapDocumentState();
            return levelSaved;
        }();
        if (ok) {
            ++saved;
        } else {
            failed.emplace_back(otherIsEntity ? GetEntityEditorAssetPath().filename().string()
                                              : m_activeScenePath.filename().string());
        }
    }
    if (IsVfxEditorDirty()) {
        if (SaveVfxEditor()) {
            ++saved;
        } else {
            failed.emplace_back(m_vfxEdit->path.filename().string());
        }
    }
    if (!failed.empty()) {
        std::string names;
        for (const std::string& name : failed) {
            names += (names.empty() ? "" : ", ") + name;
        }
        m_contentStatusMessage = "Could not save " + names + ".";
    } else {
        m_contentStatusMessage = saved == 0U ? "Nothing to save." : "Saved " + std::to_string(saved) + (saved == 1U ? " file." : " files.");
    }
    return saved;
}

bool Editor::SaveSelectedPrefab(const std::filesystem::path& path) {
    if (!IsLifecycleCommandAllowed() || path.empty() || !IsDocumentEntity(m_selectedEntity)) {
        return false;
    }
    const Asset::AssetGuid guid = m_services->GetPrefabSystem().SavePrefab(
        m_services->GetEntityManager(), m_services->GetAssetDatabase(), m_selectedEntity, path);
    return guid != Asset::kInvalidAssetGuid;
}

std::filesystem::path Editor::MakeUniqueContentPath(const std::filesystem::path& directory,
                                                          const std::string_view stem,
                                                          const std::string_view extension) {
    const std::string base{stem.empty() ? std::string_view{"New"} : stem};
    std::error_code error;
    std::filesystem::path candidate = directory / (base + std::string{extension});
    for (int suffix = 2; std::filesystem::exists(candidate, error); ++suffix) {
        candidate = directory / (base + " " + std::to_string(suffix) + std::string{extension});
    }
    return candidate;
}

std::optional<std::filesystem::path> Editor::CreateContentCatalogueItem(
    const std::string_view itemId, const std::filesystem::path& directory) {
    const ContentCatalogueItem* const item = FindContentCatalogueItem(itemId);
    std::error_code error;
    if (item == nullptr || !IsAuthoringCommandAllowed() || directory.empty() ||
        !std::filesystem::is_directory(directory, error)) {
        return std::nullopt;
    }

    if (item->action == ContentCatalogueAction::Folder) {
        const std::filesystem::path folder = MakeUniqueContentPath(directory, "New Folder", "");
        if (!std::filesystem::create_directory(folder, error) || error) {
            return std::nullopt;
        }
        return folder;
    }
    if (item->action == ContentCatalogueAction::MaterialAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aemat");
        Asset::MaterialAsset mat{};
        mat.kind = Asset::MaterialKind::Standard;
        if (!Asset::SaveMaterialAsset(mat, path)) {
            return std::nullopt;
        }
        m_services->GetAssetDatabase().Register(path);
        return path;
    }
    if (item->action == ContentCatalogueAction::ShaderAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aeshader");
        Asset::ShaderAsset shader{};
        shader.stage = Asset::ShaderStageKind::Fragment;
        shader.entryPointName = "main";
        shader.sourceCode =
            "// AfterlightEngine Custom Shader\n"
            "#version 450\n\n"
            "layout(location = 0) in vec2 v_TexCoord;\n"
            "layout(location = 0) out vec4 outColor;\n\n"
            "void main() {\n"
            "    outColor = vec4(1.0, 1.0, 1.0, 1.0);\n"
            "}\n";
        if (!Asset::SaveShaderAsset(shader, path)) {
            return std::nullopt;
        }
        m_services->GetAssetDatabase().Register(path);
        return path;
    }
    if (item->action == ContentCatalogueAction::SceneAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aescene");
        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
        const Scene::Entity root = CreateObjectDefinitionEntityInternal(
            Scene::SceneRootObjectDefinition{}, Scene::ApplySceneRootObjectDefinition);
        const Scene::Entity viewport = CreateObjectDefinitionEntityInternal(
            Scene::Viewport3DObjectDefinition{}, Scene::ApplyViewport3DObjectDefinition);
        // A new scene is its root and its Viewport, and nothing else. The World folder used to be
        // created here, so every level opened with an empty folder above an empty level; it now
        // appears with the first object that needs somewhere to live.
        if (root == Scene::kInvalidEntity || viewport == Scene::kInvalidEntity) {
            if (root != Scene::kInvalidEntity) DestroyDocumentSubtree(root);
            if (viewport != Scene::kInvalidEntity) DestroyDocumentSubtree(viewport);
            return std::nullopt;
        }
        sceneGraph.SetParent(entityManager, viewport, root);
        const bool saved = m_services->GetSceneSerializer().Save(entityManager, {root}, path, Scene::SceneAssetType::Scene);
        DestroyDocumentSubtree(root);
        InvalidateHierarchyFilterCache();
        return saved ? std::optional<std::filesystem::path>{path} : std::nullopt;
    }

    if (item->action == ContentCatalogueAction::MontageAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aemontage");
        if (!Asset::SaveMotionMontageAsset(Asset::MotionMontageAsset{}, path)) {
            return std::nullopt;
        }
        static_cast<void>(m_services->GetAssetDatabase().Register(path));
        return path;
    }

    if (item->action == ContentCatalogueAction::MontageLibraryAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aemontagelib");
        Asset::MontageLibraryAsset library;
        library.libraryId = path.stem().generic_string().empty() ? std::string{"montages"} : path.stem().generic_string();
        if (!Asset::SaveMontageLibraryAsset(library, path)) {
            return std::nullopt;
        }
        static_cast<void>(m_services->GetAssetDatabase().Register(path));
        return path;
    }

    if (item->action == ContentCatalogueAction::LibraryAsset) {
        const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
        const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aeanimlib");
        Asset::AnimationLibraryAsset library;
        library.libraryId = path.stem().generic_string();
        if (library.libraryId.empty()) {
            library.libraryId = "library";
        }
        if (!Asset::SaveAnimationLibraryAsset(library, path)) {
            return std::nullopt;
        }
        return path;
    }

    if (item->objects.empty()) {
        return std::nullopt;
    }

    // The tree is built in the live entity manager, saved, and destroyed again in this call: it is
    // never a document object, never selected and never in the undo history.
    const std::string_view stem = item->fileStem.empty() ? item->label : item->fileStem;
    const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aeentity");
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    std::vector<Scene::Entity> built;
    built.reserve(item->objects.size());
    bool complete = true;
    for (const ContentCatalogueObject& object : item->objects) {
        const Scene::Entity entity = CreateSceneObjectEntityInternal(object.kind);
        if (entity == Scene::kInvalidEntity || object.parent >= static_cast<std::int32_t>(built.size()) ||
            (built.empty() != (object.parent < 0))) {
            if (entity != Scene::kInvalidEntity) {
                built.push_back(entity);
            }
            complete = false;
            break;
        }
        const std::string name = built.empty() ? path.stem().string() : std::string{object.name};
        if (!name.empty()) {
            entityManager.GetComponent<Scene::NameComponent>(entity).name = name;
        }
        if (object.parent >= 0) {
            sceneGraph.SetParent(entityManager, entity, built[static_cast<std::size_t>(object.parent)]);
        }
        if (object.position.x != 0.0F || object.position.y != 0.0F || object.position.z != 0.0F) {
            Scene::TransformComponent placed = entityManager.GetComponent<Scene::TransformComponent>(entity);
            placed.localPosition = object.position;
            sceneGraph.SetLocalTransform(entityManager, entity, placed);
        }
        // The player's camera root is chosen, not guessed: the root's Player3D points at it.
        if (object.isPlayerCameraRoot && !built.empty() &&
            entityManager.HasComponent<Scene::PlayerComponent>(built.front())) {
            entityManager.GetComponent<Scene::PlayerComponent>(built.front()).cameraRoot = entity;
        }
        built.push_back(entity);
    }

    Asset::AssetGuid guid = Asset::kInvalidAssetGuid;
    if (complete) {
        guid = m_services->GetPrefabSystem().SavePrefab(entityManager, m_services->GetAssetDatabase(),
                                                             built.front(), path);
    }
    if (!built.empty()) {
        DestroyDocumentSubtree(built.front());
    }
    InvalidateHierarchyFilterCache();
    if (guid == Asset::kInvalidAssetGuid) {
        return std::nullopt;
    }
    return path;
}

std::optional<std::filesystem::path> Editor::CreateWidgetBlueprintAsset(const std::filesystem::path& directory,
                                                                             const std::string_view stem) {
    if (!IsAuthoringCommandAllowed()) {
        return std::nullopt;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::filesystem::path path = MakeUniqueContentPath(directory, stem, ".aewbp");
    // The script slot names the file as the engine reads it: relative to the project root.
    std::string projectPath;
    if (const std::filesystem::path probe = m_services->GetFileSystem().ResolveRealPath("ae_root_probe"); !probe.empty()) {
        const std::filesystem::path root = std::filesystem::weakly_canonical(probe.parent_path(), error);
        const std::filesystem::path relative = std::filesystem::weakly_canonical(path, error).lexically_relative(root);
        if (!relative.empty() && *relative.begin() != "..") {
            projectPath = relative.generic_string();
        }
    }
    if (projectPath.empty()) {
        const std::filesystem::path content = m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
        const std::filesystem::path relative = path.lexically_relative(content.parent_path());
        projectPath = relative.empty() || *relative.begin() == ".." ? path.filename().generic_string() : relative.generic_string();
    }

    // Built in the live entity manager, saved and destroyed again here, like a catalogue item.
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const Scene::Entity root = CreateSceneObjectEntityInternal(Scene::Objects::SceneObjectKind::Canvas);
    if (root == Scene::kInvalidEntity) {
        return std::nullopt;
    }
    const auto make = [&](const Scene::Objects::SceneObjectKind kind, const std::string& name, const Scene::Entity parent) {
        const Scene::Entity entity = CreateSceneObjectEntityInternal(kind);
        if (entity != Scene::kInvalidEntity) {
            entityManager.GetComponent<Scene::NameComponent>(entity).name = name;
            sceneGraph.SetParent(entityManager, entity, parent);
        }
        return entity;
    };
    entityManager.GetComponent<Scene::NameComponent>(root).name = path.stem().string();
    if (entityManager.HasComponent<Scene::CanvasComponent>(root)) {
        // Laid out on this device's screen, fitted to whatever screen it is shown on.
        entityManager.GetComponent<Scene::CanvasComponent>(root).scaleWithScreen = true;
    }
    Scene::ScriptComponent script;
    script.scriptAssetPath = projectPath;
    if (entityManager.HasComponent<Scene::ScriptComponent>(root)) {
        entityManager.GetComponent<Scene::ScriptComponent>(root) = script;
    } else {
        entityManager.AddComponent<Scene::ScriptComponent>(root, script);
    }
    const Scene::Entity title = make(Scene::Objects::SceneObjectKind::UIText, "Title", root);
    if (title != Scene::kInvalidEntity && entityManager.HasComponent<Scene::UITextComponent>(title)) {
        Scene::UITextComponent& text = entityManager.GetComponent<Scene::UITextComponent>(title);
        text.text = "Hello, Widget";
        text.positionPixels = Math::Vector2{80.0F, 60.0F};
        text.fontSize = 36.0F;
    }
    const Scene::Entity start = make(Scene::Objects::SceneObjectKind::UIButton, "Start", root);
    if (start != Scene::kInvalidEntity && entityManager.HasComponent<Scene::UIButtonComponent>(start)) {
        Scene::UIButtonComponent& button = entityManager.GetComponent<Scene::UIButtonComponent>(start);
        button.rect = Math::Rect{Math::Vector2{80.0F, 130.0F}, Math::Vector2{220.0F, 56.0F}};
        button.normalColor = Math::Vector3{0.16F, 0.42F, 0.86F};
        button.hoverColor = Math::Vector3{0.24F, 0.52F, 0.95F};
        button.pressedColor = Math::Vector3{0.10F, 0.30F, 0.66F};
    }
    const Scene::Entity label = make(Scene::Objects::SceneObjectKind::UIText, "StartLabel", start != Scene::kInvalidEntity ? start : root);
    if (label != Scene::kInvalidEntity && entityManager.HasComponent<Scene::UITextComponent>(label)) {
        Scene::UITextComponent& text = entityManager.GetComponent<Scene::UITextComponent>(label);
        text.text = "Start";
        text.fontSize = 22.0F;
        // Centred on its button, however the button is sized.
        text.fillParent = true;
        text.horizontalAlign = Scene::UITextHorizontalAlign::Center;
        text.verticalAlign = Scene::UITextVerticalAlign::Middle;
    }

    const Asset::AssetGuid guid =
        m_services->GetPrefabSystem().SavePrefab(entityManager, m_services->GetAssetDatabase(), root, path);
    DestroyDocumentSubtree(root);
    InvalidateHierarchyFilterCache();
    if (guid == Asset::kInvalidAssetGuid) {
        return std::nullopt;
    }
    // Its graph: Event Construct, and a click on Start sets the title.
    Asset::BlueprintAsset graph;
    graph.parentKind = "Canvas";
    Asset::BlueprintNode construct;
    construct.id = 1U;
    construct.type = "ui_on_construct";
    Asset::BlueprintNode clicked;
    clicked.id = 2U;
    clicked.type = "ui_on_clicked";
    clicked.y = 180.0F;
    clicked.inputValues = {"Start"};
    Asset::BlueprintNode setText;
    setText.id = 3U;
    setText.type = "ui_set_text";
    setText.x = 320.0F;
    setText.y = 180.0F;
    setText.inputValues = {"", "Title", "Clicked!"};
    graph.nodes = {construct, clicked, setText};
    graph.wires = {Asset::BlueprintWire{2U, 0U, 3U, 0U}};
    if (!Asset::SaveWidgetBlueprintGraph(path, graph)) {
        return std::nullopt;
    }
    return path;
}

Scene::Entity Editor::PlaceEntityAsset(const std::filesystem::path& path, Scene::Entity parent) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    std::error_code error;
    const std::string fileName = path.filename().string();
    if (!IsAuthoringCommandAllowed()) {
        m_nextPlacementPoint.reset();
        m_contentStatusMessage = "Stop Play before placing " + fileName + ".";
        return Scene::kInvalidEntity;
    }
    if ((extension != ".aeentity" && extension != ".aeprefab") || !std::filesystem::is_regular_file(path, error)) {
        m_nextPlacementPoint.reset();
        m_contentStatusMessage = fileName + " is not an entity asset on disk.";
        return Scene::kInvalidEntity;
    }
    if (parent == Scene::kInvalidEntity || !IsDocumentEntity(parent)) {
        parent = ResolveNewObjectParent();
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::string rootName = MakeUniqueDocumentEntityName(path.stem().string());
    const Asset::AssetGuid guid = m_services->GetAssetDatabase().Register(path);
    const Scene::Entity root = m_services->GetPrefabSystem().Instantiate(
        entityManager, m_services->GetSceneGraph(), m_services->GetAssetDatabase(), guid, parent);
    if (root == Scene::kInvalidEntity) {
        m_nextPlacementPoint.reset();
        m_contentStatusMessage = "Could not place " + fileName +
                                 ": the file is damaged or has no single root object (details in the Output Log).";
        return Scene::kInvalidEntity;
    }
    if (entityManager.HasComponent<Scene::NameComponent>(root)) {
        entityManager.GetComponent<Scene::NameComponent>(root).name = rootName;
    }
    // Where the entity sat in the Entity Editor is where its author put it to look at it, not part of the
    // entity: the level places it, so it starts at its parent's origin and the placement rule below moves it.
    // Without this an entity saved after a nudge in its editor landed that far from where it was dropped.
    // (Rotation and scale are the entity's own and stay. Inside an Entity Editor session the offset of a nested
    // entity is the author's layout, so it is left alone there.)
    if (!m_entityDocumentActive && entityManager.HasComponent<Scene::TransformComponent>(root)) {
        Scene::TransformComponent rootTransform = entityManager.GetComponent<Scene::TransformComponent>(root);
        rootTransform.localPosition = Math::Vector3{};
        m_services->GetSceneGraph().SetLocalTransform(entityManager, root, rootTransform);
    }
    InvalidateHierarchyFilterCache();
    PlaceNewDocumentObject(root);

    const std::optional<Scene::SceneSnapshot> snapshot = CaptureSubtree(root);
    if (!snapshot.has_value()) {
        DestroyDocumentSubtree(root);
        RestoreSelection(selectionBefore);
        m_sceneDirty = dirtyBefore;
        m_contentStatusMessage = "Could not place " + fileName +
                                 ": one of its components holds values this version refuses (details in the Output Log).";
        return Scene::kInvalidEntity;
    }
    SelectEntity(root);
    m_sceneDirty = true;
    RecordHistory(SceneObjectCreationHistoryEntry{*snapshot, Scene::ResolveSceneObjectKind(entityManager, root),
                                                      root, selectionBefore, CaptureSelectionSnapshot(),
                                                      dirtyBefore, true, parent});
    // An asset from an older engine places, but say what of it could not be restored so the
    // author is not left wondering why part of it is missing.
    std::vector<std::string> unresolvedNames;
    std::vector<Scene::Entity> placedSubtree{root};
    for (std::size_t index = 0U; index < placedSubtree.size(); ++index) {
        for (const Scene::Entity child : m_services->GetSceneGraph().GetChildren(entityManager, placedSubtree[index])) {
            placedSubtree.push_back(child);
        }
    }
    for (const Scene::Entity entity : placedSubtree) {
        if (!entityManager.HasComponent<Scene::UnresolvedComponentsComponent>(entity)) {
            continue;
        }
        for (const auto& [name, unusedJson] : entityManager.GetComponent<Scene::UnresolvedComponentsComponent>(entity).entries) {
            static_cast<void>(unusedJson);
            if (std::find(unresolvedNames.begin(), unresolvedNames.end(), name) == unresolvedNames.end()) {
                unresolvedNames.push_back(name);
            }
        }
    }
    if (unresolvedNames.empty()) {
        m_contentStatusMessage = "Placed " + fileName + ".";
    } else {
        std::string list;
        for (const std::string& name : unresolvedNames) {
            list += (list.empty() ? "" : ", ") + name;
        }
        m_contentStatusMessage = "Placed " + fileName + ". Kept but not restored (not available in this version): " + list + ".";
    }
    return root;
}

bool Editor::SetDefaultPlayerEntity(const std::filesystem::path& contentRelativePath) {
    Config::SettingsDocument& project = m_services->GetProjectSettings();
    const std::string value = contentRelativePath.generic_string();
    if (!project.SetValue(Core::EngineProjectSettingId::kDefaultPlayerEntity, Config::SettingValue{value})) {
        return false;
    }
    return SaveProjectSettings();
}

std::string Editor::GetDefaultPlayerEntity() const {
    const std::optional<Config::SettingValue> value =
        m_services->GetProjectSettings().GetValue(Core::EngineProjectSettingId::kDefaultPlayerEntity);
    const auto* const text = value.has_value() ? std::get_if<std::string>(&*value) : nullptr;
    return text != nullptr ? *text : std::string{};
}

bool Editor::RefreshSelectedPrefab() {
    if (!IsLifecycleCommandAllowed() || !IsDocumentEntity(m_selectedEntity)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::PrefabInstanceComponent>(m_selectedEntity)) {
        return false;
    }
    const Scene::PrefabRefreshResult result = m_services->GetPrefabSystem().RefreshInstance(
        entityManager, m_services->GetSceneGraph(), m_services->GetAssetDatabase(), m_selectedEntity);
    if (!result.IsSuccess()) {
        return false;
    }
    if (result.code == Scene::PrefabRefreshCode::Refreshed) {
        SelectEntity(result.rootEntity);
        m_sceneDirty = true;
        InvalidateHierarchyFilterCache();
    }
    return true;
}

bool Editor::DiscardSelectedPrefabOverridesAndRefresh() {
    if (!IsLifecycleCommandAllowed() || !IsDocumentEntity(m_selectedEntity)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::PrefabInstanceComponent>(m_selectedEntity)) {
        return false;
    }
    Scene::PrefabInstanceComponent cleared =
        entityManager.GetComponent<Scene::PrefabInstanceComponent>(m_selectedEntity);
    if (cleared.overrides.empty()) {
        return RefreshSelectedPrefab();
    }
    cleared.overrides.clear();
    entityManager.AddComponent<Scene::PrefabInstanceComponent>(m_selectedEntity, cleared);
    const Scene::PrefabRefreshResult result = m_services->GetPrefabSystem().RefreshInstance(
        entityManager, m_services->GetSceneGraph(), m_services->GetAssetDatabase(), m_selectedEntity, true);
    if (!result.IsSuccess()) {
        return false;
    }
    if (result.code == Scene::PrefabRefreshCode::Refreshed) {
        SelectEntity(result.rootEntity);
        InvalidateHierarchyFilterCache();
    }
    m_sceneDirty = true;
    return true;
}

bool Editor::LoadScene() {
    if (m_entityDocumentActive) {
        return false;
    }
    static_cast<void>(CommitComponentPropertyPreview());
    if (!IsAuthoringCommandAllowed() || m_activeScenePath.empty() ||
        !std::filesystem::exists(m_activeScenePath)) {
        return false;
    }

    const std::filesystem::path recoveryPath = MakeRecoveryPath(m_activeScenePath);
    std::error_code error;
    std::filesystem::remove(recoveryPath, error);

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::vector<Scene::Entity> documentRoots = GetDocumentRoots();
    if (!m_services->GetSceneSerializer().Save(
            entityManager, documentRoots, recoveryPath, Asset::AssetKind::Scene)) {
        return false;
    }

    ClearHistory();
    ClearDocumentScene();
    const std::vector<Scene::Entity> loadedRoots =
        m_services->GetSceneSerializer().Load(entityManager, m_activeScenePath);
    if (loadedRoots.empty()) {
        ClearDocumentScene();
        static_cast<void>(m_services->GetSceneSerializer().Load(entityManager, recoveryPath));
        std::filesystem::remove(recoveryPath, error);
        // Even a total load failure must not leave a rootless document behind.
        static_cast<void>(EnsureDocumentSceneRoot());
        return false;
    }

    std::filesystem::remove(recoveryPath, error);
    // Auto-migrate: a loaded document must end with exactly one scene root. Files saved before
    // the root existed are legitimately multi-root (every Add-Object used to create a new root),
    // so wrap their top-level entities under a fresh SceneRoot; files that already carry the
    // root pass through untouched. Either way the in-memory document afterwards holds the
    // one-root invariant every other document seam relies on.
    bool migrated = false;
    const Scene::Entity sceneRoot = EnsureDocumentSceneRoot();
    if (sceneRoot != Scene::kInvalidEntity) {
        Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();

        // Strip any marker other than the one root this document keeps. A .aescene is plain JSON
        // on disk, so a file can arrive carrying two of them - a badly resolved merge, a
        // hand-edit, a future tool - and the loop below would then reparent the second one UNDER
        // the first, leaving a root inside a root. That is not cosmetic: the editor refuses to
        // delete or reparent a scene root, so the surplus would be an entity the user has no way
        // to remove.
        //
        // The marker is stripped rather than the entity destroyed. The surplus root may well have
        // children, and discarding authored content to repair a structural mistake is the wrong
        // trade - demoted to an ordinary object it keeps its name, its transform and its subtree,
        // and the migration below folds it under the real root like any other top-level entity.
        std::vector<Scene::Entity> surplusRoots;
        entityManager.ForEach<Scene::SceneRootComponent>(
            [&surplusRoots, sceneRoot](const Scene::Entity entity, const Scene::SceneRootComponent&) {
                if (entity != sceneRoot) {
                    surplusRoots.push_back(entity);
                }
            });
        for (const Scene::Entity surplus : surplusRoots) {
            entityManager.RemoveComponent<Scene::SceneRootComponent>(surplus);
            migrated = true; // the document no longer matches the bytes it was loaded from
        }

        for (const Scene::Entity topLevel : GetDocumentRoots()) {
            if (topLevel != sceneRoot) {
                sceneGraph.SetParent(entityManager, topLevel, sceneRoot);
                migrated = true;
            }
        }
    }
    // Levels saved before the Outliner layout get its Viewport3D, and their objects a folder.
    migrated = EnsureDocumentLayout() || migrated;
    ClearSelection();
    ClearHistory();
    m_sceneDirty = migrated; // a wrapped legacy file no longer matches its bytes on disk
    InvalidateHierarchyFilterCache();
    return true;
}

bool Editor::OpenSceneAsset(const std::filesystem::path& path) {
    std::error_code error;
    if (!IsAuthoringCommandAllowed() || path.empty() || path.extension() != ".aescene" ||
        !std::filesystem::is_regular_file(path, error)) {
        return false;
    }
    const std::filesystem::path previous = m_activeScenePath;
    m_activeScenePath = path;
    if (LoadScene()) {
        SetViewportOrthographic(false);
        m_viewportOverlayState.view = ViewportView::User;
        return true;
    }
    m_activeScenePath = previous;
    return false;
}

void Editor::Shutdown() {
    StopBackgroundModelImportWorker();
    if (m_loadingManager != nullptr) {
        m_loadingManager->CancelAll();
    }
    if (m_state == EditorState::Shutdown || m_state == EditorState::Uninitialized) {
        return;
    }
    static_cast<void>(CommitComponentPropertyPreview());
    // An open entity is closed without saving (nothing here can ask), so the scene is back in
    // place for whatever runs after the editor.
    if (m_entityEditSession.has_value()) {
        static_cast<void>(CloseEntityEditor(false));
    }
    CloseRetargetWindow();
    CloseMontageEditor();

    // An interactive session keeps its editor preferences (panels, snapping, grid, Inspector folds,
    // favourites) without the author having to remember "Save Editor Preferences" first. Headless
    // runs - tests, tools - have no UI and leave the stored preferences alone.
    if (m_uiInitialized) {
        static_cast<void>(SaveSessionSettings());
    }
    static_cast<void>(SaveSharedShelves());
    // Project settings and the input map changed in this session belong to the project, whatever
    // ran the editor.
    static_cast<void>(SaveProjectSettings());
    static_cast<void>(SaveInputMap());

    if (m_playModeState != EditorPlayModeState::Edit) {
        if (!StopPlayMode() && m_simulationControl != nullptr) {
            static_cast<void>(m_simulationControl->SetSimulationExecutionMode(
                Core::SimulationExecutionMode::Running));
            static_cast<void>(m_simulationControl->SetTransientSimulationSessionActive(false));
            m_playModeSession.reset();
            m_playModeState = EditorPlayModeState::Edit;
        }
    }
    if (m_uiInitialized) {
        m_thumbnailGpuWorkQueue.clear();
        ClearTextureThumbnailCache();
        ClearMeshThumbnailCache();
        ClearMaterialThumbnailCache();
        ClearVfxThumbnailCache();
        CloseVfxEditor();
        m_meshThumbnailRenderer.Shutdown();
        m_materialThumbnailRenderer.Shutdown();
        m_uiAssets.Shutdown();
        if (m_levelShell != nullptr) {
            m_levelShell->Shutdown();
            m_levelShell.reset();
        }
        m_uiInitialized = false;
    }

    ClearSelection();
    ClearHistory();
    m_state = EditorState::Shutdown;
}


} // namespace AE::Editor
