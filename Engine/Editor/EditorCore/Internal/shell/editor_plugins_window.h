// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "plugin_manager.h"
#include "prism/Widget.h"

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::Editor {

class Editor;
class EditorHost;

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
    /// The whole description.
    std::string description;
    std::string author;
    std::string url;
    std::string folder;
    /// The picture file the manifest names (empty: none).
    std::string icon;
    /// "Loaded", "Switched off", "Failed", "No library for this platform", "For other platforms", "Found".
    std::string status;
    std::string reason;
    bool enabled = true;
    bool experimental = false;
    PluginHealth health = PluginHealth::Off;
    Plugins::PluginState state = Plugins::PluginState::Found;
};

/// Which plugins the left tree selects: everything, one source ("project" / "engine"), or one category of a source.
struct PluginScope {
    /// Empty: any source.
    std::string source;
    /// Empty: any category.
    std::string category;
    [[nodiscard]] bool operator==(const PluginScope&) const = default;
};

/// One line of the left tree: "All plugins", a source ("Project", "Engine"), or a category under a source.
struct PluginTreeNode {
    std::string label;
    PluginScope scope;
    std::size_t count = 0U;
    /// A source line (collapsible, holds its categories), not a category.
    bool section = false;
};

/// The tree: All plugins, then each source that has plugins (Project, Engine), each followed by its
/// categories alphabetically, with how many plugins each holds (across everything, whatever the search says).
[[nodiscard]] std::vector<PluginTreeNode> PluginTree(std::span<const Plugins::PluginInfo> plugins);

/// What the Settings menu switches.
struct PluginViewOptions {
    /// Plugins marked experimental by their author.
    bool showExperimental = true;
    /// Plugins whose manifest is for other platforms.
    bool showOtherPlatforms = true;
};

/// The rows to show: those in `scope` that pass `filter` and the view options and contain every word of
/// `search` (any case) in the name, id, description, author, category, source, status or capabilities,
/// by name.
[[nodiscard]] std::vector<PluginRow> MakePluginRows(std::span<const Plugins::PluginInfo> plugins, std::string_view search,
                                                    const PluginScope& scope = {}, PluginFilter filter = PluginFilter::All,
                                                    const PluginViewOptions& options = {});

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

/// Asks for the Plugins window to be shown (Window > Plugins): the editor's shell opens it on its next frame.
void ShowPluginsWindow(Editor& editor);

/// The Plugins window, in an OS window of its own with the editor's header and menus:
///
///   [logo] [File View Tools Help | drag strip | - [] x]
///   [      ] [Plugins tab]
///   [ + Add | Search plugins ...................... | Settings ]
///   [ tree: All plugins / Project / Engine, each with its categories and counts | cards, one per plugin ]
///
/// Each card has the plugin's switch, its health (a coloured rail and status), name, an Experimental tag
/// when its author marked it, the description, its version and author, and what to do with it: show its
/// details or its folder. A change is saved at once and takes effect at the next start.
class EditorPluginsWindow final {
public:
    EditorPluginsWindow(Editor& editor, EditorHost& host);
    ~EditorPluginsWindow();
    EditorPluginsWindow(const EditorPluginsWindow&) = delete;
    EditorPluginsWindow& operator=(const EditorPluginsWindow&) = delete;

    /// Opens, refreshes and closes the window as the editor's `show` flag says; once a frame.
    void Frame();
    [[nodiscard]] int WindowId() const noexcept { return m_window; }
    bool SaveScreenshot(const std::filesystem::path& path);

private:
    struct Impl;
    [[nodiscard]] prism::Ref<prism::Widget> Build();

    Editor& m_editor;
    EditorHost& m_host;
    int m_window = 0;
    bool m_closePending = false;
    std::shared_ptr<Impl> m_impl;
};

} // namespace AE::Editor
