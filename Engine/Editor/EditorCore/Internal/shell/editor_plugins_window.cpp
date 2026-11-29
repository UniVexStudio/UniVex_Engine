// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_plugins_window.h"

#include "editor.h"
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
    row.category = info.category;
    row.source = info.source;
    row.summary = FirstLine(info.description, 110U);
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

std::vector<PluginCategoryCount> PluginCategories(const std::span<const Plugins::PluginInfo> plugins) {
    std::map<std::string, std::size_t> counts;
    for (const Plugins::PluginInfo& info : plugins) {
        ++counts[info.category.empty() ? std::string("Other") : info.category];
    }
    std::vector<PluginCategoryCount> categories;
    for (const auto& [name, count] : counts) {
        categories.push_back(PluginCategoryCount{name, count});
    }
    return categories;
}

std::vector<PluginRow> MakePluginRows(const std::span<const Plugins::PluginInfo> plugins, const std::string_view search,
                                      const std::string_view category, const PluginFilter filter) {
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
        if (!category.empty() && info.category != category) {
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

/// One plugin in the list: a switch, a dot for how it is doing, its name and one line about it.
/// A click on the switch turns it on or off; anywhere else selects it.
class PluginRowWidget final : public prism::Widget {
public:
    PluginRowWidget(PluginRow row, const bool selected, std::function<void(const std::string&)> onSelect,
                    std::function<void(const std::string&, bool)> onToggle)
        : m_row(std::move(row)), m_selected(selected), m_onSelect(std::move(onSelect)), m_onToggle(std::move(onToggle)) {
        setTooltip(m_row.reason.empty() ? m_row.status : m_row.status + ": " + m_row.reason);
    }
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2{200.0F, 44.0F}); }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        if (m_selected) {
            c.fillRoundRect(r, 3.0F, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 55));
        } else if (m_hot) {
            c.fillRoundRect(r, 3.0F, prism::Color(255, 255, 255, 14));
        }
        // The switch.
        const prism::Rect box{r.x + 10.0F, r.y + (r.h - 16.0F) * 0.5F, 16.0F, 16.0F};
        c.fillRoundRect(box, 3.0F, m_row.state == Plugins::PluginState::Unsupported ? prism::Color(50, 52, 58) : (m_row.enabled ? t.highlight : t.field));
        c.strokeRoundRect(box, 3.0F, t.borderStrong);
        if (m_row.enabled && m_row.state != Plugins::PluginState::Unsupported) {
            c.line(prism::Vec2{box.x + 3.5F, box.y + 8.5F}, prism::Vec2{box.x + 6.5F, box.y + 11.5F}, prism::Color(255, 255, 255), 1.8F);
            c.line(prism::Vec2{box.x + 6.5F, box.y + 11.5F}, prism::Vec2{box.x + 12.5F, box.y + 4.5F}, prism::Color(255, 255, 255), 1.8F);
        }
        // How it is doing.
        c.fillCircle(prism::Vec2{r.x + 42.0F, r.y + r.h * 0.5F}, 5.0F, HealthColour(m_row.health));
        const float textX = r.x + 56.0F;
        const float rightEdge = r.right() - 8.0F;
        c.textIn(*t.ui, prism::Rect{textX, r.y + 4.0F, rightEdge - textX - 110.0F, 20.0F},
                 m_row.name + "  " + m_row.version + (m_row.experimental ? "   (experimental)" : ""), t.textBright, prism::HAlign::Left, true);
        const std::string line = m_row.reason.empty() || m_row.health == PluginHealth::Good ? m_row.summary : m_row.reason;
        c.textIn(*t.small, prism::Rect{textX, r.y + 24.0F, rightEdge - textX - 110.0F, 16.0F}, line,
                 m_row.health == PluginHealth::Error ? prism::Color(225, 120, 120) : t.textDim, prism::HAlign::Left, true);
        c.textIn(*t.small, prism::Rect{rightEdge - 104.0F, r.y + 4.0F, 104.0F, 16.0F}, m_row.category, t.textDim, prism::HAlign::Right, true);
        c.textIn(*t.small, prism::Rect{rightEdge - 104.0F, r.y + 24.0F, 104.0F, 16.0F}, m_row.status, HealthColour(m_row.health),
                 prism::HAlign::Right, true);
        c.hline(r.x, r.right(), std::floor(r.bottom()) - 1.0F, prism::Color(255, 255, 255, 12));
    }
    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.button != prism::MouseButton::Left) {
            return false;
        }
        const prism::Rect r = rect();
        if (e.pos.x >= r.x + 4.0F && e.pos.x <= r.x + 32.0F) {
            // A plugin for another platform has nothing to switch.
            if (m_row.state != Plugins::PluginState::Unsupported) {
                m_onToggle(m_row.id, !m_row.enabled);
            }
        } else {
            m_onSelect(m_row.id);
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
    PluginRow m_row;
    bool m_selected = false;
    bool m_hot = false;
    std::function<void(const std::string&)> m_onSelect;
    std::function<void(const std::string&, bool)> m_onToggle;
};

/// The whole window's content: search, restart notice, categories, the list, the details and a summary.
class PluginsPanel final : public prism::Widget {
public:
    explicit PluginsPanel(Plugins::PluginManager& manager) : m_manager(manager) {
        m_search = prism::make<prism::TextInput>("", "Search plugins by name, description, author or capability");
        m_search->onChanged = [this](const std::string& text) {
            m_query = text;
            RebuildList();
        };
        m_banner = prism::make<prism::Label>("", prism::FontRole::Medium);
        m_banner->setColor(prism::Color(240, 190, 80));
        m_left = prism::vbox(2.0F);
        m_left->setPadding(prism::Margin(2.0F));
        m_list = prism::vbox(0.0F);
        m_listScroll = prism::make<prism::ScrollView>();
        m_listScroll->setContent(m_list);
        m_details = prism::vbox(4.0F);
        m_details->setPadding(prism::Margin(8.0F));
        m_detailsScroll = prism::make<prism::ScrollView>();
        m_detailsScroll->setContent(m_details);
        m_summary = prism::make<prism::Label>("", prism::FontRole::Small);

        auto leftBox = prism::make<prism::SizeBox>();
        leftBox->setWidthOverride(170.0F);
        leftBox->setContent(m_left);
        auto detailsBox = prism::make<prism::SizeBox>();
        detailsBox->setWidthOverride(270.0F);
        detailsBox->setContent(m_detailsScroll);
        auto body = prism::hbox(6.0F);
        body->add(leftBox);
        body->add(m_listScroll, prism::Slot{1.0F});
        body->add(detailsBox);

        m_root = prism::vbox(6.0F);
        m_root->setPadding(prism::Margin(8.0F));
        m_root->add(m_search);
        m_root->add(m_banner);
        m_root->add(body, prism::Slot{1.0F});
        m_root->add(m_summary);
        addChild(m_root);
        RebuildAll();
    }
    prism::Vec2 measure(const prism::Vec2 available) override {
        m_root->measure(available);
        return m_desired = constrain(prism::Vec2{std::max(available.x, 860.0F), 520.0F});
    }
    void arrange(const prism::Rect r) override {
        m_rect = r;
        m_root->arrange(r);
    }
    void paint(prism::Canvas& c) override { paintChildren(c); }

private:
    void RebuildAll() {
        RebuildCategories();
        RebuildList();
    }

    void RebuildCategories() {
        m_left->clearChildren();
        const auto header = [this](const std::string& text) {
            auto label = prism::make<prism::Label>(text, prism::FontRole::Small);
            label->setColor(prism::ThemeColor(&prism::Theme::textDim));
            m_left->add(label);
        };
        const auto choice = [this](const std::string& text, const bool checked, std::function<void()> action) {
            auto button = prism::make<prism::Button>(text, prism::Icon::None, prism::ButtonStyle::Toolbar);
            button->setCheckable(true);
            button->setChecked(checked);
            button->onClick = std::move(action);
            m_left->add(button);
        };
        header("SHOW");
        struct Entry {
            const char* label;
            PluginFilter filter;
        };
        for (const Entry& entry : {Entry{"All", PluginFilter::All}, Entry{"Enabled", PluginFilter::Enabled}, Entry{"Disabled", PluginFilter::Disabled},
                                   Entry{"Needs attention", PluginFilter::NeedsAttention}}) {
            choice(entry.label, m_filter == entry.filter, [this, filter = entry.filter] {
                m_filter = filter;
                RebuildAll();
            });
        }
        header("CATEGORY");
        choice("All categories (" + std::to_string(m_manager.Plugins().size()) + ")", m_category.empty(), [this] {
            m_category.clear();
            RebuildAll();
        });
        for (const PluginCategoryCount& category : PluginCategories(m_manager.Plugins())) {
            choice(category.name + " (" + std::to_string(category.count) + ")", m_category == category.name, [this, name = category.name] {
                m_category = name;
                RebuildAll();
            });
        }
    }

    void RebuildList() {
        m_list->clearChildren();
        const std::vector<PluginRow> rows = MakePluginRows(m_manager.Plugins(), m_query, m_category, m_filter);
        if (rows.empty()) {
            auto none = prism::make<prism::Label>(m_manager.Plugins().empty()
                                                      ? "No plugins found. A plugin is a folder with a plugin.json in the engine's or the project's Plugins folder."
                                                      : "No plugin matches the search and filters.",
                                                  prism::FontRole::Small);
            none->setColor(prism::ThemeColor(&prism::Theme::textDim));
            m_list->add(none);
        }
        // The selection stays only while its plugin is still listed.
        if (!std::any_of(rows.begin(), rows.end(), [this](const PluginRow& row) { return row.id == m_selected; })) {
            m_selected = rows.empty() ? std::string{} : rows.front().id;
        }
        for (const PluginRow& row : rows) {
            m_list->add(prism::make<PluginRowWidget>(
                row, row.id == m_selected, [this](const std::string& id) { Select(id); },
                [this](const std::string& id, const bool on) { Toggle(id, on); }));
        }
        RebuildDetails();
        UpdateNotices();
        relayout();
    }

    void Select(const std::string& id) {
        m_selected = id;
        RebuildList();
    }

    void RebuildDetails() {
        m_details->clearChildren();
        const PluginDetails details = MakePluginDetails(m_manager, m_selected);
        const auto line = [this](const std::string& text, const prism::FontRole role = prism::FontRole::Small, const bool dim = false) {
            auto label = prism::make<prism::Label>(text, role);
            if (dim) {
                label->setColor(prism::ThemeColor(&prism::Theme::textDim));
            }
            m_details->add(label);
        };
        if (!details.found) {
            line("Select a plugin to see its details.", prism::FontRole::Small, true);
            return;
        }
        constexpr std::size_t kColumns = 40U;
        const auto wrapped = [&](const std::string& text, const bool dim = false) {
            for (const std::string& piece : WrapText(text, kColumns)) {
                line(piece, prism::FontRole::Small, dim);
            }
        };
        line(details.row.name, prism::FontRole::Semibold);
        line("Version " + details.row.version + "   " + details.row.category);
        wrapped(details.row.status + (details.row.reason.empty() ? "" : ": " + details.row.reason));
        if (details.row.experimental) {
            line("Marked experimental by its author.");
        }
        line("");
        wrapped(details.description.empty() ? "No description." : details.description, details.description.empty());
        line("");
        if (!details.author.empty()) {
            wrapped("Author: " + details.author);
        }
        if (!details.url.empty()) {
            wrapped("Home: " + details.url);
        }
        wrapped("Id: " + details.row.id);
        wrapped("From: " + details.row.source + " - " + details.folder);
        wrapped("Platforms: " + details.platforms);
        if (!details.capabilities.empty()) {
            line("");
            line("Provides", prism::FontRole::Medium);
            for (const std::string& capability : details.capabilities) {
                line("  " + capability);
            }
        }
        if (!details.dependencies.empty()) {
            line("");
            line("Needs", prism::FontRole::Medium);
            for (const std::string& dependency : details.dependencies) {
                wrapped("  " + dependency);
            }
        }
        if (!details.neededBy.empty()) {
            line("");
            line("Needed by", prism::FontRole::Medium);
            for (const std::string& name : details.neededBy) {
                line("  " + name);
            }
        }
    }

    void UpdateNotices() {
        const bool restart = m_manager.RestartNeeded();
        m_banner->setText(restart ? "Restart the editor for the change to take effect. Save your work first." : "");
        m_banner->setVisible(restart);
        m_summary->setText(PluginSummary(m_manager.Plugins(), restart));
    }

    /// Switches `id` on or off. A plugin that needs others, is needed by others or is marked experimental
    /// asks first; "yes" changes the others with it.
    void Toggle(const std::string& id, const bool enable) {
        const PluginToggleAdvice advice = AdviseToggle(m_manager, id, enable);
        const auto apply = [this, id, enable, advice] {
            for (const std::string& other : advice.alsoChange) {
                static_cast<void>(m_manager.SetEnabled(other, enable));
            }
            static_cast<void>(m_manager.SetEnabled(id, enable));
            static_cast<void>(m_manager.SaveSettings());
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

    Plugins::PluginManager& m_manager;
    std::string m_query;
    std::string m_category;
    std::string m_selected;
    PluginFilter m_filter = PluginFilter::All;
    std::shared_ptr<prism::TextInput> m_search;
    std::shared_ptr<prism::Label> m_banner;
    std::shared_ptr<prism::Box> m_left;
    std::shared_ptr<prism::Box> m_list;
    std::shared_ptr<prism::ScrollView> m_listScroll;
    std::shared_ptr<prism::Box> m_details;
    std::shared_ptr<prism::ScrollView> m_detailsScroll;
    std::shared_ptr<prism::Label> m_summary;
    std::shared_ptr<prism::Box> m_root;
};

} // namespace

void ShowPluginsWindow(Editor& editor) {
    Plugins::PluginManager* const manager = editor.GetActiveServices().TryGetPluginManager();
    if (manager == nullptr || !prism::Application::exists()) {
        return;
    }
    prism::showDialog("Plugins", prism::make<PluginsPanel>(*manager), {prism::DialogButton{"Close", true, {}}}, 920.0F);
}

} // namespace AE::Editor
