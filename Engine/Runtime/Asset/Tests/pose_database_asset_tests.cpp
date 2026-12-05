// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_database_asset.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

#include "ae_file_envelope.h"
#include "asset_type_registry.h"
#include "animation_library_asset.h"

namespace AE::Asset::Tests {
namespace {

std::filesystem::path TestPath(const char* const name) {
    return ::AE::Tests::ScratchRoot() / name;
}

PoseDatabaseAsset MakeAsset() {
    PoseDatabaseAsset asset;
    asset.databaseId = "locomotion";
    asset.animationLibrary = AssetGuid{77U};
    asset.schemaJson = R"({"id":"s"})";
    asset.quantization = "float16";
    asset.index = "vp";
    asset.clipRules = {PoseDatabaseClipRule{AssetGuid{7U}, true, true, {"walk"}},
                       PoseDatabaseClipRule{AssetGuid{9U}, false, false, {}}};
    return asset;
}

} // namespace

TEST(PoseDatabaseAssetTest, ARegisteredExtensionMapsToItsKind) {
    EXPECT_EQ(ExpectedAssetKindForExtension("aeposedb"), AssetKind::PoseDatabase);
    EXPECT_TRUE(IsCookableNativeEnvelopeExtension(".AEPOSEDB"));
    EXPECT_EQ(ClassifyImportSourceKindForExtension("aeposedb"), AssetImportSourceKind::PoseDatabaseEnvelope);
    EXPECT_EQ(AssetImportSourceKindLabel(AssetImportSourceKind::PoseDatabaseEnvelope), "poseDatabaseEnvelope");
}

TEST(PoseDatabaseAssetTest, SaveThenLoadRoundTripsEverything) {
    const std::filesystem::path path = TestPath("ae_pose_database_round_trip.aeposedb");
    std::filesystem::remove(path);
    const PoseDatabaseAsset original = MakeAsset();
    ASSERT_TRUE(SavePoseDatabaseAsset(original, path));
    PoseDatabaseAsset reloaded;
    ASSERT_TRUE(LoadPoseDatabaseAsset(path, reloaded));
    EXPECT_EQ(reloaded, original);
    std::filesystem::remove(path);
}

TEST(PoseDatabaseAssetTest, AFreshDatabaseIsValid) {
    PoseDatabaseAsset fresh;
    fresh.databaseId = "new";
    EXPECT_TRUE(IsPoseDatabaseAssetValid(fresh));
}

TEST(PoseDatabaseAssetTest, ValidationRefusesWhatCannotBeStored) {
    const auto invalid = [](const auto& change) {
        PoseDatabaseAsset asset = MakeAsset();
        change(asset);
        return !IsPoseDatabaseAssetValid(asset);
    };
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.databaseId.clear(); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.databaseId = std::string(129U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.quantization = "double"; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.index = "hnsw"; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.schemaJson = std::string(kMaximumPoseDatabaseSchemaBytes + 1U, 'x'); }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[1].clip = a.clipRules[0].clip; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].clip = kInvalidAssetGuid; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].tags = {""}; }));
    EXPECT_TRUE(invalid([](PoseDatabaseAsset& a) { a.clipRules[0].tags.assign(kMaximumPoseDatabaseTags + 1U, "t"); }));
}

TEST(PoseDatabaseAssetTest, AnInvalidAssetIsNotWritten) {
    const std::filesystem::path path = TestPath("ae_pose_database_invalid.aeposedb");
    std::filesystem::remove(path);
    PoseDatabaseAsset bad = MakeAsset();
    bad.index = "nope";
    EXPECT_FALSE(SavePoseDatabaseAsset(bad, path));
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PoseDatabaseAssetTest, ALoadRefusesAnotherKindAndLeavesTheOutputAlone) {
    const std::filesystem::path path = TestPath("ae_pose_database_wrong_kind.aeanimlib");
    std::filesystem::remove(path);
    AnimationLibraryAsset library;
    library.libraryId = "lib";
    ASSERT_TRUE(SaveAnimationLibraryAsset(library, path));
    PoseDatabaseAsset out = MakeAsset();
    const PoseDatabaseAsset before = out;
    EXPECT_FALSE(LoadPoseDatabaseAsset(path, out));
    EXPECT_EQ(out, before);
    EXPECT_FALSE(LoadPoseDatabaseAsset(TestPath("ae_pose_database_missing.aeposedb"), out));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests
