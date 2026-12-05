// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// The Retarget window's own world. The editor has one viewport that draws whatever the world
// holds, so the preview works the way the Entity Editor does: a small world of its own (a sun and
// the character alone, in the middle - the source skeleton is drawn in the window's source box,
// not here), and the level is never touched. The sky, the ground and the floor with
// its fog are the viewport's studio view (ViewportOverlayState::studioView), not objects.

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "animation_clip_asset.h"
#include "i_asset_database.h"
#include "mesh_asset.h"
#include "name_component.h"
#include "transform_component.h"
#include "engine_services.h"
#include "editor.h"
#include "i_entity_manager.h"
#include "quaternion.h"
#include "mesh_instance_3d.h"
#include "object_3d.h"
#include "skeleton_3d.h"
#include "skeleton_asset.h"
#include "retarget_conform.h"
#include "retarget_humanoid.h"
#include "i_scene_graph.h"
#include "i_scene_serializer.h"
#include "scene_object_type.h"
#include "scene_object.h"

namespace AE::Editor {
namespace {


[[nodiscard]] Math::Quaternion Euler(const float x, const float y, const float z) {
    Math::Quaternion rotation;
    static_cast<void>(Math::TryMakeEuler(Math::Vector3{x, y, z}, rotation));
    return rotation;
}

[[nodiscard]] std::vector<Scene::SkeletonBone> BonesOf(const Retarget::RetargetSkeleton& rig) {
    std::vector<Scene::SkeletonBone> bones;
    bones.reserve(rig.bones.size());
    for (const Retarget::RetargetBone& bone : rig.bones) {
        bones.push_back(Scene::SkeletonBone{bone.name, bone.parent, bone.position, bone.rotation,
                                               Math::Vector3{bone.scale, bone.scale, bone.scale}});
    }
    return bones;
}

struct RetargetPreviewPreparedAssets final {
    Asset::MeshAsset mesh;
    bool hasMesh = false;
    std::optional<Retarget::RetargetSkeleton> meshRig;
    std::optional<Retarget::RetargetSkeleton> animationRig;
    float figureHeight = 1.8F;
};

} // namespace

bool Editor::BeginRetargetPreview() {
    if (m_retargetPreview.has_value()) {
        return true;
    }
    if (!m_documentSceneFactory) {
        return false;
    }
    // A world of its own beside the level (as the Motion Montage Editor's): the level is not touched.
    RetargetPreview preview;
    preview.scene = std::shared_ptr<Core::DocumentScene>(m_documentSceneFactory());
    if (preview.scene == nullptr) {
        return false;
    }
    m_retargetPreview = std::move(preview);
    return true;
}

bool Editor::EndRetargetPreview() {
    if (!m_retargetPreview.has_value()) {
        return true;
    }
    if (m_retargetPreview->loadRequest != 0U) {
        m_loadingManager->Cancel(m_retargetPreview->loadRequest);
        m_retargetPreview->loadRequest = 0U;
    }
    if (m_retargetPreview->loadSession != 0U) {
        m_loadingManager->CancelSession(m_retargetPreview->loadSession);
        m_retargetPreview->loadSession = 0U;
    }
    ++m_retargetPreview->loadGeneration;
    if (m_retargetPreview->scene != nullptr && m_documentSceneClosing) {
        m_documentSceneClosing(m_retargetPreview->scene->GetServices());
    }
    m_retargetPreview.reset();
    m_retargetViewportOverlayState.bones.clear();
    return true;
}

void Editor::WithRetargetScene(const std::function<void()>& work) {
    if (!m_retargetPreview.has_value() || m_retargetPreview->scene == nullptr || m_retargetSceneActive) {
        return;
    }
    // Only the services are borrowed; the level's selection and dirty flag come back as they were.
    Core::EngineServices* const services = m_services;
    const std::vector<Scene::Entity> selected = m_selectedEntities;
    const Scene::Entity selectedEntity = m_selectedEntity;
    const bool dirty = m_sceneDirty;
    m_services = &m_retargetPreview->scene->GetServices();
    m_selectedEntities.clear();
    m_selectedEntity = Scene::kInvalidEntity;
    m_retargetSceneActive = true;
    const auto restore = [&] {
        m_retargetSceneActive = false;
        m_services = services;
        m_selectedEntities = selected;
        m_selectedEntity = selectedEntity;
        m_sceneDirty = dirty;
    };
    try {
        work();
    } catch (...) {
        restore();
        throw;
    }
    restore();
}

std::uint64_t Editor::RenderRetargetPreview(const Math::Vector2& size, Math::Vector2& outUsed,
                                                 const EditorViewportInput& input) {
    outUsed = Math::Vector2{0.0F, 0.0F};
    std::uint64_t texture = 0U;
    if (!m_retargetPreview.has_value() || !m_viewports.retarget) {
        return texture;
    }
    RetargetPreview& preview = *m_retargetPreview;
    ViewportOverlayState& state = m_retargetViewportOverlayState;
    // The camera faces the character from the front, its whole height in view.
    if (preview.frameRequested) {
        const float height = std::clamp(preview.figureHeight, 0.2F, 50.0F);
        state.studioTarget = {0.0F, height * 0.5F, 0.0F};
        state.studioRadius = height * 0.62F;
        ++state.studioFramingSerial;
        preview.frameRequested = false;
    }
    WithRetargetScene([&] {
        state.studioView = true;
        state.entityAuthoringView = false;
        state.gameWorkspaceActive = false;
        state.hostDrawsGizmos = false;
        state.pointerOverOverlay = false;
        state.bones.clear();
        state.colliderLines.clear();
        BuildSkeletonOverlay(state.bones);
        state.input = input;
        texture = m_viewports.retarget(size, outUsed, state);
    });
    return texture;
}

void Editor::RebuildRetargetPreview(const RetargetPlan& plan, const std::filesystem::path& modelFile) {
    if (!m_retargetPreview.has_value()) return;
    RetargetPreview& preview = *m_retargetPreview;
    if (preview.loadRequest != 0U) {
        m_loadingManager->Cancel(preview.loadRequest);
        preview.loadRequest = 0U;
    }
    if (preview.loadSession == 0U) preview.loadSession = m_loadingManager->CreateSession();
    if (preview.loadSession == 0U) return;

    const auto prepared = std::make_shared<RetargetPreviewPreparedAssets>();
    const std::vector<std::filesystem::path> animations =
        m_retargetWindow.has_value() ? m_retargetWindow->animations : std::vector<std::filesystem::path>{};
    const RetargetPlan planCopy = plan;
    const std::uint64_t generation = ++preview.loadGeneration;
    preview.builtFor = modelFile;
    preview.loadRequest = m_loadingManager->Submit(
        preview.loadSession, 40,
        [prepared, modelFile, animations](const EditorLoadCancellation& cancellation,
                                          const EditorLoadProgressReporter& reporter) {
            reporter.Report(EditorLoadStage::Reading, 0.05F, "Reading Retarget preview assets");
            std::error_code error;
            if (!modelFile.empty() && std::filesystem::is_regular_file(modelFile, error) &&
                Asset::LoadMeshAsset(modelFile, prepared->mesh)) {
                prepared->hasMesh = true;
                prepared->figureHeight = std::max(
                    0.2F, prepared->mesh.localBounds.max.y - std::min(0.0F, prepared->mesh.localBounds.min.y));
                prepared->meshRig = Retarget::RigFromMesh(prepared->mesh);
                if (prepared->meshRig.has_value()) {
                    std::filesystem::path skeletonFile = modelFile;
                    skeletonFile.replace_extension(".aeskel");
                    Asset::SkeletonAsset skeleton;
                    if (std::filesystem::is_regular_file(skeletonFile, error) &&
                        Asset::LoadSkeletonAsset(skeletonFile, skeleton) &&
                        skeleton.joints.size() == prepared->meshRig->bones.size()) {
                        bool same = true;
                        for (std::size_t joint = 0U; joint < skeleton.joints.size() && same; ++joint)
                            same = skeleton.joints[joint].name == prepared->meshRig->bones[joint].name;
                        if (same) {
                            for (std::size_t joint = 0U; joint < skeleton.joints.size(); ++joint) {
                                prepared->meshRig->bones[joint].position = skeleton.joints[joint].position;
                                prepared->meshRig->bones[joint].rotation = skeleton.joints[joint].rotation;
                                prepared->meshRig->bones[joint].scale = skeleton.joints[joint].scale.x;
                            }
                        }
                    }
                }
            } else {
                for (const std::filesystem::path& animation : animations) {
                    if (cancellation.IsCancellationRequested()) return;
                    Asset::AnimationClipAsset clip;
                    if (!Asset::LoadAnimationClipAsset(animation, clip) || clip.rest.empty() ||
                        clip.rest.size() > Scene::kMaximumSkeletonBones) continue;
                    Retarget::RetargetSkeleton rig;
                    rig.bones.reserve(clip.rest.size());
                    for (const Asset::AnimationAssetRestBone& rest : clip.rest) {
                        Retarget::RetargetBone bone;
                        bone.name = rest.bone;
                        bone.parent = rest.parent;
                        bone.position = rest.position;
                        bone.rotation = rest.rotation;
                        bone.scale = rest.scale.x;
                        rig.bones.push_back(std::move(bone));
                    }
                    prepared->animationRig = std::move(rig);
                    break;
                }
            }
            if (cancellation.IsCancellationRequested()) return;
            reporter.Report(EditorLoadStage::Finalizing, 0.95F, "Preparing Retarget preview");
        },
        [this, prepared, planCopy, modelFile, generation](const EditorLoadResult& result) {
            if (!m_retargetPreview.has_value()) return;
            RetargetPreview& current = *m_retargetPreview;
            if (current.loadGeneration != generation) return;
            current.loadRequest = 0U;
            if (!result.succeeded) return;
            BuildRetargetPreviewWorld(planCopy, modelFile, prepared);
        });
    if (preview.loadRequest == 0U) ++preview.loadGeneration;
}

void Editor::BuildRetargetPreviewWorld(const RetargetPlan& plan, const std::filesystem::path& modelFile,
                                       const std::shared_ptr<void>& preparedAssets) {
    if (!m_retargetPreview.has_value() || preparedAssets == nullptr) return;
    const auto prepared = std::static_pointer_cast<RetargetPreviewPreparedAssets>(preparedAssets);
    RetargetPreview& preview = *m_retargetPreview;
    WithRetargetScene([&] {
        ClearDocumentScene();
        preview.frameRoot = preview.figures = preview.sourceSkeleton = preview.targetSkeleton = Scene::kInvalidEntity;
        preview.sourceColours.clear();
        preview.figureHeight = prepared->figureHeight;
        preview.targetColours.clear();

        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
        const Scene::Entity sceneRoot = EnsureDocumentSceneRoot();
        if (sceneRoot == Scene::kInvalidEntity) return;
        using Kind = Scene::Objects::SceneObjectKind;
        const auto place = [&](const Scene::Entity entity, const std::string& name, const Kind kind,
                               const Scene::Entity parent, const Math::Vector3 position = {},
                               const Math::Quaternion rotation = {},
                               const Math::Vector3 scale = {1.0F, 1.0F, 1.0F}) {
            if (entity == Scene::kInvalidEntity) return entity;
            entityManager.GetComponent<Scene::NameComponent>(entity).name = name;
            Scene::SetSceneObjectKind(entityManager, entity, kind);
            sceneGraph.SetParent(entityManager, entity, parent);
            Scene::TransformComponent transform = entityManager.GetComponent<Scene::TransformComponent>(entity);
            transform.localPosition = position;
            transform.localRotation = rotation;
            transform.localScale = scale;
            sceneGraph.SetLocalTransform(entityManager, entity, transform);
            return entity;
        };
        const auto shell = [&](const std::string& name) { return CreateDocumentEntityShellInternal(name); };
        preview.frameRoot = place(CreateSceneObjectEntityInternal(Kind::Object3D), "Retarget Preview",
                                  Kind::Object3D, sceneRoot);
        if (preview.frameRoot == Scene::kInvalidEntity) return;
        place(CreateSceneObjectEntityInternal(Kind::Light3D), "Sun", Kind::Light3D, preview.frameRoot,
              Math::Vector3{0.0F, 4.0F, 0.0F}, Euler(-0.95F, 0.55F, 0.0F));
        const Scene::Entity figures =
            place(CreateSceneObjectEntityInternal(Kind::Object3D), "Figures", Kind::Object3D, preview.frameRoot);
        preview.figures = figures;
        for (std::size_t bone = 0U; bone < plan.joints.size(); ++bone)
            if (!plan.joints[bone].characterName.empty())
                preview.targetColours[plan.joints[bone].characterName] =
                    GetRetargetStatusColour(plan.joints[bone].status);

        if (prepared->hasMesh) {
            const Scene::Entity figure = shell("Character");
            Scene::ApplyObject3DObjectDefinition(entityManager, figure, Scene::Object3DObjectDefinition{});
            place(figure, "Character", Kind::Object3D, figures);
            Scene::Entity meshParent = figure;
            if (prepared->meshRig.has_value() &&
                prepared->meshRig->bones.size() <= Scene::kMaximumSkeletonBones) {
                Scene::Skeleton3DObjectDefinition definition;
                definition.skeleton.bones = BonesOf(*prepared->meshRig);
                const Scene::Entity skeleton = shell("Character Skeleton");
                Scene::ApplySkeleton3DObjectDefinition(entityManager, skeleton, definition);
                preview.targetSkeleton = place(skeleton, "Character Skeleton", Kind::Skeleton3D, figure);
                meshParent = preview.targetSkeleton;
            }
            Scene::MeshInstance3DObjectDefinition meshDefinition;
            meshDefinition.mesh.meshGuid = RegisterImportedModelArtifacts(modelFile);
            const Scene::Entity meshEntity = shell("Character Mesh");
            Scene::ApplyMeshInstance3DObjectDefinition(entityManager, meshEntity, meshDefinition);
            place(meshEntity, "Character Mesh", Kind::MeshInstance3D, meshParent);
        } else if (prepared->animationRig.has_value()) {
            const Scene::Entity figure = shell("Character");
            Scene::ApplyObject3DObjectDefinition(entityManager, figure, Scene::Object3DObjectDefinition{});
            place(figure, "Character", Kind::Object3D, figures);
            Scene::Skeleton3DObjectDefinition definition;
            definition.skeleton.bones = BonesOf(*prepared->animationRig);
            const Scene::Entity skeleton = shell("Character Skeleton");
            Scene::ApplySkeleton3DObjectDefinition(entityManager, skeleton, definition);
            preview.targetSkeleton = place(skeleton, "Character Skeleton", Kind::Skeleton3D, figure);
        }
        preview.frameRequested = true;
    });
}

} // namespace AE::Editor
