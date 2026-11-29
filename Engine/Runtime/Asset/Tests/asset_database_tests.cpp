// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "asset_database.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "log_sink.h"
#include "logger.h"

namespace AE::Asset::Tests {
namespace {

void WriteFixtureFile(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream file(path);
    ASSERT_TRUE(file.is_open());
    file << contents;
}

class CurrentWorkingDirectoryGuard final {
public:
    CurrentWorkingDirectoryGuard() : m_originalPath(std::filesystem::current_path()) {}

    ~CurrentWorkingDirectoryGuard() {
        std::error_code errorCode;
        std::filesystem::current_path(m_originalPath, errorCode);
    }

    CurrentWorkingDirectoryGuard(const CurrentWorkingDirectoryGuard&) = delete;
    CurrentWorkingDirectoryGuard& operator=(const CurrentWorkingDirectoryGuard&) = delete;

private:
    std::filesystem::path m_originalPath;
};

TEST(AssetDatabaseTest, GetRegisteredAssets_EmptyDatabase_ReturnsEmptySnapshot) {
    AssetDatabase database;
    EXPECT_TRUE(database.GetRegisteredAssets().empty());
}

TEST(AssetDatabaseTest, GetRegisteredAssets_SortsLexicallyThenByGuid) {
    const std::filesystem::path fixturePath = "ae_asset_database_tests_snapshot_sort.aeassetdb";
    WriteFixtureFile(
        fixturePath,
        R"({
            "0000000000000020": "assets/same.aeprefab",
            "0000000000000010": "assets/same.aeprefab",
            "0000000000000030": "assets/zebra.aeprefab",
            "0000000000000040": "assets/apple.aeprefab"
        })");

    AssetDatabase database;
    ASSERT_TRUE(database.Load(fixturePath));
    const std::vector<AssetRecord> records = database.GetRegisteredAssets();

    ASSERT_EQ(records.size(), 4U);
    EXPECT_EQ(records[0].path, std::filesystem::path("assets/apple.aeprefab"));
    EXPECT_EQ(records[0].guid, AssetGuid{0x40U});
    EXPECT_EQ(records[1].path, std::filesystem::path("assets/same.aeprefab"));
    EXPECT_EQ(records[1].guid, AssetGuid{0x10U});
    EXPECT_EQ(records[2].path, std::filesystem::path("assets/same.aeprefab"));
    EXPECT_EQ(records[2].guid, AssetGuid{0x20U});
    EXPECT_EQ(records[3].path, std::filesystem::path("assets/zebra.aeprefab"));
    EXPECT_EQ(records[3].guid, AssetGuid{0x30U});

    std::filesystem::remove(fixturePath);
}

TEST(AssetDatabaseTest, GetRegisteredAssets_ReturnsSnapshotIsolatedFromLaterRegistration) {
    AssetDatabase database;
    const AssetGuid initialGuid = database.Register("assets/initial.aeprefab");
    const std::vector<AssetRecord> snapshot = database.GetRegisteredAssets();

    static_cast<void>(database.Register("assets/later.aeprefab"));

    ASSERT_EQ(snapshot.size(), 1U);
    EXPECT_EQ(snapshot.front().guid, initialGuid);
    EXPECT_EQ(snapshot.front().path, std::filesystem::path("assets/initial.aeprefab"));
    EXPECT_EQ(database.GetRegisteredAssets().size(), 2U);
}

TEST(AssetDatabaseTest, Register_SamePathTwice_ReturnsSameGuid) {
    AssetDatabase database;
    const AssetGuid first = database.Register("meshes/cube.aemodel");
    const AssetGuid second = database.Register("meshes/cube.aemodel");
    EXPECT_EQ(first, second);
}

TEST(AssetDatabaseTest, Relocate_KeepsTheGuidAtTheNewPath) {
    AssetDatabase db;
    const AssetGuid run = db.Register("anims/Run.aeanim");
    const AssetGuid walk = db.Register("anims/Walk.aeanim");
    ASSERT_TRUE(db.Relocate(run, "anims/Sprint.aeanim"));
    EXPECT_EQ(db.Resolve(run), std::filesystem::path("anims/Sprint.aeanim"));
    EXPECT_EQ(db.Register("anims/Sprint.aeanim"), run) << "the new path is the same asset";
    EXPECT_NE(db.Register("anims/Run.aeanim"), run) << "the old path is free again";
    EXPECT_FALSE(db.Relocate(walk, "anims/Sprint.aeanim")) << "taken by another asset";
    EXPECT_FALSE(db.Relocate(AssetGuid{12345U}, "anims/X.aeanim")) << "unknown guid";
}

TEST(AssetDatabaseTest, RelocateMovedContent_RepointsEntriesToTheCurrentContentFolder) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "ae_asset_db_relocate_test";
    std::filesystem::remove_all(root);
    const std::filesystem::path content = root / "NewHome" / "Content";
    std::filesystem::create_directories(content / "Props");
    { std::ofstream(content / "Props" / "crate.aeentity") << "x"; }
    { std::ofstream(content / "Props" / "taken.aeentity") << "x"; }

    AssetDatabase database;
    // An absolute path that does not exist, as the project's old home would not any more.
    const std::filesystem::path oldContent = root / "OldHome" / "MyGame" / "Content";
    // Registered while the project lived somewhere else: gone from there, present under today's Content.
    const AssetGuid moved = database.Register(oldContent / "Props" / "crate.aeentity");
    // A relative entry belongs to its own package root, never to the process directory.
    const AssetGuid relative = database.Register("Content/Props/crate.aeentity");
    // The file at its current place already belongs to another GUID: this one is left alone.
    const AssetGuid owner = database.Register(content / "Props" / "taken.aeentity");
    const AssetGuid duplicate = database.Register(oldContent / "Props" / "taken.aeentity");

    EXPECT_EQ(database.RelocateMovedContent(content), 1U);
    EXPECT_EQ(database.Resolve(moved), (content / "Props" / "crate.aeentity").lexically_normal());
    EXPECT_EQ(database.Resolve(relative), std::filesystem::path{"Content/Props/crate.aeentity"});
    EXPECT_EQ(database.Resolve(owner), (content / "Props" / "taken.aeentity").lexically_normal());
    EXPECT_EQ(database.Resolve(duplicate), (oldContent / "Props" / "taken.aeentity").lexically_normal());
    EXPECT_EQ(database.Register(content / "Props" / "crate.aeentity"), moved)
        << "the new path now maps back to the same GUID";
    EXPECT_EQ(database.RelocateMovedContent(content), 0U) << "nothing left to move";
    std::filesystem::remove_all(root);
}

TEST(AssetDatabaseTest, Register_DifferentPaths_ReturnDifferentGuids) {
    AssetDatabase database;
    const AssetGuid first = database.Register("meshes/cube.aemodel");
    const AssetGuid second = database.Register("meshes/sphere.aemodel");
    EXPECT_NE(first, second);
}

TEST(AssetDatabaseTest, Register_EquivalentLexicalPaths_ReturnSameGuidAndNormalizedStoredPath) {
    AssetDatabase database;
    const AssetGuid first = database.Register("meshes/generated/../cube.aemodel");
    const AssetGuid second = database.Register("meshes/cube.aemodel");

    EXPECT_EQ(first, second);
    EXPECT_EQ(database.Resolve(first), std::filesystem::path("meshes/cube.aemodel"));
    const std::vector<AssetRecord> records = database.GetRegisteredAssets();
    ASSERT_EQ(records.size(), 1U);
    EXPECT_EQ(records.front().path, std::filesystem::path("meshes/cube.aemodel"));
}

TEST(AssetDatabaseTest, Register_StableRelativePath_IsIndependentOfCurrentWorkingDirectory) {
    std::error_code errorCode;
    const std::filesystem::path fixtureRoot =
        std::filesystem::absolute("ae_asset_database_tests_working_directory", errorCode);
    ASSERT_FALSE(errorCode);
    const std::filesystem::path firstWorkingDirectory = fixtureRoot / "first";
    const std::filesystem::path secondWorkingDirectory = fixtureRoot / "second";
    std::filesystem::remove_all(fixtureRoot);
    std::filesystem::create_directories(firstWorkingDirectory);
    std::filesystem::create_directories(secondWorkingDirectory);

    {
        CurrentWorkingDirectoryGuard workingDirectoryGuard;
        errorCode.clear();
        AssetDatabase database;
        std::filesystem::current_path(firstWorkingDirectory, errorCode);
        ASSERT_FALSE(errorCode);
        const AssetGuid firstGuid = database.Register("assets/tree.aeprefab");

        std::filesystem::current_path(secondWorkingDirectory, errorCode);
        ASSERT_FALSE(errorCode);
        const AssetGuid secondGuid = database.Register("assets/tree.aeprefab");

        EXPECT_EQ(firstGuid, secondGuid);
        EXPECT_EQ(database.Resolve(firstGuid), std::filesystem::path("assets/tree.aeprefab"));
    }
    std::filesystem::remove_all(fixtureRoot);
}

TEST(AssetDatabaseTest, Resolve_RoundTripsRegisteredPath) {
    AssetDatabase database;
    const AssetGuid guid = database.Register("prefabs/tree.aeprefab");
    EXPECT_EQ(database.Resolve(guid), std::filesystem::path("prefabs/tree.aeprefab"));
}

TEST(AssetDatabaseTest, Resolve_UnknownGuid_ReturnsEmptyPath) {
    AssetDatabase database;
    EXPECT_TRUE(database.Resolve(AssetGuid{12345}).empty());
}

TEST(AssetDatabaseTest, HasGuid_TrueForRegisteredFalseOtherwise) {
    AssetDatabase database;
    const AssetGuid guid = database.Register("prefabs/rock.aeprefab");
    EXPECT_TRUE(database.HasGuid(guid));
    EXPECT_FALSE(database.HasGuid(AssetGuid{999}));
    EXPECT_FALSE(database.HasGuid(kInvalidAssetGuid));
}

TEST(AssetDatabaseTest, Load_LegacyEquivalentPathAliases_UsesSmallestGuidForFutureRegistration) {
    const std::filesystem::path fixturePath = "ae_asset_database_tests_legacy_aliases.aeassetdb";
    WriteFixtureFile(
        fixturePath,
        R"({
            "0000000000000020": "assets/generated/../tree.aeprefab",
            "0000000000000010": "assets/tree.aeprefab"
        })");

    AssetDatabase database;
    ASSERT_TRUE(database.Load(fixturePath));
    EXPECT_EQ(database.Register("assets/tree.aeprefab"), AssetGuid{0x10U});
    EXPECT_EQ(database.Register("assets/./tree.aeprefab"), AssetGuid{0x10U});

    const std::vector<AssetRecord> records = database.GetRegisteredAssets();
    ASSERT_EQ(records.size(), 2U);
    EXPECT_EQ(records[0].path, std::filesystem::path("assets/tree.aeprefab"));
    EXPECT_EQ(records[1].path, std::filesystem::path("assets/tree.aeprefab"));
    std::filesystem::remove(fixturePath);
}

TEST(AssetDatabaseTest, SaveThenLoad_RoundTripsThroughDisk) {
    const std::filesystem::path savePath = "ae_asset_database_tests_roundtrip.aeassetdb";
    std::filesystem::remove(savePath);

    AssetGuid guid{};
    {
        AssetDatabase writer;
        guid = writer.Register("prefabs/tree.aeprefab");
        ASSERT_TRUE(writer.Save(savePath));
    }

    AssetDatabase reader;
    ASSERT_TRUE(reader.Load(savePath));
    EXPECT_EQ(reader.Resolve(guid), std::filesystem::path("prefabs/tree.aeprefab"));

    std::filesystem::remove(savePath);
}

TEST(AssetDatabaseTest, Load_MissingFile_LogsWarning) {
    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    AssetDatabase database;
    EXPECT_FALSE(database.Load("ae_asset_database_tests_nonexistent.aeassetdb"));

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundWarning =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Warning &&
                   message.message.contains("not found");
        });
    EXPECT_TRUE(foundWarning);

    logger.Shutdown();
}

TEST(AssetDatabaseTest, Load_MalformedJson_PreservesPreviousRegistryAndSaveTarget) {
    const std::filesystem::path previousPath = "ae_asset_database_tests_previous_target.aeassetdb";
    const std::filesystem::path malformedPath = "ae_asset_database_tests_malformed_target.aeassetdb";
    std::filesystem::remove(previousPath);
    std::filesystem::remove(malformedPath);

    AssetDatabase database;
    const AssetGuid stableGuid = database.Register("assets/stable.aeasset");
    ASSERT_TRUE(database.Save(previousPath));
    WriteFixtureFile(malformedPath, "{ not valid json");

    EXPECT_FALSE(database.Load(malformedPath));
    EXPECT_TRUE(database.HasGuid(stableGuid));
    const AssetGuid laterGuid = database.Register("assets/later.aeasset");
    ASSERT_TRUE(database.Save());

    AssetDatabase reader;
    ASSERT_TRUE(reader.Load(previousPath));
    EXPECT_TRUE(reader.HasGuid(stableGuid));
    EXPECT_TRUE(reader.HasGuid(laterGuid));
    EXPECT_EQ(std::ifstream(malformedPath).peek(), std::char_traits<char>::to_int_type('{'));

    std::filesystem::remove(previousPath);
    std::filesystem::remove(malformedPath);
}

TEST(AssetDatabaseTest, Load_MalformedJson_ReturnsFalseAndLogsError) {
    const std::filesystem::path fixturePath = "ae_asset_database_tests_malformed.aeassetdb";
    WriteFixtureFile(fixturePath, "{ not valid json");

    Debug::Logger logger;
    logger.Init(Debug::LogLevel::Trace);
    auto memorySink = std::make_unique<Debug::MemorySink>();
    Debug::MemorySink* const memorySinkPtr = memorySink.get();
    logger.AddSink(std::move(memorySink));

    AssetDatabase database;
    EXPECT_FALSE(database.Load(fixturePath));

    const std::vector<Debug::LogMessage> messages = memorySinkPtr->GetMessages();
    const bool foundParseError =
        std::any_of(messages.begin(), messages.end(), [](const Debug::LogMessage& message) {
            return message.level == Debug::LogLevel::Error &&
                   message.message.contains("failed to parse");
        });
    EXPECT_TRUE(foundParseError);

    logger.Shutdown();
    std::filesystem::remove(fixturePath);
}

} // namespace
} // namespace AE::Asset::Tests
