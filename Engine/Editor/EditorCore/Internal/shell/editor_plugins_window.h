// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "plugin_manager.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::Editor {

class Editor;

/// One line of the Plugins window, as text: nothing in it needs the plugin manager to read.
struct PluginRow {
    std::string id;
    std::string name;
    std::string version;
    /// "engine" or "project".
    std::string source;
    /// "ui.widget, input.touch" (empty: none declared yet).
    std::string capabilities;
    /// "Loaded", "Switched off", "Failed", "No library for this platform", "Found".
    std::string status;
    /// What went wrong, or what the state means.
    std::string reason;
    std::string description;
    bool enabled = true;
    Plugins::PluginState state = Plugins::PluginState::Found;
};

/// The rows to show for `plugins` and a search: every row for an empty search, otherwise those
/// containing every word of it (any case) in the name, id, source, status or capabilities.
[[nodiscard]] std::vector<PluginRow> MakePluginRows(std::span<const Plugins::PluginInfo> plugins, std::string_view search);

/// "3 plugins, 2 loaded, 1 failed", with a note that a restart is needed when it is.
[[nodiscard]] std::string PluginSummary(std::span<const Plugins::PluginInfo> plugins, bool restartNeeded);

/// The Plugins window (Window > Plugins): the plugins the engine found, with their state, and a
/// switch to turn each on or off for the project (taking effect at the next start).
void ShowPluginsWindow(Editor& editor);

} // namespace AE::Editor
