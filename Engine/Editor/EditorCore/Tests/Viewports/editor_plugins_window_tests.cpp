// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <filesystem>
#include <fstream>
#include <vector>

#include <gtest/gtest.h>

#include "editor_plugins_window.h"

namespace AE::Editor {
namespace {

Plugins::PluginInfo Make(const std::string& id, const std::string& name, const Plugins::PluginState state, const std::string& category = "Other",
                         const std::string& source = "engine") {
    Plugins::PluginInfo info;
    info.id = id;
    info.displayName = name;
    info.version = Plugins::NativePluginVersion{1U, 2U, 3U};
    info.source = source;
    info.category = category;
    info.state = state;
    return info;
}

std::vector<Plugins::PluginInfo> Sample() {
    Plugins::PluginInfo touch = Make("ae.touch-controls", "Touch Controls", Plugins::PluginState::Loaded, "Input");
    touch.capabilityIds = {"ui.widget", "input.touch"};
    touch.description = "On-screen buttons and sticks.\nSecond line that is not shown in the list.";
    touch.author = "Westward Studio";
    Plugins::PluginInfo off = Make("ae.motion", "Motion Matching", Plugins::PluginState::Disabled, "Animation", "project");
    off.enabled = false;
    Plugins::PluginInfo broken = Make("ae.broken", "Broken", Plugins::PluginState::Failed, "Input", "project");
    broken.reason = "plugin.json: it has no \"id\"";
    Plugins::PluginInfo nolib = Make("ae.nolib", "No Library", Plugins::PluginState::NoLibrary, "Tools");
    Plugins::PluginInfo other = Make("ae.mac", "Mac Only", Plugins::PluginState::Unsupported, "Tools");
    return {touch, off, broken, nolib, other};
}

TEST(EditorPluginsWindowTest, EveryPluginIsARowWithItsStateReasonAndHealth) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    const std::vector<PluginRow> rows = MakePluginRows(plugins, "");
    ASSERT_EQ(rows.size(), 5U);
    // By name: Broken, Mac Only, Motion Matching, No Library, Touch Controls.
    EXPECT_EQ(rows[0].name, "Broken");
    EXPECT_EQ(rows[0].health, PluginHealth::Error);
    EXPECT_EQ(rows[0].reason, "plugin.json: it has no \"id\"");
    EXPECT_EQ(rows[1].status, "Other platform");
    EXPECT_EQ(rows[1].health, PluginHealth::Off) << "another platform is nothing wrong";
    EXPECT_EQ(rows[2].status, "Switched off");
    EXPECT_EQ(rows[2].health, PluginHealth::Off);
    EXPECT_FALSE(rows[2].enabled);
    EXPECT_EQ(rows[3].health, PluginHealth::Warning);
    EXPECT_EQ(rows[3].status, "No library");
    EXPECT_EQ(rows[4].name, "Touch Controls");
    EXPECT_EQ(rows[4].version, "1.2.3");
    EXPECT_EQ(rows[4].status, "Loaded");
    EXPECT_EQ(rows[4].health, PluginHealth::Good);
    EXPECT_EQ(rows[4].summary, "On-screen buttons and sticks.") << "only the first line, for the list";
}

TEST(EditorPluginsWindowTest, TheRowCarriesTheNamedPictureFileOrNothing) {
    Plugins::PluginInfo with = Make("a.with", "With", Plugins::PluginState::Loaded);
    with.icon = std::filesystem::path("/plugins/with/thumb.png");
    const Plugins::PluginInfo without = Make("a.without", "Without", Plugins::PluginState::Loaded);
    const std::vector<Plugins::PluginInfo> plugins{with, without};
    const std::vector<PluginRow> rows = MakePluginRows(plugins, "");
    ASSERT_EQ(rows.size(), 2U);
    EXPECT_EQ(rows[0].name, "With");
    EXPECT_EQ(rows[0].icon, "/plugins/with/thumb.png");
    EXPECT_TRUE(rows[1].icon.empty());
}

TEST(EditorPluginsWindowTest, AChangeWaitingForARestartShowsAsPending) {
    Plugins::PluginInfo loadedButNowOff = Make("a", "A", Plugins::PluginState::Loaded);
    loadedButNowOff.enabled = false;
    EXPECT_EQ(HealthOf(loadedButNowOff), PluginHealth::Pending);
    Plugins::PluginInfo onButNotLoaded = Make("b", "B", Plugins::PluginState::Disabled);
    onButNotLoaded.enabled = true;
    EXPECT_EQ(HealthOf(onButNotLoaded), PluginHealth::Pending);
}

TEST(EditorPluginsWindowTest, TheSearchLooksAtNameIdDescriptionAuthorCategorySourceStatusAndCapabilities) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    EXPECT_EQ(MakePluginRows(plugins, "touch").size(), 1U);
    EXPECT_EQ(MakePluginRows(plugins, "on-screen").size(), 1U) << "the description";
    EXPECT_EQ(MakePluginRows(plugins, "westward").size(), 1U) << "the author";
    EXPECT_EQ(MakePluginRows(plugins, "animation").size(), 1U) << "the category";
    EXPECT_EQ(MakePluginRows(plugins, "PROJECT").size(), 2U) << "the source, any case";
    EXPECT_EQ(MakePluginRows(plugins, "failed").size(), 1U);
    EXPECT_EQ(MakePluginRows(plugins, "switched off").size(), 1U) << "every word must match";
    EXPECT_EQ(MakePluginRows(plugins, "input.touch").size(), 1U);
    EXPECT_TRUE(MakePluginRows(plugins, "nothing like it").empty());
    EXPECT_EQ(MakePluginRows(plugins, "   ").size(), 5U);
}

TEST(EditorPluginsWindowTest, TheTreeHoldsAllPluginsThenEachSourceWithItsCategoriesAndCounts) {
    const std::vector<PluginTreeNode> tree = PluginTree(Sample());
    // All, Project (Animation 1, Input 1), Engine (Input 1, Tools 2).
    ASSERT_EQ(tree.size(), 7U);
    EXPECT_EQ(tree[0].label, "All plugins");
    EXPECT_EQ(tree[0].count, 5U);
    EXPECT_TRUE(tree[0].section);
    EXPECT_EQ(tree[1].label, "Project");
    EXPECT_EQ(tree[1].count, 2U);
    EXPECT_TRUE(tree[1].section);
    EXPECT_EQ(tree[2].label, "Animation");
    EXPECT_FALSE(tree[2].section);
    EXPECT_EQ(tree[2].scope, (PluginScope{"project", "Animation"}));
    EXPECT_EQ(tree[3].label, "Input");
    EXPECT_EQ(tree[4].label, "Engine");
    EXPECT_EQ(tree[4].count, 3U);
    EXPECT_EQ(tree[5].label, "Input");
    EXPECT_EQ(tree[5].count, 1U);
    EXPECT_EQ(tree[6].label, "Tools");
    EXPECT_EQ(tree[6].count, 2U);
}

TEST(EditorPluginsWindowTest, ASourceWithNoPluginsIsNotInTheTree) {
    const std::vector<Plugins::PluginInfo> plugins{Make("a", "A", Plugins::PluginState::Loaded, "Core", "engine")};
    const std::vector<PluginTreeNode> tree = PluginTree(plugins);
    ASSERT_EQ(tree.size(), 3U);
    EXPECT_EQ(tree[1].label, "Engine");
}

TEST(EditorPluginsWindowTest, AScopeAndAFilterNarrowTheList) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    EXPECT_EQ(MakePluginRows(plugins, "", PluginScope{"project", ""}).size(), 2U);
    EXPECT_EQ(MakePluginRows(plugins, "", PluginScope{"", "Input"}).size(), 2U);
    EXPECT_EQ(MakePluginRows(plugins, "", PluginScope{"project", "Input"}).size(), 1U);
    EXPECT_EQ(MakePluginRows(plugins, "", PluginScope{"", "Input"}, PluginFilter::NeedsAttention).size(), 1U) << "only the failed one";
    EXPECT_EQ(MakePluginRows(plugins, "", {}, PluginFilter::NeedsAttention).size(), 2U) << "failed and no library";
    EXPECT_EQ(MakePluginRows(plugins, "", {}, PluginFilter::Disabled).size(), 1U);
    EXPECT_EQ(MakePluginRows(plugins, "", {}, PluginFilter::Enabled).size(), 4U);
    EXPECT_EQ(MakePluginRows(plugins, "controls", PluginScope{"", "Animation"}).size(), 0U) << "search and scope both apply";
}

TEST(EditorPluginsWindowTest, TheViewOptionsHideExperimentalAndOtherPlatformPlugins) {
    std::vector<Plugins::PluginInfo> plugins = Sample();
    plugins[0].experimental = true;
    PluginViewOptions options;
    options.showExperimental = false;
    EXPECT_EQ(MakePluginRows(plugins, "", {}, PluginFilter::All, options).size(), 4U);
    options = PluginViewOptions{};
    options.showOtherPlatforms = false;
    EXPECT_EQ(MakePluginRows(plugins, "", {}, PluginFilter::All, options).size(), 4U) << "the Mac-only one";
    EXPECT_TRUE(MakePluginRows(plugins, "")[4].experimental);
}

TEST(EditorPluginsWindowTest, TextIsWrappedAtSpacesAndKeepsItsOwnLineBreaks) {
    EXPECT_EQ(WrapText("one two three four", 9), (std::vector<std::string>{"one two", "three", "four"}));
    EXPECT_EQ(WrapText("short", 40), (std::vector<std::string>{"short"}));
    EXPECT_EQ(WrapText("a\nb", 40), (std::vector<std::string>{"a", "b"})) << "its own line breaks stay";
    EXPECT_EQ(WrapText("a\n\nb", 40), (std::vector<std::string>{"a", "", "b"})) << "and so does an empty line";
    EXPECT_EQ(WrapText("abcdefghijklmnop", 8), (std::vector<std::string>{"abcdefgh", "ijklmnop"})) << "a long word is cut";
    EXPECT_EQ(WrapText("", 10), (std::vector<std::string>{""}));
    for (const std::string& line : WrapText("a long sentence that has to go over several lines of forty columns or fewer, honestly", 40)) {
        EXPECT_LE(line.size(), 40U);
    }
}

TEST(EditorPluginsWindowTest, AnUnnamedPluginIsShownByItsIdAndAnUncategorisedOneIsOther) {
    std::vector<Plugins::PluginInfo> plugins{Make("ae.anonymous", "", Plugins::PluginState::Found, "")};
    const std::vector<PluginRow> rows = MakePluginRows(plugins, "");
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].name, "ae.anonymous");
    EXPECT_EQ(rows[0].category, "Other");
}

TEST(EditorPluginsWindowTest, TheSummaryCountsWhatLoadedAndWhatDidNotAndAsksForARestart) {
    const std::vector<Plugins::PluginInfo> plugins = Sample();
    EXPECT_EQ(PluginSummary(plugins, false), "5 plugins, 1 loaded, 2 not loaded");
    EXPECT_EQ(PluginSummary(plugins, true), "5 plugins, 1 loaded, 2 not loaded  -  restart the editor for the change to take effect");
    EXPECT_EQ(PluginSummary({}, false), "0 plugins, 0 loaded");
    const std::vector<Plugins::PluginInfo> one{Make("a.b", "A", Plugins::PluginState::Loaded)};
    EXPECT_EQ(PluginSummary(one, false), "1 plugin, 1 loaded");
}

class PluginDetailsTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / "ae_plugin_window_tests";
        std::filesystem::remove_all(root);
        Write("base", R"({"id":"ae.base","displayName":"Base","version":"1.0.0","category":"Core","description":"The base.","author":"Me","platforms":["linux","windows"]})");
        Write("user", R"({"id":"ae.user","displayName":"User","version":"2.0.0","experimental":true,"dependencies":[{"id":"ae.base","version":"1.0.0"},"ae.ghost"]})");
        manager.Discover(root, "project", "linux");
    }
    void TearDown() override { std::filesystem::remove_all(root); }
    void Write(const std::string& folder, const std::string& manifest) {
        std::filesystem::create_directories(root / folder);
        std::ofstream(root / folder / "plugin.json") << manifest;
    }
    std::filesystem::path root;
    Plugins::PluginManager manager;
};

TEST_F(PluginDetailsTest, TheDetailsGatherWhatThePaneShows) {
    const PluginDetails base = MakePluginDetails(manager, "ae.base");
    ASSERT_TRUE(base.found);
    EXPECT_EQ(base.row.name, "Base");
    EXPECT_EQ(base.description, "The base.");
    EXPECT_EQ(base.author, "Me");
    EXPECT_EQ(base.platforms, "linux, windows");
    EXPECT_NE(base.folder.find("base"), std::string::npos);
    EXPECT_EQ(base.neededBy, (std::vector<std::string>{"User"}));
    const PluginDetails user = MakePluginDetails(manager, "ae.user");
    ASSERT_EQ(user.dependencies.size(), 2U);
    EXPECT_NE(user.dependencies[0].find("Base 1.0.0 or newer"), std::string::npos);
    EXPECT_NE(user.dependencies[1].find("ae.ghost - not installed"), std::string::npos);
    EXPECT_EQ(user.platforms, "all");
    EXPECT_FALSE(MakePluginDetails(manager, "nope").found);
}

TEST_F(PluginDetailsTest, SwitchingOnAPluginThatNeedsAnotherAsksAboutIt) {
    manager.SetDisabledIds({"ae.base", "ae.user"});
    const PluginToggleAdvice advice = AdviseToggle(manager, "ae.user", true);
    EXPECT_EQ(advice.alsoChange, (std::vector<std::string>{"ae.base"}));
    EXPECT_TRUE(advice.experimentalWarning);
    EXPECT_NE(advice.question.find("User needs Base. Switch on it too?"), std::string::npos);
    EXPECT_NE(advice.question.find("experimental"), std::string::npos) << "both questions in one";
}

TEST_F(PluginDetailsTest, SwitchingOffAPluginAnotherNeedsAsksAboutThatOne) {
    const PluginToggleAdvice advice = AdviseToggle(manager, "ae.base", false);
    EXPECT_EQ(advice.alsoChange, (std::vector<std::string>{"ae.user"}));
    EXPECT_FALSE(advice.experimentalWarning);
    EXPECT_NE(advice.question.find("User needs Base. Switch it off too?"), std::string::npos);
}

TEST_F(PluginDetailsTest, NothingIsAskedWhenNothingFollowsAndNothingIsExperimental) {
    manager.SetDisabledIds({"ae.base"});
    const PluginToggleAdvice onBase = AdviseToggle(manager, "ae.base", true);
    EXPECT_TRUE(onBase.alsoChange.empty());
    EXPECT_TRUE(onBase.question.empty());
    const PluginToggleAdvice offUser = AdviseToggle(manager, "ae.user", false);
    EXPECT_TRUE(offUser.alsoChange.empty());
    EXPECT_TRUE(offUser.question.empty()) << "switching an experimental plugin off needs no warning";
    EXPECT_TRUE(AdviseToggle(manager, "nope", true).question.empty());
}

} // namespace
} // namespace AE::Editor
