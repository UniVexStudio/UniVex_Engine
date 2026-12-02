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

Editor::EditorSelectionSnapshot Editor::CaptureSelectionSnapshot() const {
    EditorSelectionSnapshot selection{};
    for (const Scene::Entity entity : m_selectedEntities) {
        if (IsDocumentEntity(entity) &&
            std::find(selection.entities.begin(), selection.entities.end(), entity) == selection.entities.end()) {
            selection.entities.push_back(entity);
        }
    }
    if (IsDocumentEntity(m_selectedEntity) &&
        std::find(selection.entities.begin(), selection.entities.end(), m_selectedEntity) != selection.entities.end()) {
        selection.activeEntity = m_selectedEntity;
    } else if (!selection.entities.empty()) {
        selection.activeEntity = selection.entities.back();
    }
    return selection;
}

void Editor::RestoreSelection(EditorSelectionSnapshot selection) noexcept {
    std::vector<Scene::Entity> restored;
    restored.reserve(selection.entities.size());
    for (const Scene::Entity entity : selection.entities) {
        if (IsDocumentEntity(entity) && std::find(restored.begin(), restored.end(), entity) == restored.end()) {
            restored.push_back(entity);
        }
    }

    const bool activeValid = IsDocumentEntity(selection.activeEntity) &&
                             std::find(restored.begin(), restored.end(), selection.activeEntity) != restored.end();
    const Scene::Entity restoredActive = activeValid
                                                ? selection.activeEntity
                                                : (restored.empty() ? Scene::kInvalidEntity : restored.back());
    const bool changed = restored != m_selectedEntities || restoredActive != m_selectedEntity;
    m_selectedEntities = std::move(restored);
    m_selectedEntity = restoredActive;
    if (changed) {
        CancelHierarchyRename();
    }
}

void Editor::PruneSelection() noexcept {
    RestoreSelection(CaptureSelectionSnapshot());
}

bool Editor::IsEntitySelected(const Scene::Entity entity) const noexcept {
    return std::find(m_selectedEntities.begin(), m_selectedEntities.end(), entity) != m_selectedEntities.end();
}

Editor::EditorSelectionPaths Editor::CaptureSelectionPaths(
    const std::vector<Scene::Entity>& roots) const {
    EditorSelectionPaths paths{};
    const EditorSelectionSnapshot selection = CaptureSelectionSnapshot();
    const auto capturePath = [this, &roots](const Scene::Entity entity) -> std::optional<EditorSelectionPath> {
        for (std::size_t rootIndex = 0U; rootIndex < roots.size(); ++rootIndex) {
            EditorSelectionPath path{};
            path.rootIndex = rootIndex;
            if (FindSelectionPath(roots[rootIndex], entity, path.childIndices)) {
                return path;
            }
        }
        return std::nullopt;
    };

    for (const Scene::Entity entity : selection.entities) {
        if (const std::optional<EditorSelectionPath> path = capturePath(entity); path.has_value()) {
            paths.entityPaths.push_back(*path);
        }
    }
    paths.activePath = capturePath(selection.activeEntity);
    return paths;
}

Editor::EditorSelectionSnapshot Editor::ResolveSelectionPaths(
    const EditorSelectionPaths& paths, const std::vector<Scene::Entity>& roots) const {
    EditorSelectionSnapshot selection{};
    for (const EditorSelectionPath& path : paths.entityPaths) {
        const Scene::Entity entity = ResolveSelectionPath(path, roots);
        if (IsDocumentEntity(entity) &&
            std::find(selection.entities.begin(), selection.entities.end(), entity) == selection.entities.end()) {
            selection.entities.push_back(entity);
        }
    }
    if (paths.activePath.has_value()) {
        const Scene::Entity active = ResolveSelectionPath(*paths.activePath, roots);
        if (std::find(selection.entities.begin(), selection.entities.end(), active) != selection.entities.end()) {
            selection.activeEntity = active;
        }
    }
    if (selection.activeEntity == Scene::kInvalidEntity && !selection.entities.empty()) {
        selection.activeEntity = selection.entities.back();
    }
    return selection;
}

Scene::Entity Editor::ResolveSelectionPath(const EditorSelectionPath& path,
                                                     const std::vector<Scene::Entity>& roots) const {
    if (path.rootIndex >= roots.size() || !IsDocumentEntity(roots[path.rootIndex])) {
        return Scene::kInvalidEntity;
    }

    Scene::Entity resolved = roots[path.rootIndex];
    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    for (const std::size_t childIndex : path.childIndices) {
        const std::vector<Scene::Entity> children =
            m_services->GetSceneGraph().GetChildren(entityManager, resolved);
        if (childIndex >= children.size() || !IsDocumentEntity(children[childIndex])) {
            return Scene::kInvalidEntity;
        }
        resolved = children[childIndex];
    }
    return resolved;
}

bool Editor::FindSelectionPath(const Scene::Entity current, const Scene::Entity target,
                                     std::vector<std::size_t>& inOutChildIndices) const {
    if (current == target) {
        return true;
    }
    if (!IsDocumentEntity(current)) {
        return false;
    }

    Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    const std::vector<Scene::Entity> children =
        m_services->GetSceneGraph().GetChildren(entityManager, current);
    for (std::size_t childIndex = 0U; childIndex < children.size(); ++childIndex) {
        inOutChildIndices.push_back(childIndex);
        if (FindSelectionPath(children[childIndex], target, inOutChildIndices)) {
            return true;
        }
        inOutChildIndices.pop_back();
    }
    return false;
}

void Editor::RecordHistory(HistoryEntry entry) {
    m_redoHistory.clear();
    if (m_undoHistory.size() >= m_historyCapacity) {
        m_undoHistory.pop_front();
    }
    m_undoHistory.push_back(std::move(entry));
}

void Editor::ClearHistory() noexcept {
    m_undoHistory.clear();
    m_redoHistory.clear();
}

bool Editor::UndoHistoryEntry(HistoryEntry& entry) {
    return std::visit(
        [this](auto& typedEntry) -> bool {
            using EntryType = std::decay_t<decltype(typedEntry)>;
            if constexpr (std::is_same_v<EntryType, TransformHistoryEntry>) {
                if (!ApplyLocalTransform(typedEntry.entity, typedEntry.before)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, NameHistoryEntry>) {
                if (!ApplyEntityNameState(typedEntry.entity, typedEntry.beforeName)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, PrimitiveAppearanceHistoryEntry>) {
                if (!ApplyPrimitiveMeshState(typedEntry.entity, typedEntry.before)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MeshSourceHistoryEntry>) {
                if (!ApplyMeshSourceState(typedEntry.entity, typedEntry.beforeMesh, typedEntry.beforeShape)) {
                    return false;
                }
                Scene::IEntityManager& em = m_services->GetEntityManager();
                if (typedEntry.createdSkeletonEntity != Scene::kInvalidEntity &&
                    IsDocumentEntity(typedEntry.createdSkeletonEntity)) {
                    DestroyDocumentSubtree(typedEntry.createdSkeletonEntity);
                    typedEntry.createdSkeletonEntity = Scene::kInvalidEntity;
                }
                if (typedEntry.syncedSkeletonEntity != Scene::kInvalidEntity &&
                    typedEntry.beforeSkeleton.has_value() &&
                    IsDocumentEntity(typedEntry.syncedSkeletonEntity) &&
                    em.HasComponent<Scene::Skeleton3DComponent>(typedEntry.syncedSkeletonEntity)) {
                    em.GetComponent<Scene::Skeleton3DComponent>(typedEntry.syncedSkeletonEntity) =
                        *typedEntry.beforeSkeleton;
                }
                if (typedEntry.beforeSkin.has_value()) {
                    em.AddComponent<Scene::SkinComponent>(typedEntry.entity, *typedEntry.beforeSkin);
                } else if (em.HasComponent<Scene::SkinComponent>(typedEntry.entity)) {
                    em.RemoveComponent<Scene::SkinComponent>(typedEntry.entity);
                }
                InvalidateHierarchyFilterCache();
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, SceneComponentHistoryEntry>) {
                if (!ApplySceneComponentState(typedEntry.entity, typedEntry.kind, typedEntry.before)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, ComponentPropertyHistoryEntry>) {
                if (!ApplyComponentPropertySnapshot(typedEntry.entity, typedEntry.metadata,
                                                       typedEntry.before.Get())) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MultiComponentPropertyHistoryEntry>) {
                for (auto it = typedEntry.edits.rbegin(); it != typedEntry.edits.rend(); ++it) {
                    // An edit that added the component is undone by taking it away.
                    if (it->added ? !DetachComponentFromMetadata(it->entity, it->metadata)
                                  : !ApplyComponentPropertySnapshot(it->entity, it->metadata, it->before.Get())) {
                        return false;
                    }
                }
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, CreationHistoryEntry>) {
                if (!IsDocumentEntity(typedEntry.activeEntity)) {
                    return false;
                }
                DestroyDocumentSubtree(typedEntry.activeEntity);
                typedEntry.activeEntity = Scene::kInvalidEntity;
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, SceneObjectCreationHistoryEntry>) {
                if (!IsDocumentEntity(typedEntry.activeEntity)) {
                    return false;
                }
                DestroyDocumentSubtree(typedEntry.activeEntity);
                typedEntry.activeEntity = Scene::kInvalidEntity;
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, DuplicationHistoryEntry>) {
                if (!IsDocumentEntity(typedEntry.activeEntity)) {
                    return false;
                }
                DestroyDocumentSubtree(typedEntry.activeEntity);
                typedEntry.activeEntity = Scene::kInvalidEntity;
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, DeletionHistoryEntry>) {
                if (typedEntry.activeEntity != Scene::kInvalidEntity &&
                    m_services->GetEntityManager().IsAlive(typedEntry.activeEntity)) {
                    return false;
                }
                const Scene::Entity restored = RestoreSubtreeUnderParent(typedEntry.snapshot, typedEntry.originalParent);
                if (restored == Scene::kInvalidEntity) {
                    return false;
                }
                static_cast<void>(m_services->GetSceneGraph().SetSiblingIndex(
                    m_services->GetEntityManager(), restored, typedEntry.siblingIndex));
                typedEntry.activeEntity = restored;
                typedEntry.selectionBefore = EditorSelectionSnapshot{{restored}, restored};
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MultiDeletionHistoryEntry>) {
                for (const DeletionHistoryEntry& deletion : typedEntry.deletions) {
                    if (deletion.activeEntity != Scene::kInvalidEntity &&
                        m_services->GetEntityManager().IsAlive(deletion.activeEntity)) {
                        return false;
                    }
                }
                std::vector<Scene::Entity> restoredRoots(typedEntry.deletions.size(), Scene::kInvalidEntity);
                Scene::Entity restoredActive = Scene::kInvalidEntity;
                for (std::size_t index = typedEntry.deletions.size(); index-- > 0U;) {
                    DeletionHistoryEntry& deletion = typedEntry.deletions[index];
                    const Scene::Entity restored = RestoreSubtreeUnderParent(deletion.snapshot, deletion.originalParent);
                    if (restored == Scene::kInvalidEntity) {
                        // Leave no half-done undo behind: remove the subtrees this undo already brought back.
                        for (std::size_t r = index + 1U; r < restoredRoots.size(); ++r) {
                            if (IsDocumentEntity(restoredRoots[r])) {
                                DestroyDocumentSubtree(restoredRoots[r]);
                            }
                        }
                        return false;
                    }
                    static_cast<void>(m_services->GetSceneGraph().SetSiblingIndex(
                        m_services->GetEntityManager(), restored, deletion.siblingIndex));
                    if (deletion.activeEntity != Scene::kInvalidEntity &&
                        deletion.activeEntity == typedEntry.selectionBefore.activeEntity) {
                        restoredActive = restored;
                    }
                    deletion.activeEntity = restored;
                    restoredRoots[index] = restored;
                }
                typedEntry.selectionBefore = EditorSelectionSnapshot{std::move(restoredRoots), restoredActive};
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                InvalidateHierarchyFilterCache();
                return true;
            } else {
                // A move among siblings keeps its parent, so it needs neither a reparent nor a
                // transform - and a pure Object, which has no transform, can make one.
                const bool reparented = typedEntry.parentBefore != typedEntry.parentAfter;
                if (reparented ? (!IsReparentableObject(typedEntry.entity) ||
                                  (typedEntry.parentBefore != Scene::kInvalidEntity &&
                                   !IsHierarchyObject(typedEntry.parentBefore)) ||
                                  DoesSubtreeContainEntity(typedEntry.entity, typedEntry.parentBefore))
                               : !IsHierarchyObject(typedEntry.entity)) {
                    return false;
                }
                if (reparented) {
                    m_services->GetSceneGraph().SetParent(
                        m_services->GetEntityManager(), typedEntry.entity, typedEntry.parentBefore);
                    if (HasSceneGraphObject(typedEntry.entity) &&
                        !ApplyLocalTransform(typedEntry.entity, typedEntry.localTransformBefore)) {
                        return false;
                    }
                }
                static_cast<void>(m_services->GetSceneGraph().SetSiblingIndex(
                    m_services->GetEntityManager(), typedEntry.entity, typedEntry.siblingIndexBefore));
                RestoreSelection(typedEntry.selectionBefore);
                m_sceneDirty = typedEntry.dirtyBefore;
                InvalidateHierarchyFilterCache();
                return true;
            }
        },
        entry);
}

bool Editor::RedoHistoryEntry(HistoryEntry& entry) {
    return std::visit(
        [this](auto& typedEntry) -> bool {
            using EntryType = std::decay_t<decltype(typedEntry)>;
            if constexpr (std::is_same_v<EntryType, TransformHistoryEntry>) {
                if (!ApplyLocalTransform(typedEntry.entity, typedEntry.after)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, NameHistoryEntry>) {
                if (!ApplyEntityNameState(typedEntry.entity, typedEntry.afterName)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, PrimitiveAppearanceHistoryEntry>) {
                if (!ApplyPrimitiveMeshState(typedEntry.entity, typedEntry.after)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MeshSourceHistoryEntry>) {
                if (!ApplyMeshSourceState(typedEntry.entity, typedEntry.afterMesh, typedEntry.afterShape)) {
                    return false;
                }
                Scene::IEntityManager& em = m_services->GetEntityManager();
                if (typedEntry.createdSkeletonSnapshot.has_value() &&
                    (typedEntry.createdSkeletonEntity == Scene::kInvalidEntity ||
                     !em.IsAlive(typedEntry.createdSkeletonEntity))) {
                    const Scene::Entity restored =
                        RestoreSubtreeUnderParent(*typedEntry.createdSkeletonSnapshot, typedEntry.entity);
                    if (restored != Scene::kInvalidEntity) {
                        typedEntry.createdSkeletonEntity = restored;
                    }
                }
                if (typedEntry.syncedSkeletonEntity != Scene::kInvalidEntity &&
                    typedEntry.afterSkeleton.has_value() &&
                    IsDocumentEntity(typedEntry.syncedSkeletonEntity) &&
                    em.HasComponent<Scene::Skeleton3DComponent>(typedEntry.syncedSkeletonEntity)) {
                    em.GetComponent<Scene::Skeleton3DComponent>(typedEntry.syncedSkeletonEntity) =
                        *typedEntry.afterSkeleton;
                }
                if (typedEntry.afterSkin.has_value()) {
                    em.AddComponent<Scene::SkinComponent>(typedEntry.entity, *typedEntry.afterSkin);
                } else if (em.HasComponent<Scene::SkinComponent>(typedEntry.entity)) {
                    em.RemoveComponent<Scene::SkinComponent>(typedEntry.entity);
                }
                InvalidateHierarchyFilterCache();
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, SceneComponentHistoryEntry>) {
                if (!ApplySceneComponentState(typedEntry.entity, typedEntry.kind, typedEntry.after)) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, ComponentPropertyHistoryEntry>) {
                if (!ApplyComponentPropertySnapshot(typedEntry.entity, typedEntry.metadata,
                                                       typedEntry.after.Get())) {
                    return false;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MultiComponentPropertyHistoryEntry>) {
                for (const ComponentPropertyHistoryEntry& edit : typedEntry.edits) {
                    if (edit.added ? !AttachComponentFromMetadata(edit.entity, edit.metadata, edit.after.Get())
                                   : !ApplyComponentPropertySnapshot(edit.entity, edit.metadata, edit.after.Get())) {
                        return false;
                    }
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, CreationHistoryEntry>) {
                if (typedEntry.activeEntity != Scene::kInvalidEntity &&
                    m_services->GetEntityManager().IsAlive(typedEntry.activeEntity)) {
                    return false;
                }
                const Scene::Entity recreated =
                    CreateDocumentEntityInternal(typedEntry.kind, std::optional<std::string>{typedEntry.name});
                if (recreated == Scene::kInvalidEntity) {
                    return false;
                }
                typedEntry.activeEntity = recreated;
                typedEntry.selectionAfter = EditorSelectionSnapshot{{recreated}, recreated};
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, SceneObjectCreationHistoryEntry>) {
                if (typedEntry.activeEntity != Scene::kInvalidEntity &&
                    m_services->GetEntityManager().IsAlive(typedEntry.activeEntity)) {
                    return false;
                }
                Scene::Entity redoParent = typedEntry.createdUnderParent;
                if (redoParent == Scene::kInvalidEntity || !IsDocumentEntity(redoParent)) {
                    // The original parent is gone (deleted by later history, say) - re-home
                    // under the scene root rather than dropping the object to document top level.
                    redoParent = EnsureDocumentSceneRoot();
                }
                const Scene::Entity restored =
                    RestoreSubtreeUnderParent(typedEntry.snapshot, redoParent);
                if (restored == Scene::kInvalidEntity) {
                    return false;
                }
                typedEntry.activeEntity = restored;
                typedEntry.selectionAfter = EditorSelectionSnapshot{{restored}, restored};
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                InvalidateHierarchyFilterCache();
                return true;
            } else if constexpr (std::is_same_v<EntryType, DuplicationHistoryEntry>) {
                if (typedEntry.activeEntity != Scene::kInvalidEntity &&
                    m_services->GetEntityManager().IsAlive(typedEntry.activeEntity)) {
                    return false;
                }
                const Scene::Entity restored = RestoreSubtreeUnderParent(typedEntry.snapshot, typedEntry.originalParent);
                if (restored == Scene::kInvalidEntity) {
                    return false;
                }
                if (typedEntry.duplicateRootName.has_value() &&
                    !ApplyEntityNameState(restored, typedEntry.duplicateRootName)) {
                    DestroyDocumentSubtree(restored);
                    return false;
                }
                static_cast<void>(m_services->GetSceneGraph().SetSiblingIndex(
                    m_services->GetEntityManager(), restored, typedEntry.siblingIndex));
                typedEntry.activeEntity = restored;
                typedEntry.selectionAfter = EditorSelectionSnapshot{{restored}, restored};
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, DeletionHistoryEntry>) {
                if (!IsDocumentEntity(typedEntry.activeEntity)) {
                    return false;
                }
                DestroyDocumentSubtree(typedEntry.activeEntity);
                typedEntry.activeEntity = Scene::kInvalidEntity;
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                return true;
            } else if constexpr (std::is_same_v<EntryType, MultiDeletionHistoryEntry>) {
                for (const DeletionHistoryEntry& deletion : typedEntry.deletions) {
                    if (!IsDocumentEntity(deletion.activeEntity)) {
                        return false;
                    }
                }
                for (DeletionHistoryEntry& deletion : typedEntry.deletions) {
                    DestroyDocumentSubtree(deletion.activeEntity);
                    deletion.activeEntity = Scene::kInvalidEntity;
                }
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                InvalidateHierarchyFilterCache();
                return true;
            } else {
                const bool reparented = typedEntry.parentBefore != typedEntry.parentAfter;
                if (reparented ? (!IsReparentableObject(typedEntry.entity) ||
                                  (typedEntry.parentAfter != Scene::kInvalidEntity &&
                                   !IsHierarchyObject(typedEntry.parentAfter)) ||
                                  DoesSubtreeContainEntity(typedEntry.entity, typedEntry.parentAfter))
                               : !IsHierarchyObject(typedEntry.entity)) {
                    return false;
                }
                if (reparented) {
                    m_services->GetSceneGraph().SetParent(
                        m_services->GetEntityManager(), typedEntry.entity, typedEntry.parentAfter);
                    if (HasSceneGraphObject(typedEntry.entity) &&
                        !ApplyLocalTransform(typedEntry.entity, typedEntry.localTransformAfter)) {
                        return false;
                    }
                }
                static_cast<void>(m_services->GetSceneGraph().SetSiblingIndex(
                    m_services->GetEntityManager(), typedEntry.entity, typedEntry.siblingIndexAfter));
                RestoreSelection(typedEntry.selectionAfter);
                m_sceneDirty = typedEntry.dirtyAfter;
                InvalidateHierarchyFilterCache();
                return true;
            }
        },
        entry);
}

void Editor::ApplyLayoutPreset(const EditorLayoutPreset preset) noexcept {
    switch (preset) {
        case EditorLayoutPreset::Default:
            m_scenePanelVisible = true;
            m_inspectorPanelVisible = true;
            m_bottomDockVisible = true;
            m_activeRightPanelTab = EditorRightPanelTab::Inspector;
            m_activeBottomDock = EditorBottomDock::FileSystem;
            // The panel widths go back to their defaults too - "Default Layout" that kept a
            // half-collapsed Outliner would not be the default.
            m_scenePanelWidth = -1.0F;
            m_inspectorPanelWidth = -1.0F;
            m_bottomDockHeight = kAssetsPanelHeight;
            break;
        case EditorLayoutPreset::FocusViewport:
            m_scenePanelVisible = false;
            m_inspectorPanelVisible = false;
            m_bottomDockVisible = false;
            break;
        case EditorLayoutPreset::ContentReview:
            m_scenePanelVisible = true;
            m_inspectorPanelVisible = true;
            m_bottomDockVisible = true;
            m_activeRightPanelTab = EditorRightPanelTab::Import;
            m_activeBottomDock = EditorBottomDock::FileSystem;
            break;
    }
}

void Editor::LoadSessionSettings() {
    Config::IConfigManager& config = m_services->GetConfigManager();
    constexpr std::int64_t kSessionVersion = 1;
    const std::int64_t version = config.GetInt("editor.sessionSettingsVersion", 0);
    if (version > kSessionVersion) {
        return;
    }
    // Aliases marked Deprecated move their legacy values to the replacement ids before the editor
    // reads the current descriptors; legal values already at the new ids win.
    static_cast<void>(m_settingsRegistry.MigrateDeprecatedValues(config));

    // Inspector folds used to be stored as objects (`<id>.<index>.key/.open`). Convert that
    // legacy shape once to the StringList descriptor's ordered `key`/state records before the
    // registry reads it; current list entries are leaf strings at `<id>.<index>`.
    const std::string foldId{EditorSettingId::kInspectorFolds};
    const std::int64_t legacyFoldCount = std::clamp(
        config.GetInt(foldId + ".count", 0), std::int64_t{0},
        static_cast<std::int64_t>(kMaxRememberedInspectorFolds));
    bool hasLegacyFoldShape = legacyFoldCount > 0 && !config.HasKey(foldId + ".0");
    for (std::size_t index = 0U; index < kMaxRememberedInspectorFolds && !hasLegacyFoldShape; ++index) {
        const std::string prefix = foldId + "." + std::to_string(index);
        hasLegacyFoldShape = config.HasKey(prefix + ".key") || config.HasKey(prefix + ".open");
    }
    if (hasLegacyFoldShape) {
        Config::SettingStringList encodedFolds;
        encodedFolds.reserve(static_cast<std::size_t>(legacyFoldCount));
        for (std::int64_t index = 0; index < legacyFoldCount; ++index) {
            const std::string prefix = foldId + "." + std::to_string(index) + ".";
            const std::string key = config.GetString(prefix + "key", "");
            if (!key.empty()) {
                encodedFolds.push_back(std::string{config.GetBool(prefix + "open", true) ? "1:" : "0:"} + key);
            }
        }
        for (std::size_t index = 0U; index < kMaxRememberedInspectorFolds; ++index) {
            const std::string prefix = foldId + "." + std::to_string(index);
            static_cast<void>(config.RemoveKey(prefix + ".key"));
            static_cast<void>(config.RemoveKey(prefix + ".open"));
        }
        static_cast<void>(m_settingsRegistry.SetValue(config, foldId, encodedFolds));
    }

    // Every value read through the registry is legal for its setting - anything missing, mistyped
    // or out of range comes back as that one setting's default - so each binding applies it.
    for (const Config::SettingDescriptor* descriptor : m_settingsRegistry.GetAll()) {
        // A renamed setting's old name is an alias for the migration above only: its value was
        // just moved to the new name, and applying it again would overwrite what the new name
        // already holds.
        if (descriptor->HasFlag(Config::kSettingFlagDeprecated)) {
            continue;
        }
        if (const std::optional<Config::SettingValue> value = m_settingsRegistry.GetValue(config, descriptor->id)) {
            static_cast<void>(SetEditorSetting(descriptor->id, *value));
        }
    }
    // The host owns the viewport's axis defaults. Adopt a complete stored palette only; otherwise
    // leave the current state untouched. A new editor starts unset so the host can seed it, while
    // an already-seeded host palette must not be replaced by missing or invalid stored data.
    constexpr std::string_view kLegacyAxisPaletteSetKey = "editor.viewport.axisColors.set";
    const bool hasLegacyAxisMarker = config.HasKey(kLegacyAxisPaletteSetKey);
    const bool shouldRestoreAxisPalette = hasLegacyAxisMarker
                                              ? config.GetBool(kLegacyAxisPaletteSetKey, false)
                                              : true;
    if (shouldRestoreAxisPalette) {
        const std::optional<Config::SettingValue> x =
            m_settingsRegistry.GetStoredValue(config, EditorSettingId::kViewportAxisColorX);
        const std::optional<Config::SettingValue> y =
            m_settingsRegistry.GetStoredValue(config, EditorSettingId::kViewportAxisColorY);
        const std::optional<Config::SettingValue> z =
            m_settingsRegistry.GetStoredValue(config, EditorSettingId::kViewportAxisColorZ);
        if (x && y && z) {
            const auto toAxisColor = [](const Config::SettingValue& value) {
                const Config::SettingColor& color = std::get<Config::SettingColor>(value);
                return ViewportAxisColor{color.r, color.g, color.b};
            };
            static_cast<void>(SetViewportAxisColors(toAxisColor(*x), toAxisColor(*y), toAxisColor(*z)));
        }
    } else {
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorX));
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorY));
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorZ));
    }
    if (hasLegacyAxisMarker) {
        static_cast<void>(config.RemoveKey(kLegacyAxisPaletteSetKey));
    }

    // Recent "+ Add" items; an id the catalogue no longer has is dropped rather than kept.
    m_contentCreateRecent.clear();
    const std::int64_t recentCount = std::clamp(config.GetInt("editor.content.recent.count", 0), std::int64_t{0},
                                                std::int64_t{5});
    for (std::int64_t index = recentCount - 1; index >= 0; --index) {
        const std::string id = config.GetString("editor.content.recent." + std::to_string(index), "");
        if (FindContentCatalogueItem(id) != nullptr) {
            PushContentCreateRecent(m_contentCreateRecent, id);
        }
    }
    // Personal shelves: a name and its items each, bounded like the pins. The team's shelves come
    // from the project (LoadSharedShelves) and are left alone here; a personal shelf whose name
    // a team shelf has is kept under a new name rather than dropped.
    m_contentShelves.RemoveAll(false);
    const std::int64_t shelfCount =
        std::clamp(config.GetInt("editor.shelves.count", 0), std::int64_t{0},
                   static_cast<std::int64_t>(ContentShelves::kMaxShelves));
    for (std::int64_t index = 0; index < shelfCount; ++index) {
        const std::string prefix = "editor.shelves." + std::to_string(index) + ".";
        const std::string storedName = config.GetString(prefix + "name", "");
        const std::string name = storedName.empty() ? std::string{} : m_contentShelves.Create(storedName);
        if (name.empty()) {
            continue;
        }
        const std::int64_t itemCount =
            std::clamp(config.GetInt(prefix + "items.count", 0), std::int64_t{0},
                       static_cast<std::int64_t>(ContentShelves::kMaxItemsPerShelf));
        for (std::int64_t item = 0; item < itemCount; ++item) {
            const std::string stored = config.GetString(prefix + "items." + std::to_string(item), "");
            if (!stored.empty()) {
                static_cast<void>(m_contentShelves.AddItem(name, stored));
            }
        }
    }
}

bool Editor::SaveSessionSettings() {
    if (m_state != EditorState::Running ||
        !AreTransformSnappingSettingsValid(m_transformSnappingSettings)) {
        return false;
    }
    Config::IConfigManager& config = m_services->GetConfigManager();
    config.SetInt("editor.sessionSettingsVersion", 1);
    // Each value was accepted by a setter whose range is the one its setting declares, so the
    // registry takes it. The exception is the Game workspace, which a session is never restored
    // into: that write is refused and the last restorable workspace stays stored.
    for (const Config::SettingDescriptor* descriptor : m_settingsRegistry.GetAll()) {
        if (const std::optional<Config::SettingValue> value = GetEditorSetting(descriptor->id)) {
            static_cast<void>(m_settingsRegistry.SetValue(config, descriptor->id, *value));
        }
    }
    // The axis palette has no editor-owned default. Store all three descriptor values when the
    // host has seeded or restored a complete palette; absence means "ask the host for its defaults".
    if (m_viewportOverlayState.axisColorsValid) {
        const auto toSettingColor = [](const ViewportAxisColor color) {
            return Config::SettingColor{color.r, color.g, color.b};
        };
        static_cast<void>(m_settingsRegistry.SetValue(
            config, EditorSettingId::kViewportAxisColorX, toSettingColor(m_viewportOverlayState.axisColorX)));
        static_cast<void>(m_settingsRegistry.SetValue(
            config, EditorSettingId::kViewportAxisColorY, toSettingColor(m_viewportOverlayState.axisColorY)));
        static_cast<void>(m_settingsRegistry.SetValue(
            config, EditorSettingId::kViewportAxisColorZ, toSettingColor(m_viewportOverlayState.axisColorZ)));
    } else {
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorX));
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorY));
        static_cast<void>(m_settingsRegistry.ClearValue(config, EditorSettingId::kViewportAxisColorZ));
    }
    static_cast<void>(config.RemoveKey("editor.viewport.axisColors.set"));
    config.SetInt("editor.content.recent.count", static_cast<std::int64_t>(m_contentCreateRecent.size()));
    for (std::size_t index = 0U; index < m_contentCreateRecent.size(); ++index) {
        config.SetString("editor.content.recent." + std::to_string(index), m_contentCreateRecent[index]);
    }
    std::vector<ContentShelf> shelves;
    std::ranges::copy_if(m_contentShelves.GetAll(), std::back_inserter(shelves),
                         [](const ContentShelf& shelf) { return !shelf.shared; });
    config.SetInt("editor.shelves.count", static_cast<std::int64_t>(shelves.size()));
    for (std::size_t index = 0U; index < shelves.size(); ++index) {
        const std::string prefix = "editor.shelves." + std::to_string(index) + ".";
        config.SetString(prefix + "name", shelves[index].name);
        config.SetInt(prefix + "items.count", static_cast<std::int64_t>(shelves[index].items.size()));
        for (std::size_t item = 0U; item < shelves[index].items.size(); ++item) {
            config.SetString(prefix + "items." + std::to_string(item), shelves[index].items[item].generic_string());
        }
    }
    return config.Save();
}

bool Editor::IsHierarchyFilterActive() const noexcept {
    return !m_hierarchyFilter.empty();
}

bool Editor::IsHierarchyEntityVisible(const Scene::Entity entity) const {
    return !IsHierarchyFilterActive() ||
           std::find(m_cachedHierarchyVisibleEntities.begin(), m_cachedHierarchyVisibleEntities.end(), entity) !=
               m_cachedHierarchyVisibleEntities.end();
}

bool Editor::IsSealedHierarchyRow(const Scene::Entity entity) const noexcept {
    if (m_entityDocumentActive || !IsDocumentEntity(entity)) {
        return false;
    }
    const Scene::IEntityManager& entityManager = m_services->GetEntityManager();
    if (!entityManager.HasComponent<Scene::PrefabInstanceComponent>(entity)) {
        return false;
    }
    // A record that names no asset is not an instance of anything - a half-restored entity, or one
    // whose source was never registered. It owns its children like any other object.
    return entityManager.GetComponent<Scene::PrefabInstanceComponent>(entity).sourcePrefabGuid !=
           Asset::kInvalidAssetGuid;
}

Scene::Entity Editor::ResolveHierarchyRowOwner(const Scene::Entity entity) const noexcept {
    if (!IsDocumentEntity(entity)) {
        return entity;
    }
    Scene::Entity cursor = entity;
    Scene::Entity parent = Scene::kInvalidEntity;
    // Bounded by the entity count so a malformed parent link cannot hang selection. The nearest
    // sealed ancestor wins: a placed entity inside another placed entity belongs to the inner one.
    for (std::size_t guard = 0U; guard < 4096U && TryGetDocumentParent(cursor, parent) &&
                                 parent != Scene::kInvalidEntity;
         ++guard) {
        if (IsSealedHierarchyRow(parent)) {
            return parent;
        }
        cursor = parent;
    }
    return entity;
}

void Editor::InvalidateHierarchyFilterCache() noexcept {
    m_hierarchyFilterCacheDirty = true;
}

void Editor::CancelHierarchyRename() noexcept {
    m_hierarchyRenameEntity = Scene::kInvalidEntity;
    m_hierarchyRenameBuffer.clear();
    m_hierarchyRenameFocusRequested = false;
}

void Editor::RebuildHierarchyFilterCache() {
    if (!m_hierarchyFilterCacheDirty && m_cachedHierarchyFilter == m_hierarchyFilter) {
        return;
    }
    m_cachedHierarchyVisibleEntities.clear();
    m_cachedHierarchyFilter = m_hierarchyFilter;
    m_hierarchyFilterCacheDirty = false;
    if (!IsHierarchyFilterActive()) {
        return;
    }
    const auto visit = [this](const auto& self, const Scene::Entity entity) -> bool {
        if (!IsDocumentEntity(entity)) {
            return false;
        }
        const std::string displayLabel = GetEntityDisplayLabel(entity);
        const std::string typeTag = GetOutlinerTypeTag(entity);
        const bool hasTypeQuery = m_hierarchyFilter.rfind("type:", 0U) == 0U;
        const std::string_view typeQuery = hasTypeQuery ? std::string_view{m_hierarchyFilter}.substr(5U) : std::string_view{};
        // The object's type ("Static3D") or its older specialised tag ("Collision Box") both count.
        const bool typeMatches = !hasTypeQuery || ContainsCaseInsensitive(typeTag, typeQuery) ||
                                 ContainsCaseInsensitive(GetObjectTypeName(entity), typeQuery);
        Scene::Entity parent = Scene::kInvalidEntity;
        const bool isRoot = !TryGetDocumentParent(entity, parent) || parent == Scene::kInvalidEntity;
        const bool nameMatches = hasTypeQuery || ContainsCaseInsensitive(displayLabel, m_hierarchyFilter) ||
                                 (m_hierarchyFilter == "root" && isRoot);
        bool visible = typeMatches && nameMatches;
        Scene::IEntityManager& entityManager = m_services->GetEntityManager();
        // A sealed row shows none of its children, so a search must not reveal it because one of
        // them matched: the match would open a row that still draws nothing.
        if (!IsSealedHierarchyRow(entity)) {
            for (const Scene::Entity child : m_services->GetSceneGraph().GetChildren(entityManager, entity)) {
                visible = self(self, child) || visible;
            }
        }
        if (visible) {
            m_cachedHierarchyVisibleEntities.push_back(entity);
        }
        return visible;
    };
    for (const Scene::Entity root : GetDocumentRoots()) {
        static_cast<void>(visit(visit, root));
    }
}


} // namespace AE::Editor
