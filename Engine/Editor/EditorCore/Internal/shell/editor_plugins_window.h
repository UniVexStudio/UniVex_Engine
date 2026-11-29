// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "plugin_manager.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::Editor {

class Editor;

/// How a plugin is doing, for its dot in the list.
enum class PluginHealth {
    /// Loaded and on.
    Good,
    /// Switched off (or for another platform): nothing wrong.
    Off,
    /// A change is waiting for a restart: it is on but not loaded, or loaded but now off.
    Pending,
    /// Not loaded for a reason the author can fix: no library for this platform.
    Warning,
    /// Failed to load: a broken manifest or library, a missing dependency.
    Error,
};

/// What the list shows.
enum class PluginFilter { All, Enabled, Disabled, NeedsAttention };

/// One line of the list, as text: nothing in it needs the plugin manager to read.
struct PluginRow {
    std::string id;
    std::string name;
    std::string version;
    std::string category;
    /// "engine" or "project".
    std::string source;
    /// One line of the description (the first, cut to fit).
    std::string summary;
    /// "Loaded", "Switched off", "Failed", "No library for this platform", "For other platforms", "Found".
    std::string status;
    std::string reason;
    bool enabled = true;
    bool experimental = false;
    PluginHealth health = PluginHealth::Off;
    Plugins::PluginState state = Plugins::PluginState::Found;
};

/// A category and how many plugins it holds (across everything, whatever the search says).
struct PluginCategoryCount {
    std::string name;
    std::size_t count = 0U;
};

/// The categories of `plugins`, alphabetical.
[[nodiscard]] std::vector<PluginCategoryCount> PluginCategories(std::span<const Plugins::PluginInfo> plugins);

/// The rows to show: those in `category` (empty: any) that pass `filter` and contain every word of
/// `search` (any case) in the name, id, description, author, category, source, status or capabilities.
[[nodiscard]] std::vector<PluginRow> MakePluginRows(std::span<const Plugins::PluginInfo> plugins, std::string_view search,
                                                    std::string_view category = {}, PluginFilter filter = PluginFilter::All);

[[nodiscard]] PluginHealth HealthOf(const Plugins::PluginInfo& info) noexcept;

/// `text` broken into lines of at most `columns` characters, at spaces where it can (a word longer than a
/// line is cut), and at the newlines it already has: what the details pane shows where PRISM's labels do not wrap.
[[nodiscard]] std::vector<std::string> WrapText(std::string_view text, std::size_t columns);

/// "3 plugins, 2 loaded, 1 not loaded", with a note that a restart is needed when it is.
[[nodiscard]] std::string PluginSummary(std::span<const Plugins::PluginInfo> plugins, bool restartNeeded);

/// What the details pane shows for one plugin.
struct PluginDetails {
    bool found = false;
    PluginRow row;
    std::string description;
    std::string author;
    std::string url;
    std::string folder;
    std::string platforms;
    std::vector<std::string> capabilities;
    /// "Input Core 1.0.0 or newer - loaded", "Missing Plugin - not installed" ...
    std::vector<std::string> dependencies;
    /// The names of the plugins that need this one.
    std::vector<std::string> neededBy;
};

[[nodiscard]] PluginDetails MakePluginDetails(const Plugins::PluginManager& manager, std::string_view id);

/// What switching a plugin on or off drags along, and what to warn about, before it is done.
struct PluginToggleAdvice {
    /// The plugins that change with it (not counting itself), the order to change them in.
    std::vector<std::string> alsoChange;
    /// True when the plugin is marked experimental and is being switched on.
    bool experimentalWarning = false;
    /// What to ask the author, or empty when nothing needs asking.
    std::string question;
};

[[nodiscard]] PluginToggleAdvice AdviseToggle(const Plugins::PluginManager& manager, std::string_view id, bool enable);

/// The Plugins window (Window > Plugins): the categories on the left, the plugins in the middle with
/// their state, and the selected one's details on the right. A switch turns each on or off for the
/// project; the change takes effect at the next start.
void ShowPluginsWindow(Editor& editor);

} // namespace AE::Editor
