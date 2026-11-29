// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_plugins_window.h"

#include "editor.h"
#include "prism/Menu.h"
#include "prism/Font.h"
#include "process_launcher.h"
#include "editor_host.h"
#include "editor_chrome.h"
#include "prism/Application.h"
#include "prism/Canvas.h"
#include "prism/Containers.h"
#include "prism/Icons.h"
#include "prism/Layouts.h"
#include "prism/Cards.h"
#include "prism/Controls.h"
#include "prism/TextInput.h"
#include "prism/Theme.h"
#include "prism/Views.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <filesystem>
#include <utility>
#include <set>

namespace AE::Editor {
namespace {

[[nodiscard]] std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

[[nodiscard]] const char* StatusText(const Plugins::PluginState state) {
    switch (state) {
        case Plugins::PluginState::Found: return "Found";
        case Plugins::PluginState::Loaded: return "Loaded";
        case Plugins::PluginState::Disabled: return "Switched off";
        case Plugins::PluginState::Failed: return "Failed";
        case Plugins::PluginState::NoLibrary: return "No library";
        case Plugins::PluginState::Unsupported: return "Other platform";
    }
    return "";
}

[[nodiscard]] std::string Join(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& part : parts) {
        out += (out.empty() ? "" : ", ") + part;
    }
    return out;
}

[[nodiscard]] std::string VersionOf(const Plugins::NativePluginVersion& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

[[nodiscard]] std::string FirstLine(const std::string& text, const std::size_t limit) {
    std::string line = text.substr(0U, text.find('\n'));
    if (line.size() > limit) {
        line = line.substr(0U, limit - 3U) + "...";
    }
    return line;
}

[[nodiscard]] PluginRow MakeRow(const Plugins::PluginInfo& info) {
    PluginRow row;
    row.id = info.id;
    row.name = info.displayName.empty() ? info.id : info.displayName;
    row.version = VersionOf(info.version);
    row.category = info.category.empty() ? std::string("Other") : info.category;
    row.source = info.source;
    row.summary = FirstLine(info.description, 110U);
    row.description = info.description;
    row.author = info.author;
    row.url = info.url;
    row.folder = info.directory.generic_string();
    row.status = StatusText(info.state);
    row.reason = info.reason;
    row.enabled = info.enabled;
    row.experimental = info.experimental;
    row.health = HealthOf(info);
    row.state = info.state;
    return row;
}

} // namespace

PluginHealth HealthOf(const Plugins::PluginInfo& info) noexcept {
    switch (info.state) {
        case Plugins::PluginState::Loaded:
            return info.enabled ? PluginHealth::Good : PluginHealth::Pending;
        case Plugins::PluginState::Disabled:
            return info.enabled ? PluginHealth::Pending : PluginHealth::Off;
        case Plugins::PluginState::Failed:
            return PluginHealth::Error;
        case Plugins::PluginState::NoLibrary:
            return PluginHealth::Warning;
        case Plugins::PluginState::Unsupported:
        case Plugins::PluginState::Found:
            return PluginHealth::Off;
    }
    return PluginHealth::Off;
}

std::vector<PluginTreeNode> PluginTree(const std::span<const Plugins::PluginInfo> plugins) {
    std::vector<PluginTreeNode> tree;
    tree.push_back(PluginTreeNode{"All plugins", PluginScope{}, plugins.size(), true});
    struct Source {
        const char* id;
        const char* label;
    };
    for (const Source& source : {Source{"project", "Project"}, Source{"engine", "Engine"}}) {
        std::map<std::string, std::size_t> categories;
        std::size_t total = 0U;
        for (const Plugins::PluginInfo& info : plugins) {
            if (info.source == source.id) {
                ++categories[info.category.empty() ? std::string("Other") : info.category];
                ++total;
            }
        }
        if (total == 0U) {
            continue;
        }
        tree.push_back(PluginTreeNode{source.label, PluginScope{source.id, {}}, total, true});
        for (const auto& [name, count] : categories) {
            tree.push_back(PluginTreeNode{name, PluginScope{source.id, name}, count, false});
        }
    }
    return tree;
}

std::vector<PluginRow> MakePluginRows(const std::span<const Plugins::PluginInfo> plugins, const std::string_view search,
                                      const PluginScope& scope, const PluginFilter filter, const PluginViewOptions& options) {
    std::vector<std::string> words;
    {
        std::istringstream stream{Lower(search)};
        std::string word;
        while (stream >> word) {
            words.push_back(word);
        }
    }
    std::vector<PluginRow> rows;
    for (const Plugins::PluginInfo& info : plugins) {
        if (!scope.source.empty() && info.source != scope.source) {
            continue;
        }
        if (!scope.category.empty() && (info.category.empty() ? std::string("Other") : info.category) != scope.category) {
            continue;
        }
        if ((!options.showExperimental && info.experimental) || (!options.showOtherPlatforms && info.state == Plugins::PluginState::Unsupported)) {
            continue;
        }
        const PluginHealth health = HealthOf(info);
        const bool needsAttention = health == PluginHealth::Error || health == PluginHealth::Warning;
        if ((filter == PluginFilter::Enabled && !info.enabled) || (filter == PluginFilter::Disabled && info.enabled) ||
            (filter == PluginFilter::NeedsAttention && !needsAttention)) {
            continue;
        }
        PluginRow row = MakeRow(info);
        const std::string haystack = Lower(row.name + " " + row.id + " " + info.description + " " + info.author + " " + row.category + " " +
                                           row.source + " " + row.status + " " + Join(info.capabilityIds));
        if (std::all_of(words.begin(), words.end(), [&](const std::string& word) { return haystack.find(word) != std::string::npos; })) {
            rows.push_back(std::move(row));
        }
    }
    // By name, as a plugin list reads best (and the same whatever order the folders were found in).
    std::stable_sort(rows.begin(), rows.end(), [](const PluginRow& a, const PluginRow& b) { return Lower(a.name) < Lower(b.name); });
    return rows;
}

std::vector<std::string> WrapText(const std::string_view text, const std::size_t columns) {
    std::vector<std::string> lines;
    const std::size_t width = std::max<std::size_t>(columns, 8U);
    std::size_t start = 0U;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string_view paragraph = text.substr(start, end - start);
        if (paragraph.empty()) {
            lines.emplace_back();
        }
        while (!paragraph.empty()) {
            if (paragraph.size() <= width) {
                lines.emplace_back(paragraph);
                break;
            }
            std::size_t cut = paragraph.rfind(' ', width);
            if (cut == std::string_view::npos || cut == 0U) {
                cut = width;
                lines.emplace_back(paragraph.substr(0U, cut));
                paragraph.remove_prefix(cut);
            } else {
                lines.emplace_back(paragraph.substr(0U, cut));
                paragraph.remove_prefix(cut + 1U);
            }
        }
        if (end == text.size()) {
            break;
        }
        start = end + 1U;
    }
    return lines;
}

std::string PluginSummary(const std::span<const Plugins::PluginInfo> plugins, const bool restartNeeded) {
    std::size_t loaded = 0U;
    std::size_t failed = 0U;
    for (const Plugins::PluginInfo& info : plugins) {
        loaded += info.state == Plugins::PluginState::Loaded ? 1U : 0U;
        failed += (info.state == Plugins::PluginState::Failed || info.state == Plugins::PluginState::NoLibrary) ? 1U : 0U;
    }
    std::string text = std::to_string(plugins.size()) + (plugins.size() == 1U ? " plugin, " : " plugins, ") + std::to_string(loaded) + " loaded";
    if (failed > 0U) {
        text += ", " + std::to_string(failed) + " not loaded";
    }
    if (restartNeeded) {
        text += "  -  restart the editor for the change to take effect";
    }
    return text;
}

PluginDetails MakePluginDetails(const Plugins::PluginManager& manager, const std::string_view id) {
    PluginDetails details;
    const Plugins::PluginInfo* info = manager.Find(id);
    if (info == nullptr) {
        return details;
    }
    details.found = true;
    details.row = MakeRow(*info);
    details.description = info->description;
    details.author = info->author;
    details.url = info->url;
    details.folder = info->directory.generic_string();
    details.platforms = info->platforms.empty() ? std::string("all") : Join(info->platforms);
    details.capabilities = info->capabilityIds;
    for (const Plugins::PluginDependency& dependency : info->dependencies) {
        const Plugins::PluginInfo* needed = manager.Find(dependency.id);
        std::string line = needed != nullptr && !needed->displayName.empty() ? needed->displayName : dependency.id;
        if (dependency.minimumVersion != Plugins::NativePluginVersion{}) {
            line += " " + VersionOf(dependency.minimumVersion) + " or newer";
        }
        line += needed == nullptr ? " - not installed" : std::string(" - ") + StatusText(needed->state);
        details.dependencies.push_back(std::move(line));
    }
    for (const std::string& dependent : manager.DependentsOf(id)) {
        const Plugins::PluginInfo* user = manager.Find(dependent);
        details.neededBy.push_back(user != nullptr && !user->displayName.empty() ? user->displayName : dependent);
    }
    return details;
}

PluginToggleAdvice AdviseToggle(const Plugins::PluginManager& manager, const std::string_view id, const bool enable) {
    PluginToggleAdvice advice;
    const Plugins::PluginInfo* info = manager.Find(id);
    if (info == nullptr) {
        return advice;
    }
    const auto nameOf = [&](const std::string& other) {
        const Plugins::PluginInfo* found = manager.Find(other);
        return found != nullptr && !found->displayName.empty() ? found->displayName : other;
    };
    const std::vector<std::string> plan = enable ? manager.PlanEnable(id) : manager.PlanDisable(id);
    for (const std::string& other : plan) {
        if (other != id) {
            advice.alsoChange.push_back(other);
        }
    }
    advice.experimentalWarning = enable && info->experimental;
    if (!advice.alsoChange.empty()) {
        std::string names;
        for (const std::string& other : advice.alsoChange) {
            names += (names.empty() ? "" : ", ") + nameOf(other);
        }
        advice.question = enable ? nameOf(std::string(id)) + " needs " + names + ". Switch on " + (advice.alsoChange.size() == 1U ? "it" : "them") + " too?"
                                 : names + (advice.alsoChange.size() == 1U ? " needs " : " need ") + nameOf(std::string(id)) +
                                       ". Switch " + (advice.alsoChange.size() == 1U ? "it" : "them") + " off too?";
    }
    if (advice.experimentalWarning) {
        advice.question += std::string(advice.question.empty() ? "" : "\n\n") + nameOf(std::string(id)) +
                           " is marked experimental by its author: it may be unfinished or change without notice. Switch it on anyway?";
    }
    return advice;
}

namespace {

/// Where a plugin stands, as the theme's own state colours (so the Light theme and JSON themes follow).
[[nodiscard]] prism::ThemeColor HealthRole(const PluginHealth health) {
    switch (health) {
        case PluginHealth::Good: return prism::ThemeColor(&prism::Theme::success);
        case PluginHealth::Off: return prism::ThemeColor(&prism::Theme::textDisabled);
        case PluginHealth::Pending: return prism::ThemeColor(&prism::Theme::info);
        case PluginHealth::Warning: return prism::ThemeColor(&prism::Theme::warning);
        case PluginHealth::Error: return prism::ThemeColor(&prism::Theme::error);
    }
    return prism::ThemeColor(&prism::Theme::textDisabled);
}

/// The same index for the same category every time: how a plugin's tile says what kind it is.
[[nodiscard]] std::size_t CategoryIndex(const std::string& category) {
    std::size_t hash = 1469598103U;
    for (const unsigned char c : category) {
        hash = (hash ^ c) * 16777619U;
    }
    return hash;
}

/// The tile of a card: a plug in the colour of the plugin's category (grey when it is off).
class PluginGlyph final : public prism::Widget {
public:
    PluginGlyph(std::string category, const bool dim) : m_category(std::move(category)), m_dim(dim) { setFixedSize(64.0F, 64.0F); }
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2{64.0F, 64.0F}); }
    bool hitSelf() const override { return false; }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        c.fillRoundRect(r, t.radius * 3.0F, t.field);
        c.strokeRoundRect(r, t.radius * 3.0F, t.borderSoft);
        const prism::Color tint = m_dim ? t.textDisabled : t.tint(CategoryIndex(m_category));
        const prism::Vec2 mid{r.x + 32.0F, r.y + 30.0F};
        c.fillRoundRect(prism::Rect{mid.x - 12.0F, mid.y - 2.0F, 24.0F, 20.0F}, 5.0F, tint);
        c.fillRoundRect(prism::Rect{mid.x - 8.0F, mid.y - 15.0F, 5.0F, 14.0F}, 2.0F, tint);
        c.fillRoundRect(prism::Rect{mid.x + 3.0F, mid.y - 15.0F, 5.0F, 14.0F}, 2.0F, tint);
        c.line(prism::Vec2{mid.x, mid.y + 18.0F}, prism::Vec2{mid.x, mid.y + 28.0F}, tint, 3.0F);
    }

private:
    std::string m_category;
    bool m_dim = false;
};

/// A coloured line of small text (a category, a status) that gets its colour from the theme at paint time.
[[nodiscard]] prism::Ref<prism::Label> SmallLine(std::string text, const prism::ThemeColor colour, const prism::HAlign align = prism::HAlign::Right) {
    auto label = prism::make<prism::Label>(std::move(text), prism::FontRole::Small);
    label->setColor(colour);
    label->setAlign(align);
    return label;
}

struct CardHandlers {
    std::function<void(const std::string&, bool)> toggle;
    std::function<void(const std::string&)> expand;
    std::function<void(const std::string&)> showFolder;
};

/// One plugin as a card made of PRISM parts: the switch, the tile, the name with its tags, the description, what can
/// be done with it, and on the right its version, author, category and status.
[[nodiscard]] prism::Ref<prism::Card> MakePluginCard(const PluginRow& row, const PluginDetails& details, const bool expanded,
                                                     const CardHandlers& handlers) {
    const bool unsupported = row.state == Plugins::PluginState::Unsupported;
    auto card = prism::make<prism::Card>();
    card->setPadding(prism::Margin(14.0F, 12.0F, 16.0F, 12.0F));
    card->setRail(HealthRole(row.health));
    card->setDimmed(row.health == PluginHealth::Off);
    card->setTooltip(row.reason.empty() ? row.status : row.status + ": " + row.reason);
    card->onActivate = [id = row.id, expand = handlers.expand] { expand(id); };

    auto content = prism::hbox(14.0F);

    auto toggle = prism::make<prism::CheckBox>("", row.enabled && !unsupported);
    toggle->setEnabled(!unsupported);
    toggle->setAccessName("Switch " + row.name + (row.enabled ? " off" : " on"));
    toggle->onChange = [id = row.id, on = !row.enabled, handler = handlers.toggle](bool) { handler(id, on); };
    toggle->slot.v = prism::VAlign::Top;
    toggle->slot.pad = prism::Margin(0.0F, 2.0F, 0.0F, 0.0F);
    content->add(toggle);

    auto glyph = prism::make<PluginGlyph>(row.category, unsupported || row.health == PluginHealth::Off);
    glyph->slot.v = prism::VAlign::Top;
    content->add(glyph);

    auto body = prism::vbox(4.0F);
    auto title = prism::hbox(8.0F);
    title->add(prism::make<prism::Label>(row.name, prism::FontRole::Semibold));
    if (row.experimental) {
        auto tag = prism::make<prism::Badge>("Experimental", prism::Badge::Tone::Warning);
        tag->slot.v = prism::VAlign::Center;
        title->add(tag);
    }
    body->add(title);
    auto description = prism::make<prism::TextBlock>(row.description.empty() ? std::string("No description.") : row.description,
                                                     prism::FontRole::Small, expanded ? 0U : 3U);
    if (row.description.empty()) {
        description->setColor(prism::ThemeColor(&prism::Theme::textDim));
    }
    body->add(description);
    if (!row.reason.empty()) {
        auto reason = prism::make<prism::TextBlock>(row.reason, prism::FontRole::Small, 3U);
        reason->setColor(HealthRole(row.health));
        body->add(reason);
    }
    auto links = prism::hbox(14.0F);
    auto detailsLink = prism::make<prism::LinkButton>(expanded ? "Hide details" : "Details");
    detailsLink->onClick = [id = row.id, expand = handlers.expand] { expand(id); };
    auto folderLink = prism::make<prism::LinkButton>("Show folder");
    folderLink->onClick = [folder = row.folder, show = handlers.showFolder] { show(folder); };
    links->add(detailsLink);
    links->add(folderLink);
    links->slot.pad = prism::Margin(0.0F, 4.0F, 0.0F, 0.0F);
    body->add(links);
    if (expanded) {
        std::vector<std::pair<std::string, std::string>> lines;
        lines.emplace_back("Id", row.id);
        lines.emplace_back("From", row.source + " - " + details.folder);
        lines.emplace_back("Platforms", details.platforms);
        if (!details.url.empty()) {
            lines.emplace_back("Home", details.url);
        }
        for (std::size_t i = 0U; i < details.capabilities.size(); ++i) {
            lines.emplace_back(i == 0U ? "Provides" : "", details.capabilities[i]);
        }
        for (std::size_t i = 0U; i < details.dependencies.size(); ++i) {
            lines.emplace_back(i == 0U ? "Needs" : "", details.dependencies[i]);
        }
        for (std::size_t i = 0U; i < details.neededBy.size(); ++i) {
            lines.emplace_back(i == 0U ? "Needed by" : "", details.neededBy[i]);
        }
        auto grid = prism::vbox(2.0F);
        for (const auto& [heading, value] : lines) {
            auto line = prism::hbox(8.0F);
            auto name = SmallLine(heading, prism::ThemeColor(&prism::Theme::textDim), prism::HAlign::Left);
            name->setFixedWidth(84.0F);
            line->add(name);
            line->add(prism::make<prism::TextBlock>(value, prism::FontRole::Small), prism::Slot{1.0F});
            grid->add(line);
        }
        grid->slot.pad = prism::Margin(0.0F, 8.0F, 0.0F, 0.0F);
        body->add(grid);
    }
    content->add(body, prism::Slot{1.0F});

    auto info = prism::vbox(2.0F);
    info->setFixedWidth(150.0F);
    info->add(SmallLine("Version " + row.version, prism::ThemeColor(&prism::Theme::text)));
    info->add(SmallLine(row.author.empty() ? row.source : row.author, prism::ThemeColor(&prism::Theme::textDim)));
    auto category = SmallLine(row.category, prism::ThemeColor(prism::theme().tint(CategoryIndex(row.category))));
    info->add(category);
    info->add(SmallLine(row.status, HealthRole(row.health)));
    info->slot.v = prism::VAlign::Top;
    content->add(info);

    card->setChild(content);
    return card;
}

} // namespace


/// What the window holds: the manager's list, what is selected and searched, and the widgets that show them.
struct EditorPluginsWindow::Impl {
    Impl(Editor& editorRef, Plugins::PluginManager& managerRef) : editor(editorRef), manager(managerRef) {}
    Editor& editor;
    Plugins::PluginManager& manager;
    std::string search;
    PluginScope scope;
    PluginFilter filter = PluginFilter::All;
    PluginViewOptions options;
    std::set<std::string> expanded;
    std::shared_ptr<prism::TextInput> searchBox;
    std::shared_ptr<prism::TreeView> tree;
    /// What each tree line selects, by the id of its node.
    std::map<int, PluginScope> treeScopes;
    std::shared_ptr<prism::Box> cards;
    std::shared_ptr<prism::Label> status;
    std::shared_ptr<prism::Label> notice;
    std::function<void()> requestClose;

    void RebuildAll() {
        RebuildTree();
        RebuildCards();
    }

    void RebuildTree() {
        if (!tree) {
            return;
        }
        tree->clear();
        treeScopes.clear();
        const std::vector<PluginTreeNode> nodes = PluginTree(manager.Plugins());
        int nextId = 1;
        int selectedId = 1;
        prism::TreeNode* section = nullptr;
        for (const PluginTreeNode& node : nodes) {
            const int id = nextId++;
            treeScopes[id] = node.scope;
            prism::TreeNode* parent = node.section && node.scope.source.empty() ? nullptr : (node.section ? nullptr : section);
            prism::TreeNode* made = tree->addNode(parent, node.label, node.section ? prism::Icon::Folder : prism::Icon::Layers, id);
            made->badge = std::to_string(node.count);
            made->toggles = false;
            if (node.section && !node.scope.source.empty()) {
                section = made;
            }
            if (node.scope == scope) {
                selectedId = id;
            }
        }
        tree->setSelection({selectedId});
        tree->refresh();
    }

    void RebuildCards() {
        if (!cards) {
            return;
        }
        cards->clearChildren();
        const std::vector<PluginRow> rows = MakePluginRows(manager.Plugins(), search, scope, filter, options);
        if (rows.empty()) {
            auto none = prism::make<prism::Label>(manager.Plugins().empty()
                                                      ? "No plugins yet. Use Add to start one, or put a folder with a plugin.json in the Plugins folder."
                                                      : "No plugin matches. Change the search, the category or the Settings filters.",
                                                  prism::FontRole::Regular);
            none->setColor(prism::ThemeColor(&prism::Theme::textDim));
            none->setPadding(prism::Margin(16.0F));
            cards->add(none);
        }
        CardHandlers handlers;
        handlers.toggle = [this](const std::string& id, const bool on) { Toggle(id, on); };
        handlers.expand = [this](const std::string& id) {
            if (expanded.count(id) != 0U) {
                expanded.erase(id);
            } else {
                expanded.insert(id);
            }
            RebuildCards();
        };
        handlers.showFolder = [](const std::string& folder) {
            if (!folder.empty()) {
                static_cast<void>(Platform::RevealInFileManager(std::filesystem::path(folder)));
            }
        };
        for (const PluginRow& row : rows) {
            const bool open = expanded.count(row.id) != 0U;
            auto card = MakePluginCard(row, open ? MakePluginDetails(manager, row.id) : PluginDetails{}, open, handlers);
            card->slot.pad = prism::Margin(0.0F, 0.0F, 0.0F, 6.0F);
            cards->add(card);
        }
        UpdateStatus();
        cards->relayout();
    }

    void UpdateStatus() {
        const bool restart = manager.RestartNeeded();
        if (status) {
            status->setText(PluginSummary(manager.Plugins(), false));
        }
        if (notice) {
            notice->setText(restart ? "Restart the editor for the change to take effect. Save your work first." : "");
            notice->setVisible(restart);
        }
    }

    /// Switches `id` on or off. A plugin that needs others, is needed by others or is marked experimental
    /// asks first; "yes" changes the others with it.
    void Toggle(const std::string& id, const bool enable) {
        const PluginToggleAdvice advice = AdviseToggle(manager, id, enable);
        const auto apply = [this, id, enable, advice] {
            for (const std::string& other : advice.alsoChange) {
                static_cast<void>(manager.SetEnabled(other, enable));
            }
            static_cast<void>(manager.SetEnabled(id, enable));
            static_cast<void>(manager.SaveSettings());
            RebuildAll();
        };
        if (advice.question.empty() || !prism::Application::exists()) {
            apply();
            return;
        }
        auto question = prism::make<prism::Label>(advice.question, prism::FontRole::Regular);
        prism::showDialog("Plugins", question,
                          {prism::DialogButton{"Cancel", false, [this] { RebuildCards(); }},
                           prism::DialogButton{advice.alsoChange.empty() ? "Switch on" : (enable ? "Switch all on" : "Switch all off"), true, apply}},
                          460.0F);
    }

    /// Add > New plugin: asks for a name and a category, makes the folder with its plugin.json and lists it.
    void NewPlugin() {
        const std::filesystem::path root = manager.SettingsFile().parent_path();
        if (root.empty() || !prism::Application::exists()) {
            return;
        }
        auto name = prism::make<prism::TextInput>("", "Name, for example My Tool");
        auto category = prism::make<prism::TextInput>("", "Category, for example Input");
        auto form = prism::vbox(8.0F);
        form->add(prism::make<prism::Label>("A new plugin is a folder in this project's Plugins folder, with a plugin.json to fill in.", prism::FontRole::Small));
        form->add(name);
        form->add(category);
        const auto create = [this, root, name, category] {
            const Plugins::PluginManager::CreateResult made = Plugins::PluginManager::CreateSkeleton(root, name->text(), category->text());
            if (!made.created) {
                prism::showDialog("New plugin", prism::make<prism::Label>(made.message, prism::FontRole::Regular),
                                  {prism::DialogButton{"Close", true, {}}}, 420.0F);
                return;
            }
            manager.DiscoverFolder(made.directory, "project", Plugins::PluginManager::CurrentPlatform());
            expanded.insert(made.id);
            RebuildAll();
        };
        prism::showDialog("New plugin", form, {prism::DialogButton{"Cancel", false, {}}, prism::DialogButton{"Create", true, create}}, 460.0F);
        prism::Application::get().setFocus(name.get());
    }
};

EditorPluginsWindow::EditorPluginsWindow(Editor& editor, EditorHost& host) : m_editor(editor), m_host(host) {}

EditorPluginsWindow::~EditorPluginsWindow() {
    if (m_window != 0 && m_host.IsReady()) {
        m_host.CloseWindow(m_window);
    }
}

bool EditorPluginsWindow::SaveScreenshot(const std::filesystem::path& path) {
    return m_window != 0 && m_host.IsReady() && m_host.SaveWindowScreenshot(m_window, path);
}

prism::Ref<prism::Widget> EditorPluginsWindow::Build() {
    Plugins::PluginManager* const manager = m_editor.GetActiveServices().TryGetPluginManager();
    m_impl = std::make_shared<Impl>(m_editor, *manager);
    Impl& impl = *m_impl;
    impl.requestClose = [this] {
        m_editor.m_showPluginsWindow = false;
        m_closePending = true;
    };

    auto tab = prism::make<DocumentTab>();
    tab->setName("Plugins");
    tab->setFallbackIcon(prism::Icon::Layers);

    // The toolbar: Add, the search, Settings.
    auto add = prism::make<prism::Button>("Add", prism::Icon::Plus, prism::ButtonStyle::Success);
    add->setTooltip("Start a new plugin in this project");
    add->onClick = [this, button = add.get()] {
        std::vector<prism::MenuItem> items;
        prism::MenuItem fresh = prism::MenuItem::Item("New plugin...", [this] { m_impl->NewPlugin(); }, "", prism::Icon::Plus);
        fresh.enabled = !m_impl->manager.SettingsFile().empty();
        items.push_back(std::move(fresh));
        prism::showMenu(std::move(items), button->rect(), prism::PopupPlacement::Below);
    };
    impl.searchBox = prism::make<prism::TextInput>("", "Search plugins by name, description, author or capability");
    impl.searchBox->onChanged = [this](const std::string& text) {
        m_impl->search = text;
        m_impl->RebuildCards();
    };
    auto settings = prism::make<prism::Button>("Settings", prism::Icon::Settings, prism::ButtonStyle::Toolbar);
    settings->onClick = [this, button = settings.get()] {
        Impl& state = *m_impl;
        std::vector<prism::MenuItem> items;
        items.push_back(prism::MenuItem::Check("Show experimental plugins", state.options.showExperimental, [this] {
            m_impl->options.showExperimental = !m_impl->options.showExperimental;
            m_impl->RebuildCards();
        }));
        items.push_back(prism::MenuItem::Check("Show plugins for other platforms", state.options.showOtherPlatforms, [this] {
            m_impl->options.showOtherPlatforms = !m_impl->options.showOtherPlatforms;
            m_impl->RebuildCards();
        }));
        items.push_back(prism::MenuItem::Sep());
        struct Entry {
            const char* label;
            PluginFilter filter;
        };
        for (const Entry& entry : {Entry{"All", PluginFilter::All}, Entry{"Only switched on", PluginFilter::Enabled},
                                   Entry{"Only switched off", PluginFilter::Disabled}, Entry{"Only those needing attention", PluginFilter::NeedsAttention}}) {
            items.push_back(prism::MenuItem::Check(entry.label, state.filter == entry.filter, [this, filter = entry.filter] {
                m_impl->filter = filter;
                m_impl->RebuildCards();
            }));
        }
        prism::showMenu(std::move(items), button->rect(), prism::PopupPlacement::Below);
    };
    auto toolbar = prism::hbox(8.0F);
    toolbar->setPadding(prism::Margin(8.0F, 6.0F, 8.0F, 6.0F));
    toolbar->add(add);
    toolbar->add(impl.searchBox, prism::Slot{1.0F});
    toolbar->add(settings);

    EditorHeaderDesc desc;
    desc.documentTab = tab;
    desc.toolbarRow = toolbar;
    desc.onClose = impl.requestClose;
    desc.menus.push_back({"File", [this] {
        std::vector<prism::MenuItem> items;
        prism::MenuItem fresh = prism::MenuItem::Item("New plugin...", [this] { m_impl->NewPlugin(); }, "", prism::Icon::Plus);
        fresh.enabled = !m_impl->manager.SettingsFile().empty();
        items.push_back(std::move(fresh));
        items.push_back(prism::MenuItem::Item("Show project plugins folder", [this] {
            const std::filesystem::path folder = m_impl->manager.SettingsFile().parent_path();
            if (!folder.empty()) {
                std::error_code error;
                std::filesystem::create_directories(folder, error);
                static_cast<void>(Platform::RevealInFileManager(folder));
            }
        }, "", prism::Icon::Folder));
        items.push_back(prism::MenuItem::Sep());
        items.push_back(prism::MenuItem::Item("Close", [this] { m_impl->requestClose(); }, "", prism::Icon::Close));
        return items;
    }});
    desc.menus.push_back({"View", [this] {
        Impl& state = *m_impl;
        std::vector<prism::MenuItem> items;
        items.push_back(prism::MenuItem::Check("Experimental plugins", state.options.showExperimental, [this] {
            m_impl->options.showExperimental = !m_impl->options.showExperimental;
            m_impl->RebuildCards();
        }));
        items.push_back(prism::MenuItem::Check("Plugins for other platforms", state.options.showOtherPlatforms, [this] {
            m_impl->options.showOtherPlatforms = !m_impl->options.showOtherPlatforms;
            m_impl->RebuildCards();
        }));
        items.push_back(prism::MenuItem::Sep());
        items.push_back(prism::MenuItem::Item("Expand all details", [this] {
            for (const Plugins::PluginInfo& info : m_impl->manager.Plugins()) {
                m_impl->expanded.insert(info.id);
            }
            m_impl->RebuildCards();
        }));
        items.push_back(prism::MenuItem::Item("Collapse all details", [this] {
            m_impl->expanded.clear();
            m_impl->RebuildCards();
        }));
        return items;
    }});
    desc.menus.push_back({"Help", [] {
        return std::vector<prism::MenuItem>{prism::MenuItem::Item("A plugin is a folder with a plugin.json and its library", {}).disabled()};
    }});

    // The body: the tree on the left, the cards on the right.
    impl.tree = prism::make<prism::TreeView>();
    impl.tree->onSelect = [this](const std::vector<prism::TreeNode*>& picked) {
        if (picked.empty() || !m_impl) {
            return;
        }
        const auto found = m_impl->treeScopes.find(picked.back()->id);
        if (found != m_impl->treeScopes.end() && !(found->second == m_impl->scope)) {
            m_impl->scope = found->second;
            m_impl->RebuildCards();
        }
    };
    impl.cards = prism::vbox(0.0F);
    impl.cards->setPadding(prism::Margin(prism::theme().pad));
    auto cardScroll = prism::make<prism::ScrollView>();
    cardScroll->setContent(impl.cards);
    auto body = prism::make<prism::Splitter>(prism::Orientation::Horizontal);
    body->add(Panel(impl.tree), prism::Splitter::Pane{250.0F, 160.0F, 420.0F, false});
    body->add(Panel(cardScroll), prism::Splitter::Pane{800.0F, 420.0F, 1e9F, true});

    impl.status = prism::make<prism::Label>("", prism::FontRole::Small);
    impl.status->setColor(prism::ThemeColor(&prism::Theme::textDim));
    impl.notice = prism::make<prism::Label>("", prism::FontRole::Small);
    impl.notice->setColor(prism::ThemeColor(&prism::Theme::warning));
    auto footerRow = prism::hbox(12.0F);
    footerRow->add(impl.status, prism::Slot{1.0F});
    footerRow->add(impl.notice);
    auto footer = prism::make<prism::Border>();
    footer->setBackground(&prism::Theme::statusBar);
    footer->setPadding(prism::Margin(prism::theme().pad, 3.0F));
    footer->setChild(footerRow);
    footer->setMinSize(0.0F, prism::theme().statusH);

    auto window = prism::vbox();
    window->add(BuildEditorHeader(std::move(desc)));
    window->add(body, prism::Slot{1.0F});
    window->add(footer);
    impl.RebuildAll();
    return window;
}

void EditorPluginsWindow::Frame() {
    bool& visible = m_editor.m_showPluginsWindow;
    if (m_window != 0 && m_host.WindowCloseRequested(m_window)) {
        m_host.ClearCloseRequest(m_window);
        visible = false;
    }
    if (m_window != 0 && (m_closePending || !visible)) {
        m_host.CloseWindow(m_window);
        m_window = 0;
        m_closePending = false;
        m_impl.reset();
        return;
    }
    m_closePending = false;
    if (!visible) {
        return;
    }
    if (m_editor.GetActiveServices().TryGetPluginManager() == nullptr) {
        visible = false;
        return;
    }
    const bool freshlyOpened = (m_window == 0);
    if (freshlyOpened) {
        m_window = m_host.OpenWindow(Build(), "Plugins", 1180, 760);
        if (m_window == 0) {
            visible = false;
            m_impl.reset();
            return;
        }
    }
    if (freshlyOpened || m_editor.m_pluginsFocusPending) {
        m_editor.m_pluginsFocusPending = false;
        m_host.FocusWindow(m_window);
    }
    m_host.RenderWindow(m_window, {});
}

void ShowPluginsWindow(Editor& editor) {
    editor.m_showPluginsWindow = true;
    editor.m_pluginsFocusPending = true;
}

} // namespace AE::Editor
