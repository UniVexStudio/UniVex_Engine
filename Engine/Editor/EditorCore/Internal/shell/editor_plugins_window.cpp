// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_plugins_window.h"

#include "editor.h"
#include "prism/Menu.h"
#include "prism/Font.h"
#include "process_launcher.h"
#include "editor_host.h"
#include "editor_chrome.h"
#include "editor_image_file.h"
#include "editor_square_thumbnail.h"
#include "prism/Application.h"
#include "prism/Canvas.h"
#include "prism/Containers.h"
#include "prism/Icons.h"
#include "prism/Layouts.h"
#include "prism/Adaptive.h"
#include "prism/Cards.h"
#include "prism/Controls.h"
#include "prism/TextInput.h"
#include "prism/Theme.h"
#include "prism/Views.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <set>
#include <vector>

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
    row.icon = info.icon.generic_string();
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

/// The side of a plugin's picture, in layout units. Every card has the same square, in every layout.
constexpr float kThumbnailSide = 72.0F;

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

/// A large letter for the tile of a plugin with no picture; made once at the size it is drawn.
[[nodiscard]] const prism::Font& InitialFont() {
    static std::shared_ptr<prism::Font> font;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const prism::Theme& t = prism::theme();
        auto made = std::make_shared<prism::Font>(t.fontDir + "/fonts/Inter-SemiBold.otf", 30);
        if (made->ok()) {
            font = std::move(made);
        }
    }
    return font ? *font : *prism::theme().semibold;
}

/// The square a plugin shows: its picture centre-cropped (never stretched) and rounded, at the size the screen
/// really draws it (so one picture pixel is one screen pixel), or, with no picture, a quiet tile with its first
/// letter. The picture is made once per size, not on every paint.
class PluginThumbnail final : public prism::Widget {
public:
    PluginThumbnail(std::shared_ptr<const ImageArgb> picture, std::string name, const bool dim)
        : m_picture(std::move(picture)), m_name(std::move(name)), m_dim(dim) {
        setFixedSize(kThumbnailSide, kThumbnailSide);
    }
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2{kThumbnailSide, kThumbnailSide}); }
    bool hitSelf() const override { return false; }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        const float radius = t.radiusCard;
        if (m_picture != nullptr && m_picture->Valid()) {
            const float scale = prism::Application::exists() ? std::max(0.5F, prism::Application::get().platform().dpiScale()) : 1.0F;
            const int side = std::max(1, static_cast<int>(std::lround(r.w * scale)));
            if (side != m_madeSide) {
                m_made = MakeSquareThumbnail(*m_picture, side, radius * scale, t.frame.argb());
                m_madeSide = side;
            }
            if (m_made.Valid()) {
                c.blitBlend(m_made.pixels.data(), m_made.width, m_made.height, m_made.width, r);
            }
        } else {
            c.fillRoundRect(r, radius, t.field);
            c.strokeRoundRect(r, radius, t.frame, 1);
            std::string letter = m_name.empty() ? std::string("?") : m_name.substr(0U, 1U);
            for (char& ch : letter) {
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            }
            c.textIn(InitialFont(), r, letter, t.textDim, prism::HAlign::Center, false);
        }
        if (m_dim) {
            c.fillRoundRect(r, radius, t.card.withAlpha(140));
        }
    }

private:
    std::shared_ptr<const ImageArgb> m_picture;
    std::string m_name;
    bool m_dim = false;
    ImageArgb m_made;
    int m_madeSide = 0;
};

[[nodiscard]] prism::Ref<prism::Label> SmallLine(std::string text, const prism::ThemeColor colour, const prism::HAlign align = prism::HAlign::Left) {
    auto label = prism::make<prism::Label>(std::move(text), prism::FontRole::Small);
    label->setColor(colour);
    label->setAlign(align);
    return label;
}

/// A slot that keeps its child at the top / middle of its row (Box::add replaces a child's own slot, so these are given
/// to add, not set on the child first).
[[nodiscard]] prism::Slot TopSlot(const prism::Margin pad = {}) {
    return prism::Slot{0.0F, pad, prism::HAlign::Left, prism::VAlign::Top};
}
[[nodiscard]] prism::Slot MiddleSlot() {
    return prism::Slot{0.0F, {}, prism::HAlign::Left, prism::VAlign::Center};
}

struct CardHandlers {
    std::function<void(const std::string&, bool)> toggle;
    std::function<void(const std::string&)> expand;
    std::function<void(const std::string&)> showFolder;
};

/// One plugin as a card made of PRISM parts: the switch, the square picture, the name with its version and tag,
/// the description, who made it and what it is for, what can be done with it, and how it is doing. No outline and
/// no stripe: the card is a step lighter than the list, and the state is words next to a dot.
/// `compact` puts the state under the text instead of beside it, for a narrow list.
[[nodiscard]] prism::Ref<prism::Card> MakePluginCard(const PluginRow& row, const PluginDetails& details, const bool expanded,
                                                     const bool compact, std::shared_ptr<const ImageArgb> picture,
                                                     const CardHandlers& handlers) {
    const prism::Theme& t = prism::theme();
    const bool unsupported = row.state == Plugins::PluginState::Unsupported;
    auto card = prism::make<prism::Card>();
    card->setPadding(prism::Margin(t.space4, t.space4, t.space5, t.space4));
    card->setTooltip(row.reason.empty() ? row.status : row.status + ": " + row.reason);
    card->onActivate = [id = row.id, expand = handlers.expand] { expand(id); };

    auto content = prism::hbox(t.space4);

    auto toggle = prism::make<prism::CheckBox>("", row.enabled && !unsupported);
    toggle->setEnabled(!unsupported);
    toggle->setAccessName("Switch " + row.name + (row.enabled ? " off" : " on"));
    toggle->onChange = [id = row.id, on = !row.enabled, handler = handlers.toggle](bool) { handler(id, on); };
    content->add(toggle, TopSlot(prism::Margin(0.0F, 2.0F, 0.0F, 0.0F)));

    auto thumbnail = prism::make<PluginThumbnail>(std::move(picture), row.name, unsupported || row.health == PluginHealth::Off);
    content->add(thumbnail, TopSlot());

    // How it is doing: a dot and the words.
    const auto makeStatus = [&] {
        auto status = prism::hbox(t.space2 + 2.0F);
        auto dot = prism::make<prism::StatusDot>(HealthRole(row.health));
        status->add(dot, MiddleSlot());
        status->add(SmallLine(row.status, prism::ThemeColor(&prism::Theme::text)), MiddleSlot());
        return status;
    };

    auto body = prism::vbox(t.space2);
    auto title = prism::hbox(t.space3);
    title->add(prism::make<prism::Label>(row.name, prism::FontRole::Semibold));
    auto version = SmallLine(row.version, prism::ThemeColor(&prism::Theme::textDim));
    title->add(version, MiddleSlot());
    if (row.experimental) {
        auto tag = prism::make<prism::Badge>("Experimental", prism::Badge::Tone::Warning);
        title->add(tag, MiddleSlot());
    }
    body->add(title);
    auto description = prism::make<prism::TextBlock>(row.description.empty() ? std::string("No description.") : row.description,
                                                     prism::FontRole::Small, expanded ? 0U : 2U);
    if (row.description.empty()) {
        description->setColor(prism::ThemeColor(&prism::Theme::textDim));
    }
    body->add(description);
    if (!row.reason.empty()) {
        auto reason = prism::make<prism::TextBlock>(row.reason, prism::FontRole::Small, expanded ? 0U : 3U);
        reason->setColor(HealthRole(row.health));
        body->add(reason);
    }
    // Who made it and what it is for.
    auto meta = prism::hbox(t.space4);
    meta->add(SmallLine(row.author.empty() ? row.source : row.author, prism::ThemeColor(&prism::Theme::textDim)));
    meta->add(SmallLine(row.category, prism::ThemeColor(&prism::Theme::textDim)));
    if (compact) {
        meta->add(makeStatus());
    }
    body->add(meta, prism::Slot{0.0F, prism::Margin(0.0F, 2.0F, 0.0F, 0.0F)});
    auto links = prism::hbox(t.space4);
    auto detailsLink = prism::make<prism::LinkButton>(expanded ? "Hide details" : "Details");
    detailsLink->onClick = [id = row.id, expand = handlers.expand] { expand(id); };
    auto folderLink = prism::make<prism::LinkButton>("Show folder");
    folderLink->onClick = [folder = row.folder, show = handlers.showFolder] { show(folder); };
    links->add(detailsLink);
    links->add(folderLink);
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
        auto grid = prism::vbox(t.space1);
        for (const auto& [heading, value] : lines) {
            auto line = prism::hbox(t.space3);
            auto name = SmallLine(heading, prism::ThemeColor(&prism::Theme::textDim));
            name->setFixedWidth(84.0F);
            line->add(name);
            line->add(prism::make<prism::TextBlock>(value, prism::FontRole::Small), prism::Slot{1.0F});
            grid->add(line);
        }
        body->add(grid, prism::Slot{0.0F, prism::Margin(0.0F, t.space3, 0.0F, 0.0F)});
    }
    content->add(body, prism::Slot{1.0F});

    if (!compact) {
        content->add(makeStatus(), TopSlot(prism::Margin(0.0F, 2.0F, 0.0F, 0.0F)));
    }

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
    /// Narrow list: each card puts its state under its text. Set from the list's width, see Frame().
    bool compact = false;
    prism::LayoutClass cardsClass = prism::LayoutClass::Expanded;
    /// Each plugin's picture, read from its folder once (null: it has none, or the file is not a picture).
    std::map<std::string, std::shared_ptr<const ImageArgb>> pictures;

    [[nodiscard]] std::shared_ptr<const ImageArgb> PictureOf(const PluginRow& row) {
        if (row.icon.empty()) {
            return nullptr;
        }
        const auto found = pictures.find(row.id);
        if (found != pictures.end()) {
            return found->second;
        }
        std::shared_ptr<const ImageArgb> picture;
        if (const std::optional<ImageArgb> loaded = LoadImageFileArgb(std::filesystem::path(row.icon))) {
            // Kept as the square the card shows, no larger than 256 px a side: the card makes the exact size from it.
            const int side = std::min(std::min(loaded->width, loaded->height), 256);
            ImageArgb square = MakeSquareThumbnail(*loaded, side, 0.0F);
            if (square.Valid()) {
                picture = std::make_shared<const ImageArgb>(std::move(square));
            }
        }
        pictures[row.id] = picture;
        return picture;
    }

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
            made->hasTint = true;
            made->tint = prism::theme().textDim;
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
            const bool nothingInstalled = manager.Plugins().empty();
            const bool canCreate = !manager.SettingsFile().empty();
            std::shared_ptr<prism::EmptyState> none;
            if (nothingInstalled) {
                none = prism::make<prism::EmptyState>(
                    prism::Icon::Layers, "No plugins yet",
                    "A plugin is a folder with a plugin.json and its library, in this project's Plugins folder or the engine's.",
                    canCreate ? "New plugin" : "", [this] { NewPlugin(); });
            } else {
                none = prism::make<prism::EmptyState>(prism::Icon::Search, "No plugin matches",
                                                      "Change the search, pick another category, or loosen the Settings filters.",
                                                      "Clear search and filters", [this] {
                                                          search.clear();
                                                          if (searchBox) {
                                                              searchBox->setText("");
                                                          }
                                                          filter = PluginFilter::All;
                                                          scope = PluginScope{};
                                                          RebuildAll();
                                                      });
            }
            none->setFixedHeight(320.0F);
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
            auto card = MakePluginCard(row, open ? MakePluginDetails(manager, row.id) : PluginDetails{}, open, compact, PictureOf(row), handlers);
            cards->add(card, prism::Slot{0.0F, prism::Margin(0.0F, 0.0F, 0.0F, prism::theme().space3)});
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
    auto add = prism::make<prism::Button>("Add", prism::Icon::Plus, prism::ButtonStyle::Primary);
    add->setTooltip("Start a new plugin in this project");
    add->onClick = [this, button = add.get()] {
        std::vector<prism::MenuItem> items;
        prism::MenuItem fresh = prism::MenuItem::Item("New plugin...", [this] { m_impl->NewPlugin(); }, "", prism::Icon::Plus);
        fresh.enabled = !m_impl->manager.SettingsFile().empty();
        items.push_back(std::move(fresh));
        prism::showMenu(std::move(items), button->rect(), prism::PopupPlacement::Below);
    };
    impl.searchBox = prism::makeSearchField("Search plugins by name, description, author or capability");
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
    // A narrow list (the Compact width class) puts each card's state under its text; the class has the hysteresis
    // that keeps a window dragged across the width from flipping back and forth.
    if (m_impl != nullptr && m_impl->cards != nullptr) {
        const float width = m_impl->cards->rect().w;
        if (width > 0.0F) {
            m_impl->cardsClass = prism::layoutClassFor(width, m_impl->cardsClass);
            const bool wantCompact = m_impl->cardsClass == prism::LayoutClass::Compact;
            if (wantCompact != m_impl->compact) {
                m_impl->compact = wantCompact;
                m_impl->RebuildCards();
            }
        }
    }
    m_host.RenderWindow(m_window, {});
}

void ShowPluginsWindow(Editor& editor) {
    editor.m_showPluginsWindow = true;
    editor.m_pluginsFocusPending = true;
}

} // namespace AE::Editor
