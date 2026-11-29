// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_plugins_window.h"

#include "editor.h"
#include "prism/Application.h"
#include "prism/Canvas.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/TextInput.h"
#include "prism/Theme.h"
#include "prism/Views.h"

#include <algorithm>
#include <cctype>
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
        case Plugins::PluginState::NoLibrary: return "No library for this platform";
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

} // namespace

std::vector<PluginRow> MakePluginRows(const std::span<const Plugins::PluginInfo> plugins, const std::string_view search) {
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
        PluginRow row;
        row.id = info.id;
        row.name = info.displayName.empty() ? info.id : info.displayName;
        row.version = std::to_string(info.version.major) + "." + std::to_string(info.version.minor) + "." + std::to_string(info.version.patch);
        row.source = info.source;
        row.capabilities = Join(info.capabilityIds);
        row.status = StatusText(info.state);
        row.reason = info.reason;
        row.description = info.description;
        row.enabled = info.enabled;
        row.state = info.state;
        const std::string haystack = Lower(row.name + " " + row.id + " " + row.source + " " + row.status + " " + row.capabilities);
        if (std::all_of(words.begin(), words.end(), [&](const std::string& word) { return haystack.find(word) != std::string::npos; })) {
            rows.push_back(std::move(row));
        }
    }
    return rows;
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

namespace {

/// The list inside the window: a search box, the plugins as rows with a switch each, and a summary.
class PluginsPanel final : public prism::Widget {
public:
    explicit PluginsPanel(Plugins::PluginManager& manager) : m_manager(manager) {
        m_search = prism::make<prism::TextInput>("", "Search plugins");
        m_search->onChanged = [this](const std::string& text) {
            m_query = text;
            Rebuild();
        };
        m_list = prism::vbox(2.0F);
        m_list->setPadding(prism::Margin(4.0F));
        m_scroll = prism::make<prism::ScrollView>();
        m_scroll->setContent(m_list);
        m_summary = prism::make<prism::Label>("", prism::FontRole::Small);
        m_root = prism::vbox(6.0F);
        m_root->setPadding(prism::Margin(8.0F));
        m_root->add(m_search);
        m_root->add(m_scroll, prism::Slot{1.0F});
        m_root->add(m_summary);
        addChild(m_root);
        Rebuild();
    }
    prism::Vec2 measure(const prism::Vec2 available) override {
        m_root->measure(available);
        return m_desired = constrain(prism::Vec2{std::max(available.x, 560.0F), 380.0F});
    }
    void arrange(const prism::Rect r) override {
        m_rect = r;
        m_root->arrange(r);
    }
    void paint(prism::Canvas& c) override { paintChildren(c); }

private:
    void Rebuild() {
        m_list->clearChildren();
        const std::vector<PluginRow> rows = MakePluginRows(m_manager.Plugins(), m_query);
        if (rows.empty()) {
            m_list->add(prism::make<prism::Label>(m_manager.Plugins().empty() ? "No plugins found. A plugin is a folder with a plugin.json in the engine's or the project's Plugins folder."
                                                                              : "No plugin matches the search.",
                                                  prism::FontRole::Small));
        }
        for (const PluginRow& row : rows) {
            auto line = prism::hbox(8.0F);
            auto toggle = prism::make<prism::CheckBox>("", row.enabled);
            toggle->setTooltip("Switched on for this project; a change takes effect when the editor starts again");
            toggle->onChange = [this, id = row.id](const bool on) {
                if (m_manager.SetEnabled(id, on)) {
                    static_cast<void>(m_manager.SaveSettings());
                }
                UpdateSummary();
            };
            line->add(toggle);
            auto name = prism::make<prism::Label>(row.name + "  " + row.version, prism::FontRole::Regular);
            line->add(name, prism::Slot{1.0F});
            line->add(prism::make<prism::Label>(row.source, prism::FontRole::Small));
            auto status = prism::make<prism::Label>(row.status, prism::FontRole::Small);
            status->setTooltip(row.reason.empty() ? row.description : row.reason);
            line->add(status);
            m_list->add(line);
            if (row.state == Plugins::PluginState::Failed || row.state == Plugins::PluginState::NoLibrary) {
                m_list->add(prism::make<prism::Label>("    " + row.reason, prism::FontRole::Small));
            } else if (!row.capabilities.empty()) {
                m_list->add(prism::make<prism::Label>("    " + row.capabilities, prism::FontRole::Small));
            }
        }
        UpdateSummary();
        relayout();
    }
    void UpdateSummary() {
        m_summary->setText(PluginSummary(m_manager.Plugins(), m_manager.RestartNeeded()));
    }

    Plugins::PluginManager& m_manager;
    std::string m_query;
    std::shared_ptr<prism::TextInput> m_search;
    std::shared_ptr<prism::ScrollView> m_scroll;
    std::shared_ptr<prism::Box> m_list;
    std::shared_ptr<prism::Label> m_summary;
    std::shared_ptr<prism::Box> m_root;
};

} // namespace

void ShowPluginsWindow(Editor& editor) {
    Plugins::PluginManager* const manager = editor.GetActiveServices().TryGetPluginManager();
    if (manager == nullptr || !prism::Application::exists()) {
        return;
    }
    prism::showDialog("Plugins", prism::make<PluginsPanel>(*manager), {prism::DialogButton{"Close", true, {}}}, 640.0F);
}

} // namespace AE::Editor
