// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"
#include "asset_reloaded_event.h"
#include "editor.h"
#include "editor_asset_notice.h"
#include "engine_core.h"
#include "material_asset.h"

namespace AE::Editor::Tests {
namespace {

[[nodiscard]] Core::EngineConfig MakeAssetNoticeTestConfig() {
    Core::EngineConfig config{};
    config.headless = true;
    config.logFilePath = "ae_editor_asset_notice_tests.log";
    config.settingsFilePath = "ae_editor_asset_notice_tests_settings.json";
    config.projectSettingsFilePath = "ae_editor_asset_notice_tests_project_settings.json";
    config.inputMapFilePath = "ae_editor_asset_notice_tests_input_map.json";
    config.assetDatabaseFilePath = "ae_editor_asset_notice_tests_assets.json";
    config.saveDirectoryPath = "ae_editor_asset_notice_tests_saves";
    config.shaderCachePath = "ae_editor_asset_notice_tests_shader_cache";
    config.shaderSourceRealDirectory = ::AE::Tests::RepositoryRoot() / "Engine/Runtime/RHI/Shader/built_in";
    config.shaderSourceMountPrefix = "shaders";
    return config;
}

void WriteGraphFile(const std::filesystem::path& path) {
    std::ofstream file(path);
    ASSERT_TRUE(file.good());
    file << "graph\n";
}

} // namespace

// A material graph is not an asset the manager loads, so hot reload never tracks it and a graph
// save would otherwise never reach the renderer. The editor announces its own writes instead; the
// event has to name the GUID the material holds, which is the one the graph was picked under.
TEST(EditorAssetChangeNoticeTest, AnnouncesTheGuidTheFileIsRegisteredUnder) {
    const std::filesystem::path scratch = AE::Tests::MakeTestCaseDirectory("asset_notice");
    const std::filesystem::path content = scratch / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    const std::filesystem::path graphPath = content / "Notice.aematgraph";
    WriteGraphFile(graphPath);

    Core::EngineConfig config = MakeAssetNoticeTestConfig();
    config.projectContentRoot = content;
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), scratch / "asset_notice.aescene", 16U, &engine);
        editor.Init();
        Core::EngineServices& services = engine.GetServices();
        const Asset::AssetGuid graphGuid = services.GetAssetDatabase().Register(graphPath);
        ASSERT_NE(graphGuid, Asset::kInvalidAssetGuid);

        std::vector<Asset::AssetGuid> announced;
        services.GetEventSystem().Subscribe<Asset::AssetReloadedEvent>(
            [&announced](const Asset::AssetReloadedEvent& event) { announced.push_back(event.guid); });

        NotifyAssetChangedOnDisk(services, graphPath);
        services.GetEventSystem().DispatchQueued();

        ASSERT_EQ(announced.size(), 1U);
        EXPECT_EQ(announced.front(), graphGuid);
        EXPECT_EQ(services.GetAssetDatabase().GetRegisteredAssets().size(), 1U)
            << "announcing a change must not register a second GUID for the same file";

        editor.Shutdown();
    }
    engine.Shutdown();
    std::error_code error;
    std::filesystem::remove_all(scratch, error);
}

// The registry keeps the form a path was registered in, and a project's assets are registered
// relative to its content root while the editor hands back the absolute path it wrote.
TEST(EditorAssetChangeNoticeTest, AnnouncesARecordRegisteredByRelativePath) {
    const std::filesystem::path scratch = AE::Tests::MakeTestCaseDirectory("asset_notice_relative");
    const std::filesystem::path content = scratch / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    const std::filesystem::path graphPath = content / "Notice.aematgraph";
    WriteGraphFile(graphPath);

    Core::EngineConfig config = MakeAssetNoticeTestConfig();
    config.projectContentRoot = content;
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), scratch / "asset_notice_relative.aescene", 16U, &engine);
        editor.Init();
        Core::EngineServices& services = engine.GetServices();
        const Asset::AssetGuid relativeGuid = services.GetAssetDatabase().Register("Notice.aematgraph");
        ASSERT_NE(relativeGuid, Asset::kInvalidAssetGuid);

        std::vector<Asset::AssetGuid> announced;
        services.GetEventSystem().Subscribe<Asset::AssetReloadedEvent>(
            [&announced](const Asset::AssetReloadedEvent& event) { announced.push_back(event.guid); });

        NotifyAssetChangedOnDisk(services, graphPath);
        services.GetEventSystem().DispatchQueued();

        ASSERT_EQ(announced.size(), 1U);
        EXPECT_EQ(announced.front(), relativeGuid);
        EXPECT_EQ(services.GetAssetDatabase().GetRegisteredAssets().size(), 1U);

        editor.Shutdown();
    }
    engine.Shutdown();
    std::error_code error;
    std::filesystem::remove_all(scratch, error);
}

// The Details panel saves a material by writing the file, but the scene draws it through the
// renderer's material cache, which a thumbnail invalidation does not touch. The save has to announce
// the write so an edit - a graph, or any other field - reaches the object using the material.
TEST(EditorAssetChangeNoticeTest, MaterialSaveAnnouncesTheMaterialGuid) {
    const std::filesystem::path scratch = AE::Tests::MakeTestCaseDirectory("asset_notice_material");
    const std::filesystem::path content = scratch / "Content";
    ASSERT_TRUE(std::filesystem::create_directories(content));
    const std::filesystem::path materialPath = content / "Notice.aemat";
    {
        Asset::MaterialAsset material{};
        ASSERT_TRUE(Asset::SaveMaterialAsset(material, materialPath));
    }

    Core::EngineConfig config = MakeAssetNoticeTestConfig();
    config.projectContentRoot = content;
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), scratch / "asset_notice_material.aescene", 16U, &engine);
        editor.Init();
        Core::EngineServices& services = engine.GetServices();
        const Asset::AssetGuid materialGuid = services.GetAssetDatabase().Register(materialPath);
        ASSERT_NE(materialGuid, Asset::kInvalidAssetGuid);

        std::vector<Asset::AssetGuid> announced;
        services.GetEventSystem().Subscribe<Asset::AssetReloadedEvent>(
            [&announced](const Asset::AssetReloadedEvent& event) { announced.push_back(event.guid); });

        ASSERT_TRUE(SaveMaterialAndNotify(services, materialPath, [](Asset::MaterialAsset& material) {
            material.metallic = 0.5F;
        }));
        services.GetEventSystem().DispatchQueued();

        ASSERT_EQ(announced.size(), 1U)
            << "a material save must announce the material GUID so the scene redraws it";
        EXPECT_EQ(announced.front(), materialGuid);

        Asset::MaterialAsset reloaded{};
        ASSERT_TRUE(Asset::LoadMaterialAsset(materialPath, reloaded));
        EXPECT_FLOAT_EQ(reloaded.metallic, 0.5F) << "the edit is written to the file";

        editor.Shutdown();
    }
    engine.Shutdown();
    std::error_code error;
    std::filesystem::remove_all(scratch, error);
}

} // namespace AE::Editor::Tests
