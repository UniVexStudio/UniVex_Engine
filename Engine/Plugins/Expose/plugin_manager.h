// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "native_plugin_host.h"
#include "plugin_registry.h"

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace AE::Plugins {

/// Where a plugin stands once the manager has looked at its folder.
enum class PluginState : std::uint8_t {
    /// Found, not loaded yet (before LoadAll).
    Found = 0,
    /// Its library is open and its initialize ran.
    Loaded,
    /// Switched off by the author: left alone, shown in the list.
    Disabled,
    /// Its manifest or library is wrong, or it refused to load: `reason` says why.
    Failed,
    /// Its manifest names no library for this platform.
    NoLibrary,
};

/// One plugin folder: what its `plugin.json` says and what became of it.
struct PluginInfo {
    /// "ae.touch-controls": the id the author switches it on and off by.
    std::string id;
    std::string displayName;
    std::string description;
    NativePluginVersion version;
    /// "engine" (the engine's Plugins folder) or "project" (the open project's).
    std::string source;
    /// The folder it was found in, and the library file for this platform (empty: none named).
    std::filesystem::path directory;
    std::filesystem::path library;
    /// What the library declared (known once it loaded).
    std::vector<std::string> capabilityIds;
    bool enabled = true;
    PluginState state = PluginState::Found;
    /// Why it is Failed (the exact message), or what a Disabled / NoLibrary state means.
    std::string reason;
};

/// Finds the plugins in the engine's and the project's `Plugins` folders, loads the ones that are
/// switched on, and keeps every outcome for the editor's Plugins window.
///
/// A plugin is a folder `Plugins/<name>/` holding `plugin.json`:
///   { "id": "ae.touch-controls", "displayName": "Touch Controls", "version": "1.0.0",
///     "description": "...", "libraries": { "linux": "libtouch.so", "windows": "touch.dll", "android": "libtouch.so" } }
/// and the shared library it names (a native plugin: the host's protocol 1). The library's own
/// descriptor must agree with the manifest's id.
///
/// Which plugins are switched off is the author's choice per project, kept as `{"disabled": [ids]}`
/// in a small file (ReadDisabledIds / WriteDisabledIds). A change is picked up at the next start:
/// the plugins are loaded once, when the engine starts.
/// Caller-synchronised, like the rest of the plugin module.
class PluginManager final {
public:
    PluginManager() noexcept;
    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    /// Looks through the subfolders of `root` (sorted by name) for `plugin.json`, adding what it finds.
    /// `source` is shown in the window ("engine" / "project"); `platform` picks the library from the
    /// manifest. A missing `root` is no plugins, not an error. A folder whose manifest is wrong is
    /// listed as Failed with the reason, so nothing is silently left out.
    void Discover(const std::filesystem::path& root, std::string_view source, std::string_view platform);

    /// The ids switched off. Applies to what is listed now and to what is discovered after.
    void SetDisabledIds(std::set<std::string> ids);
    [[nodiscard]] const std::set<std::string>& DisabledIds() const noexcept { return m_disabled; }

    /// Loads every plugin that is found, enabled and has a library for this platform. A failure is
    /// recorded on that plugin and does not stop the others.
    void LoadAll(const NativePluginCapabilityPolicy& policy = {});

    /// Where the switched-off list is kept (empty: nowhere, SaveSettings does nothing and says false).
    void SetSettingsFile(std::filesystem::path file) { m_settingsFile = std::move(file); }
    [[nodiscard]] const std::filesystem::path& SettingsFile() const noexcept { return m_settingsFile; }
    /// Writes the switched-off list to the settings file.
    [[nodiscard]] bool SaveSettings() const;

    /// Switches a plugin on or off in the list (false: no plugin has that id). Nothing is loaded or
    /// unloaded now - see RestartNeeded.
    bool SetEnabled(std::string_view id, bool enabled);
    /// True when what is switched on differs from what is loaded: a restart will change it.
    [[nodiscard]] bool RestartNeeded() const noexcept;

    [[nodiscard]] const std::vector<PluginInfo>& Plugins() const noexcept { return m_plugins; }
    [[nodiscard]] const PluginInfo* Find(std::string_view id) const noexcept;
    [[nodiscard]] std::size_t LoadedCount() const noexcept { return m_host.LoadedCount(); }
    [[nodiscard]] NativePluginRegistry& Registry() noexcept { return m_registry; }

    /// The platform name `plugin.json` uses for this build: "windows", "linux", "android" or "macos".
    [[nodiscard]] static std::string_view CurrentPlatform() noexcept;
    /// Reads and writes the switched-off list. A missing or unreadable file is an empty list.
    [[nodiscard]] static std::set<std::string> ReadDisabledIds(const std::filesystem::path& file);
    [[nodiscard]] static bool WriteDisabledIds(const std::filesystem::path& file, const std::set<std::string>& ids);

private:
    NativePluginRegistry m_registry;
    NativePluginHost m_host;
    std::vector<PluginInfo> m_plugins;
    std::set<std::string> m_disabled;
    std::filesystem::path m_settingsFile;
};

} // namespace AE::Plugins
