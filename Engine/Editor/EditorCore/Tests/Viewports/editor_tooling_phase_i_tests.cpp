// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "editor_tooling_services.h"
#include "entity_manager.h"
#include "event_system.h"
#include "memory_manager.h"
#include "mesh_component.h"
#include "rigid_3d.h"

namespace AE::Editor {
namespace {

TEST(EditorToolingPhaseITest, DependencyIndexSearchAndValidatorWorkEndToEnd) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "ae_test_phase_i_project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "Materials");
    std::filesystem::create_directories(root / "Textures");
    {
        std::ofstream f(root / "Main.aescene");
        f << R"({"material":"Materials/Stone.aematerial"})";
    }
    {
        std::ofstream f(root / "Materials/Stone.aematerial");
        f << R"({"albedo":"Textures/Stone.aetex"})";
    }
    {
        std::ofstream f(root / "Textures/Stone.aetex");
        f << "TEX_USED";
    }
    {
        std::ofstream f(root / "Textures/Orphan.aetex");
        f << "TEX_UNUSED";
    }

    EditorAssetDependencyIndex depIndex;
    depIndex.RebuildFromProject(root);
    const auto stoneRefs = depIndex.GetReferencers("Textures/Stone.aetex");
    ASSERT_EQ(stoneRefs.size(), 1U);
    EXPECT_EQ(stoneRefs[0], "Materials/Stone.aematerial");

    const auto hits = SearchProjectContent(root, "Stone.aetex");
    EXPECT_FALSE(hits.empty());

    Memory::MemoryManager memoryManager;
    Events::EventSystem eventSystem;
    Scene::EntityManager em{memoryManager.GetDefaultAllocator(), eventSystem};
    const Scene::Entity badMesh = em.CreateEntity();
    em.AddComponent<Scene::MeshComponent>(badMesh, Scene::MeshComponent{});
    const Scene::Entity bareRigid = em.CreateEntity();
    em.AddComponent<Scene::Rigid3DComponent>(bareRigid, Scene::Rigid3DComponent{});

    const auto issues = RunEditorSceneValidation(
        em, &depIndex, {"Main.aescene", "Materials/Stone.aematerial", "Textures/Stone.aetex", "Textures/Orphan.aetex"});
    EXPECT_GE(issues.size(), 3U); // broken mesh + missing collider + unused Orphan.aetex

    std::filesystem::remove_all(root);
}

TEST(EditorToolingPhaseITest, MultiScenePrefabDiffTerrainBrushGitVcsAndExtensionsWork) {
    EditorMultiSceneSession session;
    session.SetPrimaryScene("Levels/Main.aescene");
    ASSERT_TRUE(session.AddSubScene("Levels/Lighting.aescene"));
    ASSERT_TRUE(session.SetActiveEditScene("Levels/Lighting.aescene"));
    EXPECT_EQ(session.ActiveEditScene(), "Levels/Lighting.aescene");
    ASSERT_TRUE(session.SetSubSceneLoaded("Levels/Lighting.aescene", false));
    EXPECT_EQ(session.ActiveEditScene(), "Levels/Main.aescene");

    EditorPrefabTransformSnapshot prefab{"Crate", {}};
    EditorPrefabTransformSnapshot inst = prefab;
    inst.transform.localPosition = Math::Vector3{5.0F, 0.0F, 0.0F};
    const auto diffs = DiffPrefabInstance(prefab, inst);
    ASSERT_EQ(diffs.size(), 1U);
    EXPECT_EQ(diffs[0].propertyName, "Position");
    RevertInstanceToPrefab(prefab, inst);
    EXPECT_TRUE(DiffPrefabInstance(prefab, inst).empty());

    Scene::Terrain3DComponent terrain{};
    terrain.resolution = 16U;
    Scene::Terrain3D::InitializeHeightData(terrain);
    const float hBefore = Scene::Terrain3D::SampleHeightLocal(terrain, 0.0F, 0.0F);
    EditorTerrainBrushSettings brush{};
    brush.mode = EditorTerrainBrushMode::Raise;
    brush.radiusMetres = 8.0F;
    brush.strength = 2.0F;
    ApplyEditorTerrainBrushStroke(terrain, 0.0F, 0.0F, brush, 0.5F);
    EXPECT_GT(Scene::Terrain3D::SampleHeightLocal(terrain, 0.0F, 0.0F), hBefore);

    EditorGitVcsProvider vcs;
    vcs.ParsePorcelainOutput(" M Assets/Main.aescene\n?? Assets/NewMat.aematerial\nA  Assets/Added.aetex\n");
    EXPECT_EQ(vcs.GetFileStatus("Assets/Main.aescene"), EditorVcsFileStatus::Modified);
    EXPECT_EQ(vcs.GetFileStatus("Assets/NewMat.aematerial"), EditorVcsFileStatus::Untracked);
    EXPECT_EQ(vcs.GetFileStatus("Assets/Added.aetex"), EditorVcsFileStatus::Added);
    EXPECT_EQ(vcs.GetFileStatus("Assets/Clean.aetex"), EditorVcsFileStatus::Clean);

    EditorExtensionRegistry ext;
    bool invoked = false;
    ext.RegisterMenuItem({"Tools", "Custom Bake", [&]() { invoked = true; }});
    ext.RegisterPanel({"custom.panel", "Custom Panel"});
    ext.RegisterImporter({".myfmt", "CustomImporter", [](const std::filesystem::path&) { return true; }});
    EXPECT_TRUE(ext.InvokeMenuItem("Tools", "Custom Bake"));
    EXPECT_TRUE(invoked);
    EXPECT_TRUE(ext.TryImportFile("test/asset.MYFMT"));
}

} // namespace
} // namespace AE::Editor
