// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// GL/glew.h (pulled in via GlApi.h) must be included before anything that might transitively pull
// <GLFW/glfw3.h>, or GLFW's own bundled GL header conflicts with GLEW's - see GlApi.h's own
// comment. Nothing else in this file currently drags in GLFW, but this ordering is cheap
// insurance and matches every other translation unit in Engine/Editor/Viewport that mixes the two.
#include "ae/render/gl_api.h"
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "crash_reporter.h"
#include "engine_core.h"
#include "project_launcher.h"
#include "project_template.h"
#include "project_registry.h"
#include "project_list.h"
#include "engine_install.h"
#include "quaternion.h"
#include "scalar.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/Views.h"
#include "prism/Application.h"
#include "logging_macros.h"
#include "editor_bridge_stdio.h"
#include "editor.h"
#include "vector3.h"
#include "light_component.h"
#include "transform_component.h"
#include "name_component.h"
#include "i_entity_manager.h"
#include "editor_viewport_host.h"
#include "application_runtime.h"
#include "editor_main.h"
#include "editor_host.h"
#include "process_launcher.h"

namespace {

/// File name of the editor log. Without a project it is written to the working directory; with one
/// it moves under the project's log directory (see PrepareProjectEditor).
inline constexpr std::string_view kEditorLogFileName = "ae_editor.log";
/// Built-in shader sources packaged beside the editor executable.
inline constexpr std::string_view kShadersDirectoryName = "shaders";
/// The level the editor opens when neither --scene nor the project's startup scene names one,
/// relative to the content root.
inline constexpr std::string_view kDefaultViewportFolder = "Viewport";
inline constexpr std::string_view kDefaultViewportSceneFile = "Viewport.aescene";

[[nodiscard]] std::filesystem::path EditorExecutableDirectory(const char* const argv0) {
#if !defined(__ANDROID__)
    const std::filesystem::path self = AE::Platform::CurrentExecutablePath();
    if (!self.empty()) {
        return self.parent_path();
    }
#endif
    std::error_code error;
    const std::filesystem::path executable = std::filesystem::absolute(std::filesystem::path(argv0), error);
    return error ? std::filesystem::current_path(error) : executable.parent_path();
}
/// Where levels were saved before the Viewport asset existed, relative to the working directory.
inline constexpr std::string_view kLegacyEditorSceneFile = "editor_scene.aescene";
inline constexpr std::string_view kProjectOption = AE::Pack::kEditorProjectOption;
/// Accepts upgrading an older project to this engine without asking, for runs with no one to ask.
inline constexpr std::string_view kUpgradeProjectOption = "--upgrade-project";
/// Prints the engine version and exits; release tooling checks a build against its tag with it.
inline constexpr std::string_view kVersionOption = "--version";
/// Records opened projects in this registry file instead of the user's own, for isolated runs.
inline constexpr std::string_view kProjectRegistryOption = AE::Pack::kEditorProjectRegistryOption;
inline constexpr float kUpgradeDialogWidth = 520.0F;
inline constexpr float kUpgradeDialogLineSpacing = 6.0F;
/// Process exit code for a command line the editor cannot act on.
inline constexpr int kInvalidCommandLineExitCode = 2;
/// Process exit code for a project the editor cannot open.
inline constexpr int kProjectUnavailableExitCode = 1;

struct EditorLaunchOptions final {
    /// The `.aeproject` to author. Empty keeps the working-directory layout.
    std::filesystem::path projectFile;
    /// Registry that records the opened project; empty uses the current user's registry.
    std::filesystem::path projectRegistry;
    /// Upgrade an older project to this engine without the confirmation dialog.
    bool upgradeProject = false;
    bool uiScaleExplicit = false;
    bool printVersion = false;
    /// Set when the command line cannot be acted on; the editor reports it and exits.
    std::optional<std::string> error;
    /// Empty means the project's default Viewport: Content/Viewport/Viewport.aescene.
    std::filesystem::path scenePath;
    std::optional<int> frameLimit;
    std::optional<std::uint32_t> glMajor;
    std::optional<std::uint32_t> glMinor;
    bool headless = false;
    bool bridgeStdio = false;
    bool decorated = false;
    /// The PRISM editor shell instead of the previous UI backend.
    // The editor's UI is PRISM; "--prism-ui" is still accepted (it was the opt-in while both existed).
    bool prismUi = true;
    /// After the last frame (--frames), save the PRISM editor frame as PNG here.
    std::filesystem::path prismScreenshot;
    /// Automation aids for checking the Entity Editor (used with --frames): open this `.aeentity`
    /// once the editor is up, start its Simulate preview, and after the last frame save the Entity
    /// Editor window as PNG.
    std::filesystem::path openEntity;
    bool entitySimulate = false;
    std::filesystem::path entityScreenshot;
    std::filesystem::path openMaterialGraph;
    std::filesystem::path materialGraphScreenshot;
    /// Screenshot aid: put a folder, a sun, a camera and a box in the level and select the box, so the
    /// panels and the viewport gizmos have content.
    bool prismDemoObject = false;
    int prismDemoGrid = 0;
    bool prismDemoGizmos = false;
};

[[nodiscard]] bool ParseGlVersion(const std::string_view value, std::uint32_t& major,
                                     std::uint32_t& minor) {
    const std::size_t separator = value.find('.');
    if (separator == std::string_view::npos || separator == 0U || separator + 1U >= value.size()) {
        return false;
    }

    const std::string_view majorText = value.substr(0U, separator);
    const std::string_view minorText = value.substr(separator + 1U);
    const auto [majorEnd, majorError] =
        std::from_chars(majorText.data(), majorText.data() + majorText.size(), major);
    const auto [minorEnd, minorError] =
        std::from_chars(minorText.data(), minorText.data() + minorText.size(), minor);
    return majorError == std::errc{} && minorError == std::errc{} &&
           majorEnd == majorText.data() + majorText.size() && minorEnd == minorText.data() + minorText.size();
}

[[nodiscard]] EditorLaunchOptions ParseOptions(const int argc, char** argv) {
    EditorLaunchOptions options{};
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument{argv[index]};
        if (argument == "--headless") {
            options.headless = true;
            continue;
        }
        if (argument == "--bridge-stdio") {
            options.bridgeStdio = true;
            options.headless = true;
            continue;
        }
        if (argument == "--prism-ui") {
            options.prismUi = true;
            continue;
        }
        if (argument == "--prism-demo-object") {
            options.prismDemoObject = true;
            continue;
        }
        if (argument == "--prism-demo-gizmos") {
            options.prismDemoObject = true;
            options.prismDemoGizmos = true;
            continue;
        }
        if (argument == "--prism-demo-grid" && index + 1 < argc) {
            int side = 0;
            const std::string_view text{argv[index + 1]};
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), side);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || side < 1 || side > 64) {
                options.error = "--prism-demo-grid requires a layer count from 1 to 64";
                return options;
            }
            options.prismDemoGrid = side;
            options.prismDemoObject = true;
            ++index;
            continue;
        }
        if (argument == "--prism-screenshot" && index + 1 < argc) {
            options.prismScreenshot = argv[++index];
            continue;
        }
        if (argument == "--open-entity" && index + 1 < argc) {
            options.openEntity = argv[++index];
            continue;
        }
        if (argument == "--entity-simulate") {
            options.entitySimulate = true;
            continue;
        }
        if (argument == "--entity-screenshot" && index + 1 < argc) {
            options.entityScreenshot = argv[++index];
            continue;
        }
        if (argument == "--open-material-graph" && index + 1 < argc) {
            options.openMaterialGraph = argv[++index];
            continue;
        }
        if (argument == "--material-graph-screenshot" && index + 1 < argc) {
            options.materialGraphScreenshot = argv[++index];
            continue;
        }
        if (argument == "--decorated") {
            options.decorated = true;
            continue;
        }
        if (argument == kProjectOption) {
            if (!options.projectFile.empty()) {
                options.error = std::string(kProjectOption) + " may only be supplied once";
                return options;
            }
            if (index + 1 >= argc || std::string_view{argv[index + 1]}.starts_with("--")) {
                options.error = std::string(kProjectOption) + " requires a path to a .aeproject file";
                return options;
            }
            options.projectFile = argv[++index];
            continue;
        }
        if (argument == kProjectRegistryOption) {
            if (index + 1 >= argc || std::string_view{argv[index + 1]}.starts_with("--")) {
                options.error = std::string(kProjectRegistryOption) + " requires a registry file path";
                return options;
            }
            options.projectRegistry = argv[++index];
            continue;
        }
        if (argument == "--touch-preview") {
            // Touch-sized controls on a computer, to check the touch layout without a phone.
            AE::Editor::SetTouchPreview(true);
            continue;
        }
        if (argument == "--simulate-keyboard" && index + 1 < argc) {
            // A soft keyboard of this height (layout units) while a text field is focused.
            const std::string_view text{argv[++index]};
            float height = 0.0F;
            const auto [end, parseError] = std::from_chars(text.data(), text.data() + text.size(), height);
            if (parseError == std::errc{} && end == text.data() + text.size() && height > 0.0F) {
                AE::Editor::SetSimulatedKeyboardHeight(height);
            }
            continue;
        }
        if (argument == "--ui-scale" && index + 1 < argc) {
            const std::string_view text{argv[++index]};
            float zoom = 0.0F;
            const auto [end, parseError] = std::from_chars(text.data(), text.data() + text.size(), zoom);
            if (parseError == std::errc{} && end == text.data() + text.size() && zoom > 0.0F) {
                AE::Editor::SetUserInterfaceScale(zoom);
                options.uiScaleExplicit = true;
            }
            continue;
        }
        if (argument == kVersionOption) {
            options.printVersion = true;
            continue;
        }
        if (argument == kUpgradeProjectOption) {
            options.upgradeProject = true;
            continue;
        }
        if (argument == "--scene" && index + 1 < argc) {
            options.scenePath = argv[++index];
            continue;
        }
        if (argument == "--frames" && index + 1 < argc) {
            int frameLimit = 0;
            const std::string_view value{argv[++index]};
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), frameLimit);
            if (error == std::errc{} && end == value.data() + value.size() && frameLimit >= 0) {
                options.frameLimit = frameLimit;
            }
            continue;
        }
        if (argument == "--gl-version" && index + 1 < argc) {
            std::uint32_t major = 0;
            std::uint32_t minor = 0;
            if (ParseGlVersion(argv[++index], major, minor)) {
                options.glMajor = major;
                options.glMinor = minor;
            }
        }
    }
    if (options.upgradeProject && options.projectFile.empty() && !options.error.has_value()) {
        options.error = std::string(kUpgradeProjectOption) + " requires " + std::string(kProjectOption);
    }
    if (options.headless && !options.frameLimit.has_value()) {
        options.frameLimit = 1;
    }
    return options;
}

/// Asks whether to upgrade `project` to this engine. Upgrade records the acceptance; Close ends the
/// session without touching the project. Dismissing the dialog keeps the project open un-upgraded.
void ShowProjectUpgradeDialog(const AE::Pack::ProjectEditorSetup& project, bool& upgradeAccepted,
                                 bool& closeRequested) {
    const std::string projectVersion = AE::Pack::FormatProjectVersion(project.package.engineVersion);
    const std::string engineVersion = AE::Core::EngineCore::GetEngineVersion().ToString();
    auto body = prism::vbox(kUpgradeDialogLineSpacing);
    body->add(prism::make<prism::Label>("'" + project.package.displayName + "' was saved with engine " +
                                        projectVersion + "."));
    body->add(prism::make<prism::Label>("Upgrade it to engine " + engineVersion + "?"));
    body->add(prism::make<prism::Label>("Once upgraded, older engines may no longer open it."));
    prism::showDialog("Upgrade Project", body,
                      {{"Close", false, [&closeRequested] { closeRequested = true; }},
                       {"Upgrade", true, [&upgradeAccepted] { upgradeAccepted = true; }}},
                      kUpgradeDialogWidth);
}

/// Builds a new project's startup scene from the starter objects its template declared. Objects
/// of a kind the editor does not know are reported and skipped. True when every object was placed.
[[nodiscard]] bool PopulateStarterScene(AE::Editor::Editor& editor, AE::Scene::IEntityManager& entities,
                                           const AE::Pack::StarterScene& scene) {
    bool placedAll = true;
    for (const AE::Pack::StarterObject& object : scene.objects) {
        // New objects join the selected object; starter objects all sit at the level's top.
        editor.ClearSelection();
        const std::optional<AE::Editor::EditorEntityKind> kind = AE::Editor::ParseEditorEntityKind(object.kind);
        const AE::Scene::Entity entity =
            kind.has_value() ? editor.CreateDocumentEntity(*kind) : AE::Scene::kInvalidEntity;
        if (entity == AE::Scene::kInvalidEntity) {
            AE_WARNING("ae_editor: the starter object kind '{}' cannot be created", object.kind);
            placedAll = false;
            continue;
        }
        // A new entity is the selection, so the rename applies to it. A name that is already the
        // kind's default needs no rename.
        const bool keepsDefaultName = !entities.HasComponent<AE::Scene::NameComponent>(entity) ||
                                      entities.GetComponent<AE::Scene::NameComponent>(entity).name == object.name;
        if (!object.name.empty() && !keepsDefaultName && !editor.SetSelectedEntityName(object.name)) {
            AE_WARNING("ae_editor: the starter object name '{}' is not usable", object.name);
        }
        if (entities.HasComponent<AE::Scene::TransformComponent>(entity)) {
            auto& transform = entities.GetComponent<AE::Scene::TransformComponent>(entity);
            transform.localPosition = object.position;
            transform.localScale = object.scale;
            const AE::Math::Vector3 radians{AE::Math::DegToRad(object.rotationDegrees.x),
                                                AE::Math::DegToRad(object.rotationDegrees.y),
                                                AE::Math::DegToRad(object.rotationDegrees.z)};
            AE::Math::Quaternion rotation{};
            if (AE::Math::TryMakeEulerOrdered(radians, transform.eulerOrder, rotation)) {
                transform.localEulerRadians = radians;
                transform.localRotation = rotation;
            }
        }
    }
    editor.ClearSelection();
    return placedAll;
}

} // namespace

/// Starts the standalone AfterlightEngine Editor Foundation v1. `--project <file.aeproject>` opens that
/// project: its content root, settings, input map and asset database replace the working-directory
/// defaults, and its startup scene is the level opened when `--scene` is not given. A project saved
/// with a newer engine beyond the compatibility policy is refused; an older one asks before it is
/// upgraded, unless `--upgrade-project` accepts in advance (headless runs never ask). `--scene <path>` selects the `.aescene`
/// document. `--frames <n>` bounds a run for automation, while the normal windowed invocation runs
/// until the user closes the editor. `--gl-version <major.minor>` overrides the requested desktop
/// OpenGL version for an explicitly chosen platform capability (for example virtual-display CI).
/// `--headless` keeps the editor's non-visual lifecycle usable in CI and defaults to a single frame.
/// `--bridge-stdio` always implies headless mode and runs a framed JSON-RPC bridge server instead
/// of constructing native GLFW presentation for this process.
/// `--open-entity <file.aeentity>` opens that entity in the Entity Editor a short while after start-up,
/// `--entity-simulate` then starts its Simulate preview, and `--entity-screenshot <png>` saves the
/// Entity Editor window after the last frame; all three are meant for a bounded `--frames` run.
///
/// The editor drives EngineCore's lifecycle by hand (Init()/Load()/TickFrame()) rather than
/// through Run() — the one desktop entry point that does not automatically get Run()'s
/// built-in exception boundary (see EngineCore::Run()'s doc comment) — so this function
/// wraps that entire hand-driven lifecycle in its own boundary below, following the same shape:
/// log via AE_FATAL, still run Shutdown() if (and only if) the engine had reached
/// EngineState::Running by the time something threw, and return
/// EngineCore::kUnhandledExceptionExitCode instead of letting the exception unwind out of
/// main() into std::terminate().
int AE::App::RunEditor(const int argc, char** argv, const EditorPlatform& platform) {
    EditorLaunchOptions options = ParseOptions(argc, argv);
    if (options.error.has_value() || options.printVersion || options.headless || options.bridgeStdio) {
        AE::Platform::AttachParentConsoleForCli();
    }
    if (options.error.has_value()) {
        std::cerr << "ae_editor: " << *options.error << '\n';
        return kInvalidCommandLineExitCode;
    }
    if (options.printVersion) {
        std::cout << AE::Core::EngineCore::GetEngineVersion().ToString() << '\n';
        return 0;
    }

    const std::filesystem::path executableDirectory = EditorExecutableDirectory(argv[0]);
    AE::Core::EngineConfig config{};
    config.logFilePath = platform.logDirectory.empty() ? std::filesystem::path(kEditorLogFileName)
                                                       : platform.logDirectory / kEditorLogFileName;
    config.nativeWindowHandle = platform.nativeSurface;
    if (!platform.shaderDirectory.empty()) {
        config.shaderSourceRealDirectory = platform.shaderDirectory;
    } else {
        std::error_code shaderError;
        const std::filesystem::path bundledShaders = executableDirectory / kShadersDirectoryName;
        if (std::filesystem::is_directory(bundledShaders, shaderError)) {
            config.shaderSourceRealDirectory = bundledShaders;
        }
    }
    if (!platform.shaderCacheDirectory.empty()) {
        config.shaderCachePath = platform.shaderCacheDirectory;
    }
    // The engine's own plugins sit in a Plugins folder beside the editor.
    config.enginePluginsDirectory = executableDirectory / "Plugins";
#if defined(__ANDROID__)
    config.renderBackendPreference = AE::Core::RenderBackendPreference::OpenGL;
#endif
    config.enableConsoleLogging = !options.bridgeStdio;
    config.headless = options.headless;
    config.windowBorderless = !options.decorated;
    config.commandLineArgs = std::vector<std::string>(argv + 1, argv + argc);
    // The editor never needs more than the display shows: as many frames as the monitor refreshes
    // while one of its windows has focus (set once the window exists, below), 15 behind another
    // program's window (a minimised one draws nothing at all), so a laptop's GPU and fan are not
    // spent on a scene nobody is looking at. On Android, EGL VSync paces natively at 60/90/120 Hz.
#if defined(__ANDROID__)
    config.focusedFrameRateCap = 0U;
#else
    config.focusedFrameRateCap = 60U;
#endif
    config.unfocusedFrameRateCap = 15U;
    if (options.glMajor.has_value() && options.glMinor.has_value()) {
        config.windowGlVersionMajor = *options.glMajor;
        config.windowGlVersionMinor = *options.glMinor;
    }

    // A level named on the command line is opened as given; otherwise the editor chooses one and
    // makes sure it exists.
    const bool sceneNamedOnCommandLine = !options.scenePath.empty();
    std::optional<AE::Pack::ProjectEditorSetup> project;
    if (!options.projectFile.empty()) {
        AE::Pack::ProjectEditorSetupResult setupResult =
            AE::Pack::PrepareProjectEditor(options.projectFile, AE::Core::EngineCore::GetEngineVersion(),
                                               config);
        if (!setupResult.IsReady()) {
            std::cerr << "ae_editor: " << setupResult.message << '\n';
            return kProjectUnavailableExitCode;
        }
        project = std::move(setupResult.setup);
        if (options.scenePath.empty()) {
            options.scenePath = project->startupScene;
        }
    }

    if (options.prismUi && !options.headless) {
        // Interactive PRISM sessions detect external Content/ additions asynchronously in
        // Editor::TickExternalContentWatcher (focus regain + 2s off-thread metadata scan
        // with 300ms write-stability debounce), preventing synchronous SHA-256 hashing of large
        // externally pasted folders on the UI thread inside EngineCore::TickFrame().
        config.projectChangeWatchPollIntervalSeconds = 86400.0;
    }

    AE::Core::EngineCore engine(config);
    AE::Platform::CrashReporter crashReporter;
    try {
        engine.Init();
        if (!options.headless && !options.bridgeStdio) {
            const AE::Core::EngineConfig& effectiveConfig = engine.GetConfig();
            if (effectiveConfig.crashHandlerEnabled && !effectiveConfig.userDataDirectoryPath.empty()) {
                const std::filesystem::path dumpDir =
                    effectiveConfig.crashDumpDirectory.is_absolute()
                        ? effectiveConfig.crashDumpDirectory
                        : (effectiveConfig.userDataDirectoryPath / effectiveConfig.crashDumpDirectory);
                static_cast<void>(crashReporter.Install(dumpDir, "ae_editor"));
            }
        }
        if (!engine.Load()) {
            engine.Shutdown();
            return 1;
        }
        // Vsync paces the frames to the monitor (60, 120, 144 Hz ...); the cap sits a tenth above
        // its refresh, only as a guard for when vsync cannot block (a covered window), so it never
        // fights the display and adds no stutter of its own.
        if (GLFWmonitor* const monitor = glfwGetPrimaryMonitor()) {
            if (const GLFWvidmode* const mode = glfwGetVideoMode(monitor); mode != nullptr && mode->refreshRate >= 30) {
                const auto refresh = static_cast<std::uint32_t>(std::min(mode->refreshRate, 360));
                engine.SetFrameRateCaps(refresh + refresh / 10U, 15U);
            }
        }

        // The level is a Viewport asset in the Asset Table: Content/Viewport/Viewport.aescene
        // unless --scene or the project's startup scene names another. Outside a project, a level
        // saved at the old working-directory default moves there once.
        bool createDefaultViewport = false;
        if (options.scenePath.empty()) {
            options.scenePath = engine.GetServices().GetProjectFileIndex().GetSnapshot().contentRoot /
                                kDefaultViewportFolder / kDefaultViewportSceneFile;
        }
        if (!sceneNamedOnCommandLine) {
            std::error_code error;
            std::filesystem::create_directories(options.scenePath.parent_path(), error);
            if (!std::filesystem::exists(options.scenePath, error)) {
                const std::filesystem::path legacyScene{kLegacyEditorSceneFile};
                if (!project.has_value() && std::filesystem::exists(legacyScene, error)) {
                    std::filesystem::copy_file(legacyScene, options.scenePath, error);
                } else {
                    createDefaultViewport = true;
                }
            }
        }

        AE::Editor::Editor editor(engine.GetServices(), options.scenePath, 100U, &engine);
        if (project.has_value()) {
            editor.SetProjectFilePath(project->projectFile);
        }
        if (options.prismUi && !options.headless) {
            // PRISM's fonts / themes / locales ship next to the executable (AEBT copies them).
            std::error_code assetError;
            std::filesystem::path assetDir = executableDirectory / "prism_assets";
            if (!platform.prismAssetsDirectory.empty()) {
                assetDir = platform.prismAssetsDirectory;
            } else if (!std::filesystem::is_directory(assetDir, assetError)) {
                assetDir = "prism_assets";
            }
            editor.SetPrismUiEnabled(true, assetDir);
            if (platform.safeArea) {
                editor.SetSafeAreaCallback(platform.safeArea);
            }
        }
        if (!options.uiScaleExplicit) {
            if (const std::optional<std::filesystem::path> reg = AE::Pack::DefaultProjectRegistryFile(); reg.has_value()) {
                const AE::Pack::LauncherSettings launcherSettings =
                    AE::Pack::LoadLauncherSettings(reg->parent_path() / AE::Pack::kLauncherSettingsFileName);
                AE::Editor::SetUserInterfaceScale(launcherSettings.editorZoom);
            }
        }
        editor.Init();
        if (project.has_value() &&
            project->compatibility.verdict == AE::Pack::ProjectCompatibilityVerdict::NewerCompatible) {
            AE_WARNING("ae_editor: {}", project->compatibility.message);
        }

        std::optional<std::filesystem::path> registryFile;
        if (project.has_value()) {
            std::string registryError;
            registryFile = options.projectRegistry.empty() ? AE::Pack::DefaultProjectRegistryFile(&registryError)
                                                           : std::optional<std::filesystem::path>(options.projectRegistry);
            if (!registryFile.has_value()) {
                AE_WARNING("ae_editor: the recent-projects list is unavailable: {}", registryError);
            } else if (const AE::Pack::ProjectRegistryResult recorded =
                           AE::Pack::RecordProjectOpened(*registryFile, project->projectFile, project->package);
                       !recorded.IsApplied()) {
                AE_WARNING("ae_editor: could not record the project in the recent-projects list: {}",
                            recorded.message);
            }
        }

        bool upgradeAccepted = options.upgradeProject;
        bool upgradePersisted = false;
        bool closeRequested = false;
        const auto persistProjectUpgradeNow = [&]() {
            if (!project.has_value() || upgradePersisted ||
                !AE::Pack::ShouldRecordEngineVersion(project->compatibility.verdict, upgradeAccepted)) {
                return;
            }
            const AE::Core::Version engineVersion = AE::Core::EngineCore::GetEngineVersion();
            const AE::Platform::EditorProjectPackageResult recorded =
                AE::Pack::RecordProjectEngineVersion(project->projectFile, engineVersion);
            if (!recorded.IsAccepted()) {
                AE_WARNING("ae_editor: could not record the engine version in {}: {}",
                            project->projectFile.string(), recorded.message);
                return;
            }
            upgradePersisted = true;
            project->package.engineVersion = AE::Platform::EditorProjectVersion{
                engineVersion.major, engineVersion.minor, engineVersion.patch, engineVersion.build};
            // Keep the Hub's project registry in sync immediately so Hub shows "Ready" instead of stale "Upgrade".
            if (registryFile.has_value()) {
                static_cast<void>(
                    AE::Pack::RecordProjectOpened(*registryFile, project->projectFile, project->package));
            }
        };

        if (project.has_value() && project->compatibility.NeedsUpgradeConfirmation() && !upgradeAccepted &&
            editor.IsPrismUiActive()) {
            ShowProjectUpgradeDialog(*project, upgradeAccepted, closeRequested);
            engine.SetPostRenderCallback([&editor] { editor.RenderOverlay(); });
            int promptFrames = 0;
            while (!upgradeAccepted && !closeRequested && prism::Application::exists() &&
                   prism::Application::get().hasBlockingPopup() &&
                   !engine.GetServices().GetWindowManager().IsCloseRequested() &&
                   (!options.frameLimit.has_value() || promptFrames < *options.frameLimit)) {
                if (platform.beforeFrame && !platform.beforeFrame(engine)) {
                    closeRequested = true;
                    break;
                }
                engine.TickFrame();
                ++promptFrames;
            }
            engine.SetPostRenderCallback({});
            if (closeRequested || engine.GetServices().GetWindowManager().IsCloseRequested()) {
                editor.Shutdown();
                engine.Shutdown();
                return 0;
            }
        }
        persistProjectUpgradeNow();

        if (std::filesystem::exists(options.scenePath)) {
            static_cast<void>(editor.LoadScene());
        } else if (createDefaultViewport) {
            // A project created from a template begins with the objects the template listed.
            bool starterSceneBuilt = false;
            if (project.has_value()) {
                const AE::Pack::StarterSceneLoadResult starter =
                    AE::Pack::LoadProjectStarterScene(project->projectRoot);
                if (starter.code == AE::Pack::StarterSceneCode::Invalid) {
                    AE_WARNING("ae_editor: {}", starter.message);
                } else if (starter.code == AE::Pack::StarterSceneCode::Loaded) {
                    static_cast<void>(PopulateStarterScene(
                        editor, engine.GetServices().GetEntityManager(), starter.scene));
                    starterSceneBuilt = true;
                }
            }
            // The default Viewport asset exists from the start.
            if (editor.SaveScene() && starterSceneBuilt &&
                !AE::Pack::RemoveProjectStarterScene(project->projectRoot)) {
                AE_WARNING("ae_editor: could not remove the consumed starter scene from {}",
                            project->projectRoot.string());
            }
        }
        if (options.prismDemoObject) {
            static_cast<void>(editor.CreateDocumentSceneObject(AE::Scene::Objects::SceneObjectKind::Folder));
            const AE::Scene::Entity sun =
                editor.CreateDocumentSceneObject(AE::Scene::Objects::SceneObjectKind::DirectionalLight3D);
            const AE::Scene::Entity camera =
                editor.CreateDocumentSceneObject(AE::Scene::Objects::SceneObjectKind::Camera3D);
            if (options.prismDemoGizmos) {
                // The sun and the camera beside the box rather than inside it.
                AE::Scene::IEntityManager& placed = engine.GetServices().GetEntityManager();
                const auto place = [&placed](const AE::Scene::Entity entity, const AE::Math::Vector3 at) {
                    if (entity != AE::Scene::kInvalidEntity &&
                        placed.HasComponent<AE::Scene::TransformComponent>(entity)) {
                        placed.GetComponent<AE::Scene::TransformComponent>(entity).localPosition = at;
                    }
                };
                place(sun, AE::Math::Vector3{2.5F, 2.0F, 2.5F});
                place(camera, AE::Math::Vector3{-2.5F, 1.0F, 2.0F});
                // One of each object with a gizmo of its own, spread out along X.
                using Kind = AE::Scene::Objects::SceneObjectKind;
                const std::array<Kind, 7> kinds{Kind::Light3D, Kind::Decal3D, Kind::Marker3D,
                                                   Kind::SpawnPoint3D, Kind::RayCast3D, Kind::SpringArm3D,
                                                   Kind::NavMeshVolume3D};
                AE::Scene::IEntityManager& entities = engine.GetServices().GetEntityManager();
                float x = -6.0F;
                for (const Kind kind : kinds) {
                    const AE::Scene::Entity entity =
                        editor.CreateDocumentSceneObject(kind, editor.GetDocumentViewport());
                    if (entity != AE::Scene::kInvalidEntity &&
                        entities.HasComponent<AE::Scene::TransformComponent>(entity)) {
                        entities.GetComponent<AE::Scene::TransformComponent>(entity).localPosition =
                            AE::Math::Vector3{x, 1.0F, -3.0F};
                    }
                    // The light as a spot, so its cone shows.
                    if (kind == Kind::Light3D && entities.HasComponent<AE::Scene::LightComponent>(entity)) {
                        auto& light = entities.GetComponent<AE::Scene::LightComponent>(entity);
                        light.type = AE::Scene::LightType::Spot;
                        light.range = 4.0F;
                        light.spotAngleDegrees = 30.0F;
                    }
                    x += 2.0F;
                }
            }
            static_cast<void>(editor.CreateDocumentSceneObject(AE::Scene::Objects::SceneObjectKind::BoxMesh3D));
            if (options.prismDemoGrid > 0) {
                // A stack of large overlapping boxes at staggered depths. Many small boxes would
                // measure per-draw setup instead; this measures the thing a fill-rate change
                // changes - how much screen area every pass has to shade.
                AE::Scene::IEntityManager& entities = engine.GetServices().GetEntityManager();
                const int count = options.prismDemoGrid;
                for (int index = 0; index < count; ++index) {
                    const AE::Scene::Entity entity = editor.CreateDocumentSceneObject(
                        AE::Scene::Objects::SceneObjectKind::BoxMesh3D, editor.GetDocumentViewport());
                    if (entity == AE::Scene::kInvalidEntity ||
                        !entities.HasComponent<AE::Scene::TransformComponent>(entity)) {
                        continue;
                    }
                    auto& transform = entities.GetComponent<AE::Scene::TransformComponent>(entity);
                    const float stagger = static_cast<float>(index);
                    transform.localPosition = AE::Math::Vector3{
                        0.05F * static_cast<float>((index * 37) % 7) - 0.15F,
                        0.05F * static_cast<float>((index * 53) % 7) - 0.15F,
                        -0.35F * stagger};
                    transform.localScale = AE::Math::Vector3{5.0F, 5.0F, 5.0F};
                }
                // The per-object selection outline is editor overlay work that scales with the
                // grid and would sit on top of whatever the renderer does; leave it out of the
                // measurement.
                editor.ClearSelection();
            }
        }

        if (options.bridgeStdio) {
            AE::Asset::DataTableRegistry dataTableRegistry;
            AE::Editor::EditorBridge bridge(editor, &dataTableRegistry);
            AE::Editor::EditorBridgeStdioServer server(bridge);
            const int result = server.Serve(std::cin, std::cout, std::cerr);
            editor.Shutdown();
            engine.Shutdown();
            return result;
        }

        // EngineCore's own scene render stays a documented no-op (the editor doesn't own a
        // gameplay camera), so each editor window's 3D view comes from its dedicated viewport
        // owned by EditorViewportHost: level_viewport, camera_preview_viewport,
        // entity_viewport, widget_preview_viewport, retarget_viewport, montage_viewport, and
        // vfx_viewport. Only constructed in real windowed mode: it needs an actual current GL
        // context, which headless mode's NullRenderDevice never creates.
        std::unique_ptr<AE::App::Viewports::EditorViewportHost> viewportHost;
        editor.SetDocumentSceneFactory([&engine] { return engine.CreateDocumentScene(); });
        editor.SetDocumentSceneClosing([&viewportHost](const AE::Core::EngineServices& services) {
            if (viewportHost != nullptr) {
                viewportHost->ForgetServices(services);
            }
        });
        if (!options.headless) {
            viewportHost = std::make_unique<AE::App::Viewports::EditorViewportHost>(editor, engine);
            viewportHost->BindToEditor(editor);
        }
        engine.SetPostRenderCallback([&editor] { editor.RenderOverlay(); });

        // The Entity Editor is opened, and its simulation started, a fixed number of frames in so the
        // window and the first layout exist before either happens.
        constexpr int kOpenEntityFrame = 30;
        constexpr int kSimulateEntityFrame = kOpenEntityFrame + 30;
        int framesRun = 0;
        while (!closeRequested && !engine.GetServices().GetWindowManager().IsCloseRequested() &&
               (!options.frameLimit.has_value() || framesRun < *options.frameLimit)) {
            if (platform.beforeFrame && !platform.beforeFrame(engine)) {
                break;
            }
            if (framesRun == kOpenEntityFrame && !options.openEntity.empty() &&
                !editor.OpenEntityEditor(options.openEntity)) {
                std::fprintf(stderr, "ae_editor: could not open the entity \"%s\"\n",
                             options.openEntity.string().c_str());
            }
            if (framesRun == kOpenEntityFrame && !options.openMaterialGraph.empty() &&
                !editor.OpenMaterialGraphEditor(options.openMaterialGraph)) {
                std::fprintf(stderr, "ae_editor: could not open the material graph \"%s\"\n",
                             options.openMaterialGraph.string().c_str());
            }
            if (framesRun == kSimulateEntityFrame && options.entitySimulate && !editor.PlayEntitySimulation()) {
                std::fprintf(stderr, "ae_editor: could not start the entity simulation\n");
            }
            editor.Tick();
            engine.TickFrame();
            ++framesRun;
        }

        if (!options.prismScreenshot.empty() && !editor.SavePrismScreenshot(options.prismScreenshot)) {
            std::fprintf(stderr, "ae_editor: could not save the PRISM screenshot\n");
        }
        if (!options.entityScreenshot.empty() && !editor.SaveEntityEditorScreenshot(options.entityScreenshot)) {
            std::fprintf(stderr, "ae_editor: could not save the Entity Editor screenshot\n");
        }
        if (!options.materialGraphScreenshot.empty() && !editor.SaveMaterialGraphScreenshot(options.materialGraphScreenshot)) {
            std::fprintf(stderr, "ae_editor: could not save the Material Graph Editor screenshot\n");
        }
        engine.SetPostRenderCallback({});
        if (viewportHost != nullptr) {
            viewportHost->UnbindFromEditor(editor);
        }
        // Destroyed here, before engine.Shutdown() tears down the window/GL context below - its
        // destructor deletes real GL objects (framebuffers/textures) that must still be valid.
        viewportHost.reset();
        editor.Shutdown();
        persistProjectUpgradeNow();
        engine.Shutdown();
        return 0;
    } catch (const std::exception& exception) {
        AE_FATAL("ae_editor_app: unhandled exception escaped the editor lifecycle - shutting down: {}",
                   exception.what());
    } catch (...) {
        AE_FATAL("ae_editor_app: unhandled non-std::exception escaped the editor lifecycle - shutting down");
    }

    // Reached only via one of the catches above. Only safe to call Shutdown() if the engine had
    // actually reached Running - see EngineCore::Run()'s doc comment for why an exception
    // during Init() itself must not force a Shutdown() call. `editor` (and any object declared
    // inside the try block above) is already out of scope here, having been destroyed normally
    // during stack unwinding.
    if (engine.GetState() == AE::Core::EngineState::Running) {
        try {
            engine.Shutdown();
        } catch (const std::exception& exception) {
            AE_FATAL("ae_editor_app: engine.Shutdown() itself threw while recovering from the exception "
                       "above: {}",
                       exception.what());
        } catch (...) {
            AE_FATAL("ae_editor_app: engine.Shutdown() itself threw a non-std::exception while recovering "
                       "from the exception above");
        }
    }
    return AE::Core::EngineCore::kUnhandledExceptionExitCode;
}

#if !defined(__ANDROID__)
int main(const int argc, char** argv) {
    return AE::App::RunEditor(argc, argv, {});
}
#endif
