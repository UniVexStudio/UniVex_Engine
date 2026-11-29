// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_palette.h"

#include "editor_icons.h"
#include "prism/Cards.h"
#include "prism/Application.h"
#include "prism/Canvas.h"
#include "prism/DragDrop.h"
#include "prism/Theme.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AE::Editor {
namespace {

[[nodiscard]] std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// One listed widget: its icon and name; a press and a pull drags it out, a click adds it.
class PaletteRow final : public prism::Widget {
public:
    PaletteRow(WidgetPalettePanel& owner, std::string id, std::string label, const WidgetKind kind)
        : m_owner(owner), m_id(std::move(id)), m_label(std::move(label)), m_kind(kind) {
        setTooltip("Click to add " + m_label + "; drag it onto the Designer to place it");
    }
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2{160.0F, 26.0F}); }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        if (m_hot) {
            c.fillRoundRect(r, 3.0F, t.highlight.withAlpha(40));
        }
        if (const EditorIcons::Image icon = WidgetIcon(m_kind, 16); icon) {
            c.blitBlend(icon.pixels, icon.size, icon.size, icon.size, prism::Rect{r.x + 6.0F, r.y + 5.0F, 16.0F, 16.0F});
        }
        c.textIn(*t.ui, prism::Rect{r.x + 30.0F, r.y, r.w - 34.0F, r.h}, m_label, t.textBright, prism::HAlign::Left, true);
    }
    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.button != prism::MouseButton::Left) {
            return false;
        }
        m_pressed = true;
        m_press = e.pos;
        return true;
    }
    bool onMouseMove(const prism::MouseEvent& e) override {
        if (m_pressed && (e.pos - m_press).length() > 6.0F) {
            m_pressed = false;
            m_owner.BeginDrag(m_id);
            return true;
        }
        if (!m_hot) {
            m_hot = true;
            invalidate();
        }
        return false;
    }
    bool onMouseUp(const prism::MouseEvent& e) override {
        const bool click = m_pressed && e.button == prism::MouseButton::Left;
        m_pressed = false;
        if (click) {
            m_owner.Create(m_id);
        }
        return click;
    }
    void onMouseLeave() override {
        m_hot = false;
        m_pressed = false;
        invalidate();
    }
    prism::Cursor cursor() const override { return prism::Cursor::Hand; }

private:
    WidgetPalettePanel& m_owner;
    std::string m_id;
    std::string m_label;
    WidgetKind m_kind;
    bool m_hot = false;
    bool m_pressed = false;
    prism::Vec2 m_press{};
};

} // namespace

std::vector<std::size_t> FilterWidgetPalette(const std::span<const WidgetPaletteEntry> entries, const std::string_view query) {
    std::vector<std::string> words;
    {
        std::istringstream stream{Lower(query)};
        std::string word;
        while (stream >> word) {
            words.push_back(word);
        }
    }
    std::vector<std::size_t> shown;
    for (std::size_t i = 0U; i < entries.size(); ++i) {
        const std::string haystack = Lower(entries[i].label) + " " + Lower(entries[i].category);
        const bool all = std::all_of(words.begin(), words.end(), [&](const std::string& word) { return haystack.find(word) != std::string::npos; });
        if (all) {
            shown.push_back(i);
        }
    }
    return shown;
}

WidgetPalettePanel::WidgetPalettePanel(std::function<std::vector<WidgetPaletteEntry>()> provider) : m_provider(std::move(provider)) {
    m_search = prism::makeSearchField("Search widgets");
    m_search->onChanged = [this](const std::string& text) { SetSearch(text); };
    m_list = prism::vbox(1.0F);
    m_list->setPadding(prism::Margin(4.0F, 2.0F));
    m_scroll = prism::make<prism::ScrollView>();
    m_scroll->setContent(m_list);
    m_root = prism::vbox(4.0F);
    m_root->setPadding(prism::Margin(6.0F));
    m_root->add(m_search);
    m_root->add(m_scroll, prism::Slot{1.0F});
    addChild(m_root);
    Refresh();
}

void WidgetPalettePanel::Refresh() {
    m_entries = m_provider ? m_provider() : std::vector<WidgetPaletteEntry>{};
    Rebuild();
}

std::vector<std::size_t> WidgetPalettePanel::Shown() const {
    return FilterWidgetPalette(m_entries, m_query);
}

void WidgetPalettePanel::SetSearch(const std::string& query) {
    m_query = query;
    Rebuild();
}

void WidgetPalettePanel::Rebuild() {
    m_list->clearChildren();
    std::string category;
    for (const std::size_t index : Shown()) {
        const WidgetPaletteEntry& entry = m_entries[index];
        if (entry.category != category) {
            category = entry.category;
            auto header = prism::make<prism::Label>(category, prism::FontRole::Small);
            header->setColor(prism::ThemeColor(&prism::Theme::textDim));
            header->setPadding(prism::Margin(4.0F, 6.0F, 4.0F, 2.0F));
            m_list->add(header);
        }
        m_list->add(prism::make<PaletteRow>(*this, entry.id, entry.label, entry.kind));
    }
    relayout();
}

bool WidgetPalettePanel::Create(const std::string_view id, const std::optional<Math::Vector2>& at) {
    for (const WidgetPaletteEntry& entry : m_entries) {
        if (entry.id == id && entry.create) {
            entry.create(at);
            return true;
        }
    }
    return false;
}

void WidgetPalettePanel::BeginDrag(const std::string_view id) {
    if (!prism::Application::exists()) {
        return;
    }
    for (const WidgetPaletteEntry& entry : m_entries) {
        if (entry.id != id) {
            continue;
        }
        auto op = std::make_shared<prism::DragDropOperation>(kWidgetPaletteDragTag);
        op->setPayload(std::string(entry.id));
        const std::string label = entry.label;
        const WidgetKind kind = entry.kind;
        op->setDecorator([label, kind](prism::Canvas& c, const prism::Vec2 mouse) {
            const prism::Theme& t = prism::theme();
            const prism::Rect card{mouse.x + 12.0F, mouse.y + 12.0F, std::min(220.0F, t.ui->width(label) + 40.0F), 26.0F};
            c.shadow(card, 3, 6, t.shadow);
            c.fillRoundRect(card, 4.0F, t.popup.withAlpha(240));
            c.strokeRoundRect(card, 4.0F, t.highlight, 1);
            if (const EditorIcons::Image icon = WidgetIcon(kind, 16); icon) {
                c.blitBlend(icon.pixels, icon.size, icon.size, icon.size, prism::Rect{card.x + 6.0F, card.y + 5.0F, 16.0F, 16.0F});
            }
            c.textIn(*t.ui, prism::Rect{card.x + 28.0F, card.y, card.w - 32.0F, card.h}, label, t.textBright, prism::HAlign::Left);
        });
        prism::Application::get().startDragDrop(op);
        return;
    }
}

prism::Vec2 WidgetPalettePanel::measure(const prism::Vec2 available) {
    m_root->measure(available);
    return m_desired = constrain(prism::Vec2{std::max(available.x, 180.0F), std::max(available.y, 160.0F)});
}

void WidgetPalettePanel::arrange(const prism::Rect r) {
    m_rect = r;
    m_root->arrange(r);
}

void WidgetPalettePanel::paint(prism::Canvas& c) {
    paintChildren(c);
}

} // namespace AE::Editor
