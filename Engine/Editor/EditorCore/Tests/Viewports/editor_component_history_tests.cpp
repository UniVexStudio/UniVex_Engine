// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <array>
#include <typeindex>
#include <vector>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"
#include "editor.h"
#include "engine_core.h"
#include "scene_component_metadata.h"
#include "scene_object_type.h"
#include "ui_image_component.h"

namespace AE::Editor::Tests {
namespace {

[[nodiscard]] Core::EngineConfig MakeConfig() {
    Core::EngineConfig config{};
    config.headless = true;
    config.logFilePath = "ae_editor_component_history_tests.log";
    config.settingsFilePath = "ae_editor_component_history_tests_settings.json";
    config.projectSettingsFilePath = "ae_editor_component_history_tests_project_settings.json";
    config.inputMapFilePath = "ae_editor_component_history_tests_input_map.json";
    config.assetDatabaseFilePath = "ae_editor_component_history_tests_assets.json";
    config.saveDirectoryPath = "ae_editor_component_history_tests_saves";
    config.shaderCachePath = "ae_editor_component_history_tests_shader_cache";
    config.shaderSourceRealDirectory = ::AE::Tests::RepositoryRoot() / "Engine/Runtime/RHI/Shader/built_in";
    config.shaderSourceMountPrefix = "shaders";
    return config;
}

TEST(EditorComponentHistoryTest, SeveralComponentsSetTogetherAreOneUndoStepAndOneRedoStep) {
    Core::EngineCore engine(MakeConfig());
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), "ae_editor_component_history.aescene");
        editor.Init();
        Scene::IEntityManager& em = engine.GetServices().GetEntityManager();
        const Scene::Entity a = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::UIImage);
        const Scene::Entity b = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::UIImage);
        ASSERT_NE(a, Scene::kInvalidEntity);
        ASSERT_NE(b, Scene::kInvalidEntity);
        ASSERT_TRUE(em.HasComponent<Scene::UIImageComponent>(a));
        ASSERT_TRUE(em.HasComponent<Scene::UIImageComponent>(b));
        const Core::TypeMetadataEntry* const entry = Scene::FindSceneComponentMetadata(std::type_index(typeid(Scene::UIImageComponent)));
        ASSERT_NE(entry, nullptr);

        const Math::Vector2 startA = em.GetComponent<Scene::UIImageComponent>(a).rect.position;
        const Math::Vector2 startB = em.GetComponent<Scene::UIImageComponent>(b).rect.position;
        Scene::UIImageComponent nextA = em.GetComponent<Scene::UIImageComponent>(a);
        Scene::UIImageComponent nextB = em.GetComponent<Scene::UIImageComponent>(b);
        nextA.rect.position = Math::Vector2{111.0F, 222.0F};
        nextB.rect.position = Math::Vector2{333.0F, 444.0F};
        const std::array<Editor::ComponentValueEdit, 2> edits{Editor::ComponentValueEdit{a, entry, &nextA},
                                                              Editor::ComponentValueEdit{b, entry, &nextB}};
        ASSERT_TRUE(editor.SetDocumentComponentValues(edits));
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(a).rect.position, (Math::Vector2{111.0F, 222.0F}));
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(b).rect.position, (Math::Vector2{333.0F, 444.0F}));

        ASSERT_TRUE(editor.Undo());
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(a).rect.position, startA) << "one Undo takes both back";
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(b).rect.position, startB);
        ASSERT_TRUE(editor.Redo());
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(a).rect.position, (Math::Vector2{111.0F, 222.0F}));
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(b).rect.position, (Math::Vector2{333.0F, 444.0F}));
    }
    engine.Shutdown();
}

TEST(EditorComponentHistoryTest, AnEditThatCannotBeAppliedChangesNothing) {
    Core::EngineConfig config = MakeConfig();
    config.logFilePath = "ae_editor_component_history_tests_2.log";
    Core::EngineCore engine(config);
    engine.Init();
    ASSERT_TRUE(engine.Load());
    {
        Editor editor(engine.GetServices(), "ae_editor_component_history_2.aescene");
        editor.Init();
        Scene::IEntityManager& em = engine.GetServices().GetEntityManager();
        const Scene::Entity a = editor.CreateDocumentSceneObject(Scene::Objects::SceneObjectKind::UIImage);
        ASSERT_NE(a, Scene::kInvalidEntity);
        const Core::TypeMetadataEntry* const entry = Scene::FindSceneComponentMetadata(std::type_index(typeid(Scene::UIImageComponent)));
        ASSERT_NE(entry, nullptr);
        const Math::Vector2 start = em.GetComponent<Scene::UIImageComponent>(a).rect.position;
        Scene::UIImageComponent next = em.GetComponent<Scene::UIImageComponent>(a);
        next.rect.position = Math::Vector2{50.0F, 60.0F};
        // The second edit names an entity that does not exist: the whole call is refused.
        const std::array<Editor::ComponentValueEdit, 2> edits{Editor::ComponentValueEdit{a, entry, &next},
                                                              Editor::ComponentValueEdit{Scene::Entity{999999U, 7U}, entry, &next}};
        EXPECT_FALSE(editor.SetDocumentComponentValues(edits));
        EXPECT_EQ(em.GetComponent<Scene::UIImageComponent>(a).rect.position, start);
        EXPECT_FALSE(editor.SetDocumentComponentValues({})) << "nothing to set";
    }
    engine.Shutdown();
}

} // namespace
} // namespace AE::Editor::Tests
