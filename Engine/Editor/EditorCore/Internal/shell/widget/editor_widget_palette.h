// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "editor_widget_icons.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/TextInput.h"
#include "prism/Widget.h"
#include "vector2.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::Editor {

/// The tag a widget dragged out of the Palette carries; the payload is the entry's `id`.
inline constexpr const char* kWidgetPaletteDragTag = "ae.widget";

/// One thing the Palette can make: a kind of widget, its group, its name and how to make it.
struct WidgetPaletteEntry {
    /// Names the entry in a drag ("Button", "VerticalBox" ...): unique in the palette.
    std::string id;
    /// The group it is listed under ("COMMON", "INPUT" ...).
    std::string category;
    WidgetKind kind = WidgetKind::Image;
    std::string label;
    /// Makes the widget: at the given design position (a drop), or where the Designer finds room.
    std::function<void(const std::optional<Math::Vector2>&)> create;
};

/// Which entries a search shows, in palette order: all of them for an empty query; otherwise those
/// whose label or group contains every word of the query (any case). A word that matches nothing
/// shows nothing.
[[nodiscard]] std::vector<std::size_t> FilterWidgetPalette(std::span<const WidgetPaletteEntry> entries, std::string_view query);

/// The docked Palette: a search box over the list of widgets, each draggable onto the Designer's
/// canvas and added where there is room with a click.
class WidgetPalettePanel final : public prism::Widget {
public:
    /// `provider` makes the entries; it is asked again each time the panel is shown or refreshed.
    explicit WidgetPalettePanel(std::function<std::vector<WidgetPaletteEntry>()> provider);

    /// Reads the entries again and redraws the list for the current search.
    void Refresh();
    [[nodiscard]] const std::vector<WidgetPaletteEntry>& Entries() const noexcept { return m_entries; }
    /// The entries now listed (after the search), in order.
    [[nodiscard]] std::vector<std::size_t> Shown() const;
    void SetSearch(const std::string& query);
    /// The entry with `id` made where there is room (the click), or at `at` (a drop).
    bool Create(std::string_view id, const std::optional<Math::Vector2>& at = std::nullopt);
    /// Starts dragging the entry with `id` (needs a running PRISM application).
    void BeginDrag(std::string_view id);

    prism::Vec2 measure(prism::Vec2 available) override;
    void arrange(prism::Rect r) override;
    void paint(prism::Canvas& c) override;

private:
    void Rebuild();
    std::function<std::vector<WidgetPaletteEntry>()> m_provider;
    std::vector<WidgetPaletteEntry> m_entries;
    std::string m_query;
    std::shared_ptr<prism::TextInput> m_search;
    std::shared_ptr<prism::ScrollView> m_scroll;
    std::shared_ptr<prism::Box> m_list;
    std::shared_ptr<prism::Box> m_root;
};

} // namespace AE::Editor
