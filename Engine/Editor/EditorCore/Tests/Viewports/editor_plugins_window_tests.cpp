// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <vector>

#include <gtest/gtest.h>

#include "editor_plugins_window.h"

namespace AE::Editor {
namespace {

Plugins::PluginInfo Make(const std::string& id, const std::string& name, const Plugins::PluginState state, const std::string& source = "engine") {
    Plugins::PluginInfo info;
    info.id = id;
    info.displayName = name;
    info.version = Plugins::NativePluginVersion{1U, 2U, 3U};
    info.source = source;
    info.state = state;
    return info;
}

std::vector<Plugins::PluginInfo> Sample() {
    Plugins::PluginInfo touch = Make("ae.touch-controls", "Touch Controls", Plugins::PluginState::Loaded);
    touch.capabilityIds = {"ui.widget", "input.touch"};
    Plugins::PluginInfo off = Make("ae.motion", "Motion Matching", Plugins::PluginState::Disabled, "project");
    off.enabled = false;
    Plugins::PluginInfo broken = Make("ae.broken", "Broken", Plugins::PluginState::Failed, "project");
    broken.reason = "plugin.json: it has no \"id\"";
    return {touch, off, broken};
}

TEST(EditorPluginsWindowTest, EveryPluginIsARowWithItsStateAndItsReason) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    const std::vector<PluginRow> rows = MakePluginRows(plugins, "");
    ASSERT_EQ(rows.size(), 3U);
    EXPECT_EQ(rows[0].name, "Touch Controls");
    EXPECT_EQ(rows[0].version, "1.2.3");
    EXPECT_EQ(rows[0].status, "Loaded");
    EXPECT_EQ(rows[0].capabilities, "ui.widget, input.touch");
    EXPECT_TRUE(rows[0].enabled);
    EXPECT_EQ(rows[1].status, "Switched off");
    EXPECT_FALSE(rows[1].enabled);
    EXPECT_EQ(rows[2].status, "Failed");
    EXPECT_EQ(rows[2].reason, "plugin.json: it has no \"id\"");
}

TEST(EditorPluginsWindowTest, TheSearchLooksAtNameIdSourceStatusAndCapabilities) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    EXPECT_EQ(MakePluginRows(plugins, "touch").size(), 1U) << "name, id and a capability all say touch";
    EXPECT_EQ(MakePluginRows(plugins, "PROJECT").size(), 2U) << "the source, any case";
    EXPECT_EQ(MakePluginRows(plugins, "failed").size(), 1U);
    EXPECT_EQ(MakePluginRows(plugins, "switched off").size(), 1U) << "every word must match";
    EXPECT_EQ(MakePluginRows(plugins, "ui.widget").size(), 1U);
    EXPECT_TRUE(MakePluginRows(plugins, "nothing like it").empty());
    EXPECT_EQ(MakePluginRows(plugins, "   ").size(), 3U);
}

TEST(EditorPluginsWindowTest, AnUnnamedPluginIsShownByItsId) {
    std::vector<Plugins::PluginInfo> plugins{Make("ae.anonymous", "", Plugins::PluginState::Found)};
    const std::vector<PluginRow> rows = MakePluginRows(plugins, "");
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].name, "ae.anonymous");
}

TEST(EditorPluginsWindowTest, TheSummaryCountsWhatLoadedAndWhatDidNotAndAsksForARestart) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    EXPECT_EQ(PluginSummary(plugins, false), "3 plugins, 1 loaded, 1 not loaded");
    EXPECT_EQ(PluginSummary(plugins, true), "3 plugins, 1 loaded, 1 not loaded  -  restart the editor for the change to take effect");
    EXPECT_EQ(PluginSummary({}, false), "0 plugins, 0 loaded");
    const std::vector<Plugins::PluginInfo> one{Make("a.b", "A", Plugins::PluginState::Loaded)};
    EXPECT_EQ(PluginSummary(one, false), "1 plugin, 1 loaded");
}

} // namespace
} // namespace AE::Editor
