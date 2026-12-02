// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "asset_cooker.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "Support/test_scratch.h"
#include "asset_database.h"
#include "texture_asset.h"
#include "texture_compression.h"
#include "ae_file_envelope.h"
#include "editor_project_package.h"
#include "particle_system_asset.h"
namespace AE::Pack::Tests {
namespace {
class AssetCookerTest : public ::testing::Test {
protected:
    std::filesystem::path root, output;
    Platform::EditorProjectPackage package;
    Asset::AssetGuid guid;
    void SetUp() override {
        root=::AE::Tests::MakeTestCaseDirectory("cook-source");
        output=::AE::Tests::ScratchPath("cooked-output");
        std::filesystem::create_directories(root/"content");
        package.revision=1; package.projectId="cook-test"; package.displayName="Cook Test";
        package.productMetadata.name="Cook Test"; package.productMetadata.shortName="cook-test";
        package.contentRoot="content"; package.startupScenePath="main.aescene";
        package.settingsPath="project.aesettings";package.assetDatabasePath=".aeassetdb";
        ASSERT_TRUE(Platform::EditorProjectPackageCodec::Save(root/"game.aeproject",package).IsAccepted());
        const std::string scene="{\"entities\":[]}";
        const auto* bytes=reinterpret_cast<const std::byte*>(scene.data());
        ASSERT_TRUE(Asset::WriteAeFile(root/"content/main.aescene",Asset::AssetKind::Scene,{bytes,bytes+scene.size()}));
        Asset::TextureAsset texture; texture.width=2048;texture.height=4;
        texture.pixels.resize(2048*4*4,std::byte{255});
        ASSERT_TRUE(Asset::SaveTextureAsset(texture,root/"content/hero.aetex"));
        Asset::AssetDatabase db;guid=db.Register("content/hero.aetex"); ASSERT_TRUE(db.Save(root/".aeassetdb"));
        std::ofstream(root/"content/authoring.png")<<"not runtime content";
        std::ofstream(root/"content/player.glsl")<<"void main() {}\n";
    }
    void TearDown() override {std::filesystem::remove_all(root);std::filesystem::remove_all(output);}
};
TEST_F(AssetCookerTest, AndroidProfileBoundsTexturesPreservesGuidAndRelocatesWithoutSources) {
    const auto cooked=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    ASSERT_TRUE(cooked.success)<<cooked.message;
    EXPECT_FALSE(std::filesystem::exists(output/"content/authoring.png"));
    EXPECT_TRUE(std::filesystem::exists(output/"content/player.glsl"));
    Asset::TextureAsset texture;
    ASSERT_TRUE(Asset::LoadTextureAsset(output/"content/hero.aetex",texture));
    EXPECT_LE(texture.width,1024U); EXPECT_LE(texture.height,1024U);
    std::filesystem::remove_all(root);
    Asset::AssetDatabase db;ASSERT_TRUE(db.Load(output/".aeassetdb"));
    ASSERT_TRUE(db.RootPaths(output));EXPECT_TRUE(db.HasGuid(guid));
    EXPECT_EQ(db.Resolve(guid),std::filesystem::canonical(output/"content/hero.aetex"));
    EXPECT_TRUE(Asset::LoadTextureAsset(db.Resolve(guid),texture));
}
TEST_F(AssetCookerTest, RepeatCookingProducesIdenticalCatalogAndTextureBytes) {
    const auto other=::AE::Tests::ScratchPath("cook-second");
    ASSERT_TRUE(CookProjectAssets(root/"game.aeproject",output,CookTarget::Windows).success);
    ASSERT_TRUE(CookProjectAssets(root/"game.aeproject",other,CookTarget::Windows).success);
    for(const auto& p:{".aeassetdb","content/hero.aetex","cooked.json"}) {
        std::ifstream a(output/p,std::ios::binary),b(other/p,std::ios::binary);
        const std::string x{std::istreambuf_iterator<char>(a),{}},y{std::istreambuf_iterator<char>(b),{}};
        EXPECT_EQ(x,y)<<p;
    }
    std::filesystem::remove_all(other);
}
TEST_F(AssetCookerTest, CorruptRegisteredContentDoesNotPublishOrDeleteExistingStaging) {
    std::ofstream(root/"content/hero.aetex",std::ios::trunc)<<"bad";
    const auto stage=std::filesystem::path(output.string()+".cooking");
    std::filesystem::create_directories(stage);std::ofstream(stage/"keep")<<"preexisting";
    auto result=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    EXPECT_FALSE(result.success);EXPECT_TRUE(std::filesystem::exists(stage/"keep"));
    std::filesystem::remove_all(stage);
    result=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    EXPECT_FALSE(result.success);EXPECT_FALSE(std::filesystem::exists(output));EXPECT_FALSE(std::filesystem::exists(stage));
}
TEST_F(AssetCookerTest, MissingRegistryEntryAndEscapingSymlinkFailClosed) {
    std::filesystem::remove(root/"content/hero.aetex");
    EXPECT_FALSE(CookProjectAssets(root/"game.aeproject",output,CookTarget::Windows).success);
    Asset::TextureAsset v;v.width=1;v.height=1;v.pixels.resize(4);
    ASSERT_TRUE(Asset::SaveTextureAsset(v,root/"content/hero.aetex"));
    std::error_code error;
    std::filesystem::create_symlink(root/"game.aeproject",root/"content/escape.glsl",error);
    if(error) GTEST_SKIP()<<"Symlink creation unavailable";
    EXPECT_FALSE(CookProjectAssets(root/"game.aeproject",output,CookTarget::Windows).success);
}
TEST_F(AssetCookerTest, MissingSceneGuidAndMalformedRegistryAreRejected) {
    const std::string scene="{\"entities\":[{\"components\":{\"PrimitiveMeshComponent\":{\"materialGuid\":999}}}]}";
    const auto* bytes=reinterpret_cast<const std::byte*>(scene.data());
    ASSERT_TRUE(Asset::WriteAeFile(root/"content/main.aescene",Asset::AssetKind::Scene,{bytes,bytes+scene.size()}));
    auto result=CookProjectAssets(root/"game.aeproject",output,CookTarget::Windows);
    EXPECT_FALSE(result.success);EXPECT_NE(result.message.find("Missing asset GUID"),std::string::npos);
    std::ofstream(root/".aeassetdb",std::ios::trunc)<<"{\"not-a-guid\":\"content/hero.aetex\"}";
    result=CookProjectAssets(root/"game.aeproject",output,CookTarget::Windows);
    EXPECT_FALSE(result.success);EXPECT_NE(result.message.find("database GUID"),std::string::npos);
}
TEST_F(AssetCookerTest, OutputInsideContentIsRejectedBeforeCreatingStaging) {
    auto result=CookProjectAssets(root/"game.aeproject",root/"content/build",CookTarget::Android);
    EXPECT_FALSE(result.success);EXPECT_FALSE(std::filesystem::exists(root/"content/build.cooking"));
    std::error_code error;
    std::filesystem::create_directory_symlink(root/"content",root/"content-alias",error);
    if(error) GTEST_SKIP()<<"Directory symlink unavailable";
    result=CookProjectAssets(root/"game.aeproject",root/"content-alias/build",CookTarget::Android);
    EXPECT_FALSE(result.success);EXPECT_FALSE(std::filesystem::exists(root/"content/build.cooking"));
}
TEST_F(AssetCookerTest, OmitsRegisteredAuthoringSourcesButRejectsRuntimeReferencesToThem) {
    Asset::AssetDatabase db;ASSERT_TRUE(db.Load(root/".aeassetdb"));
    const auto sourceGuid=db.Register("content/authoring.png");ASSERT_TRUE(db.Save());
    const auto cooked=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    ASSERT_TRUE(cooked.success)<<cooked.message;
    Asset::AssetDatabase shipped;ASSERT_TRUE(shipped.Load(output/".aeassetdb"));
    EXPECT_TRUE(shipped.HasGuid(guid));EXPECT_FALSE(shipped.HasGuid(sourceGuid));
    EXPECT_FALSE(std::filesystem::exists(output/"content/authoring.png"));
    std::filesystem::remove_all(output);
    const auto scene=nlohmann::json{{"entities",nlohmann::json::array({
        {{"components",{{"PrimitiveMeshComponent",{{"materialGuid",sourceGuid.value}}}}}}})}}.dump();
    const auto* bytes=reinterpret_cast<const std::byte*>(scene.data());
    ASSERT_TRUE(Asset::WriteAeFile(root/"content/main.aescene",Asset::AssetKind::Scene,{bytes,bytes+scene.size()}));
    const auto rejected=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    EXPECT_FALSE(rejected.success);EXPECT_NE(rejected.message.find("authoring source"),std::string::npos);
}
TEST_F(AssetCookerTest, ExistingDanglingStagingSymlinkIsNeverOwnedOrRemoved) {
    const auto stage=std::filesystem::path(output.string()+".cooking");
    std::error_code error;
    std::filesystem::create_symlink(root/"missing-target",stage,error);
    if(error) GTEST_SKIP()<<"Symlink creation unavailable";
    const auto result=CookProjectAssets(root/"game.aeproject",output,CookTarget::Android);
    EXPECT_FALSE(result.success);EXPECT_TRUE(std::filesystem::is_symlink(std::filesystem::symlink_status(stage)));
    std::filesystem::remove(stage);
}
TEST_F(AssetCookerTest, RootedCatalogRefusesTraversalWithoutChangingRecords) {
    std::ofstream(root/"bad-db")<<"{\"0000000000000001\":\"../outside\"}";
    Asset::AssetDatabase db; ASSERT_TRUE(db.Load(root/"bad-db"));
    EXPECT_FALSE(db.RootPaths(root));EXPECT_EQ(db.Resolve({1}),std::filesystem::path("../outside"));
}
TEST_F(AssetCookerTest, ParticleSystemAssetsAndDependenciesAreValidatedDuringCook) {
    Asset::ParticleSystemAsset sys;
    Asset::ParticleEmitterAsset em;
    em.name = "Sparks";
    em.emitterUpdate.push_back(Asset::MakeDefaultParticleModule(1U, Asset::ParticleModuleType::SpawnRate));
    em.particleSpawn.push_back(Asset::MakeDefaultParticleModule(2U, Asset::ParticleModuleType::ShapePoint));
    auto sprite = Asset::MakeDefaultParticleModule(3U, Asset::ParticleModuleType::SpriteRenderer);
    sprite.strings["Texture"] = "hero.aetex";
    em.render.push_back(sprite);
    sys.emitters.push_back(em);
    ASSERT_TRUE(Asset::SaveParticleSystemAsset(sys, root/"content/VFX_Sparks.aefx"));

    Asset::AssetDatabase db;
    ASSERT_TRUE(db.Load(root/".aeassetdb"));
    const auto vfxGuid = db.Register("content/VFX_Sparks.aefx");
    ASSERT_TRUE(db.Save());

    const auto cooked = CookProjectAssets(root/"game.aeproject", output, CookTarget::Windows);
    ASSERT_TRUE(cooked.success) << cooked.message;
    EXPECT_TRUE(std::filesystem::exists(output/"content/VFX_Sparks.aefx"));
    Asset::AssetDatabase shipped;
    ASSERT_TRUE(shipped.Load(output/".aeassetdb"));
    EXPECT_TRUE(shipped.HasGuid(vfxGuid));
    std::filesystem::remove_all(output);

    const auto sourceGuid = db.Register("content/authoring.png");
    ASSERT_TRUE(db.Save());
    sys.emitters[0].render[0].strings["Texture"] = std::to_string(sourceGuid.value);
    ASSERT_TRUE(Asset::SaveParticleSystemAsset(sys, root/"content/VFX_Sparks.aefx"));
    const auto rejectedSource = CookProjectAssets(root/"game.aeproject", output, CookTarget::Windows);
    EXPECT_FALSE(rejectedSource.success);
    EXPECT_NE(rejectedSource.message.find("authoring source"), std::string::npos);

    sys.emitters[0].render[0].strings["Texture"] = "999999999999";
    ASSERT_TRUE(Asset::SaveParticleSystemAsset(sys, root/"content/VFX_Sparks.aefx"));
    const auto rejectedMissing = CookProjectAssets(root/"game.aeproject", output, CookTarget::Windows);
    EXPECT_FALSE(rejectedMissing.success);
    EXPECT_NE(rejectedMissing.message.find("Missing asset GUID"), std::string::npos);
}
TEST_F(AssetCookerTest, CooksAuthoredMaterialsEntitiesAndHonorsConfiguredMaxTextureSize) {
    const std::string entityJson = "{\"entities\":[]}";
    const auto* entityBytes = reinterpret_cast<const std::byte*>(entityJson.data());
    ASSERT_TRUE(Asset::WriteAeFile(root/"content/hero.aeentity", Asset::AssetKind::Prefab,
                                       {entityBytes, entityBytes + entityJson.size()}));
    Asset::TextureAsset largeTex;
    largeTex.width = 4096U;
    largeTex.height = 4U;
    largeTex.pixels.resize(4096U * 4U * 4U, std::byte{255});
    ASSERT_TRUE(Asset::SaveTextureAsset(largeTex, root/"content/hero.aetex"));
    std::ofstream(root/"project.aesettings") << "{\"rendering\":{\"textures\":{\"maxSizePerTier\":4096}}}\n";

    Asset::AssetDatabase db;
    ASSERT_TRUE(db.Load(root/".aeassetdb"));
    const auto entityGuid = db.Register("content/hero.aeentity");
    ASSERT_TRUE(db.Save());

    const auto cooked = CookProjectAssets(root/"game.aeproject", output, CookTarget::Windows);
    ASSERT_TRUE(cooked.success) << cooked.message;
    EXPECT_TRUE(std::filesystem::exists(output/"content/hero.aeentity"));
    Asset::AssetDatabase shipped;
    ASSERT_TRUE(shipped.Load(output/".aeassetdb"));
    EXPECT_TRUE(shipped.HasGuid(entityGuid));
    Asset::TextureAsset cookedTex;
    ASSERT_TRUE(Asset::LoadTextureAsset(output/"content/hero.aetex", cookedTex));
    EXPECT_EQ(cookedTex.width, 4096U);
}

TEST_F(AssetCookerTest, CookLinuxTargetWritesLinuxMetadata) {
    const auto cooked = CookProjectAssets(root/"game.aeproject", output, CookTarget::Linux);
    ASSERT_TRUE(cooked.success) << cooked.message;
    std::ifstream report(output/"cooked.json");
    ASSERT_TRUE(report.good());
    const std::string contents((std::istreambuf_iterator<char>(report)), std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find("\"target\": \"linux\""), std::string::npos);
}
} // namespace
} // namespace AE::Pack::Tests
