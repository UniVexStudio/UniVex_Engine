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

void Editor::SelectEntity(const Scene::Entity entity) noexcept {
    if (!IsAuthoringCommandAllowed()) {
        return;
    }
    if (!IsDocumentEntity(entity)) {
        ClearSelection();
        return;
    }
    // An object inside a placed entity is not a row the Outliner shows, so selecting it would leave
    // the tree with nothing highlighted and the Inspector describing something the author cannot
    // see. The instance is the thing the level addresses, so that is what gets selected.
    const Scene::Entity row = ResolveHierarchyRowOwner(entity);
    RestoreSelection(EditorSelectionSnapshot{{row}, row});
}

void Editor::ToggleEntitySelection(const Scene::Entity entity) noexcept {
    if (!IsAuthoringCommandAllowed() || !IsDocumentEntity(entity)) {
        return;
    }

    const Scene::Entity row = ResolveHierarchyRowOwner(entity);
    const auto selectedIt = std::find(m_selectedEntities.begin(), m_selectedEntities.end(), row);
    if (selectedIt == m_selectedEntities.end()) {
        m_selectedEntities.push_back(row);
        m_selectedEntity = row;
        CancelHierarchyRename();
        return;
    }

    const bool removedActive = row == m_selectedEntity;
    m_selectedEntities.erase(selectedIt);
    if (m_selectedEntities.empty()) {
        m_selectedEntity = Scene::kInvalidEntity;
    } else if (removedActive) {
        m_selectedEntity = m_selectedEntities.back();
    }
    CancelHierarchyRename();
}

void Editor::ClearSelection() noexcept {
    m_selectedEntities.clear();
    m_selectedEntity = Scene::kInvalidEntity;
    CancelHierarchyRename();
}

const std::vector<Scene::Entity>& Editor::GetSelectedEntities() const noexcept {
    return m_selectedEntities;
}

bool Editor::HasSingleDocumentSelection() const noexcept {
    return m_selectedEntities.size() == 1U && m_selectedEntities.front() == m_selectedEntity &&
           IsDocumentEntity(m_selectedEntity);
}

bool Editor::SetSelectedLocalTransform(const Scene::TransformComponent& transform) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection() ||
        !IsTransformFinite(transform)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(m_selectedEntity)) {
        return false;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const Scene::TransformComponent before =
        entityManager.GetComponent<Scene::TransformComponent>(m_selectedEntity);
    if (AreTransformsEqual(before, transform)) {
        return false;
    }

    const bool dirtyBefore = m_sceneDirty;
    if (!ApplyLocalTransform(m_selectedEntity, transform)) {
        return false;
    }

    m_sceneDirty = true;
    RecordHistory(TransformHistoryEntry{
        m_selectedEntity, before, transform, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return true;
}

bool Editor::SetSelectedPrimitiveMesh(const Scene::PrimitiveMeshComponent& primitive) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection() ||
        !Scene::IsPrimitiveMeshComponentValid(primitive)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::PrimitiveMeshComponent>(m_selectedEntity)) {
        return false;
    }

    const Scene::PrimitiveMeshComponent before =
        entityManager.GetComponent<Scene::PrimitiveMeshComponent>(m_selectedEntity);
    if (before.kind == primitive.kind && before.baseColor == primitive.baseColor) {
        return false;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    if (!ApplyPrimitiveMeshState(m_selectedEntity, primitive)) {
        return false;
    }

    m_sceneDirty = true;
    RecordHistory(PrimitiveAppearanceHistoryEntry{
        m_selectedEntity, before, primitive, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return true;
}

bool Editor::SetSelectedMeshSource(const Asset::AssetGuid model,
                                         const std::optional<Scene::PrimitiveMeshKind> shape) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection()) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::MeshComponent>(m_selectedEntity)) {
        return false;
    }
    const Scene::MeshComponent beforeMesh = entityManager.GetComponent<Scene::MeshComponent>(m_selectedEntity);
    std::optional<Scene::PrimitiveMeshComponent> beforeShape;
    if (entityManager.HasComponent<Scene::PrimitiveMeshComponent>(m_selectedEntity)) {
        beforeShape = entityManager.GetComponent<Scene::PrimitiveMeshComponent>(m_selectedEntity);
    }
    Scene::MeshComponent afterMesh = beforeMesh;
    std::optional<Scene::PrimitiveMeshComponent> afterShape;
    if (shape.has_value()) {
        afterMesh.meshGuid = Asset::kInvalidAssetGuid;
        Scene::PrimitiveMeshComponent primitive = beforeShape.value_or(Scene::PrimitiveMeshComponent{});
        primitive.kind = *shape;
        // The surface keeps the material the mesh had.
        if (primitive.materialGuid == Asset::kInvalidAssetGuid) {
            primitive.materialGuid = beforeMesh.materialGuid;
        }
        afterShape = primitive;
    } else {
        afterMesh.meshGuid = model;
        // The model keeps the material the shape had.
        if (afterMesh.materialGuid == Asset::kInvalidAssetGuid && beforeShape.has_value()) {
            afterMesh.materialGuid = beforeShape->materialGuid;
        }
    }
    const bool sameShape = beforeShape.has_value() == afterShape.has_value() &&
                           (!afterShape.has_value() || beforeShape->kind == afterShape->kind);
    if (afterMesh.meshGuid == beforeMesh.meshGuid && sameShape) {
        return false;
    }
    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    std::optional<Scene::SkinComponent> beforeSkin;
    if (entityManager.HasComponent<Scene::SkinComponent>(m_selectedEntity)) {
        beforeSkin = entityManager.GetComponent<Scene::SkinComponent>(m_selectedEntity);
    }
    if (!ApplyMeshSourceState(m_selectedEntity, afterMesh, afterShape)) {
        return false;
    }
    Scene::Entity syncedSkeletonEntity = Scene::kInvalidEntity;
    std::optional<Scene::Skeleton3DComponent> beforeSkeleton;
    std::optional<Scene::Skeleton3DComponent> afterSkeleton;
    Scene::Entity createdSkeletonEntity = Scene::kInvalidEntity;
    std::optional<Scene::SceneSnapshot> createdSkeletonSnapshot;
    // A skinned mesh takes the bones of the model it now draws. When a rigged model is assigned to
    // a MeshInstance3D (e.g. under Player3D / Character3D / Entity), ensure a matching Skeleton3D
    // loaded from its sibling .aeskel (A-pose once retargeted) stands beside it so the renderer
    // skins into the skeleton's rest pose instead of falling back to raw unskinned T-pose vertices.
    if (!shape.has_value() && model != Asset::kInvalidAssetGuid) {
        if (const std::optional<Asset::MeshAsset> meshAsset = LoadEntityMeshAsset(m_selectedEntity);
            meshAsset.has_value() && !meshAsset->joints.empty()) {
            const Asset::ProjectFileSnapshot project = m_services->GetProjectFileIndex().GetSnapshot();
            std::filesystem::path resolvedModel = m_services->GetAssetDatabase().Resolve(model);
            std::error_code ec;
            if (resolvedModel.extension() != ".aemodel" || !std::filesystem::is_regular_file(resolvedModel, ec)) {
                const std::filesystem::path rel = resolvedModel.lexically_relative(project.contentRoot);
                if (!rel.empty() && *rel.begin() != "..") {
                    const std::filesystem::path imported = GetImportedModelPath(rel);
                    if (std::filesystem::is_regular_file(imported, ec)) {
                        resolvedModel = imported;
                    }
                }
            }
            const std::optional<Asset::GltfSkeleton> modelSkeleton =
                ReadSkeletonForModelFile(resolvedModel, Scene::kMaximumSkeletonBones);
            if (modelSkeleton.has_value() && !modelSkeleton->joints.empty()) {
                // Recover the cleanest asset path for Skeleton3DComponent::skeletonAssetPath so
                // future Retarget / Undo runs keep this skeleton synchronized automatically.
                std::string skelAssetPath;
                const std::filesystem::path relToContent = resolvedModel.lexically_relative(project.contentRoot);
                if (!relToContent.empty() && *relToContent.begin() != "..") {
                    skelAssetPath = relToContent.generic_string();
                } else {
                    const std::filesystem::path cacheRoot = m_services->GetDerivedArtifactCache().GetCacheRoot();
                    std::filesystem::path importedRoot =
                        cacheRoot.has_filename() ? cacheRoot.parent_path() : cacheRoot.parent_path().parent_path();
                    importedRoot /= "Imported";
                    const std::filesystem::path relToImported = resolvedModel.lexically_relative(importedRoot);
                    if (!relToImported.empty() && *relToImported.begin() != ".." && relToImported.extension() == ".aemodel") {
                        std::filesystem::path sourceRel = relToImported;
                        sourceRel.replace_extension();
                        skelAssetPath = sourceRel.generic_string();
                    } else {
                        skelAssetPath = resolvedModel.generic_string();
                    }
                }

                // Locate an existing Skeleton3D in SkinForEntity's scope (self, child, parent, sibling).
                Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
                Scene::Entity existingSkel = Scene::kInvalidEntity;
                if (entityManager.HasComponent<Scene::Skeleton3DComponent>(m_selectedEntity)) {
                    existingSkel = m_selectedEntity;
                } else {
                    for (const Scene::Entity child : sceneGraph.GetChildren(entityManager, m_selectedEntity)) {
                        if (entityManager.HasComponent<Scene::Skeleton3DComponent>(child)) {
                            existingSkel = child;
                            break;
                        }
                    }
                    if (existingSkel == Scene::kInvalidEntity &&
                        entityManager.HasComponent<Scene::HierarchyComponent>(m_selectedEntity)) {
                        const Scene::Entity parent =
                            entityManager.GetComponent<Scene::HierarchyComponent>(m_selectedEntity).parent;
                        if (parent != Scene::kInvalidEntity) {
                            if (entityManager.HasComponent<Scene::Skeleton3DComponent>(parent)) {
                                existingSkel = parent;
                            } else {
                                for (const Scene::Entity sibling : sceneGraph.GetChildren(entityManager, parent)) {
                                    if (entityManager.HasComponent<Scene::Skeleton3DComponent>(sibling)) {
                                        existingSkel = sibling;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }

                const auto fillBones = [&modelSkeleton](Scene::Skeleton3DComponent& comp, const std::string& path) {
                    comp.skeletonAssetPath = path;
                    comp.bones.clear();
                    comp.bones.reserve(modelSkeleton->joints.size());
                    for (const Asset::GltfJoint& joint : modelSkeleton->joints) {
                        comp.bones.push_back(Scene::SkeletonBone{
                            joint.name, joint.parentIndex, joint.translation, joint.rotation, joint.scale});
                    }
                    comp.pose.clear();
                };

                if (existingSkel != Scene::kInvalidEntity) {
                    Scene::Skeleton3DComponent& skelComp =
                        entityManager.GetComponent<Scene::Skeleton3DComponent>(existingSkel);
                    bool anyOverlap = false;
                    if (!skelComp.bones.empty()) {
                        Scene::SkeletonBoneLookup lookup;
                        lookup.Build(skelComp);
                        std::uint32_t unused = 0U;
                        for (const Asset::MeshJoint& joint : meshAsset->joints) {
                            if (lookup.TryFind(joint.name, unused)) {
                                anyOverlap = true;
                                break;
                            }
                        }
                    }
                    if (skelComp.bones.empty() || !anyOverlap) {
                        syncedSkeletonEntity = existingSkel;
                        beforeSkeleton = skelComp;
                        fillBones(skelComp, skelAssetPath);
                        afterSkeleton = skelComp;
                    }
                } else {
                    Scene::Skeleton3DObjectDefinition skelDef;
                    fillBones(skelDef.skeleton, skelAssetPath);
                    const Scene::Entity skelEntity =
                        CreateDocumentEntityShellInternal(MakeUniqueDocumentEntityName("Skeleton3D"));
                    if (skelEntity != Scene::kInvalidEntity) {
                        Scene::ApplySkeleton3DObjectDefinition(entityManager, skelEntity, skelDef);
                        Scene::SetSceneObjectKind(entityManager, skelEntity, Scene::Objects::SceneObjectKind::Skeleton3D);
                        sceneGraph.SetParent(entityManager, skelEntity, m_selectedEntity);
                        InvalidateHierarchyFilterCache();
                        createdSkeletonEntity = skelEntity;
                        createdSkeletonSnapshot = CaptureSubtree(skelEntity);
                    }
                }
            }
        }
        if (entityManager.HasComponent<Scene::SkinComponent>(m_selectedEntity)) {
            auto skin = entityManager.GetComponent<Scene::SkinComponent>(m_selectedEntity);
            AutoPopulateSkinFromModel(m_selectedEntity, skin);
            entityManager.AddComponent<Scene::SkinComponent>(m_selectedEntity, skin);
        } else if (const std::optional<Asset::MeshAsset> meshAsset = LoadEntityMeshAsset(m_selectedEntity);
                   meshAsset.has_value() && !meshAsset->joints.empty()) {
            Scene::SkinComponent skin;
            if (AutoPopulateSkinFromModel(m_selectedEntity, skin)) {
                entityManager.AddComponent<Scene::SkinComponent>(m_selectedEntity, skin);
            } else {
                m_contentStatusMessage = "This model is rigged: use Place in Scene on it in the Asset Table to get "
                                         "its skeleton, or add a Skeleton3D and set its Source to this model.";
            }
        }
    }
    std::optional<Scene::SkinComponent> afterSkin;
    if (entityManager.HasComponent<Scene::SkinComponent>(m_selectedEntity)) {
        afterSkin = entityManager.GetComponent<Scene::SkinComponent>(m_selectedEntity);
    }
    m_sceneDirty = true;
    RecordHistory(MeshSourceHistoryEntry{m_selectedEntity,
                                               beforeMesh,
                                               beforeShape,
                                               afterMesh,
                                               afterShape,
                                               beforeSkin,
                                               afterSkin,
                                               syncedSkeletonEntity,
                                               beforeSkeleton,
                                               afterSkeleton,
                                               createdSkeletonEntity,
                                               createdSkeletonSnapshot,
                                               selectionBefore,
                                               CaptureSelectionSnapshot(),
                                               dirtyBefore,
                                               true});
    return true;
}

bool Editor::ApplyMeshSourceState(const Scene::Entity entity, const Scene::MeshComponent& mesh,
                                        const std::optional<Scene::PrimitiveMeshComponent>& shape) {
    if (!IsDocumentEntity(entity)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::MeshComponent>(entity)) {
        return false;
    }
    entityManager.GetComponent<Scene::MeshComponent>(entity) = mesh;
    if (shape.has_value()) {
        entityManager.AddComponent<Scene::PrimitiveMeshComponent>(entity, *shape);
        if (entityManager.HasComponent<Scene::ColliderComponent>(entity)) {
            FitColliderToPrimitiveKind(entityManager.GetComponent<Scene::ColliderComponent>(entity), shape->kind);
        }
    } else if (entityManager.HasComponent<Scene::PrimitiveMeshComponent>(entity)) {
        entityManager.RemoveComponent<Scene::PrimitiveMeshComponent>(entity);
    }
    InvalidateHierarchyFilterCache();
    return true;
}

bool Editor::IsSceneComponentValueValid(
    const EditorSceneComponentKind kind, const EditorSceneComponentValue& value) const noexcept {
    return std::visit(
        [kind](const auto& typedValue) noexcept {
            using ValueType = std::decay_t<decltype(typedValue)>;
            if constexpr (std::is_same_v<ValueType, Scene::CameraComponent>) {
                return kind == EditorSceneComponentKind::Camera && Scene::IsCameraComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::MeshComponent>) {
                return kind == EditorSceneComponentKind::Mesh && Scene::IsMeshComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::LightComponent>) {
                return kind == EditorSceneComponentKind::Light && Scene::IsLightComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ColliderComponent>) {
                return kind == EditorSceneComponentKind::Collider && Scene::IsColliderComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::Rigid3DComponent>) {
                return kind == EditorSceneComponentKind::Rigid3D && Scene::IsRigid3DComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::AudioSourceComponent>) {
                return kind == EditorSceneComponentKind::AudioSource && Scene::IsAudioSourceComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ParticleEmitterComponent>) {
                return kind == EditorSceneComponentKind::ParticleEmitter &&
                       Scene::IsParticleEmitterComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ScriptComponent>) {
                return kind == EditorSceneComponentKind::Script && Scene::IsScriptComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::AnimationSequencerComponent>) {
                return kind == EditorSceneComponentKind::AnimationSequencer &&
                       Scene::IsAnimationSequencerComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::WorldEnvironment3DComponent>) {
                return kind == EditorSceneComponentKind::WorldEnvironment &&
                       Scene::IsWorldEnvironment3DObjectComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::CharacterControllerComponent>) {
                return kind == EditorSceneComponentKind::CharacterController &&
                       Scene::IsCharacterControllerComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::CanvasComponent>) {
                return kind == EditorSceneComponentKind::Canvas && Scene::IsCanvasComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::UITextComponent>) {
                return kind == EditorSceneComponentKind::UIText && Scene::IsUITextComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::UIImageComponent>) {
                return kind == EditorSceneComponentKind::UIImage && Scene::IsUIImageComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::UIButtonComponent>) {
                return kind == EditorSceneComponentKind::UIButton && Scene::IsUIButtonComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ProcessComponent>) {
                return kind == EditorSceneComponentKind::Process &&
                       Scene::IsProcessComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ThreadGroupComponent>) {
                return kind == EditorSceneComponentKind::ThreadGroup &&
                       Scene::IsThreadGroupComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::AutoTranslateComponent>) {
                return kind == EditorSceneComponentKind::AutoTranslate &&
                       Scene::IsAutoTranslateComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::ObjectMetadataComponent>) {
                return kind == EditorSceneComponentKind::ObjectMetadata &&
                       Scene::IsObjectMetadataComponentValid(typedValue);            } else if constexpr (std::is_same_v<ValueType, Scene::PhysicsInterpolationComponent>) {
                return kind == EditorSceneComponentKind::PhysicsInterpolation &&
                       Scene::IsPhysicsInterpolationComponentValid(typedValue);
            } else if constexpr (std::is_same_v<ValueType, Scene::EditorDescriptionComponent>) {
                return kind == EditorSceneComponentKind::EditorDescription &&
                       Scene::IsEditorDescriptionComponentValid(typedValue);
            } else {
                return false;
            }
        },
        value);
}

bool Editor::AreSceneComponentValuesEqual(const EditorSceneComponentValue& lhs,
                                                 const EditorSceneComponentValue& rhs) const noexcept {
    return std::visit(
        [](const auto& left, const auto& right) noexcept {
            using LeftType = std::decay_t<decltype(left)>;
            using RightType = std::decay_t<decltype(right)>;
            if constexpr (!std::is_same_v<LeftType, RightType>) {
                return false;
            } else if constexpr (std::is_same_v<LeftType, Scene::CameraComponent>) {
                return left.fieldOfViewDegrees == right.fieldOfViewDegrees && left.nearPlane == right.nearPlane &&
                       left.farPlane == right.farPlane && left.projection == right.projection &&
                       left.orthographicSize == right.orthographicSize && left.current == right.current;
            } else if constexpr (std::is_same_v<LeftType, Scene::MeshComponent>) {
                return left.meshGuid == right.meshGuid && left.materialGuid == right.materialGuid;
            } else if constexpr (std::is_same_v<LeftType, Scene::LightComponent>) {
                return left.color == right.color && left.intensity == right.intensity && left.type == right.type &&
                       left.range == right.range && left.spotAngleDegrees == right.spotAngleDegrees;
            } else if constexpr (std::is_same_v<LeftType, Scene::ColliderComponent>) {
                return left.halfExtents == right.halfExtents && left.collisionLayer == right.collisionLayer &&
                       left.collisionMask == right.collisionMask && left.friction == right.friction &&
                       left.restitution == right.restitution && left.density == right.density &&
                       left.shapeType == right.shapeType && left.radius == right.radius &&
                       left.height == right.height && left.disabled == right.disabled;
            } else if constexpr (std::is_same_v<LeftType, Scene::Rigid3DComponent>) {
                return left.mass == right.mass && left.isKinematic == right.isKinematic &&
                       left.velocity == right.velocity && left.angularVelocity == right.angularVelocity &&
                       left.torque == right.torque && left.inverseInertia == right.inverseInertia &&
                       left.drag == right.drag && left.gravityScale == right.gravityScale;
            } else if constexpr (std::is_same_v<LeftType, Scene::AudioSourceComponent>) {
                return left.audioAssetPath == right.audioAssetPath && left.mixerGroup == right.mixerGroup &&
                       left.volume == right.volume && left.looping == right.looping && left.pitch == right.pitch &&
                       left.spatial == right.spatial && left.minDistance == right.minDistance &&
                       left.maxDistance == right.maxDistance && left.attenuationCurve == right.attenuationCurve &&
                       left.playOnAwake == right.playOnAwake;
            } else if constexpr (std::is_same_v<LeftType, Scene::ParticleEmitterComponent>) {
                return left.maxParticles == right.maxParticles && left.emitting == right.emitting &&
                       left.emissionRate == right.emissionRate && left.lifetimeSeconds == right.lifetimeSeconds &&
                       left.systemAssetPath == right.systemAssetPath && left.autoPlay == right.autoPlay &&
                       left.seed == right.seed;
            } else if constexpr (std::is_same_v<LeftType, Scene::ScriptComponent>) {
                return left.scriptAssetPath == right.scriptAssetPath && left.exportValues == right.exportValues;
            } else if constexpr (std::is_same_v<LeftType, Scene::AnimationSequencerComponent>) {
                return left.HasSameSettings(right);
            } else if constexpr (std::is_same_v<LeftType, Scene::WorldEnvironment3DComponent>) {
                return left.skyAssetPath == right.skyAssetPath && left.ambientSource == right.ambientSource &&
                       left.ambientColor == right.ambientColor && left.fogColor == right.fogColor &&
                       left.ambientEnergy == right.ambientEnergy &&
                       left.exposure == right.exposure && left.fogDensity == right.fogDensity &&
                       left.fogEnabled == right.fogEnabled &&
                       left.postProcessingEnabled == right.postProcessingEnabled;
            } else if constexpr (std::is_same_v<LeftType, Scene::CharacterControllerComponent>) {
                return left.moveSpeed == right.moveSpeed && left.jumpHeight == right.jumpHeight &&
                       left.gravityScale == right.gravityScale;
            } else if constexpr (std::is_same_v<LeftType, Scene::CanvasComponent>) {
                return left.visible == right.visible && left.sortOrder == right.sortOrder;
            } else if constexpr (std::is_same_v<LeftType, Scene::UITextComponent>) {
                return left.text == right.text && left.positionPixels == right.positionPixels &&
                       left.fontSize == right.fontSize && left.color == right.color && left.alpha == right.alpha;
            } else if constexpr (std::is_same_v<LeftType, Scene::UIImageComponent>) {
                return left.textureAssetGuid == right.textureAssetGuid && left.rect == right.rect &&
                       left.tintColor == right.tintColor && left.alpha == right.alpha;
            } else if constexpr (std::is_same_v<LeftType, Scene::UIButtonComponent>) {
                return left.rect == right.rect && left.normalColor == right.normalColor &&
                       left.hoverColor == right.hoverColor && left.pressedColor == right.pressedColor;
            } else if constexpr (std::is_same_v<LeftType, Scene::PhysicsInterpolationComponent>) {
                // Only `mode` is the authored, comparable field - the pose members are
                // runtime-computed and never part of an authoring diff (see the component's own
                // doc comment).
                return left.mode == right.mode;
            } else if constexpr (std::is_same_v<LeftType, Scene::EditorDescriptionComponent>) {
                return left.description == right.description;
            } else if constexpr (std::is_same_v<LeftType, Scene::ProcessComponent>) {
                return left.mode == right.mode && left.priority == right.priority &&
                       left.physicsPriority == right.physicsPriority;
            } else if constexpr (std::is_same_v<LeftType, Scene::ThreadGroupComponent>) {
                return left.mode == right.mode && left.order == right.order;
            } else if constexpr (std::is_same_v<LeftType, Scene::AutoTranslateComponent>) {
                return left.mode == right.mode;
            } else if constexpr (std::is_same_v<LeftType, Scene::ObjectMetadataComponent>) {
                return left.entries == right.entries;
            } else {
                return false;
            }
        },
        lhs,
        rhs);
}

bool Editor::ApplySceneComponentState(
    const Scene::Entity entity, const EditorSceneComponentKind kind,
    const std::optional<EditorSceneComponentValue>& value) {
    if (!IsDocumentEntity(entity)) {
        return false;
    }

    const auto apply = [&]<typename T>() {
        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        if (!value.has_value()) {
            if (!entityManager.HasComponent<T>(entity)) {
                return false;
            }
            entityManager.RemoveComponent<T>(entity);
            return true;
        }
        const T* const typedValue = std::get_if<T>(&*value);
        if (typedValue == nullptr) {
            return false;
        }
        if (entityManager.HasComponent<T>(entity)) {
            entityManager.GetComponent<T>(entity) = *typedValue;
        } else {
            entityManager.AddComponent<T>(entity, *typedValue);
        }
        return true;
    };

    switch (kind) {
        case EditorSceneComponentKind::Camera: {
            const bool applied = apply.template operator()<Scene::CameraComponent>();
            if (applied && value.has_value()) {
                Scene::IEntityManager& entityManager = m_services->GetEntityManager();
                if (entityManager.HasComponent<Scene::CameraComponent>(entity) &&
                    entityManager.GetComponent<Scene::CameraComponent>(entity).current) {
                    Scene::MakeCameraCurrent(entityManager, entity);
                }
            }
            return applied;
        }
        case EditorSceneComponentKind::Mesh:
            return apply.template operator()<Scene::MeshComponent>();
        case EditorSceneComponentKind::Light:
            return apply.template operator()<Scene::LightComponent>();
        case EditorSceneComponentKind::Collider: {
            Scene::IEntityManager& entityManager = m_services->GetEntityManager();
            const bool existed = entityManager.HasComponent<Scene::ColliderComponent>(entity);
            const bool applied = apply.template operator()<Scene::ColliderComponent>();
            // Born on an object that is already a primitive mesh, the collider takes that mesh's
            // shape rather than the field defaults - the same rule the Inspector applies when it is
            // the mesh that changes. Only on the frame it is added: an author who then resizes it
            // keeps what they set, because nothing here runs again for this entity.
            if (applied && !existed && entityManager.HasComponent<Scene::ColliderComponent>(entity) &&
                entityManager.HasComponent<Scene::PrimitiveMeshComponent>(entity)) {
                FitColliderToPrimitiveKind(
                    entityManager.GetComponent<Scene::ColliderComponent>(entity),
                    entityManager.GetComponent<Scene::PrimitiveMeshComponent>(entity).kind);
            }
            return applied;
        }
        case EditorSceneComponentKind::Rigid3D:
            return apply.template operator()<Scene::Rigid3DComponent>();
        case EditorSceneComponentKind::AudioSource:
            return apply.template operator()<Scene::AudioSourceComponent>();
        case EditorSceneComponentKind::ParticleEmitter:
            return apply.template operator()<Scene::ParticleEmitterComponent>();
        case EditorSceneComponentKind::Script:
            return apply.template operator()<Scene::ScriptComponent>();
        case EditorSceneComponentKind::AnimationSequencer:
            return apply.template operator()<Scene::AnimationSequencerComponent>();
        case EditorSceneComponentKind::WorldEnvironment:
            return apply.template operator()<Scene::WorldEnvironment3DComponent>();
        case EditorSceneComponentKind::CharacterController:
            return apply.template operator()<Scene::CharacterControllerComponent>();
        case EditorSceneComponentKind::Canvas:
            return apply.template operator()<Scene::CanvasComponent>();
        case EditorSceneComponentKind::UIText:
            return apply.template operator()<Scene::UITextComponent>();
        case EditorSceneComponentKind::UIImage:
            return apply.template operator()<Scene::UIImageComponent>();
        case EditorSceneComponentKind::UIButton:
            return apply.template operator()<Scene::UIButtonComponent>();
        case EditorSceneComponentKind::PhysicsInterpolation:
            return apply.template operator()<Scene::PhysicsInterpolationComponent>();
        case EditorSceneComponentKind::EditorDescription:
            return apply.template operator()<Scene::EditorDescriptionComponent>();
        case EditorSceneComponentKind::Process:
            return apply.template operator()<Scene::ProcessComponent>();
        case EditorSceneComponentKind::ThreadGroup:
            return apply.template operator()<Scene::ThreadGroupComponent>();
        case EditorSceneComponentKind::AutoTranslate:
            return apply.template operator()<Scene::AutoTranslateComponent>();
        case EditorSceneComponentKind::ObjectMetadata:
            return apply.template operator()<Scene::ObjectMetadataComponent>();
    }
    return false;
}

bool Editor::SetSelectedSceneComponent(const EditorSceneComponentKind kind,
                                              const EditorSceneComponentValue& value) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection() ||
        !IsSceneComponentValueValid(kind, value)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::optional<EditorSceneComponentValue> before;
    switch (kind) {
        case EditorSceneComponentKind::Camera:
            if (entityManager.HasComponent<Scene::CameraComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::CameraComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Mesh:
            if (entityManager.HasComponent<Scene::MeshComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::MeshComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Light:
            if (entityManager.HasComponent<Scene::LightComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::LightComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Collider:
            if (entityManager.HasComponent<Scene::ColliderComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ColliderComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Rigid3D:
            if (entityManager.HasComponent<Scene::Rigid3DComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::Rigid3DComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::AudioSource:
            if (entityManager.HasComponent<Scene::AudioSourceComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::AudioSourceComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::ParticleEmitter:
            if (entityManager.HasComponent<Scene::ParticleEmitterComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ParticleEmitterComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Script:
            if (entityManager.HasComponent<Scene::ScriptComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ScriptComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::AnimationSequencer:
            if (entityManager.HasComponent<Scene::AnimationSequencerComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::AnimationSequencerComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::WorldEnvironment:
            if (entityManager.HasComponent<Scene::WorldEnvironment3DComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::WorldEnvironment3DComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::CharacterController:
            if (entityManager.HasComponent<Scene::CharacterControllerComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::CharacterControllerComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Canvas:
            if (entityManager.HasComponent<Scene::CanvasComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::CanvasComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::UIText:
            if (entityManager.HasComponent<Scene::UITextComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::UITextComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::UIImage:
            if (entityManager.HasComponent<Scene::UIImageComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::UIImageComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::UIButton:
            if (entityManager.HasComponent<Scene::UIButtonComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::UIButtonComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::PhysicsInterpolation:
            if (entityManager.HasComponent<Scene::PhysicsInterpolationComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::PhysicsInterpolationComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::EditorDescription:
            if (entityManager.HasComponent<Scene::EditorDescriptionComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::EditorDescriptionComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::Process:
            if (entityManager.HasComponent<Scene::ProcessComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ProcessComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::ThreadGroup:
            if (entityManager.HasComponent<Scene::ThreadGroupComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ThreadGroupComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::AutoTranslate:
            if (entityManager.HasComponent<Scene::AutoTranslateComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::AutoTranslateComponent>(m_selectedEntity);
            }
            break;
        case EditorSceneComponentKind::ObjectMetadata:
            if (entityManager.HasComponent<Scene::ObjectMetadataComponent>(m_selectedEntity)) {
                before = entityManager.GetComponent<Scene::ObjectMetadataComponent>(m_selectedEntity);
            }
            break;
    }
    if (before.has_value() && AreSceneComponentValuesEqual(*before, value)) {
        return false;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    if (!ApplySceneComponentState(m_selectedEntity, kind, value)) {
        return false;
    }
    m_sceneDirty = true;
    RecordHistory(SceneComponentHistoryEntry{
        m_selectedEntity, kind, before, value, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return true;
}

bool Editor::RemoveSelectedSceneComponent(const EditorSceneComponentKind kind) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection()) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::optional<EditorSceneComponentValue> before;
    switch (kind) {
        case EditorSceneComponentKind::Camera:
            if (entityManager.HasComponent<Scene::CameraComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::CameraComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Mesh:
            if (entityManager.HasComponent<Scene::MeshComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::MeshComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Light:
            if (entityManager.HasComponent<Scene::LightComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::LightComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Collider:
            if (entityManager.HasComponent<Scene::ColliderComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ColliderComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Rigid3D:
            if (entityManager.HasComponent<Scene::Rigid3DComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::Rigid3DComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::AudioSource:
            if (entityManager.HasComponent<Scene::AudioSourceComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::AudioSourceComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::ParticleEmitter:
            if (entityManager.HasComponent<Scene::ParticleEmitterComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ParticleEmitterComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Script:
            if (entityManager.HasComponent<Scene::ScriptComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ScriptComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::AnimationSequencer:
            if (entityManager.HasComponent<Scene::AnimationSequencerComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::AnimationSequencerComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::WorldEnvironment:
            if (entityManager.HasComponent<Scene::WorldEnvironment3DComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::WorldEnvironment3DComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::CharacterController:
            if (entityManager.HasComponent<Scene::CharacterControllerComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::CharacterControllerComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Canvas:
            if (entityManager.HasComponent<Scene::CanvasComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::CanvasComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::UIText:
            if (entityManager.HasComponent<Scene::UITextComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::UITextComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::UIImage:
            if (entityManager.HasComponent<Scene::UIImageComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::UIImageComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::UIButton:
            if (entityManager.HasComponent<Scene::UIButtonComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::UIButtonComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::PhysicsInterpolation:
            if (entityManager.HasComponent<Scene::PhysicsInterpolationComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::PhysicsInterpolationComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::EditorDescription:
            if (entityManager.HasComponent<Scene::EditorDescriptionComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::EditorDescriptionComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::Process:
            if (entityManager.HasComponent<Scene::ProcessComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ProcessComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::ThreadGroup:
            if (entityManager.HasComponent<Scene::ThreadGroupComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ThreadGroupComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::AutoTranslate:
            if (entityManager.HasComponent<Scene::AutoTranslateComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::AutoTranslateComponent>(m_selectedEntity);
            break;
        case EditorSceneComponentKind::ObjectMetadata:
            if (entityManager.HasComponent<Scene::ObjectMetadataComponent>(m_selectedEntity)) before = entityManager.GetComponent<Scene::ObjectMetadataComponent>(m_selectedEntity);
            break;
    }
    if (!before.has_value()) {
        return false;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    if (!ApplySceneComponentState(m_selectedEntity, kind, std::nullopt)) {
        return false;
    }
    m_sceneDirty = true;
    RecordHistory(SceneComponentHistoryEntry{
        m_selectedEntity, kind, before, std::nullopt, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return true;
}

bool Editor::SetSelectedEntityName(std::string name) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection() ||
        !IsEntityNameValid(name)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::optional<std::string> beforeName;
    if (entityManager.HasComponent<Scene::NameComponent>(m_selectedEntity)) {
        beforeName = entityManager.GetComponent<Scene::NameComponent>(m_selectedEntity).name;
        if (*beforeName == name) {
            return false;
        }
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    const std::optional<std::string> afterName{std::move(name)};
    if (!ApplyEntityNameState(m_selectedEntity, afterName)) {
        return false;
    }

    m_sceneDirty = true;
    RecordHistory(NameHistoryEntry{
        m_selectedEntity, beforeName, afterName, selectionBefore, CaptureSelectionSnapshot(), dirtyBefore, true});
    return true;
}

bool Editor::ComputeTranslatedTransform(const Scene::Entity entity,
                                              const Math::Vector3& worldDelta,
                                              const Scene::TransformComponent& source,
                                              Scene::TransformComponent& outTransform) const {
    if (!IsFiniteVector(worldDelta)) {
        return false;
    }
    Math::Vector3 localDelta{};
    if (!ComputeLocalDeltaForWorldDelta(entity, worldDelta, localDelta)) {
        return false;
    }
    outTransform = source;
    outTransform.localPosition += localDelta;
    return true;
}

bool Editor::ComputeGestureTransform(const EditorToolSessionMode mode,
                                           const EditorTransformAxis axis, const float amount,
                                           const Scene::TransformComponent& source,
                                           Scene::TransformComponent& outTransform) const {
    if (!IsFinite(amount)) {
        return false;
    }

    outTransform = source;
    switch (mode) {
        case EditorToolSessionMode::Translate: {
            if (axis == EditorTransformAxis::None) {
                return false;
            }
            // Snap the DISTANCE along the axis, then build the delta from it - snapping the
            // resulting vector per component would quantise a diagonal axis differently.
            const float snappedDistance =
                m_transformSnappingSettings.enabled
                    ? SnapScalar(amount, m_transformSnappingSettings.translateStep)
                    : amount;
            return ComputeTranslatedTransform(m_selectedEntity,
                                                 GetAxisVector(axis) * snappedDistance, source,
                                                 outTransform);
        }
        case EditorToolSessionMode::Rotate: {
            if (axis == EditorTransformAxis::None) {
                return false;
            }
            const float rotateStepRadians =
                (m_transformSnappingSettings.rotateStepDegrees * std::numbers::pi_v<float>) / 180.0F;
            const float snappedRadians = m_transformSnappingSettings.enabled
                                             ? SnapScalar(amount, rotateStepRadians)
                                             : amount;
            Math::Quaternion localRotation{};
            if (!ComputeLocalRotationForWorldAxis(m_selectedEntity, source.localRotation,
                                                     GetAxisVector(axis), snappedRadians,
                                                     localRotation)) {
                return false;
            }
            outTransform.localRotation = localRotation;
            return true;
        }
        case EditorToolSessionMode::Scale: {
            const float snappedDelta = m_transformSnappingSettings.scaleEnabled
                                           ? SnapScalar(amount, m_transformSnappingSettings.scaleStep)
                                           : amount;
            if (axis == EditorTransformAxis::None) {
                // Uniform: every component moves by the same additive offset. The command rejects
                // as a whole if any result is invalid; it never clamps one component or silently
                // turns the request into a proportional scale.
                if (!IsFinite(snappedDelta)) {
                    return false;
                }
                outTransform.localScale.x += snappedDelta;
                outTransform.localScale.y += snappedDelta;
                outTransform.localScale.z += snappedDelta;
                return IsFinite(outTransform.localScale.x) && IsFinite(outTransform.localScale.y) &&
                       IsFinite(outTransform.localScale.z) &&
                       outTransform.localScale.x >= kMinimumLocalScale &&
                       outTransform.localScale.y >= kMinimumLocalScale &&
                       outTransform.localScale.z >= kMinimumLocalScale;
            }
            float* component = nullptr;
            switch (axis) {
                case EditorTransformAxis::X: component = &outTransform.localScale.x; break;
                case EditorTransformAxis::Y: component = &outTransform.localScale.y; break;
                case EditorTransformAxis::Z: component = &outTransform.localScale.z; break;
                case EditorTransformAxis::None: return false;
            }
            *component += snappedDelta;
            return IsFinite(*component) && *component >= kMinimumLocalScale;
        }
    }
    return false;
}

/// The shared guard the four public axis commands used to each repeat: valid editor state, a
/// single document entity selected, and that entity actually carrying a transform to read. It
/// reads the LIVE transform as the source, which is what an incremental command means.
bool Editor::TryComputeSelectedGestureTransform(const EditorToolSessionMode mode,
                                                      const EditorTransformAxis axis,
                                                      const float amount,
                                                      Scene::TransformComponent& outTransform) const {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection()) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(m_selectedEntity)) {
        return false;
    }
    const Scene::TransformComponent live =
        entityManager.GetComponent<Scene::TransformComponent>(m_selectedEntity);
    return ComputeGestureTransform(mode, axis, amount, live, outTransform);
}

// ---------------------------------------------------------------------------------------------
// Transform gestures.
//
// A pointer drag is not a sequence of commands. Every public transform command records a history
// entry, so driving one from a drag would push an undo step per mouse-move frame and leave the
// user pressing Ctrl+Z several hundred times to get back where they started. A gesture is one
// transaction: many previews, then a single history entry from where the drag began to where it
// ended.
//
// The two properties that make this correct, and that are easy to get wrong:
//
//   * Previews are computed from the BASELINE captured at Begin, never from the live transform.
//     A drag reports the total offset from the press point every frame, so re-applying an
//     incremental command each frame would compound it into a runaway.
//   * Previews go through ApplyLocalTransform, the same scene-graph write the commands use,
//     but deliberately NOT through SetSelectedLocalTransform - that is the one that records
//     history, which is precisely what a preview must not do.
// ---------------------------------------------------------------------------------------------

bool Editor::BeginTransformGesture(const EditorToolSessionMode mode) {
    if (!IsAuthoringCommandAllowed() || !HasSingleDocumentSelection()) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(m_selectedEntity)) {
        return false;
    }
    const Scene::TransformComponent baseline =
        entityManager.GetComponent<Scene::TransformComponent>(m_selectedEntity);
    // m_sceneDirty travels with the baseline so a cancelled gesture restores the document's
    // unsaved state as well as its transform - a drag that is abandoned must not leave the scene
    // looking modified.
    return m_toolSession.Begin(m_selectedEntity, mode, baseline, m_sceneDirty);
}

bool Editor::PreviewTransformGesture(const EditorTransformAxis axis, const float totalAmount) {
    if (m_toolSession.GetPhase() != EditorToolSessionPhase::Previewing) {
        return false;
    }
    const std::optional<EditorToolSessionSnapshot>& snapshot = m_toolSession.GetSnapshot();
    if (!snapshot.has_value() || !IsAuthoringCommandAllowed()) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity entity = snapshot->entity;
    if (!entityManager.IsAlive(entity) ||
        !entityManager.HasComponent<Scene::TransformComponent>(entity)) {
        // The gesture's target went away underneath it. Discard rather than cancel: there is no
        // live transform left to compare against, so no restore can be claimed.
        m_toolSession.Discard();
        return false;
    }

    Scene::TransformComponent updated{};
    if (!ComputeGestureTransform(snapshot->mode, axis, totalAmount, snapshot->baselineTransform,
                                    updated)) {
        return false;
    }
    if (!IsTransformFinite(updated) || !ApplyLocalTransform(entity, updated)) {
        return false;
    }
    m_sceneDirty = true;
    return m_toolSession.RecordPreviewApplied(updated);
}

bool Editor::PreviewTranslateGesture(const Math::Vector3& totalWorldDelta) {
    if (m_toolSession.GetPhase() != EditorToolSessionPhase::Previewing) {
        return false;
    }
    const std::optional<EditorToolSessionSnapshot>& snapshot = m_toolSession.GetSnapshot();
    if (!snapshot.has_value() || snapshot->mode != EditorToolSessionMode::Translate ||
        !IsAuthoringCommandAllowed() || !IsFiniteVector(totalWorldDelta)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity entity = snapshot->entity;
    if (!entityManager.IsAlive(entity) ||
        !entityManager.HasComponent<Scene::TransformComponent>(entity)) {
        m_toolSession.Discard();
        return false;
    }

    // A plane drag has no single axis, so each component is quantised on its own - which lands on
    // the same lattice a pair of axis drags would have reached.
    Math::Vector3 worldDelta = totalWorldDelta;
    if (m_transformSnappingSettings.enabled) {
        const float step = m_transformSnappingSettings.translateStep;
        worldDelta = Math::Vector3{SnapScalar(worldDelta.x, step), SnapScalar(worldDelta.y, step),
                                      SnapScalar(worldDelta.z, step)};
    }

    Scene::TransformComponent updated{};
    if (!ComputeTranslatedTransform(entity, worldDelta, snapshot->baselineTransform, updated)) {
        return false;
    }
    if (!IsTransformFinite(updated) || !ApplyLocalTransform(entity, updated)) {
        return false;
    }
    m_sceneDirty = true;
    return m_toolSession.RecordPreviewApplied(updated);
}

bool Editor::PreviewTransformGestureValue(const Scene::TransformComponent& transform) {
    if (m_toolSession.GetPhase() != EditorToolSessionPhase::Previewing) {
        return false;
    }
    const std::optional<EditorToolSessionSnapshot>& snapshot = m_toolSession.GetSnapshot();
    if (!snapshot.has_value() || !IsAuthoringCommandAllowed() || !IsTransformFinite(transform)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity entity = snapshot->entity;
    if (!entityManager.IsAlive(entity) ||
        !entityManager.HasComponent<Scene::TransformComponent>(entity)) {
        m_toolSession.Discard();
        return false;
    }
    if (!ApplyLocalTransform(entity, transform)) {
        return false;
    }
    m_sceneDirty = true;
    return m_toolSession.RecordPreviewApplied(transform);
}

bool Editor::CommitTransformGesture() {
    if (m_toolSession.GetPhase() != EditorToolSessionPhase::Previewing) {
        return false;
    }
    const std::optional<EditorToolSessionSnapshot>& live = m_toolSession.GetSnapshot();
    if (!live.has_value()) {
        return false;
    }
    const bool changed = !AreTransformsEqual(live->baselineTransform, live->lastAppliedTransform);

    const std::optional<EditorToolSessionSnapshot> snapshot = m_toolSession.Commit(changed);
    if (!snapshot.has_value()) {
        return false;
    }
    if (!changed) {
        // A press and release that never moved anything. Restoring the dirty flag matters: a
        // no-op gesture must not mark an unmodified scene as needing a save.
        m_sceneDirty = snapshot->baselineDirty;
        return true;
    }

    // One entry for the whole drag. Selection cannot change while a gesture owns the pointer, so
    // the same snapshot describes both sides of it.
    const EditorSelectionSnapshot selection = CaptureSelectionSnapshot();
    m_sceneDirty = true;
    RecordHistory(TransformHistoryEntry{snapshot->entity, snapshot->baselineTransform,
                                              snapshot->lastAppliedTransform, selection, selection,
                                              snapshot->baselineDirty, true});
    return true;
}

bool Editor::CancelTransformGesture() {
    if (m_toolSession.GetPhase() != EditorToolSessionPhase::Previewing) {
        return false;
    }
    const std::optional<EditorToolSessionSnapshot>& live = m_toolSession.GetSnapshot();
    if (!live.has_value()) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const Scene::Entity entity = live->entity;
    if (!entityManager.IsAlive(entity) ||
        !entityManager.HasComponent<Scene::TransformComponent>(entity)) {
        m_toolSession.Discard();
        return false;
    }

    const Scene::TransformComponent current =
        entityManager.GetComponent<Scene::TransformComponent>(entity);
    const std::optional<EditorToolSessionSnapshot> snapshot = m_toolSession.Cancel(current);
    if (!snapshot.has_value()) {
        // ExternalTransformConflict: something else moved this entity since the last preview, so
        // the baseline is stale and writing it back would silently discard that change. The
        // session has already cleared; the external value is left exactly as it stands.
        return false;
    }

    if (!ApplyLocalTransform(entity, snapshot->baselineTransform)) {
        m_toolSession.MarkRestoreFailed();
        return false;
    }
    m_sceneDirty = snapshot->baselineDirty;
    return true;
}

bool Editor::TranslateSelectedAlongAxis(const EditorTransformAxis axis, const float worldDistance) {
    Scene::TransformComponent updated{};
    if (!TryComputeSelectedGestureTransform(EditorToolSessionMode::Translate, axis, worldDistance,
                                               updated)) {
        return false;
    }
    return SetSelectedLocalTransform(updated);
}

bool Editor::RotateSelectedAroundWorldAxis(const EditorTransformAxis axis, const float radians) {
    Scene::TransformComponent updated{};
    if (!TryComputeSelectedGestureTransform(EditorToolSessionMode::Rotate, axis, radians, updated)) {
        return false;
    }
    return SetSelectedLocalTransform(updated);
}

bool Editor::ScaleSelectedAlongAxis(const EditorTransformAxis axis,
                                          const float localScaleDelta) {
    if (axis == EditorTransformAxis::None) {
        return false; // None means "uniform" to the shared helper; this command is per-axis only
    }
    Scene::TransformComponent updated{};
    if (!TryComputeSelectedGestureTransform(EditorToolSessionMode::Scale, axis, localScaleDelta,
                                               updated)) {
        return false;
    }
    return SetSelectedLocalTransform(updated);
}

bool Editor::ScaleSelectedUniformly(const float localScaleOffset) {
    Scene::TransformComponent updated{};
    if (!TryComputeSelectedGestureTransform(EditorToolSessionMode::Scale,
                                               EditorTransformAxis::None, localScaleOffset, updated)) {
        return false;
    }
    return SetSelectedLocalTransform(updated);
}

bool Editor::IsReparentModeChangeAllowed() const noexcept {
    return IsAuthoringCommandAllowed();
}

bool Editor::SetReparentTransformMode(const EditorReparentTransformMode mode) {
    if (!IsReparentModeChangeAllowed()) {
        return false;
    }
    m_reparentTransformMode = mode;
    return true;
}

EditorReparentTransformMode Editor::GetReparentTransformMode() const noexcept {
    return m_reparentTransformMode;
}

bool Editor::SetTransformSnappingSettings(const EditorTransformSnappingSettings& settings) {
    if (!IsAuthoringCommandAllowed() || !AreTransformSnappingSettingsValid(settings)) {
        return false;
    }
    const EditorTransformSnappingSettings previous = m_transformSnappingSettings;
    m_transformSnappingSettings = settings;
    m_viewportOverlayState.snapEnabled = settings.enabled;
    namespace Id = EditorSettingId;
    NotifyEditorSettingChanged(Id::kSnapEnabled, previous.enabled, settings.enabled);
    NotifyEditorSettingChanged(Id::kSnapTranslateStep, static_cast<double>(previous.translateStep),
                                  static_cast<double>(settings.translateStep));
    NotifyEditorSettingChanged(Id::kSnapRotateStepDegrees, static_cast<double>(previous.rotateStepDegrees),
                                  static_cast<double>(settings.rotateStepDegrees));
    NotifyEditorSettingChanged(Id::kSnapScaleStep, static_cast<double>(previous.scaleStep),
                                  static_cast<double>(settings.scaleStep));
    NotifyEditorSettingChanged(Id::kSnapScaleEnabled, previous.scaleEnabled, settings.scaleEnabled);
    return true;
}

const EditorTransformSnappingSettings& Editor::GetTransformSnappingSettings() const noexcept {
    return m_transformSnappingSettings;
}

std::optional<EditorSelectionBounds> Editor::TryGetSelectedBounds() const {
    return TryGetEntityBounds(m_selectedEntity);
}

std::optional<EditorSelectionBounds> Editor::TryGetEntityBounds(const Scene::Entity entity) const {
    if (m_state != EditorState::Running || !IsDocumentEntity(entity)) {
        return std::nullopt;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(entity) ||
        !entityManager.HasComponent<Scene::WorldTransformComponent>(entity) ||
        !entityManager.HasComponent<Scene::ColliderComponent>(entity)) {
        return std::nullopt;
    }

    const Scene::WorldTransformComponent& worldTransform =
        entityManager.GetComponent<Scene::WorldTransformComponent>(entity);
    const Scene::ColliderComponent& collider =
        entityManager.GetComponent<Scene::ColliderComponent>(entity);
    if (worldTransform.dirty || !IsFiniteVector(worldTransform.worldPosition) ||
        !IsFiniteVector(worldTransform.worldScale) || !IsFiniteVector(collider.halfExtents) ||
        collider.halfExtents.x <= kVectorEpsilon || collider.halfExtents.y <= kVectorEpsilon ||
        collider.halfExtents.z <= kVectorEpsilon ||
        std::abs(worldTransform.worldScale.x) <= kVectorEpsilon ||
        std::abs(worldTransform.worldScale.y) <= kVectorEpsilon ||
        std::abs(worldTransform.worldScale.z) <= kVectorEpsilon) {
        return std::nullopt;
    }

    Math::Quaternion normalizedRotation{};
    if (!Math::TryNormalize(worldTransform.worldRotation, normalizedRotation)) {
        return std::nullopt;
    }

    constexpr std::array<Math::Vector3, 8> kCornerSigns{
        Math::Vector3{-1.0F, -1.0F, -1.0F},
        Math::Vector3{1.0F, -1.0F, -1.0F},
        Math::Vector3{1.0F, 1.0F, -1.0F},
        Math::Vector3{-1.0F, 1.0F, -1.0F},
        Math::Vector3{-1.0F, -1.0F, 1.0F},
        Math::Vector3{1.0F, -1.0F, 1.0F},
        Math::Vector3{1.0F, 1.0F, 1.0F},
        Math::Vector3{-1.0F, 1.0F, 1.0F},
    };

    EditorSelectionBounds bounds{};
    bounds.worldCenter = worldTransform.worldPosition;
    for (std::size_t index = 0U; index < kCornerSigns.size(); ++index) {
        const Math::Vector3 localCorner = kCornerSigns[index] * collider.halfExtents;
        const Math::Vector3 scaledCorner = localCorner * worldTransform.worldScale;
        bounds.worldCorners[index] = worldTransform.worldPosition +
                                     Math::RotateVector(normalizedRotation, scaledCorner);
        if (!IsFiniteVector(bounds.worldCorners[index])) {
            return std::nullopt;
        }
    }
    return bounds;
}

std::optional<EditorEntityKind> ParseEditorEntityKind(const std::string_view value) noexcept {
    if (value == "object3d" || value == "empty" || value == "node3d") {
        return EditorEntityKind::Empty;
    }
    if (value == "camera") {
        return EditorEntityKind::Camera;
    }
    if (value == "directionalLight") {
        return EditorEntityKind::DirectionalLight;
    }
    if (value == "collisionBox") {
        return EditorEntityKind::CollisionBox;
    }
    if (value == "cube") {
        return EditorEntityKind::Cube;
    }
    if (value == "uvSphere") {
        return EditorEntityKind::UVSphere;
    }
    if (value == "plane") {
        return EditorEntityKind::Plane;
    }
    return std::nullopt;
}

Scene::Entity Editor::DuplicateSelectedEntity() {
    if (!IsLifecycleCommandAllowed() || !IsDocumentEntity(m_selectedEntity) ||
        IsStructuralRoot(m_selectedEntity)) {
        return Scene::kInvalidEntity;
    }

    const Scene::Entity source = m_selectedEntity;
    const std::optional<Scene::SceneSnapshot> snapshot = CaptureSubtree(source);
    if (!snapshot.has_value()) {
        return Scene::kInvalidEntity;
    }

    Scene::Entity originalParent = Scene::kInvalidEntity;
    if (!TryGetDocumentParent(source, originalParent)) {
        return Scene::kInvalidEntity;
    }

    const Scene::Entity duplicate = RestoreSubtreeUnderParent(*snapshot, originalParent);
    if (duplicate == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    // The copy goes right below the object it copies, not to the end of the list.
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const std::size_t duplicateIndex = sceneGraph.GetSiblingIndex(entityManager, source).value_or(0U) + 1U;
    static_cast<void>(sceneGraph.SetSiblingIndex(entityManager, duplicate, duplicateIndex));
    std::optional<std::string> duplicateRootName;
    if (entityManager.HasComponent<Scene::NameComponent>(source)) {
        const std::string& sourceName = entityManager.GetComponent<Scene::NameComponent>(source).name;
        if (IsEntityNameValid(sourceName)) {
            duplicateRootName = MakeUniqueDocumentEntityName(sourceName);
            if (!ApplyEntityNameState(duplicate, duplicateRootName)) {
                DestroyDocumentSubtree(duplicate);
                return Scene::kInvalidEntity;
            }
        }
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    SelectEntity(duplicate);
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    RecordHistory(DuplicationHistoryEntry{
        std::move(*snapshot), originalParent, duplicate, std::move(duplicateRootName), selectionBefore,
        CaptureSelectionSnapshot(), dirtyBefore, true, duplicateIndex});
    return duplicate;
}

bool Editor::DeleteSelectedEntity() {
    if (!IsLifecycleCommandAllowed() || !IsDocumentEntity(m_selectedEntity) ||
        IsStructuralRoot(m_selectedEntity)) {
        return false;
    }

    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    std::optional<DeletionHistoryEntry> deletion = DestroyForDeletion(m_selectedEntity);
    if (!deletion.has_value()) {
        return false;
    }
    const Scene::Entity selectionAfter = IsDocumentEntity(deletion->originalParent)
                                                ? deletion->originalParent
                                                : Scene::kInvalidEntity;
    RestoreSelection(EditorSelectionSnapshot{
        selectionAfter == Scene::kInvalidEntity ? std::vector<Scene::Entity>{}
                                                    : std::vector<Scene::Entity>{selectionAfter},
        selectionAfter});
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    deletion->selectionBefore = selectionBefore;
    deletion->selectionAfter = CaptureSelectionSnapshot();
    deletion->dirtyBefore = dirtyBefore;
    deletion->dirtyAfter = true;
    RecordHistory(std::move(*deletion));
    return true;
}

std::optional<Editor::DeletionHistoryEntry> Editor::DestroyForDeletion(const Scene::Entity target) {
    std::optional<Scene::SceneSnapshot> snapshot = CaptureSubtree(target);
    if (!snapshot.has_value()) {
        return std::nullopt;
    }

    Scene::Entity originalParent = Scene::kInvalidEntity;
    if (!TryGetDocumentParent(target, originalParent)) {
        return std::nullopt;
    }

    const std::size_t siblingIndex =
        m_services->GetSceneGraph().GetSiblingIndex(m_services->GetEntityManager(), target).value_or(0U);
    if (m_hierarchyRenameEntity == target) {
        CancelHierarchyRename();
    }
    ClearEntityContextToolbar();
    m_hierarchyPendingRowOpen.erase(target);
    DestroyDocumentSubtree(target);

    DeletionHistoryEntry deletion{};
    deletion.snapshot = std::move(*snapshot);
    deletion.originalParent = originalParent;
    deletion.activeEntity = target;
    deletion.siblingIndex = siblingIndex;
    return deletion;
}

std::vector<Scene::Entity> Editor::CollectDeletableSelection() {
    std::unordered_set<Scene::Entity> deletable;
    for (const Scene::Entity entity : m_selectedEntities) {
        if (!IsStructuralRoot(entity) && ObjectActionBlockReason(entity).empty()) {
            deletable.insert(entity);
        }
    }
    std::vector<Scene::Entity> roots;
    for (const Scene::Entity entity : m_selectedEntities) {
        if (!deletable.contains(entity) || std::find(roots.begin(), roots.end(), entity) != roots.end()) {
            continue;
        }
        // The ancestry ends with the entity itself; a deleted ancestor takes it along.
        const std::vector<Scene::Entity> ancestry = GetDocumentAncestry(entity);
        const bool underDeleted = !ancestry.empty() &&
                                  std::any_of(ancestry.begin(), ancestry.end() - 1,
                                              [&deletable](const Scene::Entity ancestor) {
                                                  return deletable.contains(ancestor);
                                              });
        if (!underDeleted) {
            roots.push_back(entity);
        }
    }
    return roots;
}

bool Editor::DeleteSelectedEntities() {
    const std::vector<Scene::Entity> roots = CollectDeletableSelection();
    if (roots.empty()) {
        return false;
    }
    if (roots.size() == 1U) {
        const EditorSelectionSnapshot selection = CaptureSelectionSnapshot();
        RestoreSelection(EditorSelectionSnapshot{{roots.front()}, roots.front()});
        if (DeleteSelectedEntity()) {
            return true;
        }
        RestoreSelection(selection);
        return false;
    }

    MultiDeletionHistoryEntry entry{};
    entry.selectionBefore = CaptureSelectionSnapshot();
    entry.dirtyBefore = m_sceneDirty;
    for (const Scene::Entity root : roots) {
        std::optional<DeletionHistoryEntry> deletion = DestroyForDeletion(root);
        if (deletion.has_value()) {
            entry.deletions.push_back(std::move(*deletion));
        }
    }
    if (entry.deletions.empty()) {
        return false;
    }

    // As a single Delete does: the shared parent stays selected when every root had the same one.
    const Scene::Entity parent = entry.deletions.front().originalParent;
    const bool sharedParent = IsDocumentEntity(parent) &&
                              std::all_of(entry.deletions.begin(), entry.deletions.end(),
                                          [parent](const DeletionHistoryEntry& deletion) {
                                              return deletion.originalParent == parent;
                                          });
    RestoreSelection(EditorSelectionSnapshot{
        sharedParent ? std::vector<Scene::Entity>{parent} : std::vector<Scene::Entity>{},
        sharedParent ? parent : Scene::kInvalidEntity});
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    entry.selectionAfter = CaptureSelectionSnapshot();
    entry.dirtyAfter = true;
    RecordHistory(std::move(entry));
    return true;
}

std::string Editor::ObjectActionBlockReason(const Scene::Entity entity) {
    if (!IsAuthoringCommandAllowed()) {
        return "Stop Play first: the scene is edited only while it is not running.";
    }
    if (!IsDocumentEntity(entity)) {
        return "This object is gone.";
    }
    if (IsSceneRootEntity(entity)) {
        return "The scene root holds the whole scene.";
    }
    if (entity == GetDocumentViewport()) {
        return "The Viewport is the level itself: every object lives in it.";
    }
    if (m_entityDocumentActive && entity == GetEntityEditorRoot()) {
        return "This is the entity itself: it is the top of its own tree.";
    }
    if (ResolveHierarchyRowOwner(entity) != entity) {
        return "It is inside a placed entity: open the entity to change what is inside it.";
    }
    if (!IsDocumentSubtree(entity)) {
        return "Something under it is not part of this document.";
    }
    return {};
}

bool Editor::CopySelectedObject() {
    if (!IsLifecycleCommandAllowed() || !ObjectActionBlockReason(m_selectedEntity).empty()) {
        return false;
    }
    std::optional<Scene::SceneSnapshot> snapshot = CaptureSubtree(m_selectedEntity);
    if (!snapshot.has_value()) {
        return false;
    }
    m_objectClipboard = std::move(*snapshot);
    return true;
}

bool Editor::CutSelectedObject() {
    return CopySelectedObject() && DeleteSelectedEntity();
}

bool Editor::CanPasteObject() const noexcept {
    return m_objectClipboard.has_value() && IsAuthoringCommandAllowed();
}

Scene::Entity Editor::PasteObject(const bool asChild) {
    if (!CanPasteObject()) {
        return Scene::kInvalidEntity;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const Scene::Entity anchor = HasSingleDocumentSelection() && IsDocumentEntity(m_selectedEntity)
                                        ? m_selectedEntity
                                        : Scene::kInvalidEntity;
    Scene::Entity parent = Scene::kInvalidEntity;
    std::optional<std::size_t> index;
    if (anchor == Scene::kInvalidEntity) {
        parent = m_entityDocumentActive ? GetEntityEditorRoot() : ResolveNewObjectParent();
    } else if (asChild || IsStructuralRoot(anchor)) {
        // Into the row itself; a placed entity takes nothing in from the level.
        if (IsSealedHierarchyRow(anchor) || ResolveHierarchyRowOwner(anchor) != anchor) {
            return Scene::kInvalidEntity;
        }
        parent = anchor;
    } else {
        if (ResolveHierarchyRowOwner(anchor) != anchor || !TryGetDocumentParent(anchor, parent)) {
            return Scene::kInvalidEntity;
        }
        index = sceneGraph.GetSiblingIndex(entityManager, anchor).value_or(0U) + 1U;
    }
    if (parent != Scene::kInvalidEntity && !IsDocumentEntity(parent)) {
        return Scene::kInvalidEntity;
    }
    const Scene::Entity pasted = RestoreSubtreeUnderParent(*m_objectClipboard, parent);
    if (pasted == Scene::kInvalidEntity) {
        return Scene::kInvalidEntity;
    }
    const std::size_t siblingIndex = index.has_value() ? *index : sceneGraph.GetSiblingIndex(entityManager, pasted).value_or(0U);
    if (index.has_value()) {
        static_cast<void>(sceneGraph.SetSiblingIndex(entityManager, pasted, siblingIndex));
    }
    std::optional<std::string> pastedName;
    if (entityManager.HasComponent<Scene::NameComponent>(pasted)) {
        const std::string sourceName = entityManager.GetComponent<Scene::NameComponent>(pasted).name;
        if (IsEntityNameValid(sourceName)) {
            // The copy itself already holds the name; a fresh one is free of both.
            static_cast<void>(ApplyEntityNameState(pasted, std::nullopt));
            pastedName = MakeUniqueDocumentEntityName(sourceName);
            if (!ApplyEntityNameState(pasted, pastedName)) {
                DestroyDocumentSubtree(pasted);
                return Scene::kInvalidEntity;
            }
        }
    }
    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    SelectEntity(pasted);
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    RecordHistory(DuplicationHistoryEntry{*m_objectClipboard, parent, pasted, std::move(pastedName), selectionBefore,
                                                CaptureSelectionSnapshot(), dirtyBefore, true, siblingIndex});
    return pasted;
}

bool Editor::ReparentSelectedEntity(const Scene::Entity newParent) {
    return ReparentDocumentEntity(m_selectedEntity, newParent);
}

bool Editor::ComputeKeepWorldLocalTransform(const Scene::Entity entity,
                                                    const Scene::Entity newParent,
                                                    Scene::TransformComponent& outTransform) const {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!IsDocumentEntity(entity) || !entityManager.HasComponent<Scene::WorldTransformComponent>(entity)) {
        return false;
    }
    const Scene::WorldTransformComponent& sourceWorld =
        entityManager.GetComponent<Scene::WorldTransformComponent>(entity);
    Math::Quaternion sourceRotation{};
    if (sourceWorld.dirty || !IsFiniteVector(sourceWorld.worldPosition) ||
        !IsFiniteVector(sourceWorld.worldScale) || !Math::TryNormalize(sourceWorld.worldRotation, sourceRotation)) {
        return false;
    }

    // No parent and a pure-Object parent both compose as identity, which falls straight through.
    const std::optional<Scene::WorldTransformComponent> parentWorld = TryGetComposingParentWorld(newParent);
    Math::Quaternion parentRotation{};
    if (!parentWorld.has_value() || parentWorld->dirty || !IsFiniteVector(parentWorld->worldPosition) ||
        !IsFiniteVector(parentWorld->worldScale) ||
        !Math::TryNormalize(parentWorld->worldRotation, parentRotation) ||
        parentWorld->worldScale.x < kMinimumLocalScale || parentWorld->worldScale.y < kMinimumLocalScale ||
        parentWorld->worldScale.z < kMinimumLocalScale) {
        return false;
    }
    const bool nonUniform = std::abs(parentWorld->worldScale.x - parentWorld->worldScale.y) > kVectorEpsilon ||
                            std::abs(parentWorld->worldScale.x - parentWorld->worldScale.z) > kVectorEpsilon ||
                            std::abs(parentWorld->worldScale.y - parentWorld->worldScale.z) > kVectorEpsilon;
    const bool rotated = std::abs(parentRotation.x) > kVectorEpsilon ||
                         std::abs(parentRotation.y) > kVectorEpsilon ||
                         std::abs(parentRotation.z) > kVectorEpsilon ||
                         std::abs(std::abs(parentRotation.w) - 1.0F) > kVectorEpsilon;
    if (nonUniform && rotated) {
        return false;
    }
    const Math::Vector3 parentPosition = parentWorld->worldPosition;
    const Math::Vector3 parentScale = parentWorld->worldScale;

    Math::Quaternion parentInverse{};
    if (!Math::TryInverse(parentRotation, parentInverse)) {
        return false;
    }
    const Math::Trs parentTrs{parentPosition, parentRotation, parentScale};
    if (!Math::TryInverseTransformPoint(parentTrs, sourceWorld.worldPosition,
                                            outTransform.localPosition)) {
        return false;
    }
    if (!Math::TryNormalize(Math::Multiply(parentInverse, sourceRotation), outTransform.localRotation)) {
        return false;
    }
    outTransform.localScale = Math::Vector3{
        sourceWorld.worldScale.x / parentScale.x, sourceWorld.worldScale.y / parentScale.y,
        sourceWorld.worldScale.z / parentScale.z};
    return IsTransformFinite(outTransform) && outTransform.localScale.x >= kMinimumLocalScale &&
           outTransform.localScale.y >= kMinimumLocalScale && outTransform.localScale.z >= kMinimumLocalScale;
}

bool Editor::ReparentDocumentEntity(const Scene::Entity entity, const Scene::Entity newParent) {
    if (!IsLifecycleCommandAllowed() || IsStructuralRoot(entity) || !IsReparentableObject(entity) ||
        !IsDocumentSubtree(entity) ||
        (newParent != Scene::kInvalidEntity && !IsHierarchyObject(newParent)) ||
        entity == newParent || DoesSubtreeContainEntity(entity, newParent)) {
        return false;
    }
    // One-root documents: "move to document root" means becoming a direct child of the
    // scene root - nothing but the root itself may sit at top level.
    // In the Entity Editor the entity's root plays that part.
    // In the level, "the top" means the object's folder, or the Viewport3D for a folder.
    const auto defaultParent = [this, entity] {
        Scene::IEntityManager& manager = m_services->GetEntityManager();
        if (GetDocumentViewport() == Scene::kInvalidEntity) {
            return EnsureDocumentSceneRoot();
        }
        if (IsTopLevelSingletonKind(Scene::ResolveSceneObjectKind(manager, entity))) {
            return EnsureDocumentSceneRoot();
        }
        return manager.HasComponent<Scene::FolderComponent>(entity) ? GetDocumentViewport()
                                                                          : ResolveObjectFolder();
    };
    const Scene::Entity effectiveParent =
        newParent != Scene::kInvalidEntity ? newParent
        : m_entityDocumentActive     ? GetEntityEditorRoot()
                                              : defaultParent();
    if (effectiveParent == Scene::kInvalidEntity || entity == effectiveParent ||
        DoesSubtreeContainEntity(entity, effectiveParent) || !IsAllowedOutlinerParent(entity, effectiveParent)) {
        return false;
    }
    Scene::Entity parentBefore = Scene::kInvalidEntity;
    if (!TryGetDocumentParent(entity, parentBefore) || parentBefore == effectiveParent) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    // A pure Object has no transform: it moves in the hierarchy and nothing else changes.
    const bool spatial = entityManager.HasComponent<Scene::TransformComponent>(entity);
    const Scene::TransformComponent localBefore =
        spatial ? entityManager.GetComponent<Scene::TransformComponent>(entity) : Scene::TransformComponent{};
    Scene::TransformComponent localAfter = localBefore;
    if (spatial && m_reparentTransformMode == EditorReparentTransformMode::KeepWorld &&
        !ComputeKeepWorldLocalTransform(entity, effectiveParent, localAfter)) {
        return false;
    }
    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    const std::size_t siblingIndexBefore =
        m_services->GetSceneGraph().GetSiblingIndex(entityManager, entity).value_or(0U);
    m_services->GetSceneGraph().SetParent(entityManager, entity, effectiveParent);
    if (spatial && !ApplyLocalTransform(entity, localAfter)) {
        m_services->GetSceneGraph().SetParent(entityManager, entity, parentBefore);
        static_cast<void>(ApplyLocalTransform(entity, localBefore));
        return false;
    }
    RestoreSelection(EditorSelectionSnapshot{{entity}, entity});
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    // The parent the entity actually got. Recording `newParent` would make redo of "move to
    // document root" set no parent at all, leaving a stray beside the scene root instead of under it.
    RecordHistory(ReparentHistoryEntry{
        entity, parentBefore, effectiveParent, localBefore, localAfter, selectionBefore,
        CaptureSelectionSnapshot(), dirtyBefore, true, siblingIndexBefore,
        m_services->GetSceneGraph().GetSiblingIndex(entityManager, entity).value_or(0U)});
    return true;
}

bool Editor::CanMoveDocumentEntity(const Scene::Entity entity, const EditorSiblingMove move) {
    if (!IsLifecycleCommandAllowed() || !IsDocumentEntity(entity) || IsStructuralRoot(entity)) {
        return false;
    }
    Scene::Entity parent = Scene::kInvalidEntity;
    if (!TryGetDocumentParent(entity, parent)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::optional<std::size_t> index = m_services->GetSceneGraph().GetSiblingIndex(entityManager, entity);
    if (!index.has_value()) {
        return false;
    }
    const std::size_t last = m_services->GetSceneGraph().GetChildren(entityManager, parent).size() - 1U;
    return move == EditorSiblingMove::Up || move == EditorSiblingMove::ToTop ? *index > 0U : *index < last;
}

bool Editor::AddSkyToEntity(const Scene::Entity entity) {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!IsDocumentEntity(entity) || !IsAuthoringCommandAllowed()) {
        return false;
    }
    if (!entityManager.HasComponent<Scene::Sky3DComponent>(entity)) {
        entityManager.AddComponent<Scene::Sky3DComponent>(entity, Scene::Sky3DComponent{});
        m_sceneDirty = true;
    }
    return true;
}

bool Editor::RemoveSkyFromEntity(const Scene::Entity entity) {
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!IsDocumentEntity(entity) || !IsAuthoringCommandAllowed() || !entityManager.HasComponent<Scene::Sky3DComponent>(entity)) {
        return false;
    }
    entityManager.RemoveComponent<Scene::Sky3DComponent>(entity);
    m_sceneDirty = true;
    return true;
}

bool Editor::PlaceDocumentEntity(const Scene::Entity entity, const Scene::Entity target, const int where) {
    if (entity == target || !IsDocumentEntity(entity) || !IsDocumentEntity(target) || !IsAuthoringCommandAllowed()) {
        return false;
    }
    if (where == 1) {
        return ReparentDocumentEntity(entity, target);
    }
    Scene::Entity parent = Scene::kInvalidEntity;
    if (!TryGetDocumentParent(target, parent)) {
        return false;
    }
    Scene::Entity current = Scene::kInvalidEntity;
    static_cast<void>(TryGetDocumentParent(entity, current));
    if (current != parent && !ReparentDocumentEntity(entity, parent)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    const std::optional<std::size_t> from = sceneGraph.GetSiblingIndex(entityManager, entity);
    const std::optional<std::size_t> at = sceneGraph.GetSiblingIndex(entityManager, target);
    if (!from.has_value() || !at.has_value()) {
        return false;
    }
    // The index the entity ends at, counted with it already out of the list.
    std::size_t to = *at + (where == 2 ? 1U : 0U);
    if (*from < to) {
        --to;
    }
    if (to == *from) {
        return true;
    }
    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    if (!sceneGraph.SetSiblingIndex(entityManager, entity, to)) {
        return false;
    }
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    const Scene::TransformComponent local =
        entityManager.HasComponent<Scene::TransformComponent>(entity)
            ? entityManager.GetComponent<Scene::TransformComponent>(entity)
            : Scene::TransformComponent{};
    RecordHistory(ReparentHistoryEntry{entity, parent, parent, local, local, selectionBefore,
                                             CaptureSelectionSnapshot(), dirtyBefore, true, *from, to});
    return true;
}

bool Editor::MoveDocumentEntity(const Scene::Entity entity, const EditorSiblingMove move) {
    if (!CanMoveDocumentEntity(entity, move)) {
        return false;
    }
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    Scene::ISceneGraph& sceneGraph = m_services->GetSceneGraph();
    Scene::Entity parent = Scene::kInvalidEntity;
    static_cast<void>(TryGetDocumentParent(entity, parent));
    const std::size_t before = sceneGraph.GetSiblingIndex(entityManager, entity).value_or(0U);
    const std::size_t last = sceneGraph.GetChildren(entityManager, parent).size() - 1U;
    std::size_t after = before;
    switch (move) {
        case EditorSiblingMove::Up:
            after = before - 1U;
            break;
        case EditorSiblingMove::Down:
            after = before + 1U;
            break;
        case EditorSiblingMove::ToTop:
            after = 0U;
            break;
        case EditorSiblingMove::ToBottom:
            after = last;
            break;
    }
    const EditorSelectionSnapshot selectionBefore = CaptureSelectionSnapshot();
    const bool dirtyBefore = m_sceneDirty;
    if (!sceneGraph.SetSiblingIndex(entityManager, entity, after)) {
        return false;
    }
    RestoreSelection(EditorSelectionSnapshot{{entity}, entity});
    m_sceneDirty = true;
    InvalidateHierarchyFilterCache();
    // Recorded as a move to the same parent, so undo and redo share the reparent path.
    const Scene::TransformComponent local =
        entityManager.HasComponent<Scene::TransformComponent>(entity)
            ? entityManager.GetComponent<Scene::TransformComponent>(entity)
            : Scene::TransformComponent{};
    RecordHistory(ReparentHistoryEntry{entity, parent, parent, local, local, selectionBefore,
                                             CaptureSelectionSnapshot(), dirtyBefore, true, before, after});
    return true;
}

bool Editor::Undo() {
    // An edit still in flight is finished first, so undo takes back that edit rather than the
    // one before it underneath a live value.
    static_cast<void>(CommitComponentPropertyPreview());
    if (!IsAuthoringCommandAllowed() || m_undoHistory.empty()) {
        return false;
    }

    HistoryEntry entry = std::move(m_undoHistory.back());
    m_undoHistory.pop_back();
    if (!UndoHistoryEntry(entry)) {
        ClearHistory();
        return false;
    }

    m_redoHistory.push_back(std::move(entry));
    return true;
}

bool Editor::Redo() {
    static_cast<void>(CommitComponentPropertyPreview());
    if (!IsAuthoringCommandAllowed() || m_redoHistory.empty()) {
        return false;
    }

    HistoryEntry entry = std::move(m_redoHistory.back());
    m_redoHistory.pop_back();
    if (!RedoHistoryEntry(entry)) {
        ClearHistory();
        return false;
    }

    m_undoHistory.push_back(std::move(entry));
    return true;
}

bool Editor::CanUndo() const noexcept {
    return IsAuthoringCommandAllowed() && !m_undoHistory.empty();
}

bool Editor::CanRedo() const noexcept {
    return IsAuthoringCommandAllowed() && !m_redoHistory.empty();
}

bool Editor::ApplyLocalTransform(const Scene::Entity entity,
                                       const Scene::TransformComponent& transform) {
    if (!IsDocumentEntity(entity) || !IsTransformFinite(transform)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::TransformComponent>(entity)) {
        return false;
    }

    m_services->GetSceneGraph().SetLocalTransform(entityManager, entity, transform);
    return true;
}

bool Editor::ApplyPrimitiveMeshState(const Scene::Entity entity,
                                            const Scene::PrimitiveMeshComponent& primitive) {
    if (!IsDocumentEntity(entity) || !Scene::IsPrimitiveMeshComponentValid(primitive)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::PrimitiveMeshComponent>(entity)) {
        return false;
    }
    entityManager.GetComponent<Scene::PrimitiveMeshComponent>(entity) = primitive;
    if (entityManager.HasComponent<Scene::ColliderComponent>(entity)) {
        FitColliderToPrimitiveKind(entityManager.GetComponent<Scene::ColliderComponent>(entity),
                                      primitive.kind);
    }
    return true;
}

bool Editor::ApplyEntityNameState(const Scene::Entity entity,
                                          const std::optional<std::string>& name) {

    if (!IsDocumentEntity(entity) || (name.has_value() && !IsEntityNameValid(*name))) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const bool hasName = entityManager.HasComponent<Scene::NameComponent>(entity);
    if (!name.has_value()) {
        if (!hasName) {
            return false;
        }
        entityManager.RemoveComponent<Scene::NameComponent>(entity);
        InvalidateHierarchyFilterCache();
        return true;
    }

    if (hasName) {
        entityManager.GetComponent<Scene::NameComponent>(entity).name = *name;
    } else {
        entityManager.AddComponent<Scene::NameComponent>(entity, Scene::NameComponent{*name});
    }
    InvalidateHierarchyFilterCache();
    return true;
}

bool Editor::IsDocumentSubtree(const Scene::Entity root) const {
    if (!IsDocumentEntity(root)) {
        return false;
    }

    // A document subtree must never absorb the editor-owned viewport camera, even if a caller
    // externally attempts an invalid reparent. Detect malformed cycles before any traversal caller
    // can act on the subtree.
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<Scene::Entity> pending{root};
    std::vector<Scene::Entity> visited;
    while (!pending.empty()) {
        const Scene::Entity current = pending.back();
        pending.pop_back();
        if (!IsDocumentEntity(current) ||
            std::find(visited.begin(), visited.end(), current) != visited.end()) {
            return false;
        }
        visited.push_back(current);
        const std::vector<Scene::Entity> children =
            m_services->GetSceneGraph().GetChildren(entityManager, current);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    return true;
}

bool Editor::DoesSubtreeContainEntity(const Scene::Entity root,
                                            const Scene::Entity candidate) const {
    if (candidate == Scene::kInvalidEntity || !IsDocumentSubtree(root)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<Scene::Entity> pending{root};
    while (!pending.empty()) {
        const Scene::Entity current = pending.back();
        pending.pop_back();
        if (current == candidate) {
            return true;
        }
        const std::vector<Scene::Entity> children =
            m_services->GetSceneGraph().GetChildren(entityManager, current);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    return false;
}

std::optional<Scene::SceneSnapshot> Editor::CaptureSubtree(const Scene::Entity root) {
    if (!IsDocumentSubtree(root)) {
        return std::nullopt;
    }

    return m_services->GetSceneSerializer().Capture(
        m_services->GetEntityManager(), {root}, Asset::AssetKind::Scene);
}

Scene::Entity Editor::RestoreSubtreeUnderParent(const Scene::SceneSnapshot& snapshot,
                                                         const Scene::Entity parent) {
    if (parent != Scene::kInvalidEntity && !IsDocumentEntity(parent)) {
        return Scene::kInvalidEntity;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<Scene::Entity> restoredRoots = m_services->GetSceneSerializer().Restore(entityManager, snapshot);
    if (restoredRoots.size() != 1U || !IsDocumentEntity(restoredRoots.front())) {
        for (const Scene::Entity restoredRoot : restoredRoots) {
            if (IsDocumentEntity(restoredRoot)) {
                DestroyDocumentSubtree(restoredRoot);
            }
        }
        return Scene::kInvalidEntity;
    }

    const Scene::Entity restoredRoot = restoredRoots.front();
    if (parent != Scene::kInvalidEntity) {
        if (!entityManager.HasComponent<Scene::HierarchyComponent>(restoredRoot)) {
            DestroyDocumentSubtree(restoredRoot);
            return Scene::kInvalidEntity;
        }
        m_services->GetSceneGraph().SetParent(entityManager, restoredRoot, parent);
    }
    return restoredRoot;
}

bool Editor::TryGetDocumentParent(const Scene::Entity entity, Scene::Entity& outParent) const {
    outParent = Scene::kInvalidEntity;
    if (!IsDocumentEntity(entity)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::HierarchyComponent>(entity)) {
        return true;
    }
    const Scene::Entity parent = entityManager.GetComponent<Scene::HierarchyComponent>(entity).parent;
    if (parent == Scene::kInvalidEntity) {
        return true;
    }
    if (!IsDocumentEntity(parent)) {
        return false;
    }
    outParent = parent;
    return true;
}

std::string_view Editor::GetObjectTypeName(const Scene::Entity entity) const {
    if (!IsDocumentEntity(entity)) {
        return {};
    }
    const Scene::Objects::SceneObjectKind kind = Scene::ResolveSceneObjectKind(m_services->GetEntityManager(), entity);
    // A UI object reads as the widget it is (a Combo Box, a 3D View ...), not as the Image it was made from.
    if (kind == Scene::Objects::SceneObjectKind::UIImage || kind == Scene::Objects::SceneObjectKind::UIText ||
        kind == Scene::Objects::SceneObjectKind::UIButton) {
        if (const std::optional<WidgetKind> widget = ClassifyWidget(m_services->GetEntityManager(), entity)) {
            return WidgetKindLabel(*widget);
        }
    }
    const Scene::Objects::SceneObjectDescriptor* const descriptor = Scene::Objects::FindSceneObjectDescriptor(kind);
    return descriptor != nullptr ? descriptor->displayName : std::string_view{};
}

std::string Editor::GetOutlinerTypeTag(const Scene::Entity entity) const {
    if (!IsDocumentEntity(entity)) {
        return {};
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (entityManager.HasComponent<Scene::PrimitiveMeshComponent>(entity)) {
        switch (entityManager.GetComponent<Scene::PrimitiveMeshComponent>(entity).kind) {
            case Scene::PrimitiveMeshKind::Plane:
                return std::string{Scene::PlaneMesh3DObjectDefinition::defaultName};
            case Scene::PrimitiveMeshKind::UVSphere:
                return std::string{Scene::SphereMesh3DObjectDefinition::defaultName};
            case Scene::PrimitiveMeshKind::Cube:
                return std::string{Scene::BoxMesh3DObjectDefinition::defaultName};
            case Scene::PrimitiveMeshKind::Capsule:
                return "CapsuleMesh";
            case Scene::PrimitiveMeshKind::Cylinder:
                return "CylinderMesh";
            case Scene::PrimitiveMeshKind::Quad:
                return "QuadMesh";
            case Scene::PrimitiveMeshKind::Prism:
                return "PrismMesh";
            case Scene::PrimitiveMeshKind::Pyramid:
                return "PyramidMesh";
            case Scene::PrimitiveMeshKind::Cone:
                return "ConeMesh";
            case Scene::PrimitiveMeshKind::Torus:
                return "TorusMesh";
        }
    }
    if (entityManager.HasComponent<Scene::CameraComponent>(entity)) {
        return std::string{Scene::Camera3DObjectDefinition::defaultName};
    }
    if (entityManager.HasComponent<Scene::LightComponent>(entity) &&
        entityManager.GetComponent<Scene::LightComponent>(entity).type == Scene::LightType::Directional) {
        return std::string{Scene::Light3DObjectDefinition::defaultName};
    }
    if (entityManager.HasComponent<Scene::ColliderComponent>(entity)) {
        return std::string{Scene::Collider3DObjectDefinition::defaultName};
    }
    return {};
}

std::vector<Scene::Entity> Editor::GetDocumentAncestry(const Scene::Entity entity) const {
    if (!IsDocumentEntity(entity)) {
        return {};
    }

    std::vector<Scene::Entity> ancestry;
    Scene::Entity current = entity;
    while (current != Scene::kInvalidEntity) {
        if (!IsDocumentEntity(current) ||
            std::find(ancestry.begin(), ancestry.end(), current) != ancestry.end()) {
            return {};
        }
        ancestry.push_back(current);

        Scene::Entity parent = Scene::kInvalidEntity;
        if (!TryGetDocumentParent(current, parent)) {
            return {};
        }
        current = parent;
    }

    std::reverse(ancestry.begin(), ancestry.end());
    return ancestry;
}

std::vector<Scene::Entity> Editor::GetEligibleReparentParents(const Scene::Entity entity) {
    if (!IsDocumentSubtree(entity)) {
        return {};
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    std::vector<Scene::Entity> excludedSubtree;
    std::vector<Scene::Entity> pending{entity};
    while (!pending.empty()) {
        const Scene::Entity current = pending.back();
        pending.pop_back();
        if (!IsDocumentEntity(current) ||
            std::find(excludedSubtree.begin(), excludedSubtree.end(), current) != excludedSubtree.end()) {
            return {};
        }
        excludedSubtree.push_back(current);
        const std::vector<Scene::Entity> children =
            m_services->GetSceneGraph().GetChildren(entityManager, current);
        pending.insert(pending.end(), children.begin(), children.end());
    }

    std::vector<Scene::Entity> candidates;
    std::vector<Scene::Entity> visited;
    const auto visit = [this, &entityManager, &excludedSubtree, &candidates, &visited](
                           const auto& self, const Scene::Entity current) -> void {
        if (!IsDocumentEntity(current) || std::find(visited.begin(), visited.end(), current) != visited.end()) {
            return;
        }
        visited.push_back(current);
        if (std::find(excludedSubtree.begin(), excludedSubtree.end(), current) == excludedSubtree.end()) {
            candidates.push_back(current);
        }
        // Never descend into a placed entity: its contents are not rows of this tree, so they
        // cannot be offered as places to move something to.
        if (IsSealedHierarchyRow(current)) {
            return;
        }
        for (const Scene::Entity child : m_services->GetSceneGraph().GetChildren(entityManager, current)) {
            self(self, child);
        }
    };

    for (const Scene::Entity root : GetDocumentRoots()) {
        visit(visit, root);
    }
    std::erase_if(candidates, [this, entity](const Scene::Entity parent) {
        return !IsAllowedOutlinerParent(entity, parent);
    });
    return candidates;
}

std::string Editor::GetHierarchyCandidateLabel(const Scene::Entity entity) const {
    return GetEntityDisplayLabel(entity);
}

bool Editor::IsLifecycleCommandAllowed() const noexcept {
    return IsAuthoringCommandAllowed() && HasSingleDocumentSelection();
}

bool Editor::IsAuthoringCommandAllowed() const noexcept {
    // The Retarget preview has a world of its own: the level stays authorable beside it.
    return m_state == EditorState::Running && m_playModeState == EditorPlayModeState::Edit &&
           !m_retargetSceneActive && !(m_entityDocumentActive && IsEntityEditorLoading());
}


} // namespace AE::Editor
