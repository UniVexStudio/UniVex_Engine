// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "editor_widget_palette.h"

namespace AE::Editor {
namespace {

std::vector<WidgetPaletteEntry> MakeEntries(std::vector<std::string>* made = nullptr) {
    const auto entry = [made](const char* id, const char* category, const WidgetKind kind, const char* label) {
        WidgetPaletteEntry e;
        e.id = id;
        e.category = category;
        e.kind = kind;
        e.label = label;
        e.create = [made, id = std::string(id)](const std::optional<Math::Vector2>& at) {
            if (made != nullptr) {
                made->push_back(id + (at.has_value() ? "@" + std::to_string(static_cast<int>(at->x)) + "," + std::to_string(static_cast<int>(at->y)) : "@free"));
            }
        };
        return e;
    };
    return {entry("Text", "COMMON", WidgetKind::Text, "Text"),         entry("Button", "COMMON", WidgetKind::Button, "Button"),
            entry("Image", "COMMON", WidgetKind::Image, "Image"),     entry("CheckBox", "INPUT", WidgetKind::CheckBox, "CheckBox"),
            entry("Slider", "INPUT", WidgetKind::Slider, "Slider"),   entry("ProgressBar", "FEEDBACK", WidgetKind::ProgressBar, "ProgressBar"),
            entry("VerticalBox", "PANEL", WidgetKind::VerticalBox, "VerticalBox")};
}

TEST(WidgetPaletteTest, AnEmptySearchListsEverythingInPaletteOrder) {
    const std::vector<WidgetPaletteEntry> entries = MakeEntries();
    const std::vector<std::size_t> shown = FilterWidgetPalette(entries, "");
    ASSERT_EQ(shown.size(), entries.size());
    for (std::size_t i = 0U; i < shown.size(); ++i) {
        EXPECT_EQ(shown[i], i);
    }
    EXPECT_EQ(FilterWidgetPalette(entries, "   ").size(), entries.size()) << "only spaces is no search";
}

TEST(WidgetPaletteTest, ASearchMatchesTheNameInAnyCase) {
    const std::vector<WidgetPaletteEntry> entries = MakeEntries();
    const std::vector<std::size_t> shown = FilterWidgetPalette(entries, "bOX");
    ASSERT_EQ(shown.size(), 2U);
    EXPECT_EQ(entries[shown[0]].id, "CheckBox");
    EXPECT_EQ(entries[shown[1]].id, "VerticalBox");
}

TEST(WidgetPaletteTest, ASearchAlsoMatchesTheGroupAndEveryWordMustMatch) {
    const std::vector<WidgetPaletteEntry> entries = MakeEntries();
    EXPECT_EQ(FilterWidgetPalette(entries, "input").size(), 2U) << "the group name";
    const std::vector<std::size_t> both = FilterWidgetPalette(entries, "input slider");
    ASSERT_EQ(both.size(), 1U);
    EXPECT_EQ(entries[both[0]].id, "Slider");
    EXPECT_TRUE(FilterWidgetPalette(entries, "input zzz").empty());
    EXPECT_TRUE(FilterWidgetPalette(entries, "nothinglikethis").empty());
}

TEST(WidgetPalettePanelTest, ThePanelListsWhatTheProviderGivesAndFollowsTheSearch) {
    WidgetPalettePanel panel([] { return MakeEntries(); });
    EXPECT_EQ(panel.Entries().size(), 7U);
    EXPECT_EQ(panel.Shown().size(), 7U);
    panel.SetSearch("button");
    ASSERT_EQ(panel.Shown().size(), 1U);
    EXPECT_EQ(panel.Entries()[panel.Shown()[0]].id, "Button");
    panel.SetSearch("");
    EXPECT_EQ(panel.Shown().size(), 7U);
}

TEST(WidgetPalettePanelTest, CreatingAWidgetCallsItsMakerWithTheDropPlaceOrNone) {
    std::vector<std::string> made;
    WidgetPalettePanel panel([&made] { return MakeEntries(&made); });
    EXPECT_TRUE(panel.Create("Button"));
    EXPECT_TRUE(panel.Create("Slider", Math::Vector2{640.0F, 360.0F}));
    EXPECT_FALSE(panel.Create("NoSuchWidget"));
    ASSERT_EQ(made.size(), 2U);
    EXPECT_EQ(made[0], "Button@free");
    EXPECT_EQ(made[1], "Slider@640,360");
}

} // namespace
} // namespace AE::Editor
