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

[[nodiscard]] prism::Color HealthColour(const PluginHealth health) {
    switch (health) {
        case PluginHealth::Good: return prism::Color(80, 190, 110);
        case PluginHealth::Off: return prism::Color(120, 124, 132);
        case PluginHealth::Pending: return prism::Color(90, 160, 240);
        case PluginHealth::Warning: return prism::Color(235, 180, 60);
        case PluginHealth::Error: return prism::Color(225, 80, 80);
    }
    return prism::Color(120, 124, 132);
}

/// A colour for a category, the same every time: how a plugin's tile says what kind it is.
[[nodiscard]] prism::Color CategoryColour(const std::string& category) {
    static const prism::Color kPalette[] = {prism::Color(110, 170, 240), prism::Color(150, 210, 130), prism::Color(235, 170, 90),
                                            prism::Color(200, 140, 230), prism::Color(120, 210, 200), prism::Color(235, 130, 130)};
    std::size_t hash = 1469598103U;
    for (const unsigned char c : category) {
        hash = (hash ^ c) * 16777619U;
    }
    return kPalette[hash % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

/// `text` in lines no wider than `width` pixels in `font` (greedy, at spaces; a word wider than a line is cut by
/// characters), at most `maxLines`, the last one ending in "..." when text was left out.
[[nodiscard]] std::vector<std::string> WrapToWidth(const prism::Font& font, const std::string& text, const float width, const std::size_t maxLines) {
    std::vector<std::string> lines;
    for (const std::string& paragraph : WrapText(text, 100000U)) {
        std::istringstream words(paragraph);
        std::string word;
        std::string line;
        while (words >> word) {
            const std::string trial = line.empty() ? word : line + " " + word;
            if (font.width(trial) <= width || line.empty()) {
                line = trial;
                while (font.width(line) > width && line.size() > 1U) {
                    // A single word wider than the line: cut it.
                    std::size_t keep = line.size() - 1U;
                    while (keep > 1U && font.width(line.substr(0U, keep)) > width) {
                        --keep;
                    }
                    lines.push_back(line.substr(0U, keep));
                    line = line.substr(keep);
                }
            } else {
                lines.push_back(line);
                line = word;
            }
        }
        lines.push_back(line);
    }
    while (!lines.empty() && lines.back().empty() && lines.size() > 1U) {
        lines.pop_back();
    }
    if (lines.size() > maxLines) {
        lines.resize(maxLines);
        lines.back() += "...";
    }
    return lines;
}

/// A line in the left tree: a source with an arrow, or a category, with how many plugins it holds.
class PluginTreeRow final : public prism::Widget {
public:
    PluginTreeRow(PluginTreeNode node, const bool selected, const bool collapsed, const bool hasArrow, std::function<void()> onSelect,
                  std::function<void()> onArrow)
        : m_node(std::move(node)), m_selected(selected), m_collapsed(collapsed), m_hasArrow(hasArrow), m_onSelect(std::move(onSelect)),
          m_onArrow(std::move(onArrow)) {}
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2{180.0F, m_node.section ? 32.0F : 28.0F}); }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        if (m_selected) {
            c.fillRoundRect(r, 3.0F, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 70));
        } else if (m_hot) {
            c.fillRoundRect(r, 3.0F, prism::Color(255, 255, 255, 14));
        }
        const float indent = m_node.section ? 8.0F : 30.0F;
        if (m_hasArrow) {
            const prism::Vec2 mid{r.x + 16.0F, r.y + r.h * 0.5F};
            const prism::Vec2 tri[] = {m_collapsed ? prism::Vec2{mid.x - 2.5F, mid.y - 4.0F} : prism::Vec2{mid.x - 4.0F, mid.y - 2.5F},
                                       m_collapsed ? prism::Vec2{mid.x - 2.5F, mid.y + 4.0F} : prism::Vec2{mid.x + 4.0F, mid.y - 2.5F},
                                       m_collapsed ? prism::Vec2{mid.x + 3.5F, mid.y} : prism::Vec2{mid.x, mid.y + 3.5F}};
            c.fillPolygon(tri, t.textDim);
        }
        c.textIn(m_node.section ? *t.semibold : *t.ui, prism::Rect{r.x + indent + (m_hasArrow ? 16.0F : 0.0F), r.y, r.w - indent - 56.0F, r.h},
                 m_node.label, m_node.section ? t.textBright : t.text, prism::HAlign::Left, true);
        c.textIn(*t.small, prism::Rect{r.right() - 52.0F, r.y, 44.0F, r.h}, std::to_string(m_node.count), t.textDim, prism::HAlign::Right, true);
    }
    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.button != prism::MouseButton::Left) {
            return false;
        }
        if (m_hasArrow && e.pos.x < rect().x + 30.0F) {
            m_onArrow();
        } else {
            m_onSelect();
        }
        return true;
    }
    bool onMouseMove(const prism::MouseEvent&) override {
        if (!m_hot) {
            m_hot = true;
            invalidate();
        }
        return false;
    }
    void onMouseLeave() override {
        m_hot = false;
        invalidate();
    }
    prism::Cursor cursor() const override { return prism::Cursor::Hand; }

private:
    PluginTreeNode m_node;
    bool m_selected = false;
    bool m_collapsed = false;
    bool m_hasArrow = false;
    bool m_hot = false;
    std::function<void()> m_onSelect;
    std::function<void()> m_onArrow;
};

/// One plugin as a card: a switch, a tile, the name and what it is, its version and author, and what can be done with it.
class PluginCard final : public prism::Widget {
public:
    struct Handlers {
        std::function<void(const std::string&, bool)> toggle;
        std::function<void(const std::string&)> expand;
        std::function<void(const std::string&)> showFolder;
    };
    PluginCard(PluginRow row, PluginDetails details, const bool expanded, Handlers handlers)
        : m_row(std::move(row)), m_details(std::move(details)), m_expanded(expanded), m_handlers(std::move(handlers)) {
        setTooltip(m_row.reason.empty() ? m_row.status : m_row.status + ": " + m_row.reason);
    }

    prism::Vec2 measure(const prism::Vec2 available) override {
        Layout(std::max(available.x, 520.0F));
        return m_desired = constrain(prism::Vec2{std::max(available.x, 520.0F), m_height});
    }
    void arrange(const prism::Rect r) override {
        m_rect = r;
        Layout(r.w);
    }

    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        Layout(r.w);
        const prism::Rect card{r.x + 2.0F, r.y + 3.0F, r.w - 4.0F, r.h - 6.0F};
        c.fillRoundRect(card, 6.0F, m_hot ? prism::Color(46, 49, 56) : prism::Color(40, 43, 49));
        // The rail: how it is doing, readable from across the list.
        c.fillRoundRect(prism::Rect{card.x, card.y + 6.0F, 4.0F, card.h - 12.0F}, 2.0F, HealthColour(m_row.health));

        // The switch.
        const prism::Rect box = SwitchRect(card);
        const bool unsupported = m_row.state == Plugins::PluginState::Unsupported;
        c.fillRoundRect(box, 4.0F, unsupported ? prism::Color(50, 52, 58) : (m_row.enabled ? t.highlight : t.field));
        c.strokeRoundRect(box, 4.0F, t.borderStrong);
        if (m_row.enabled && !unsupported) {
            c.line(prism::Vec2{box.x + 4.5F, box.y + 10.5F}, prism::Vec2{box.x + 8.0F, box.y + 14.0F}, prism::Color(255, 255, 255), 2.0F);
            c.line(prism::Vec2{box.x + 8.0F, box.y + 14.0F}, prism::Vec2{box.x + 15.0F, box.y + 5.5F}, prism::Color(255, 255, 255), 2.0F);
        }

        // The tile: a plug in the colour of its category.
        const prism::Rect tile{card.x + 56.0F, card.y + 14.0F, 64.0F, 64.0F};
        c.fillRoundRect(tile, 8.0F, prism::Color(28, 30, 35));
        c.strokeRoundRect(tile, 8.0F, prism::Color(255, 255, 255, 22));
        const prism::Color tint = unsupported || m_row.health == PluginHealth::Off ? prism::Color(120, 124, 132) : CategoryColour(m_row.category);
        const prism::Vec2 mid{tile.x + 32.0F, tile.y + 30.0F};
        c.fillRoundRect(prism::Rect{mid.x - 12.0F, mid.y - 2.0F, 24.0F, 20.0F}, 5.0F, tint);
        c.fillRoundRect(prism::Rect{mid.x - 8.0F, mid.y - 15.0F, 5.0F, 14.0F}, 2.0F, tint);
        c.fillRoundRect(prism::Rect{mid.x + 3.0F, mid.y - 15.0F, 5.0F, 14.0F}, 2.0F, tint);
        c.line(prism::Vec2{mid.x, mid.y + 18.0F}, prism::Vec2{mid.x, mid.y + 28.0F}, tint, 3.0F);

        // Name, and the tag its author gave it.
        const float textX = tile.right() + 16.0F;
        const float textW = card.right() - 190.0F - textX;
        c.textIn(*t.semibold, prism::Rect{textX, card.y + 12.0F, textW, 22.0F}, m_row.name, t.textBright, prism::HAlign::Left, true);
        float tagX = textX + t.semibold->width(m_row.name) + 10.0F;
        if (m_row.experimental) {
            const prism::Rect tag{tagX, card.y + 14.0F, t.small->width("Experimental") + 14.0F, 18.0F};
            c.fillRoundRect(tag, 9.0F, prism::Color(210, 140, 40));
            c.textIn(*t.small, tag, "Experimental", prism::Color(30, 22, 8), prism::HAlign::Center, false);
            tagX = tag.right() + 6.0F;
        }
        // What it is.
        float y = card.y + 38.0F;
        for (const std::string& line : m_description) {
            c.textIn(*t.small, prism::Rect{textX, y, textW, 16.0F}, line, t.text, prism::HAlign::Left, true);
            y += 16.0F;
        }
        if (m_description.empty()) {
            c.textIn(*t.small, prism::Rect{textX, y, textW, 16.0F}, "No description.", t.textDim, prism::HAlign::Left, true);
            y += 16.0F;
        }
        // Why not, when it is not.
        for (const std::string& line : m_reason) {
            c.textIn(*t.small, prism::Rect{textX, y, textW, 16.0F}, line, HealthColour(m_row.health), prism::HAlign::Left, true);
            y += 16.0F;
        }
        y += 6.0F;
        // What can be done with it.
        m_detailsLink = prism::Rect{textX, y, t.small->width(m_expanded ? "Hide details" : "Details") + 6.0F, 18.0F};
        m_folderLink = prism::Rect{m_detailsLink.right() + 14.0F, y, t.small->width("Show folder") + 6.0F, 18.0F};
        DrawLink(c, m_detailsLink, m_expanded ? "Hide details" : "Details", m_hoverLink == 1);
        DrawLink(c, m_folderLink, "Show folder", m_hoverLink == 2);

        // Version and author, on the right.
        const float rightX = card.right() - 176.0F;
        c.textIn(*t.ui, prism::Rect{rightX, card.y + 12.0F, 160.0F, 20.0F}, "Version " + m_row.version, t.text, prism::HAlign::Right, true);
        c.textIn(*t.small, prism::Rect{rightX, card.y + 34.0F, 160.0F, 16.0F}, m_row.author.empty() ? m_row.source : m_row.author, t.textDim,
                 prism::HAlign::Right, true);
        c.textIn(*t.small, prism::Rect{rightX, card.y + 52.0F, 160.0F, 16.0F}, m_row.category, CategoryColour(m_row.category), prism::HAlign::Right, true);
        c.textIn(*t.small, prism::Rect{rightX, card.y + 70.0F, 160.0F, 16.0F}, m_row.status, HealthColour(m_row.health), prism::HAlign::Right, true);

        if (m_expanded) {
            float dy = y + 28.0F;
            c.hline(textX, card.right() - 16.0F, std::floor(dy - 6.0F), prism::Color(255, 255, 255, 22));
            for (const auto& [heading, value] : m_detailLines) {
                c.textIn(*t.small, prism::Rect{textX, dy, 90.0F, 16.0F}, heading, t.textDim, prism::HAlign::Left, true);
                c.textIn(*t.small, prism::Rect{textX + 96.0F, dy, card.right() - textX - 112.0F, 16.0F}, value, t.text, prism::HAlign::Left, true);
                dy += 16.0F;
            }
        }
    }

    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.button != prism::MouseButton::Left) {
            return false;
        }
        const prism::Rect card{rect().x + 2.0F, rect().y + 3.0F, rect().w - 4.0F, rect().h - 6.0F};
        const prism::Rect box = SwitchRect(card);
        const prism::Rect hit{box.x - 6.0F, box.y - 6.0F, box.w + 12.0F, box.h + 12.0F};
        if (hit.contains(e.pos)) {
            if (m_row.state != Plugins::PluginState::Unsupported && m_handlers.toggle) {
                m_handlers.toggle(m_row.id, !m_row.enabled);
            }
        } else if (m_detailsLink.contains(e.pos)) {
            if (m_handlers.expand) {
                m_handlers.expand(m_row.id);
            }
        } else if (m_folderLink.contains(e.pos)) {
            if (m_handlers.showFolder) {
                m_handlers.showFolder(m_row.folder);
            }
        }
        return true;
    }
    bool onMouseMove(const prism::MouseEvent& e) override {
        const int link = m_detailsLink.contains(e.pos) ? 1 : (m_folderLink.contains(e.pos) ? 2 : 0);
        if (!m_hot || link != m_hoverLink) {
            m_hot = true;
            m_hoverLink = link;
            invalidate();
        }
        return false;
    }
    void onMouseLeave() override {
        m_hot = false;
        m_hoverLink = 0;
        invalidate();
    }
    prism::Cursor cursor() const override { return m_hoverLink != 0 ? prism::Cursor::Hand : prism::Cursor::Arrow; }

private:
    static prism::Rect SwitchRect(const prism::Rect& card) { return prism::Rect{card.x + 18.0F, card.y + 16.0F, 20.0F, 20.0F}; }

    static void DrawLink(prism::Canvas& c, const prism::Rect& r, const char* text, const bool hover) {
        const prism::Theme& t = prism::theme();
        c.textIn(*t.small, r, text, hover ? prism::Color(160, 200, 255) : t.highlight, prism::HAlign::Left, true);
        if (hover) {
            c.hline(r.x, r.x + t.small->width(text), std::floor(r.y + 15.0F), prism::Color(160, 200, 255));
        }
    }

    /// The lines of text and the height for a card `width` pixels wide.
    void Layout(const float width) {
        if (width == m_layoutWidth) {
            return;
        }
        m_layoutWidth = width;
        const prism::Theme& t = prism::theme();
        const float textW = std::max(120.0F, width - 4.0F - 190.0F - 120.0F - 16.0F);
        m_description = WrapToWidth(*t.small, m_row.description, textW, 3U);
        m_reason = m_row.reason.empty() ? std::vector<std::string>{} : WrapToWidth(*t.small, m_row.reason, textW, 3U);
        m_detailLines.clear();
        if (m_expanded) {
            m_detailLines.emplace_back("Id", m_row.id);
            m_detailLines.emplace_back("From", m_row.source + " - " + m_details.folder);
            m_detailLines.emplace_back("Platforms", m_details.platforms);
            if (!m_details.url.empty()) {
                m_detailLines.emplace_back("Home", m_details.url);
            }
            for (std::size_t i = 0U; i < m_details.capabilities.size(); ++i) {
                m_detailLines.emplace_back(i == 0U ? "Provides" : "", m_details.capabilities[i]);
            }
            for (std::size_t i = 0U; i < m_details.dependencies.size(); ++i) {
                m_detailLines.emplace_back(i == 0U ? "Needs" : "", m_details.dependencies[i]);
            }
            for (std::size_t i = 0U; i < m_details.neededBy.size(); ++i) {
                m_detailLines.emplace_back(i == 0U ? "Needed by" : "", m_details.neededBy[i]);
            }
        }
        const std::size_t textLines = std::max<std::size_t>(m_description.size(), 1U) + m_reason.size();
        m_height = std::max(104.0F, 38.0F + 16.0F * static_cast<float>(textLines) + 6.0F + 18.0F + 14.0F + 6.0F);
        if (m_expanded) {
            m_height += 28.0F + 16.0F * static_cast<float>(m_detailLines.size()) - 6.0F;
        }
    }

    PluginRow m_row;
    PluginDetails m_details;
    bool m_expanded = false;
    Handlers m_handlers;
    float m_layoutWidth = -1.0F;
    float m_height = 104.0F;
    std::vector<std::string> m_description;
    std::vector<std::string> m_reason;
    std::vector<std::pair<std::string, std::string>> m_detailLines;
    prism::Rect m_detailsLink{};
    prism::Rect m_folderLink{};
    int m_hoverLink = 0;
    bool m_hot = false;
};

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
    std::set<std::string> collapsed;
    std::set<std::string> expanded;
    std::shared_ptr<prism::TextInput> searchBox;
    std::shared_ptr<prism::Box> tree;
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
        tree->clearChildren();
        const std::vector<PluginTreeNode> nodes = PluginTree(manager.Plugins());
        std::string section;
        for (const PluginTreeNode& node : nodes) {
            const bool isAll = node.section && node.scope.source.empty();
            if (node.section) {
                section = node.scope.source;
            } else if (collapsed.count(section) != 0U) {
                continue;
            }
            const std::string key = node.scope.source;
            tree->add(prism::make<PluginTreeRow>(
                node, node.scope == scope, node.section && collapsed.count(key) != 0U, node.section && !isAll,
                [this, node] {
                    scope = node.scope;
                    RebuildAll();
                },
                [this, key] {
                    if (collapsed.count(key) != 0U) {
                        collapsed.erase(key);
                    } else {
                        collapsed.insert(key);
                    }
                    RebuildTree();
                }));
        }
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
        PluginCard::Handlers handlers;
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
            cards->add(prism::make<PluginCard>(row, open ? MakePluginDetails(manager, row.id) : PluginDetails{}, open, handlers));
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
                          {prism::DialogButton{"Cancel", false, {}},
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
    impl.tree = prism::vbox(1.0F);
    impl.tree->setPadding(prism::Margin(6.0F));
    auto treeScroll = prism::make<prism::ScrollView>();
    treeScroll->setContent(impl.tree);
    auto treeBox = prism::make<prism::SizeBox>();
    treeBox->setWidthOverride(260.0F);
    treeBox->setContent(Panel(treeScroll));
    impl.cards = prism::vbox(0.0F);
    impl.cards->setPadding(prism::Margin(8.0F));
    auto cardScroll = prism::make<prism::ScrollView>();
    cardScroll->setContent(impl.cards);
    auto body = prism::hbox(0.0F);
    body->add(treeBox);
    body->add(cardScroll, prism::Slot{1.0F});

    impl.status = prism::make<prism::Label>("", prism::FontRole::Small);
    impl.status->setColor(prism::ThemeColor(&prism::Theme::textDim));
    impl.notice = prism::make<prism::Label>("", prism::FontRole::Small);
    impl.notice->setColor(prism::Color(240, 190, 80));
    auto footer = prism::hbox(12.0F);
    footer->setPadding(prism::Margin(10.0F, 4.0F, 10.0F, 6.0F));
    footer->add(impl.status, prism::Slot{1.0F});
    footer->add(impl.notice);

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
