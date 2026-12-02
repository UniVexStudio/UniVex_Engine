// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "montage_sequencer_component.h"
#include "glfw_window_handle.h"
#include "shell/editor_shell.h"
#include "shell/widget/editor_widget_icons.h"
#include "logging_macros.h"
#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "asset_import_queue.h"
#include "montage_library_asset.h"
#include "fbx_mesh_converter.h"
#include "gltf_metadata.h"
#include "editor.h"
#include "editor_entity_thumbnail.h"
#include "model_animations.h"

#include "animation_graph_editing.h"
#include "editor_settings.h"
#include "editor_settings_binding.h"
#include "editor_render_stats.h"
#include "trs.h"

#include "editor_entity_label.h"
#include "editor_text_search.h"
#include <algorithm>
#if defined(__ANDROID__) || defined(__GLIBC__)
#include <malloc.h>
#endif
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <GLFW/glfw3.h>

#include "bmp_metadata.h"
#include "jpeg_metadata.h"
#include "mesh_asset.h"
#include "matrix4x4.h"
#include "retarget_humanoid.h"
#include "skeleton_asset.h"
#include "mesh_skinning.h"
#include "material_asset.h"
#include "material_graph_asset.h"
#include "shader_asset.h"
#include "png_metadata.h"
#include "tga_metadata.h"
#include "texture_asset.h"
#include "ae_file_envelope.h"
#include "i_config_manager.h"
#include "raycast_query.h"
#include "render_resource_descs.h"
#include "editor_project_package.h"
#include "area_component.h"
#include "camera_component.h"
#include "character_controller_component.h"
#include "collider_component.h"
#include "unresolved_components_component.h"
#include "all_objects_3d.h"
#include "preview_lighting.h"
#include "all_objects_canvas.h"
#include "scene_object_type.h"
#include "spawn_point_query.h"
#include "editor_content_catalogue.h"
#include "engine_project_settings.h"
#include "key_code.h"
#include "scene_folder.h"
#include "scene_root.h"
#include "hierarchy_component.h"
#include "light_component.h"
#include "editor_internal_entity_component.h"
#include "name_component.h"
#include "primitive_mesh_component.h"
#include "prefab_instance_component.h"
#include "script_component.h"
#include "ui_button_component.h"
#include "canvas_component.h"
#include "ui_text_component.h"
#include "widget_blueprint_asset.h"
#include "blueprint_asset.h"
#include "visibility_component.h"
#include "world_transform_component.h"

#include "editor_internal.h"

namespace AE::Editor {

using namespace Internal;

Scene::Entity Editor::CreateDocumentEntity(const EditorEntityKind kind) {
    if (!IsAuthoringCommandAllowed()) {
        return Scene::kInvalidEntity;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    const Scene::Entity entity = CreateDocumentEntityInternal(kind, std::nullopt);
    if (entity == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::string createdName = entityManager.GetComponent<Scene::NameComponent>(entity).name;
    SelectEntity(entity);
    m_sceneDirty = true;
    RecordHistory(CreationHistoryEntry{
        kind, createdName, entity, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return entity;
}

Scene::Entity Editor::CreateSceneObjectEntityInternal(const Scene::Objects::SceneObjectKind kind) {
    Scene::Entity entity = Scene::kInvalidEntity;
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const auto createObjectWithComponent = [this, &entityManager, kind](auto component) {
        // These kinds carry a component but no ObjectDefinition of their own, so they have no
        // `defaultName` to route through. Going via EditorEntityKind::Empty alone resolved every
        // one of them to Object3DObjectDefinition::defaultName - a freshly added RayCast3D, a
        // Marker3D and a LevelStreamer3D all appeared in the Outliner as "Object3D", "Object3D 2",
        // "Object3D 3", with nothing but their component list telling them apart. The registry's
        // displayName is already the kind's own name and unique per kind, so it is the name to use.
        // It still goes through MakeUniqueDocumentEntityName, matching the 29 kinds that DO have
        // a definition (CreateObjectDefinitionEntityInternal does the same), so adding two of a
        // kind yields "RayCast3D" then "RayCast3D 2" rather than a duplicate name.
        const Scene::Objects::SceneObjectDescriptor* const descriptor =
            Scene::Objects::FindSceneObjectDescriptor(kind);
        std::optional<std::string> explicitName;
        if (descriptor != nullptr) {
            explicitName = MakeUniqueDocumentEntityName(descriptor->displayName);
        }
        Scene::Entity created = CreateDocumentEntityInternal(EditorEntityKind::Empty, explicitName);
        if (created != Scene::kInvalidEntity) {
            using Component = std::decay_t<decltype(component)>;
            entityManager.AddComponent<Component>(created, std::move(component));
        }
        return created;
    };

    switch (kind) {
        // Every case creates from its own ObjectDefinition (Engine/Runtime/Objects/3D or
        // Objects/UI — one .h + .cpp per kind holds the recipe: components to attach,
        // authored defaults, default entity name). No object-kind-specific recipe is authored in
        // this switch anymore.
        case Scene::Objects::SceneObjectKind::Object3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Object3DObjectDefinition{},
                                                            Scene::ApplyObject3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Camera3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Camera3DObjectDefinition{},
                                                            Scene::ApplyCamera3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::MeshInstance3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::MeshInstance3DObjectDefinition{},
                                                            Scene::ApplyMeshInstance3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::BoxMesh3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::BoxMesh3DObjectDefinition{},
                                                            Scene::ApplyBoxMesh3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::SphereMesh3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::SphereMesh3DObjectDefinition{},
                                                            Scene::ApplySphereMesh3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::PlaneMesh3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::PlaneMesh3DObjectDefinition{},
                                                            Scene::ApplyPlaneMesh3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Light3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Light3DObjectDefinition{},
                                                            Scene::ApplyLight3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Collider3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Collider3DObjectDefinition{},
                                                            Scene::ApplyCollider3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Character3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Character3DObjectDefinition{},
                                                            Scene::ApplyCharacter3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Player3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Player3DObjectDefinition{},
                                                            Scene::ApplyPlayer3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Rigid3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Rigid3DObjectDefinition{},
                                                            Scene::ApplyRigid3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::AnimationSequencer:
            entity = CreateObjectDefinitionEntityInternal(Scene::AnimationSequencerObjectDefinition{},
                                                            Scene::ApplyAnimationSequencerObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::AudioSource3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::AudioSource3DObjectDefinition{},
                                                            Scene::ApplyAudioSource3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::ParticleEmitter3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::ParticleEmitter3DObjectDefinition{},
                                                            Scene::ApplyParticleEmitter3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Script:
            entity = CreateObjectDefinitionEntityInternal(Scene::ScriptObjectDefinition{},
                                                            Scene::ApplyScriptObjectDefinition);
            break;
        // Canvas family — the four UI kinds promoted out of the Inspector-only world, so
        // UI authoring uses the same Add-Object entry point (definitions live in
        // Engine/Runtime/Objects/UI).
        case Scene::Objects::SceneObjectKind::Canvas:
            entity = CreateObjectDefinitionEntityInternal(Scene::CanvasObjectDefinition{},
                                                            Scene::ApplyCanvasObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::UIText:
            entity = CreateObjectDefinitionEntityInternal(Scene::UITextObjectDefinition{},
                                                            Scene::ApplyUITextObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::UIImage:
            entity = CreateObjectDefinitionEntityInternal(Scene::UIImageObjectDefinition{},
                                                            Scene::ApplyUIImageObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::UIButton:
            entity = CreateObjectDefinitionEntityInternal(Scene::UIButtonObjectDefinition{},
                                                            Scene::ApplyUIButtonObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Area3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Area3DObjectDefinition{},
                                                            Scene::ApplyArea3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::RayCast3D:
            entity = createObjectWithComponent(Scene::RayCast3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::Static3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Static3DObjectDefinition{},
                                                            Scene::ApplyStatic3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Kinematic3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Kinematic3DObjectDefinition{},
                                                            Scene::ApplyKinematic3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::NavMeshVolume3D:
            entity = CreateObjectDefinitionEntityInternal(
                Scene::NavMeshVolume3DObjectDefinition{},
                Scene::ApplyNavMeshVolume3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::NavSeeker3D:
            entity = CreateObjectDefinitionEntityInternal(
                Scene::NavSeeker3DObjectDefinition{},
                Scene::ApplyNavSeeker3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Skeleton3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Skeleton3DObjectDefinition{},
                                                            Scene::ApplySkeleton3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::BoneAttachment3D:
            entity = createObjectWithComponent(Scene::BoneAttachment3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::MontageSequencer:
            entity = createObjectWithComponent(Scene::MontageSequencerComponent{});
            break;
        case Scene::Objects::SceneObjectKind::TwoBoneIK3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::TwoBoneIK3DObjectDefinition{},
                                                            Scene::ApplyTwoBoneIK3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::FullBodyIK3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::FullBodyIK3DObjectDefinition{},
                                                            Scene::ApplyFullBodyIK3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Ragdoll3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Ragdoll3DObjectDefinition{},
                                                            Scene::ApplyRagdoll3DObjectDefinition);
            break;
        // SpringArm3D carries its own component like its neighbours, but its recipe
        // (Object3D baseline plus seeding currentLength to the authored armLength the same way the
        // deserializer seeds it) is a definition's worth of behaviour, so it reads like the rest.
        case Scene::Objects::SceneObjectKind::SpringArm3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::SpringArm3DObjectDefinition{},
                                                            Scene::ApplySpringArm3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Marker3D:
            entity = CreateObjectDefinitionEntityInternal(
                Scene::Marker3DObjectDefinition{},
                Scene::ApplyMarker3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Hitbox3D:
            entity = createObjectWithComponent(Scene::Hitbox3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::Hurtbox3D:
            entity = createObjectWithComponent(Scene::Hurtbox3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::Projectile3D:
            entity = createObjectWithComponent(Scene::Projectile3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::InteractionArea3D:
            entity = createObjectWithComponent(Scene::InteractionArea3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::WorldEnvironment3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::WorldEnvironmentObjectDefinition{},
                                                            Scene::ApplyWorldEnvironmentObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Sky:
            entity = CreateObjectDefinitionEntityInternal(Scene::Sky3DObjectDefinition{},
                                                            Scene::ApplySky3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::DirectionalLight3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::DirectionalLight3DObjectDefinition{},
                                                            Scene::ApplyDirectionalLight3DObjectDefinition);
            if (entity != Scene::kInvalidEntity &&
                entityManager.HasComponent<Scene::TransformComponent>(entity)) {
                const std::optional<Math::Quaternion> rotation =
                    Scene::TryMakePreviewSunRotation(m_viewportOverlayState.previewSunAzimuth,
                                                        m_viewportOverlayState.previewSunAltitude);
                if (rotation.has_value()) {
                    auto transform = entityManager.GetComponent<Scene::TransformComponent>(entity);
                    transform.localRotation = *rotation;
                    m_services->GetSceneGraph().SetLocalTransform(entityManager, entity, transform);
                }
            }
            break;
        case Scene::Objects::SceneObjectKind::ReflectionProbe3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::ReflectionProbe3DObjectDefinition{},
                                                            Scene::ApplyReflectionProbe3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Decal3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Decal3DObjectDefinition{},
                                                            Scene::ApplyDecal3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::FogVolume3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::FogVolume3DObjectDefinition{},
                                                            Scene::ApplyFogVolume3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::LODGroup3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::LodGroup3DObjectDefinition{},
                                                            Scene::ApplyLodGroup3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Occluder3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::Occluder3DObjectDefinition{},
                                                            Scene::ApplyOccluder3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::VisibilityRegion3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::VisibilityRegion3DObjectDefinition{},
                                                            Scene::ApplyVisibilityRegion3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::SpawnPoint3D:
            entity = createObjectWithComponent(Scene::SpawnPoint3DComponent{});
            break;
        case Scene::Objects::SceneObjectKind::LevelStreamer3D:
            entity = CreateObjectDefinitionEntityInternal(
                Scene::LevelStreamer3DObjectDefinition{},
                Scene::ApplyLevelStreamer3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::WorldPartition3D:
            entity = CreateObjectDefinitionEntityInternal(Scene::WorldPartition3DObjectDefinition{},
                                                            Scene::ApplyWorldPartition3DObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::AnimationGraph:
            entity = CreateObjectDefinitionEntityInternal(Scene::AnimationGraphObjectDefinition{},
                                                            Scene::ApplyAnimationGraphObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Folder:
            entity = CreateObjectDefinitionEntityInternal(Scene::FolderObjectDefinition{},
                                                            Scene::ApplyFolderObjectDefinition);
            break;
        case Scene::Objects::SceneObjectKind::Viewport3D:
            // The level's 3D Viewport is created by the document layout (EnsureDocumentLayout).
            return Scene::kInvalidEntity;
        case Scene::Objects::SceneObjectKind::SceneRoot:
            // The scene root is created by the document lifecycle
            // (EnsureDocumentSceneRoot), never through the library path.
            return Scene::kInvalidEntity;
    }

    if (entity != Scene::kInvalidEntity) {
        // Typed at once, so snapshots taken of it (undo, prefab save) bring the type back with it.
        Scene::SetSceneObjectKind(entityManager, entity, kind);
    }
    return entity;
}

Scene::Entity Editor::CreateDocumentSceneObject(
    const Scene::Objects::SceneObjectKind kind, const Scene::Entity explicitParent) {
    if (!IsAuthoringCommandAllowed() || m_selectedEntities.size() > 1U) {
        return Scene::kInvalidEntity;
    }
    const Scene::Objects::SceneObjectDescriptor* descriptor =
        Scene::Objects::FindSceneObjectDescriptor(kind);
    if (descriptor == nullptr || !descriptor->libraryCreatable) {
        return Scene::kInvalidEntity;
    }

    // The level has one DirectionalLight3D and one WorldEnvironment at its top.
    if (IsOutlinerLayoutActive() && IsTopLevelSingletonKind(kind) &&
        FindTopLevelObject(kind) != Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();

    // New objects join the hierarchy instead of becoming document roots, and are placed before the
    // snapshot below is taken, so undo and redo restore the same place.
    Scene::Entity parentObject = explicitParent;
    if (parentObject == Scene::kInvalidEntity || !IsDocumentEntity(parentObject)) {
        parentObject = ResolveNewObjectParentFor(kind);
    }
    if (m_entityDocumentActive) {
        const Scene::Entity entityRoot = GetEntityEditorRoot();
        if (entityRoot != Scene::kInvalidEntity &&
            (parentObject == Scene::kInvalidEntity || !IsDocumentEntity(parentObject) ||
             parentObject == GetDocumentSceneRoot())) {
            parentObject = entityRoot;
        }
    }

    const Scene::Entity entity = CreateSceneObjectEntityInternal(kind);
    if (entity == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }
    // A new AnimationGraph's starting nodes get their parameters too, named after them, like every
    // node added to it later (the gameplay sets a node by its name).
    if (entityManager.HasComponent<Scene::AnimationGraphComponent>(entity)) {
        Scene::AnimationGraphComponent& graph = entityManager.GetComponent<Scene::AnimationGraphComponent>(entity);
        std::vector<std::uint32_t> ids;
        for (const Scene::AnimationGraphNode& node : graph.nodes) {
            ids.push_back(node.id);
        }
        for (const std::uint32_t id : ids) {
            BindNewNodeParameters(graph, id);
        }
    }
    if (parentObject != Scene::kInvalidEntity) {
        m_services->GetSceneGraph().SetParent(entityManager, entity, parentObject);
        InvalidateHierarchyFilterCache();

        // Auto-link skeleton references for BoneAttachment3D, IK, and Ragdoll3D across parent,
        // ancestors, and subtree descendants (handles nested Model -> Skeleton3D hierarchies).
        const auto findSkeletonInSubtree = [&](const Scene::Entity rootCandidate) -> Scene::Entity {
            if (rootCandidate == Scene::kInvalidEntity || !entityManager.IsAlive(rootCandidate)) {
                return Scene::kInvalidEntity;
            }
            std::vector<Scene::Entity> queue{rootCandidate};
            constexpr std::size_t kMaxVisited = 256U;
            for (std::size_t q = 0U; q < queue.size() && q < kMaxVisited; ++q) {
                const Scene::Entity cur = queue[q];
                if (cur == entity || !entityManager.IsAlive(cur)) {
                    continue;
                }
                if (entityManager.HasComponent<Scene::Skeleton3DComponent>(cur)) {
                    return cur;
                }
                for (const Scene::Entity child : m_services->GetSceneGraph().GetChildren(entityManager, cur)) {
                    if (queue.size() < kMaxVisited) {
                        queue.push_back(child);
                    }
                }
            }
            return Scene::kInvalidEntity;
        };
        Scene::Entity foundSkeleton = findSkeletonInSubtree(parentObject);
        if (foundSkeleton == Scene::kInvalidEntity) {
            for (Scene::Entity cur = parentObject, p = Scene::kInvalidEntity;
                 cur != Scene::kInvalidEntity && TryGetDocumentParent(cur, p) && p != Scene::kInvalidEntity;
                 cur = p) {
                if (entityManager.HasComponent<Scene::Skeleton3DComponent>(p)) {
                    foundSkeleton = p;
                    break;
                }
            }
        }
        if (foundSkeleton == Scene::kInvalidEntity && m_entityDocumentActive) {
            foundSkeleton = findSkeletonInSubtree(GetEntityEditorRoot());
        }
        if (foundSkeleton != Scene::kInvalidEntity) {
            if (kind == Scene::Objects::SceneObjectKind::BoneAttachment3D &&
                entityManager.HasComponent<Scene::BoneAttachment3DComponent>(entity)) {
                Scene::BoneAttachment3DComponent attachment =
                    entityManager.GetComponent<Scene::BoneAttachment3DComponent>(entity);
                attachment.skeleton = foundSkeleton;
                attachment.boneIndex = Scene::kInvalidSkeletonBoneIndex;
                attachment.boneName.clear();
                if (!m_selectedSkeletonBone.empty() &&
                    entityManager.HasComponent<Scene::Skeleton3DComponent>(foundSkeleton)) {
                    std::uint32_t selectedIdx = Scene::kInvalidSkeletonBoneIndex;
                    if (Scene::TryFindSkeletonBoneIndex(
                            entityManager.GetComponent<Scene::Skeleton3DComponent>(foundSkeleton),
                            m_selectedSkeletonBone, selectedIdx)) {
                        attachment.boneName = m_selectedSkeletonBone;
                        attachment.boneIndex = selectedIdx;
                    }
                }
                entityManager.GetComponent<Scene::BoneAttachment3DComponent>(entity) = attachment;
            } else if (kind == Scene::Objects::SceneObjectKind::TwoBoneIK3D &&
                       entityManager.HasComponent<Scene::TwoBoneIK3DComponent>(entity)) {
                Scene::TwoBoneIK3DComponent ik =
                    entityManager.GetComponent<Scene::TwoBoneIK3DComponent>(entity);
                ik.skeleton = foundSkeleton;
                ik.rootBoneIndex = Scene::kInvalidSkeletonBoneIndex;
                ik.rootBoneName.clear();
                ik.middleBoneIndex = Scene::kInvalidSkeletonBoneIndex;
                ik.middleBoneName.clear();
                ik.endBoneIndex = Scene::kInvalidSkeletonBoneIndex;
                ik.endBoneName.clear();
                entityManager.GetComponent<Scene::TwoBoneIK3DComponent>(entity) = ik;
            } else if (kind == Scene::Objects::SceneObjectKind::FullBodyIK3D &&
                       entityManager.HasComponent<Scene::FullBodyIK3DComponent>(entity)) {
                Scene::FullBodyIK3DComponent solve =
                    entityManager.GetComponent<Scene::FullBodyIK3DComponent>(entity);
                solve.skeleton = foundSkeleton;
                solve.rootBoneIndex = Scene::kInvalidSkeletonBoneIndex;
                solve.rootBoneName.clear();
                entityManager.GetComponent<Scene::FullBodyIK3DComponent>(entity) = solve;
            } else if (kind == Scene::Objects::SceneObjectKind::Ragdoll3D &&
                       entityManager.HasComponent<Scene::Ragdoll3DComponent>(entity)) {
                m_services->GetSceneGraph().Update(entityManager);
                Scene::Ragdoll3DComponent ragdoll =
                    entityManager.GetComponent<Scene::Ragdoll3DComponent>(entity);
                ragdoll.skeleton = foundSkeleton;
                ragdoll.bones.clear();
                if (entityManager.HasComponent<Scene::Skeleton3DComponent>(foundSkeleton)) {
                    const auto& skel = entityManager.GetComponent<Scene::Skeleton3DComponent>(foundSkeleton);
                    ragdoll.bones = Scene::BuildAutoRagdollBones(skel.bones);
                }
                ragdoll.initialized = false;
                entityManager.GetComponent<Scene::Ragdoll3DComponent>(entity) = ragdoll;
                static_cast<void>(Scene::InitializeRagdoll3D(entityManager, entity));
            }
        }
    }
    PlaceNewDocumentObject(entity);

    const std::optional<Scene::SceneSnapshot> snapshot = CaptureSubtree(entity);
    if (!snapshot.has_value()) {
        DestroyDocumentSubtree(entity);
        RestoreSelection(selectionBefore);
        m_sceneDirty = dirtyBefore;
        return Scene::kInvalidEntity;
    }

    SelectEntity(entity);
    m_sceneDirty = true;
    RecordHistory(SceneObjectCreationHistoryEntry{
        *snapshot, kind, entity, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true,
        parentObject});
    return entity;
}

Scene::Entity Editor::CreateDocumentEntityShellInternal(const std::string_view name) {
    if (name.empty() || !IsEntityNameValid(name)) {
        return Scene::kInvalidEntity;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const Scene::Entity entity = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, entity, Scene::TransformComponent{});
    entityManager.AddComponent<Scene::NameComponent>(entity, Scene::NameComponent{std::string{name}});
    InvalidateHierarchyFilterCache();
    return entity;
}

Scene::Entity Editor::CreateDocumentEntityInternal(
    const EditorEntityKind kind, const std::optional<std::string>& explicitName) {
    switch (kind) {
        case EditorEntityKind::Empty:
        case EditorEntityKind::Camera:
        case EditorEntityKind::DirectionalLight:
        case EditorEntityKind::CollisionBox:
        case EditorEntityKind::Cube:
        case EditorEntityKind::UVSphere:
        case EditorEntityKind::Plane:
            break;
        default:
            return Scene::kInvalidEntity;
    }

    const std::string defaultName = GetDefaultEntityName(kind);
    const std::string name = explicitName.has_value() ? *explicitName : MakeUniqueDocumentEntityName(defaultName);
    if (defaultName.empty() || !IsEntityNameValid(name)) {
        return Scene::kInvalidEntity;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity entity = CreateDocumentEntityShellInternal(name);
    if (entity == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }

    // The per-kind recipes below deliberately live with their object definitions in
    // Engine/Runtime/Objects/3D (one .h + .cpp per kind), not inline here: these legacy editor
    // entity kinds are alternate doors into the exact same recipes the scene-object Add-Object list
    // uses, so a kind's defaults have one home, not two.
    switch (kind) {
        case EditorEntityKind::Empty:
            break;
        case EditorEntityKind::Camera:
            Scene::ApplyCamera3DObjectDefinition(entityManager, entity, Scene::Camera3DObjectDefinition{});
            break;
        case EditorEntityKind::DirectionalLight:
            Scene::ApplyLight3DObjectDefinition(entityManager, entity, Scene::Light3DObjectDefinition{});
            break;
        case EditorEntityKind::CollisionBox:
            Scene::ApplyCollider3DObjectDefinition(entityManager, entity, Scene::Collider3DObjectDefinition{});
            break;
        case EditorEntityKind::Cube:
            Scene::ApplyBoxMesh3DObjectDefinition(entityManager, entity, Scene::BoxMesh3DObjectDefinition{});
            break;
        case EditorEntityKind::UVSphere:
            Scene::ApplySphereMesh3DObjectDefinition(entityManager, entity, Scene::SphereMesh3DObjectDefinition{});
            break;
        case EditorEntityKind::Plane:
            Scene::ApplyPlaneMesh3DObjectDefinition(entityManager, entity, Scene::PlaneMesh3DObjectDefinition{});
            break;
        default:
            return Scene::kInvalidEntity;
    }

    // These legacy kinds are the same objects the Add Object list makes, and are typed as those.
    Scene::SetSceneObjectKind(entityManager, entity, ToSceneObjectKind(kind));

    // Same hierarchy-joining rule as CreateDocumentSceneObject - never a new document root.
    if (entity != Scene::kInvalidEntity) {
        const Scene::Entity parentObject = ResolveNewObjectParent();
        if (parentObject != Scene::kInvalidEntity) {
            m_services->GetSceneGraph().SetParent(entityManager, entity, parentObject);
            InvalidateHierarchyFilterCache();
        }
        PlaceNewDocumentObject(entity);
    }
    return entity;
}

Scene::Entity Editor::ResolveNewObjectParent() {
    // In the level, an object always lives in a folder: under the selection when it is in one, else in
    // the folder new objects go to.
    if (IsOutlinerLayoutActive() && GetDocumentViewport() != Scene::kInvalidEntity) {
        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        if (m_newObjectsUnderSelection && m_selectedEntity != Scene::kInvalidEntity &&
            IsDocumentSubtree(m_selectedEntity) && m_selectedEntity != GetDocumentViewport()) {
            for (Scene::Entity cursor = m_selectedEntity, parent = Scene::kInvalidEntity;
                 cursor != Scene::kInvalidEntity && TryGetDocumentParent(cursor, parent); cursor = parent) {
                if (entityManager.HasComponent<Scene::FolderComponent>(cursor) &&
                    !entityManager.HasComponent<Scene::OutlinerViewport3DComponent>(cursor)) {
                    if (cursor == m_selectedEntity) {
                        m_lastUsedFolder = cursor;
                    }
                    // A placed entity selected inside a folder is still a sealed row: the new object
                    // goes in that folder, beside the entity, not behind its wall.
                    return ResolvePlaceableParent(m_selectedEntity);
                }
            }
        }
        return ResolveObjectFolder();
    }
    if (m_newObjectsUnderSelection && m_selectedEntity != Scene::kInvalidEntity &&
        IsDocumentSubtree(m_selectedEntity)) {
        return ResolvePlaceableParent(m_selectedEntity);
    }
    // In the Entity Editor, new objects belong to the entity. Nothing is sealed there, so the root
    // is returned as it stands - that is the whole point of opening the entity.
    if (m_entityDocumentActive) {
        const Scene::Entity entityRoot = GetEntityEditorRoot();
        if (entityRoot != Scene::kInvalidEntity) {
            return entityRoot;
        }
    }
    return EnsureDocumentSceneRoot();
}

Scene::Entity Editor::ResolveNewObjectParentFor(const Scene::Objects::SceneObjectKind kind) {
    if (!IsOutlinerLayoutActive() || GetDocumentViewport() == Scene::kInvalidEntity) {
        return ResolveNewObjectParent();
    }
    if (IsTopLevelSingletonKind(kind)) {
        return EnsureDocumentSceneRoot();
    }
    if (kind == Scene::Objects::SceneObjectKind::Folder) {
        // Into the selected folder (or the Viewport itself); otherwise the Viewport.
        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        if (m_selectedEntity != Scene::kInvalidEntity && IsDocumentSubtree(m_selectedEntity) &&
            entityManager.HasComponent<Scene::FolderComponent>(m_selectedEntity)) {
            return ResolvePlaceableParent(m_selectedEntity);
        }
        return GetDocumentViewport();
    }
    return ResolveNewObjectParent();
}

Scene::Entity Editor::ResolvePlaceableParent(const Scene::Entity candidate) {
    if (candidate == Scene::kInvalidEntity) {
        return candidate;
    }
    // An ordinary row - not a placed entity and not inside one - is already a legitimate parent.
    const Scene::Entity row = ResolveHierarchyRowOwner(candidate);
    if (row == candidate && !IsSealedHierarchyRow(candidate)) {
        return candidate;
    }
    // Otherwise the request names a row the level does not own the inside of. The level parent of
    // that row is the nearest place a new object can live and be seen; anything above it is already
    // unsealed, so one step is enough.
    Scene::Entity parent = Scene::kInvalidEntity;
    if (TryGetDocumentParent(row, parent) && parent != Scene::kInvalidEntity) {
        return parent;
    }
    return candidate;
}

bool Editor::IsOutlinerLayoutActive() const noexcept {
    return !m_retargetSceneActive;
}

Scene::Entity Editor::GetDocumentViewport() {
    if (!IsOutlinerLayoutActive()) {
        return Scene::kInvalidEntity;
    }
    Scene::Entity found = Scene::kInvalidEntity;
    m_services->GetEntityManager().ForEach<Scene::OutlinerViewport3DComponent>(
        [&found](const Scene::Entity entity, const Scene::OutlinerViewport3DComponent&) {
            if (found == Scene::kInvalidEntity) {
                found = entity;
            }
        });
    return found;
}

bool Editor::IsTopLevelSingletonKind(const Scene::Objects::SceneObjectKind kind) const noexcept {
    return kind == Scene::Objects::SceneObjectKind::DirectionalLight3D ||
           kind == Scene::Objects::SceneObjectKind::WorldEnvironment3D;
}

Scene::Entity Editor::FindTopLevelObject(const Scene::Objects::SceneObjectKind kind) {
    const Scene::Entity sceneRoot = GetDocumentSceneRoot();
    if (sceneRoot == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    for (const Scene::Entity child : m_services->GetSceneGraph().GetChildren(entityManager, sceneRoot)) {
        if (Scene::ResolveSceneObjectKind(entityManager, child) == kind) {
            return child;
        }
    }
    return Scene::kInvalidEntity;
}

bool Editor::EnsureDocumentLayout() {
    if (!IsOutlinerLayoutActive()) {
        return false;
    }
    const Scene::Entity sceneRoot = EnsureDocumentSceneRoot();
    if (sceneRoot == Scene::kInvalidEntity) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    bool changed = false;
    Scene::Entity viewport = GetDocumentViewport();
    if (viewport == Scene::kInvalidEntity) {
        viewport = CreateDocumentEntityShellInternal("Viewport3D");
        if (viewport == Scene::kInvalidEntity) {
            return false;
        }
        Scene::ApplyViewport3DObjectDefinition(entityManager, viewport, Scene::Viewport3DObjectDefinition{});
        Scene::SetSceneObjectKind(entityManager, viewport, Scene::Objects::SceneObjectKind::Viewport3D);
        sceneGraph.SetParent(entityManager, viewport, sceneRoot);
        changed = true;
    }
    if (Scene::Entity parent = Scene::kInvalidEntity;
        !TryGetDocumentParent(viewport, parent) || parent != sceneRoot) {
        sceneGraph.SetParent(entityManager, viewport, sceneRoot);
        changed = true;
    }
    static_cast<void>(sceneGraph.SetSiblingIndex(entityManager, viewport, 0U));
    // The Viewport is the open level: it carries the name of its asset in the Asset Table.
    if (const std::string stem = m_activeScenePath.stem().string(); !stem.empty()) {
        if (!entityManager.HasComponent<Scene::NameComponent>(viewport)) {
            entityManager.AddComponent<Scene::NameComponent>(viewport, Scene::NameComponent{stem});
        } else if (entityManager.GetComponent<Scene::NameComponent>(viewport).name != stem) {
            entityManager.GetComponent<Scene::NameComponent>(viewport).name = stem;
            changed = true;
        }
    }

    // Anything at the top that is not one of the three moves into a folder; a folder moves into the
    // Viewport. A second DirectionalLight3D or WorldEnvironment is an ordinary object there.
    bool seenLight = false;
    bool seenEnvironment = false;
    std::vector<Scene::Entity> strays;
    for (const Scene::Entity child : sceneGraph.GetChildren(entityManager, sceneRoot)) {
        if (child == viewport) {
            continue;
        }
        const Scene::Objects::SceneObjectKind kind = Scene::ResolveSceneObjectKind(entityManager, child);
        if (kind == Scene::Objects::SceneObjectKind::DirectionalLight3D && !seenLight) {
            seenLight = true;
        } else if (kind == Scene::Objects::SceneObjectKind::WorldEnvironment3D && !seenEnvironment) {
            seenEnvironment = true;
        } else {
            strays.push_back(child);
        }
    }
    Scene::Entity world = Scene::kInvalidEntity;
    for (const Scene::Entity stray : strays) {
        if (entityManager.HasComponent<Scene::FolderComponent>(stray)) {
            sceneGraph.SetParent(entityManager, stray, viewport);
        } else {
            if (world == Scene::kInvalidEntity) {
                world = ResolveObjectFolder();
            }
            sceneGraph.SetParent(entityManager, stray, world);
        }
        changed = true;
    }
    // No folder is created for an empty level. Opening a scene added an empty "World" before the
    // author had made anything; ResolveObjectFolder() still makes one, but only when an object
    // is actually placed and needs a folder to sit in.
    InvalidateHierarchyFilterCache();
    return changed;
}

Scene::Entity Editor::ResolveObjectFolder() {
    const Scene::Entity viewport = GetDocumentViewport();
    if (viewport == Scene::kInvalidEntity) {
        return EnsureDocumentSceneRoot();
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const auto inViewport = [&](const Scene::Entity folder) {
        for (Scene::Entity cursor = folder, parent = Scene::kInvalidEntity;
             cursor != Scene::kInvalidEntity && TryGetDocumentParent(cursor, parent); cursor = parent) {
            if (parent == viewport) {
                return true;
            }
        }
        return false;
    };
    if (m_lastUsedFolder != Scene::kInvalidEntity && entityManager.IsAlive(m_lastUsedFolder) &&
        entityManager.HasComponent<Scene::FolderComponent>(m_lastUsedFolder) && inViewport(m_lastUsedFolder)) {
        return m_lastUsedFolder;
    }
    for (const Scene::Entity child : sceneGraph.GetChildren(entityManager, viewport)) {
        if (entityManager.HasComponent<Scene::FolderComponent>(child)) {
            return m_lastUsedFolder = child;
        }
    }
    const Scene::Entity world = CreateDocumentEntityShellInternal(MakeUniqueDocumentEntityName("World"));
    if (world == Scene::kInvalidEntity) {
        return viewport;
    }
    Scene::ApplyFolderObjectDefinition(entityManager, world, Scene::FolderObjectDefinition{});
    Scene::SetSceneObjectKind(entityManager, world, Scene::Objects::SceneObjectKind::Folder);
    sceneGraph.SetParent(entityManager, world, viewport);
    InvalidateHierarchyFilterCache();
    return m_lastUsedFolder = world;
}

bool Editor::IsAllowedOutlinerParent(const Scene::Entity entity, const Scene::Entity parent) {
    if (!IsOutlinerLayoutActive() || GetDocumentViewport() == Scene::kInvalidEntity) {
        return true;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity sceneRoot = GetDocumentSceneRoot();
    const Scene::Entity viewport = GetDocumentViewport();
    if (entity == viewport) {
        return parent == sceneRoot;
    }
    const Scene::Objects::SceneObjectKind kind = Scene::ResolveSceneObjectKind(entityManager, entity);
    if (parent == sceneRoot) {
        // Only the level's own sun and environment sit beside the Viewport, one of each.
        const Scene::Entity existing = IsTopLevelSingletonKind(kind) ? FindTopLevelObject(kind) : entity;
        return IsTopLevelSingletonKind(kind) && (existing == Scene::kInvalidEntity || existing == entity);
    }
    if (parent == viewport) {
        return entityManager.HasComponent<Scene::FolderComponent>(entity);
    }
    // A placed entity is one row and its contents belong to the Entity Editor. Moving something
    // under it - or under anything already inside it - would hide that object from every window
    // while it kept existing and colliding. The drop target is skipped in the panel; this is the
    // rule behind it, so a menu, a script or a future caller cannot go around the wall.
    if (IsSealedHierarchyRow(parent) || ResolveHierarchyRowOwner(parent) != parent) {
        return false;
    }
    // Anywhere else in the Viewport's tree is inside a folder.
    for (Scene::Entity cursor = parent, up = Scene::kInvalidEntity;
         cursor != Scene::kInvalidEntity && TryGetDocumentParent(cursor, up); cursor = up) {
        if (cursor == viewport) {
            return true;
        }
        if (up == viewport) {
            return true;
        }
    }
    return false;
}

void Editor::PlaceNewDocumentObject(const Scene::Entity entity) {
    const std::optional<Math::Vector3> dropPoint = std::exchange(m_nextPlacementPoint, std::nullopt);
    const std::optional<Math::Vector3> target =
        dropPoint.has_value()
            ? dropPoint
            : (m_newObjectPlacement == EditorNewObjectPlacement::ViewFocus ? m_viewportCameraFocus : std::nullopt);
    if (!target.has_value()) {
        return;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(entity) ||
        !entityManager.HasComponent<Scene::HierarchyComponent>(entity)) {
        return; // A pure Object has no place in space.
    }
    // The object sits at its parent's origin; move it by the offset from there to the focus, taken
    // into the parent's space. A parent whose world transform is not resolved yet leaves it be.
    const std::optional<Scene::WorldTransformComponent> parentWorld =
        TryGetComposingParentWorld(entityManager.GetComponent<Scene::HierarchyComponent>(entity).parent);
    Math::Vector3 localPosition{};
    if (!parentWorld.has_value() || parentWorld->dirty ||
        !ComputeLocalDeltaForWorldDelta(entity, *target - parentWorld->worldPosition, localPosition)) {
        return;
    }
    Scene::TransformComponent transform = entityManager.GetComponent<Scene::TransformComponent>(entity);
    transform.localPosition = localPosition;
    m_services->GetSceneGraph().SetLocalTransform(entityManager, entity, transform);
}

void Editor::SetViewportCameraFocus(const Math::Vector3& focus) noexcept {
    if (IsFiniteVector(focus)) {
        m_viewportCameraFocus = focus;
    }
}

bool Editor::IsStructuralRoot(const Scene::Entity entity) {
    return IsSceneRootEntity(entity) ||
           (entity != Scene::kInvalidEntity && entity == GetDocumentViewport()) ||
           (m_entityDocumentActive && entity != Scene::kInvalidEntity && entity == GetEntityEditorRoot());
}

bool Editor::IsSceneRootEntity(const Scene::Entity entity) const {
    return entity != Scene::kInvalidEntity && m_services->GetEntityManager().IsAlive(entity) &&
           m_services->GetEntityManager().HasComponent<Scene::SceneRootComponent>(entity);
}

Scene::Entity Editor::GetDocumentSceneRoot() {
    Scene::Entity found = Scene::kInvalidEntity;
    m_services->GetEntityManager().ForEach<Scene::SceneRootComponent>(
        [&found](const Scene::Entity entity, const Scene::SceneRootComponent&) {
            if (found == Scene::kInvalidEntity) {
                found = entity; // markers are guarded to exactly one; first hit is THE root
            }
        });
    return found;
}

Scene::Entity Editor::EnsureDocumentSceneRoot() {
    const Scene::Entity existing = GetDocumentSceneRoot();
    if (existing != Scene::kInvalidEntity) {
        return existing;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity root =
        CreateDocumentEntityShellInternal(Scene::SceneRootObjectDefinition::defaultName);
    if (root == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }
    Scene::ApplySceneRootObjectDefinition(entityManager, root, Scene::SceneRootObjectDefinition{});
    return root;
}

std::vector<Scene::Entity> Editor::GetDocumentRoots() {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<Scene::Entity> roots =
        m_services->GetSceneGraph().GetChildren(entityManager, Scene::kInvalidEntity);
    // Internal engine/editor infrastructure entities (e.g. the Viewport's hidden free-look-camera
    // proxy) are also scene roots (AttachTransform always creates one), but must never be
    // treated as document content - this is the one place that decision needs to be made, since
    // every other document-root consumer (Play-mode snapshot capture/restore, the Scene Hierarchy
    // panel, ClearDocumentScene, etc.) already reaches roots exclusively through this function.
    roots.erase(std::remove_if(roots.begin(), roots.end(),
                               [&entityManager](const Scene::Entity entity) {
                                   return entityManager.HasComponent<Scene::EditorInternalEntityComponent>(
                                       entity);
                               }),
               roots.end());
    // The scene root leads. The entity manager iterates in archetype order, which it documents as
    // unspecified and which moves whenever an object's component set changes; without this the root
    // could sit anywhere among stray top-level entities, in the outliner, in the reparent list, and
    // in the order a Play-mode snapshot is captured and restored.
    std::stable_partition(roots.begin(), roots.end(), [&entityManager](const Scene::Entity entity) {
        return entityManager.HasComponent<Scene::SceneRootComponent>(entity);
    });
    return roots;
}

EditorState Editor::GetState() const noexcept {
    return m_state;
}

Scene::Entity Editor::GetSelectedEntity() const noexcept {
    return m_selectedEntity;
}

Scene::Entity Editor::GetPreviewCamera() const noexcept {
    if (m_previewCamera == Scene::kInvalidEntity || m_services == nullptr) {
        return Scene::kInvalidEntity;
    }
    if (!Scene::IsDocumentCameraEntity(m_services->GetEntityManager(), m_previewCamera)) {
        return Scene::kInvalidEntity;
    }
    return m_previewCamera;
}

void Editor::SetPreviewCamera(const Scene::Entity entity) {
    if (m_services == nullptr || !Scene::IsDocumentCameraEntity(m_services->GetEntityManager(), entity)) {
        return;
    }
    m_previewCamera = entity;
}

void Editor::ClearPreviewCamera() noexcept {
    m_previewCamera = Scene::kInvalidEntity;
}

namespace {

[[nodiscard]] bool IsFiniteVector3(const Math::Vector3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool IsViewportBookmarkWellFormed(const EditorViewportBookmark& bookmark) noexcept {
    return IsFiniteVector3(bookmark.target) && std::isfinite(bookmark.yawRadians) &&
           std::isfinite(bookmark.pitchRadians) && std::isfinite(bookmark.distance) &&
           bookmark.distance > 0.0F;
}

} // namespace

bool Editor::SetViewportBookmark(const std::size_t slot,
                                       const EditorViewportBookmark& bookmark) noexcept {
    // The clamping stays with the camera on apply (see ResolveOrbitBookmarkFromLook's doc):
    // rejecting a straight-pole pose here would throw away a perfectly valid look direction for
    // a UI-level preference, and callers composing from real look vectors should not have to
    // special-case the poles.
    if (slot >= kEditorViewportBookmarkSlotCount || !IsViewportBookmarkWellFormed(bookmark)) {
        return false;
    }
    m_viewportBookmarks[slot] = bookmark;
    return true;
}

std::optional<EditorViewportBookmark> Editor::GetViewportBookmark(
    const std::size_t slot) const noexcept {
    if (slot >= kEditorViewportBookmarkSlotCount) {
        return std::nullopt;
    }
    return m_viewportBookmarks[slot];
}

bool Editor::ClearViewportBookmark(const std::size_t slot) noexcept {
    if (slot >= kEditorViewportBookmarkSlotCount) {
        return false;
    }
    const bool wasOccupied = m_viewportBookmarks[slot].has_value();
    m_viewportBookmarks[slot].reset();
    return wasOccupied;
}

std::optional<EditorViewportBookmark> Editor::ComposeMarker3DFocusBookmark(
    const Scene::Entity entity) const {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::Marker3DComponent>(entity) ||
        !entityManager.HasComponent<Scene::WorldTransformComponent>(entity)) {
        return std::nullopt;
    }
    const Scene::Marker3DComponent& marker =
        entityManager.GetComponent<Scene::Marker3DComponent>(entity);
    if (!marker.enabled || !Scene::IsMarker3DObjectComponentValid(marker)) {
        return std::nullopt;
    }
    const Scene::WorldTransformComponent& worldTransform =
        entityManager.GetComponent<Scene::WorldTransformComponent>(entity);
    Math::Quaternion worldRotation{};
    if (!Math::TryNormalize(worldTransform.worldRotation, worldRotation)) {
        return std::nullopt; // a degenerate object rotation gives no meaningful viewpoint
    }
    const std::optional<Scene::Marker3DPose> pose = Scene::ComposeMarker3DPose(
        worldTransform.worldPosition, worldRotation, marker.localPosition, marker.localRotation);
    if (!pose.has_value()) {
        return std::nullopt;
    }
    // The engine camera convention looks down -Z (see the SpringArm3D module doc), so the
    // marker's facing is its composed rotation applied to -Z.
    const Math::Vector3 forward =
        Math::RotateVector(pose->rotation, Math::Vector3{0.0F, 0.0F, -1.0F});
    return ResolveOrbitBookmarkFromLook(pose->position, forward, kEditorMarkerFocusDistance);
}

std::optional<Math::Vector3> Editor::ResolveEntityFocusTarget(
    const Scene::Entity entity) const {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::WorldTransformComponent>(entity)) {
        return std::nullopt;
    }
    const Math::Vector3& worldPosition =
        entityManager.GetComponent<Scene::WorldTransformComponent>(entity).worldPosition;
    if (!IsFiniteVector3(worldPosition)) {
        return std::nullopt;
    }
    return worldPosition;
}

std::optional<EditorViewportBookmark> Editor::ResolveOrbitBookmarkFromLook(
    const Math::Vector3& eye, const Math::Vector3& forward, const float distance) noexcept {
    // The OrbitCamera clamps pitch to +/-1.5533 rad (~89 deg) when a pose is handed to it, so an
    // exact up/down look doesn't exist as yaw/pitch state. This inverse solves the exact angle
    // anyway (the honest inverse of the camera's own forward formula) and the camera performs
    // the final clamp on apply; the yaw=0 pole convention stays, not because the true yaw is
    // unknowable there but because expressing it would need the very clamped state we avoid.
    // That keeps the composed marker round trip exact (a fly-to-target's eye re-derives to
    // bit-comparable values through both directions of the math) - the same measured-precision
    // contract the SpawnPoint3D and SpringArm3D resolvers keep.
    constexpr float kOrbitPitchLimitRadians = 1.5707964F; // exactly pi/2 - see the clamp note
    constexpr float kDegenerateForwardEpsilon = 1.0e-6F;
    if (!IsFiniteVector3(eye) || !IsFiniteVector3(forward) || !std::isfinite(distance) ||
        distance <= 0.0F) {
        return std::nullopt;
    }
    const float forwardLengthSquared = Math::LengthSquared(forward);
    if (forwardLengthSquared < kDegenerateForwardEpsilon * kDegenerateForwardEpsilon) {
        return std::nullopt;
    }
    const float forwardLength = std::sqrt(forwardLengthSquared);
    const Math::Vector3 direction = forward * (1.0F / forwardLength);

    // OrbitCamera: eye = target + offset(yaw,pitch) * distance with offset =
    // (cos(yaw)cos(pitch), sin(pitch), sin(yaw)cos(pitch)); the look direction (target - eye)
    // is therefore -offset, i.e. sin(pitch) = -dir.y and (cos,sin)(yaw)*cos(pitch) = (-x,-z).
    EditorViewportBookmark bookmark{};
    bookmark.pitchRadians =
        std::clamp(std::asin(std::clamp(-direction.y, -1.0F, 1.0F)), -kOrbitPitchLimitRadians,
                   kOrbitPitchLimitRadians);
    // Degenerate by construction: the solvable pole convention. At the true pole the
    // atan2 input is (0,0) and yaw is genuinely unobservable - fixing it to 0 keeps the
    // fn total without inventing an angle the forward cannot encode.
    const float cosPitch = std::cos(bookmark.pitchRadians);
    if (cosPitch < kDegenerateForwardEpsilon) {
        bookmark.yawRadians = 0.0F;
    } else {
        bookmark.yawRadians = std::atan2(-direction.z, -direction.x);
    }
    bookmark.target = eye + direction * distance;
    bookmark.distance = distance;
    return bookmark;
}

Editor2DCanvasState Editor::Get2DCanvasState() const noexcept {
    return m_2dCanvasState;
}
bool Editor::Set2DCanvasZoom(const float zoom) noexcept {
    if (!std::isfinite(zoom) || zoom < kMinimum2DCanvasZoom || zoom > kMaximum2DCanvasZoom) {
        return false;
    }
    m_2dCanvasState.zoom = zoom;
    return true;
}
void Editor::Reset2DCanvasView() noexcept {
    m_2dCanvasState = Editor2DCanvasState{};
    m_2dCanvasPanning = false;
}
bool Editor::IsSceneDirty() const noexcept {

    return m_sceneDirty;
}

EditorToolSessionPhase Editor::GetToolSessionPhase() const noexcept {
    return m_toolSession.GetPhase();
}

EditorToolSessionOutcome Editor::GetLastToolSessionOutcome() const noexcept {
    return m_toolSession.GetLastOutcome();
}

const std::optional<Asset::AssetRecord>& Editor::GetSelectedAsset() const noexcept {
    return m_selectedAsset;
}

const std::optional<Asset::ProjectFileEntry>& Editor::GetSelectedProjectFile() const noexcept {
    return m_selectedProjectFile;
}

const std::string& Editor::GetAssetFilter() const noexcept {
    return m_assetFilter;
}

const std::filesystem::path& Editor::GetActiveScenePath() const noexcept {
    return m_activeScenePath;
}

void Editor::SetActiveScenePath(std::filesystem::path path) {
    if (!path.empty()) {
        m_activeScenePath = std::move(path);
    }
}

bool Editor::WriteProjectTextFile(const std::filesystem::path& path, const std::string_view text) {
    const auto writeAtomically = [text](const std::filesystem::path& target) {
        const std::filesystem::path temporaryPath = target.string() + ".tmp";
        std::error_code error;
        if (!target.parent_path().empty()) {
            std::filesystem::create_directories(target.parent_path(), error);
        }
        std::ofstream output(temporaryPath, std::ios::binary | std::ios::trunc);
        if (!output.is_open()) {
            return false;
        }
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        const bool outputGood = output.good();
        output.close();
        if (!outputGood) {
            std::filesystem::remove(temporaryPath, error);
            return false;
        }
        std::filesystem::rename(temporaryPath, target, error);
        if (error) {
            std::filesystem::remove(target, error);
            error.clear();
            std::filesystem::rename(temporaryPath, target, error);
        }
        if (error) {
            std::filesystem::remove(temporaryPath, error);
            return false;
        }
        return true;
    };

    const std::string virtualPath = path.generic_string();
    Asset::IFileSystem& fileSystem = m_services->GetFileSystem();
    const std::filesystem::path resolvedPath = fileSystem.ResolveRealPath(virtualPath);
    if (!resolvedPath.empty()) {
        return writeAtomically(resolvedPath);
    }
    std::vector<std::byte> bytes(text.size());
    if (!text.empty()) {
        std::memcpy(bytes.data(), text.data(), text.size());
    }
    if (fileSystem.WriteFile(virtualPath, bytes)) {
        return true;
    }
    // Some editor test/legacy configurations have no mounted project directory. Preserve the
    // established raw-path behavior as a compatibility fallback after the native VFS attempt.
    return writeAtomically(path);
}

std::optional<std::string> Editor::ReadProjectTextFile(const std::filesystem::path& path) const {
    // Asked first, because a VFS read that misses logs an error - and "is this name free?" is an
    // ordinary question here, not a failure.
    const Asset::IFileSystem& fileSystem = m_services->GetFileSystem();
    if (const std::optional<std::vector<std::byte>> bytes =
            fileSystem.HasFile(path.generic_string()) ? fileSystem.ReadFile(path.generic_string()) : std::nullopt;
        bytes.has_value()) {
        return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        return std::nullopt;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

void Editor::SetColorPickerPreferences(ColorPickerPreferences preferences) {
    const bool previousAdvancedOpen = m_colorPickerPreferences.advancedOpen;
    const auto sanitize = [](std::vector<EditorColor>& colors, const std::size_t cap) {
        std::erase_if(colors, [](const EditorColor& color) {
            return !std::isfinite(color.r) || !std::isfinite(color.g) || !std::isfinite(color.b) ||
                   !std::isfinite(color.a);
        });
        for (EditorColor& color : colors) {
            color = EditorColor{std::clamp(color.r, 0.0F, 1.0F), std::clamp(color.g, 0.0F, 1.0F),
                                   std::clamp(color.b, 0.0F, 1.0F), std::clamp(color.a, 0.0F, 1.0F)};
        }
        if (colors.size() > cap) {
            colors.resize(cap);
        }
    };
    sanitize(preferences.saved, kMaxSavedColors);
    sanitize(preferences.recents, kMaxRecentColors);
    m_colorPickerPreferences = std::move(preferences);
    NotifyEditorSettingChanged(EditorSettingId::kColorPickerAdvancedOpen, previousAdvancedOpen,
                                  m_colorPickerPreferences.advancedOpen);
}

void Editor::SetExtendedPreferences(EditorExtendedPreferences preferences) noexcept {
    if (preferences.undoHistoryDepth > 0) {
        m_historyCapacity = static_cast<std::size_t>(std::clamp<std::int64_t>(preferences.undoHistoryDepth, 1, 4096));
        while (m_undoHistory.size() > m_historyCapacity) {
            m_undoHistory.pop_front();
        }
    }
    m_extendedPreferences = std::move(preferences);
}

bool Editor::IsDocumentEntity(const Scene::Entity entity) const noexcept {
    return entity != Scene::kInvalidEntity && m_services->GetEntityManager().IsAlive(entity);
}

bool Editor::HasSceneGraphObject(const Scene::Entity entity) const noexcept {
    if (!IsDocumentEntity(entity)) {
        return false;
    }

    const Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    return entityManager.HasComponent<Scene::TransformComponent>(entity) &&
           entityManager.HasComponent<Scene::HierarchyComponent>(entity) &&
           entityManager.HasComponent<Scene::WorldTransformComponent>(entity);
}

bool Editor::IsReparentableObject(const Scene::Entity entity) const noexcept {
    // A spatial object carries the full transform set; a pure Object (AnimationSequencer, the scene root)
    // carries none of it. Anything in between is a half-built entity and is refused.
    if (HasSceneGraphObject(entity)) {
        return true;
    }
    const Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    return IsHierarchyObject(entity) && !entityManager.HasComponent<Scene::TransformComponent>(entity) &&
           !entityManager.HasComponent<Scene::WorldTransformComponent>(entity);
}

bool Editor::IsHierarchyObject(const Scene::Entity entity) const noexcept {
    return IsDocumentEntity(entity) &&
           m_services->GetEntityManager().HasComponent<Scene::HierarchyComponent>(entity);
}

std::optional<Scene::WorldTransformComponent> Editor::TryGetComposingParentWorld(
    const Scene::Entity parent) const {
    // Identity, already resolved: what a child with no parent, or under a pure Object, composes from.
    const Scene::WorldTransformComponent identity{
        Math::Vector3{}, Math::Quaternion{}, Math::Vector3{1.0F, 1.0F, 1.0F}, false};
    if (parent == Scene::kInvalidEntity) {
        return identity;
    }
    if (!IsDocumentEntity(parent)) {
        return std::nullopt;
    }
    const Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    // Spatial means both halves, exactly as the scene graph's sweep decides it.
    if (!entityManager.HasComponent<Scene::TransformComponent>(parent) ||
        !entityManager.HasComponent<Scene::WorldTransformComponent>(parent)) {
        return identity;
    }
    return entityManager.GetComponent<Scene::WorldTransformComponent>(parent);
}

bool Editor::IsEntityNameValid(const std::string_view name) const noexcept {
    return !name.empty() && name.size() <= kMaximumEditorEntityNameBytes && !IsWhitespaceOnly(name);
}

std::string Editor::GetEntityDisplayLabel(const Scene::Entity entity) const {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (entityManager.IsAlive(entity) && entityManager.HasComponent<Scene::NameComponent>(entity)) {
        const std::string& name = entityManager.GetComponent<Scene::NameComponent>(entity).name;
        if (!name.empty()) {
            return name;
        }
    }
    return EntityLabel(entity);
}

std::string Editor::GetDefaultEntityName(const EditorEntityKind kind) const {
    // The names themselves live with each object kind's definition in Engine/Runtime/Objects/3D —
    // this legacy-kind mapper only picks which definition to ask, never authors a name itself.
    switch (kind) {
        case EditorEntityKind::Empty:
            return std::string{Scene::Object3DObjectDefinition::defaultName};
        case EditorEntityKind::Camera:
            return std::string{Scene::Camera3DObjectDefinition::defaultName};
        case EditorEntityKind::DirectionalLight:
            return std::string{Scene::Light3DObjectDefinition::defaultName};
        case EditorEntityKind::CollisionBox:
            return std::string{Scene::Collider3DObjectDefinition::defaultName};
        case EditorEntityKind::Cube:
            return std::string{Scene::BoxMesh3DObjectDefinition::defaultName};
        case EditorEntityKind::UVSphere:
            return std::string{Scene::SphereMesh3DObjectDefinition::defaultName};
        case EditorEntityKind::Plane:
            return std::string{Scene::PlaneMesh3DObjectDefinition::defaultName};
    }
    return {};
}

std::string Editor::MakeUniqueDocumentEntityName(const std::string_view baseName) const {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<std::string> names;
    entityManager.ForEach<Scene::NameComponent>(
        [this, &names](const Scene::Entity entity, Scene::NameComponent& component) {
            if (IsDocumentEntity(entity)) {
                names.push_back(component.name);
            }
        });

    const auto isUsed = [&names](const std::string_view candidate) {
        return std::any_of(names.begin(), names.end(), [candidate](const std::string& name) {
            return name == candidate;
        });
    };
    if (!isUsed(baseName)) {
        return std::string{baseName};
    }

    for (std::size_t suffix = 2U;; ++suffix) {
        const std::string candidate = std::string{baseName} + " " + std::to_string(suffix);
        if (!isUsed(candidate)) {
            return candidate;
        }
    }
}

bool Editor::IsTransformFinite(const Scene::TransformComponent& transform) const noexcept {
    return IsFiniteVector(transform.localPosition) && IsFinite(transform.localRotation.x) &&
           IsFinite(transform.localRotation.y) && IsFinite(transform.localRotation.z) &&
           IsFinite(transform.localRotation.w) && IsFiniteVector(transform.localScale);
}

bool Editor::IsQuaternionFinite(const Math::Quaternion& quaternion) const noexcept {
    return Math::IsFinite(quaternion);
}

bool Editor::AreTransformSnappingSettingsValid(
    const EditorTransformSnappingSettings& settings) const noexcept {
    // Written as "inside the range" so NaN, which compares false, is refused too.
    const auto inRange = [](const float step, const float maximum) {
        return step >= kMinimumTransformSnapStep && step <= maximum;
    };
    return inRange(settings.translateStep, kMaximumTransformSnapTranslateStep) &&
           inRange(settings.rotateStepDegrees, kMaximumTransformSnapRotateStepDegrees) &&
           inRange(settings.scaleStep, kMaximumTransformSnapScaleStep);
}

float Editor::SnapScalar(const float value, const float increment) const noexcept {
    if (!IsFinite(value) || !IsFinite(increment) || increment <= kVectorEpsilon) {
        return value;
    }
    const float snapped = std::round(value / increment) * increment;
    return IsFinite(snapped) ? snapped : value;
}

bool Editor::IsFiniteVector(const Math::Vector3& vector) const noexcept {
    return IsFinite(vector.x) && IsFinite(vector.y) && IsFinite(vector.z);
}

Math::Vector3 Editor::GetAxisVector(const EditorTransformAxis axis) const noexcept {
    switch (axis) {
        case EditorTransformAxis::X:
            return Math::Vector3{1.0F, 0.0F, 0.0F};
        case EditorTransformAxis::Y:
            return Math::Vector3{0.0F, 1.0F, 0.0F};
        case EditorTransformAxis::Z:
            return Math::Vector3{0.0F, 0.0F, 1.0F};
        case EditorTransformAxis::None:
            return Math::Vector3{};
    }
    return Math::Vector3{};
}

bool Editor::ComputeLocalRotationForWorldAxis(const Scene::Entity entity,
                                                        const Math::Quaternion& initialLocalRotation,
                                                        const Math::Vector3& worldAxis, const float radians,
                                                        Math::Quaternion& outLocalRotation) const {
    if (!IsDocumentEntity(entity) || !IsQuaternionFinite(initialLocalRotation) ||
        !IsFinite(radians) || !IsFiniteVector(worldAxis) ||
        Math::LengthSquared(worldAxis) <= kVectorEpsilon) {
        return false;
    }

    Math::Quaternion initialNormalized{};
    Math::Quaternion worldDelta{};
    if (!Math::TryNormalize(initialLocalRotation, initialNormalized) ||
        !Math::TryMakeAxisAngle(worldAxis, radians, worldDelta)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::HierarchyComponent>(entity)) {
        return false;
    }

    const Scene::HierarchyComponent& hierarchy =
        entityManager.GetComponent<Scene::HierarchyComponent>(entity);
    Math::Quaternion localDelta = worldDelta;
    if (hierarchy.parent != Scene::kInvalidEntity) {
        const std::optional<Scene::WorldTransformComponent> composingParent =
            TryGetComposingParentWorld(hierarchy.parent);
        if (!composingParent.has_value()) {
            return false;
        }

        const Scene::WorldTransformComponent& parentWorld = *composingParent;
        if (parentWorld.dirty) {
            return false;
        }
        // One Trs value op conjugates the world-axis delta into the parent frame -
        // byte-identical to the quaternion sandwich it replaces (see
        // TryInverseTransformRotation).
        const Math::Trs parentTrs{
            parentWorld.worldPosition, parentWorld.worldRotation, parentWorld.worldScale};
        if (!Math::TryInverseTransformRotation(parentTrs, worldDelta, localDelta)) {
            return false;
        }
    }

    return Math::TryNormalize(Math::Multiply(localDelta, initialNormalized), outLocalRotation);
}

bool Editor::ComputeLocalDeltaForWorldDelta(const Scene::Entity entity,
                                                   const Math::Vector3& worldDelta,
                                                   Math::Vector3& outLocalDelta) const {
    if (!IsDocumentEntity(entity) || !IsFiniteVector(worldDelta)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::HierarchyComponent>(entity)) {
        return false;
    }

    const Scene::HierarchyComponent& hierarchy =
        entityManager.GetComponent<Scene::HierarchyComponent>(entity);
    if (hierarchy.parent == Scene::kInvalidEntity) {
        outLocalDelta = worldDelta;
        return true;
    }

    const std::optional<Scene::WorldTransformComponent> composingParent =
        TryGetComposingParentWorld(hierarchy.parent);
    if (!composingParent.has_value()) {
        return false;
    }

    const Scene::WorldTransformComponent& parentWorld = *composingParent;
    if (parentWorld.dirty || !IsFiniteVector(parentWorld.worldScale) ||
        std::abs(parentWorld.worldScale.x) <= kVectorEpsilon ||
        std::abs(parentWorld.worldScale.y) <= kVectorEpsilon ||
        std::abs(parentWorld.worldScale.z) <= kVectorEpsilon) {
        return false;
    }

    const Math::Trs parentTrs{
        parentWorld.worldPosition, parentWorld.worldRotation, parentWorld.worldScale};
    if (!Math::TryInverseTransformDirection(parentTrs, worldDelta, outLocalDelta)) {
        return false;
    }
    return IsFiniteVector(outLocalDelta);
}

void Editor::DestroyDocumentSubtree(const Scene::Entity root) {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::vector<Scene::Entity> children =
        m_services->GetSceneGraph().GetChildren(entityManager, root);
    for (const Scene::Entity child : children) {
        DestroyDocumentSubtree(child);
    }
    if (entityManager.IsAlive(root)) {
        entityManager.DestroyEntity(root);
    }
}

void Editor::ClearDocumentScene() {
    const std::vector<Scene::Entity> roots = GetDocumentRoots();
    for (const Scene::Entity root : roots) {
        DestroyDocumentSubtree(root);
    }
    ClearSelection();
}


} // namespace AE::Editor
