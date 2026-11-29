// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "plugin_manager.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include <gtest/gtest.h>

namespace AE::Plugins::Tests {
namespace {

const std::filesystem::path kValidPlugin{AE_TEST_PLUGIN_VALID_PATH};
const std::filesystem::path kBadProtocolPlugin{AE_TEST_PLUGIN_BAD_PROTOCOL_PATH};

class PluginManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / "ae_plugin_manager_tests";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "engine");
    }
    void TearDown() override { std::filesystem::remove_all(root); }

    /// A plugin folder with this manifest text and, when `library` is set, a copy of that library next to it.
    void MakePlugin(const std::string& folder, const std::string& manifest, const std::filesystem::path& library = {},
                    const std::string& libraryName = "plugin.bin") {
        const std::filesystem::path dir = root / "engine" / folder;
        std::filesystem::create_directories(dir);
        std::ofstream(dir / "plugin.json") << manifest;
        if (!library.empty()) {
            std::filesystem::copy_file(library, dir / libraryName, std::filesystem::copy_options::overwrite_existing);
        }
    }
    static std::string Manifest(const std::string& id, const std::string& libraryName = "plugin.bin") {
        return R"({"id":")" + id + R"(","displayName":"Test","version":"1.2.3","description":"d","libraries":{")" +
               std::string(PluginManager::CurrentPlatform()) + R"(":")" + libraryName + R"("}})";
    }
    std::filesystem::path root;
};

TEST_F(PluginManagerTest, ALibraryWithItsManifestIsFoundLoadedAndRemembered) {
    MakePlugin("test", Manifest("ae.test-plugin"), kValidPlugin);
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    ASSERT_EQ(manager.Plugins().size(), 1U);
    EXPECT_EQ(manager.Plugins()[0].state, PluginState::Found);
    EXPECT_EQ(manager.Plugins()[0].version, (NativePluginVersion{1U, 2U, 3U}));
    EXPECT_EQ(manager.Plugins()[0].source, "engine");

    manager.LoadAll();
    const PluginInfo* info = manager.Find("ae.test-plugin");
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->state, PluginState::Loaded) << info->reason;
    EXPECT_EQ(manager.LoadedCount(), 1U);
    EXPECT_EQ(info->capabilityIds, (std::vector<std::string>{"test.objects", "test.window"}));
    EXPECT_FALSE(manager.RestartNeeded());
}

TEST_F(PluginManagerTest, APluginSwitchedOffIsListedButNotLoaded) {
    MakePlugin("test", Manifest("ae.test-plugin"), kValidPlugin);
    PluginManager manager;
    manager.SetDisabledIds({"ae.test-plugin"});
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    const PluginInfo* info = manager.Find("ae.test-plugin");
    ASSERT_NE(info, nullptr);
    EXPECT_FALSE(info->enabled);
    EXPECT_EQ(info->state, PluginState::Disabled);
    EXPECT_EQ(manager.LoadedCount(), 0U);
}

TEST_F(PluginManagerTest, SwitchingAPluginOnOrOffAsksForARestart) {
    MakePlugin("test", Manifest("ae.test-plugin"), kValidPlugin);
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    ASSERT_EQ(manager.Find("ae.test-plugin")->state, PluginState::Loaded);
    EXPECT_TRUE(manager.SetEnabled("ae.test-plugin", false));
    EXPECT_TRUE(manager.RestartNeeded()) << "it is loaded but now switched off";
    EXPECT_EQ(manager.DisabledIds(), (std::set<std::string>{"ae.test-plugin"}));
    EXPECT_EQ(manager.Find("ae.test-plugin")->state, PluginState::Loaded) << "nothing is unloaded now";
    EXPECT_TRUE(manager.SetEnabled("ae.test-plugin", true));
    EXPECT_FALSE(manager.RestartNeeded());
    EXPECT_FALSE(manager.SetEnabled("no.such.plugin", false));
}

TEST_F(PluginManagerTest, ABrokenManifestIsListedAsFailedWithItsReason) {
    MakePlugin("nojson", "{ this is not json");
    MakePlugin("noid", R"({"version":"1.0.0"})");
    MakePlugin("badid", R"({"id":"Bad Id!","version":"1.0.0"})");
    MakePlugin("badversion", R"({"id":"ae.x","version":"one"})");
    MakePlugin("traversal", R"({"id":"ae.y","version":"1.0.0","libraries":{")" + std::string(PluginManager::CurrentPlatform()) + R"(":"../evil.so"}})");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    ASSERT_EQ(manager.Plugins().size(), 5U) << "nothing is silently left out";
    for (const PluginInfo& info : manager.Plugins()) {
        EXPECT_EQ(info.state, PluginState::Failed) << info.id;
        EXPECT_FALSE(info.reason.empty()) << info.id;
    }
    EXPECT_NE(manager.Find("nojson")->reason.find("not valid JSON"), std::string::npos);
    EXPECT_NE(manager.Find("noid")->reason.find("\"id\""), std::string::npos);
    EXPECT_NE(manager.Find("ae.y"), nullptr) << "a bad library name fails only that plugin";
    manager.LoadAll();
    EXPECT_EQ(manager.LoadedCount(), 0U);
}

TEST_F(PluginManagerTest, AManifestWithNoLibraryForThisPlatformSaysSo) {
    MakePlugin("other", R"({"id":"ae.other","version":"1.0.0","libraries":{"plan9":"x.so"}})");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    const PluginInfo* info = manager.Find("ae.other");
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->state, PluginState::NoLibrary);
    EXPECT_NE(info->reason.find(std::string(PluginManager::CurrentPlatform())), std::string::npos);
}

TEST_F(PluginManagerTest, ALibraryThatRefusesToLoadReportsTheHostsMessageAndTheOthersStillLoad) {
    MakePlugin("bad", Manifest("ae.bad"), kBadProtocolPlugin);
    MakePlugin("good", Manifest("ae.test-plugin"), kValidPlugin);
    MakePlugin("missing", Manifest("ae.missing", "not-there.bin"));
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    EXPECT_EQ(manager.Find("ae.bad")->state, PluginState::Failed);
    EXPECT_FALSE(manager.Find("ae.bad")->reason.empty());
    EXPECT_EQ(manager.Find("ae.missing")->state, PluginState::Failed);
    EXPECT_EQ(manager.Find("ae.test-plugin")->state, PluginState::Loaded) << "one failure does not stop the rest";
    EXPECT_EQ(manager.LoadedCount(), 1U);
}

TEST_F(PluginManagerTest, ALibraryThatIsAnotherPluginThanItsFolderSaysIsRefused) {
    // The valid fixture declares "ae.test-plugin"; the folder claims another id.
    MakePlugin("liar", Manifest("ae.not-the-one"), kValidPlugin);
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    const PluginInfo* info = manager.Find("ae.not-the-one");
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->state, PluginState::Failed);
    EXPECT_NE(info->reason.find("ae.test-plugin"), std::string::npos);
    EXPECT_EQ(manager.LoadedCount(), 0U) << "it was put back";
}

TEST_F(PluginManagerTest, TheSameIdTwiceKeepsTheFirstAndFailsTheSecond) {
    std::filesystem::create_directories(root / "project");
    MakePlugin("test", Manifest("ae.test-plugin"), kValidPlugin);
    const std::filesystem::path other = root / "project" / "copy";
    std::filesystem::create_directories(other);
    std::ofstream(other / "plugin.json") << Manifest("ae.test-plugin");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.Discover(root / "project", "project", PluginManager::CurrentPlatform());
    ASSERT_EQ(manager.Plugins().size(), 2U);
    EXPECT_NE(manager.Plugins()[0].state, PluginState::Failed);
    EXPECT_EQ(manager.Plugins()[1].state, PluginState::Failed);
    EXPECT_EQ(manager.Plugins()[1].source, "project");
}

TEST_F(PluginManagerTest, AMissingPluginsFolderIsNoPluginsNotAnError) {
    PluginManager manager;
    manager.Discover(root / "does-not-exist", "project", PluginManager::CurrentPlatform());
    EXPECT_TRUE(manager.Plugins().empty());
}

TEST_F(PluginManagerTest, TheSwitchedOffListRoundTripsThroughItsFile) {
    const std::filesystem::path file = root / "settings" / "plugins.json";
    EXPECT_TRUE(PluginManager::ReadDisabledIds(file).empty()) << "no file: nothing switched off";
    ASSERT_TRUE(PluginManager::WriteDisabledIds(file, {"ae.b", "ae.a"}));
    EXPECT_EQ(PluginManager::ReadDisabledIds(file), (std::set<std::string>{"ae.a", "ae.b"}));
    {
        std::ofstream(file) << "{ broken";
    }
    EXPECT_TRUE(PluginManager::ReadDisabledIds(file).empty()) << "a damaged file is an empty list";
    {
        std::ofstream(file) << R"({"disabled":["ok.id",42,"Bad Id"]})";
    }
    EXPECT_EQ(PluginManager::ReadDisabledIds(file), (std::set<std::string>{"ok.id"}));
}

TEST_F(PluginManagerTest, SavingWritesTheSwitchedOffListToTheSettingsFile) {
    MakePlugin("test", Manifest("ae.test-plugin"), kValidPlugin);
    PluginManager manager;
    EXPECT_FALSE(manager.SaveSettings()) << "no settings file yet";
    manager.SetSettingsFile(root / "project" / "Plugins" / "plugins.json");
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    ASSERT_TRUE(manager.SetEnabled("ae.test-plugin", false));
    ASSERT_TRUE(manager.SaveSettings());
    EXPECT_EQ(PluginManager::ReadDisabledIds(manager.SettingsFile()), (std::set<std::string>{"ae.test-plugin"}));
    ASSERT_TRUE(manager.SetEnabled("ae.test-plugin", true));
    ASSERT_TRUE(manager.SaveSettings());
    EXPECT_TRUE(PluginManager::ReadDisabledIds(manager.SettingsFile()).empty());
}

TEST_F(PluginManagerTest, TheManifestsCategoryAuthorUrlAndFlagsAreKept) {
    MakePlugin("rich", R"({"id":"ae.rich","version":"2.0.0","category":"Input","author":"Westward Studio","url":"https://example.org/rich","experimental":true,"enabledByDefault":false})");
    MakePlugin("plain", R"({"id":"ae.plain","version":"1.0.0"})");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    const PluginInfo* rich = manager.Find("ae.rich");
    ASSERT_NE(rich, nullptr);
    EXPECT_EQ(rich->category, "Input");
    EXPECT_EQ(rich->author, "Westward Studio");
    EXPECT_EQ(rich->url, "https://example.org/rich");
    EXPECT_TRUE(rich->experimental);
    EXPECT_FALSE(rich->enabledByDefault);
    EXPECT_FALSE(rich->enabled) << "off until switched on";
    const PluginInfo* plain = manager.Find("ae.plain");
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(plain->category, "Other");
    EXPECT_FALSE(plain->experimental);
    EXPECT_TRUE(plain->enabledByDefault);
    EXPECT_TRUE(plain->enabled);
}

TEST_F(PluginManagerTest, TheManifestsIconIsAFileInThePluginsFolder) {
    MakePlugin("shown", R"({"id":"ae.shown","version":"1.0.0","icon":"thumb.PNG"})");
    MakePlugin("odd", R"({"id":"ae.odd","version":"1.0.0","icon":"notes.txt"})");
    MakePlugin("none", R"({"id":"ae.none","version":"1.0.0"})");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    const PluginInfo* shown = manager.Find("ae.shown");
    ASSERT_NE(shown, nullptr);
    EXPECT_EQ(shown->icon, root / "engine" / "shown" / "thumb.PNG") << "the file need not exist yet; the window shows a tile without it";
    EXPECT_EQ(manager.Find("ae.odd")->icon, std::filesystem::path{}) << "not a picture kind: no icon, and no failure";
    EXPECT_NE(manager.Find("ae.odd")->state, PluginState::Failed);
    EXPECT_EQ(manager.Find("ae.none")->icon, std::filesystem::path{});
}

TEST_F(PluginManagerTest, AnIconNameThatLeavesThePluginsFolderIsRefused) {
    MakePlugin("up", R"({"id":"ae.up","version":"1.0.0","icon":"../secret.png"})");
    MakePlugin("deep", R"({"id":"ae.deep","version":"1.0.0","icon":"sub/thumb.png"})");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    for (const char* id : {"ae.up", "ae.deep"}) {
        const PluginInfo* info = manager.Find(id);
        ASSERT_NE(info, nullptr) << id;
        EXPECT_EQ(info->state, PluginState::Failed);
        EXPECT_NE(info->reason.find("icon"), std::string::npos);
        EXPECT_TRUE(info->icon.empty());
    }
}

TEST_F(PluginManagerTest, APluginOffByDefaultIsRememberedAsSwitchedOnAndRoundTrips) {
    MakePlugin("rich", R"({"id":"ae.rich","version":"2.0.0","enabledByDefault":false})");
    PluginManager manager;
    manager.SetSettingsFile(root / "settings" / "plugins.json");
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    ASSERT_TRUE(manager.SetEnabled("ae.rich", true));
    EXPECT_TRUE(manager.DisabledIds().empty());
    EXPECT_EQ(manager.EnabledIds(), (std::set<std::string>{"ae.rich"}));
    ASSERT_TRUE(manager.SaveSettings());
    EXPECT_EQ(PluginManager::ReadEnabledIds(manager.SettingsFile()), (std::set<std::string>{"ae.rich"}));

    PluginManager again;
    again.SetEnabledIds(PluginManager::ReadEnabledIds(manager.SettingsFile()));
    again.SetDisabledIds(PluginManager::ReadDisabledIds(manager.SettingsFile()));
    again.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    EXPECT_TRUE(again.Find("ae.rich")->enabled);
    ASSERT_TRUE(again.SetEnabled("ae.rich", false));
    EXPECT_TRUE(again.EnabledIds().empty());
    EXPECT_TRUE(again.DisabledIds().empty()) << "off is its default: nothing to remember";
}

TEST_F(PluginManagerTest, APluginForOtherPlatformsIsListedAsUnsupportedAndNeverLoaded) {
    MakePlugin("other", R"({"id":"ae.other","version":"1.0.0","platforms":["plan9","haiku"]})");
    MakePlugin("this", "{\"id\":\"ae.this\",\"version\":\"1.0.0\",\"platforms\":[\"" + std::string(PluginManager::CurrentPlatform()) + "\"]}");
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    EXPECT_EQ(manager.Find("ae.other")->state, PluginState::Unsupported);
    EXPECT_NE(manager.Find("ae.other")->reason.find("plan9, haiku"), std::string::npos);
    EXPECT_NE(manager.Find("ae.this")->state, PluginState::Unsupported);
    manager.LoadAll();
    EXPECT_EQ(manager.Find("ae.other")->state, PluginState::Unsupported) << "LoadAll leaves it alone";
}

TEST_F(PluginManagerTest, APluginThatNeedsAnotherSaysWhyItCannotLoad) {
    const std::string library = R"(,"libraries":{")" + std::string(PluginManager::CurrentPlatform()) + R"(":"plugin.bin"}})";
    MakePlugin("needs-missing", R"({"id":"ae.a","version":"1.0.0","dependencies":["ae.not-installed"])" + library);
    MakePlugin("needs-old", R"({"id":"ae.b","version":"1.0.0","dependencies":[{"id":"ae.c","version":"2.0.0"}])" + library);
    MakePlugin("old", R"({"id":"ae.c","version":"1.5.0"})");
    MakePlugin("needs-off", R"({"id":"ae.d","version":"1.0.0","dependencies":["ae.e"])" + library);
    MakePlugin("off", R"({"id":"ae.e","version":"1.0.0"})");
    PluginManager manager;
    manager.SetDisabledIds({"ae.e"});
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    EXPECT_EQ(manager.Find("ae.a")->state, PluginState::Failed);
    EXPECT_NE(manager.Find("ae.a")->reason.find("ae.not-installed, which is not installed"), std::string::npos);
    EXPECT_NE(manager.Find("ae.b")->reason.find("2.0.0 or newer; this is 1.5.0"), std::string::npos);
    EXPECT_NE(manager.Find("ae.d")->reason.find("ae.e, which is switched off"), std::string::npos);
}

TEST_F(PluginManagerTest, DependenciesLoadFirstAndACycleIsCaught) {
    // The valid fixture is "ae.test-plugin": the second plugin needs it and uses a library that refuses to
    // load, so its own reason (not a dependency one) shows that the dependency was loaded first.
    MakePlugin("base", Manifest("ae.test-plugin"), kValidPlugin);
    MakePlugin("top", R"({"id":"ae.top","version":"1.0.0","dependencies":["ae.test-plugin"],"libraries":{")" +
                          std::string(PluginManager::CurrentPlatform()) + R"(":"plugin.bin"}})",
               kBadProtocolPlugin);
    // listed first alphabetically, so a plain in-order pass would try it before its dependency
    MakePlugin("aaa-cycle-1", R"({"id":"ae.cycle1","version":"1.0.0","dependencies":["ae.cycle2"],"libraries":{")" +
                                  std::string(PluginManager::CurrentPlatform()) + R"(":"plugin.bin"}})",
               kValidPlugin);
    MakePlugin("aaa-cycle-2", R"({"id":"ae.cycle2","version":"1.0.0","dependencies":["ae.cycle1"],"libraries":{")" +
                                  std::string(PluginManager::CurrentPlatform()) + R"(":"plugin.bin"}})",
               kValidPlugin);
    PluginManager manager;
    manager.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    manager.LoadAll();
    EXPECT_EQ(manager.Find("ae.test-plugin")->state, PluginState::Loaded);
    const PluginInfo* top = manager.Find("ae.top");
    ASSERT_NE(top, nullptr);
    EXPECT_EQ(top->state, PluginState::Failed);
    EXPECT_EQ(top->reason.find("Needs"), std::string::npos) << "it got as far as loading its own library: " << top->reason;
    EXPECT_NE(manager.Find("ae.cycle1")->reason.find("cycle"), std::string::npos);
    EXPECT_NE(manager.Find("ae.cycle2")->reason.find("cycle"), std::string::npos);
}

TEST_F(PluginManagerTest, PlansSayWhichOthersGoWithAPluginBeingSwitchedOnOrOff) {
    MakePlugin("a", R"({"id":"ae.a","version":"1.0.0","dependencies":["ae.b"]})");
    MakePlugin("b", R"({"id":"ae.b","version":"1.0.0","dependencies":["ae.c"]})");
    MakePlugin("c", R"({"id":"ae.c","version":"1.0.0"})");
    MakePlugin("d", R"({"id":"ae.d","version":"1.0.0"})");
    {
        PluginManager off;
        off.SetDisabledIds({"ae.a", "ae.b", "ae.c", "ae.d"});
        off.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
        EXPECT_EQ(off.PlanEnable("ae.a"), (std::vector<std::string>{"ae.c", "ae.b", "ae.a"})) << "what it needs first";
        EXPECT_EQ(off.PlanEnable("ae.d"), (std::vector<std::string>{"ae.d"}));
        EXPECT_TRUE(off.PlanEnable("no.such").empty());
    }
    PluginManager on;
    on.Discover(root / "engine", "engine", PluginManager::CurrentPlatform());
    EXPECT_EQ(on.PlanDisable("ae.c"), (std::vector<std::string>{"ae.a", "ae.b", "ae.c"})) << "what needs it goes first";
    EXPECT_EQ(on.PlanDisable("ae.a"), (std::vector<std::string>{"ae.a"}));
    EXPECT_EQ(on.DependentsOf("ae.b"), (std::vector<std::string>{"ae.a"}));
    ASSERT_TRUE(on.SetEnabled("ae.b", false));
    EXPECT_EQ(on.PlanDisable("ae.c"), (std::vector<std::string>{"ae.a", "ae.c"})) << "one already off is left out";
}

TEST_F(PluginManagerTest, ANewPluginStartsAsAFolderWithAManifestThatDiscoveryReads) {
    EXPECT_EQ(PluginManager::SlugOf("My Tool!"), "my-tool");
    EXPECT_EQ(PluginManager::SlugOf("  Touch   Controls v2 "), "touch-controls-v2");
    EXPECT_TRUE(PluginManager::SlugOf("!!!").empty());
    const PluginManager::CreateResult made = PluginManager::CreateSkeleton(root / "project", "My Tool", "Input", "Does a thing.");
    ASSERT_TRUE(made.created) << made.message;
    EXPECT_EQ(made.id, "local.my-tool");
    EXPECT_TRUE(std::filesystem::is_regular_file(made.directory / "plugin.json"));
    PluginManager manager;
    manager.Discover(root / "project", "project", PluginManager::CurrentPlatform());
    const PluginInfo* info = manager.Find("local.my-tool");
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->displayName, "My Tool");
    EXPECT_EQ(info->category, "Input");
    EXPECT_EQ(info->description, "Does a thing.");
    EXPECT_EQ(info->version, (NativePluginVersion{0U, 1U, 0U}));
    manager.LoadAll();
    EXPECT_EQ(manager.Find("local.my-tool")->state, PluginState::NoLibrary) << "it has no library yet";
}

TEST_F(PluginManagerTest, ANewPluginIsRefusedWithoutANameOrOverAnExistingFolder) {
    const PluginManager::CreateResult none = PluginManager::CreateSkeleton(root / "project", "***", "Input");
    EXPECT_FALSE(none.created);
    EXPECT_FALSE(none.message.empty());
    ASSERT_TRUE(PluginManager::CreateSkeleton(root / "project", "Twin", "").created);
    const PluginManager::CreateResult again = PluginManager::CreateSkeleton(root / "project", "twin", "");
    EXPECT_FALSE(again.created);
    EXPECT_NE(again.message.find("already exists"), std::string::npos);
    PluginManager manager;
    manager.Discover(root / "project", "project", PluginManager::CurrentPlatform());
    ASSERT_EQ(manager.Plugins().size(), 1U) << "nothing was changed";
    EXPECT_EQ(manager.Plugins()[0].category, "Other") << "no category means Other";
}

} // namespace
} // namespace AE::Plugins::Tests
