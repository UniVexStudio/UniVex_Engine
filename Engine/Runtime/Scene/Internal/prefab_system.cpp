// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "prefab_system.h"

#include <exception>
#include <optional>
#include <vector>

#include "asset_content_fingerprint.h"

#include "logging_macros.h"
#include "hierarchy_component.h"
#include "prefab_instance_component.h"
#include "transform_component.h"
#include "world_transform_component.h"
#include "prefab_revision_policy.h"

namespace AE::Scene {
namespace {

void DestroySubtree(IEntityManager& entityManager, ISceneGraph& sceneGraph, const Entity root) {
    if (!entityManager.IsAlive(root)) {
        return;
    }
    const std::vector<Entity> children = sceneGraph.GetChildren(entityManager, root);
    for (const Entity child : children) {
        DestroySubtree(entityManager, sceneGraph, child);
    }
    entityManager.DestroyEntity(root);
}

} // namespace

std::optional<std::uint64_t> ComputePrefabSourceRevision(const std::filesystem::path& path) {
    const std::optional<Asset::AssetContentFingerprint> fingerprint =
        Asset::ComputeAssetContentFingerprint(path);
    if (!fingerprint.has_value() || fingerprint->byteCount == 0U) {
        return std::nullopt;
    }
    std::uint64_t revision = fingerprint->hash;
    if (revision == 0U) {
        revision = fingerprint->byteCount;
    }
    return revision == 0U ? std::optional<std::uint64_t>{1U} : std::optional<std::uint64_t>{revision};
}

Asset::AssetGuid PrefabSystem::SavePrefab(IEntityManager& entityManager,
                                                    Asset::IAssetDatabase& assetDatabase,
                                                    Entity rootEntity, const std::filesystem::path& path) {
    // A `.aeentity` is the same envelope; the extension only tells the editor it is an entity asset.
    // A `.aewbp` (Widget Blueprint) is one too, its graph kept beside the widgets in the payload.
    if (path.empty() ||
        (path.extension() != ".aeprefab" && path.extension() != ".aeentity" && path.extension() != ".aewbp")) {
        AE_ERROR("PrefabSystem: prefab path must use the .aeprefab, .aeentity or .aewbp extension");
        return Asset::kInvalidAssetGuid;
    }
    const bool saved =
        m_sceneSerializer.Save(entityManager, {rootEntity}, path, SceneAssetType::Prefab);
    if (!saved) {
        AE_ERROR("PrefabSystem: failed to save prefab to \"{}\"", path.string());
        return Asset::kInvalidAssetGuid;
    }

    Asset::AssetGuid guid = Asset::kInvalidAssetGuid;
    try {
        guid = assetDatabase.Register(path);
        if (guid == Asset::kInvalidAssetGuid) {
            AE_ERROR("PrefabSystem: asset database rejected prefab registration for \"{}\"", path.string());
            return Asset::kInvalidAssetGuid;
        }
        static_cast<void>(assetDatabase.Save());
    } catch (const std::exception& exception) {
        AE_ERROR("PrefabSystem: asset database threw while registering prefab \"{}\": {}", path.string(),
                  exception.what());
        return Asset::kInvalidAssetGuid;
    } catch (...) {
        AE_ERROR("PrefabSystem: asset database threw an unknown exception while registering prefab \"{}\"",
                  path.string());
        return Asset::kInvalidAssetGuid;
    }
    return guid;
}

Entity PrefabSystem::Instantiate(IEntityManager& entityManager, ISceneGraph& sceneGraph,
                                           Asset::IAssetDatabase& assetDatabase,
                                           Asset::AssetGuid prefabGuid, Entity parent) {
    std::filesystem::path path;
    try {
        path = assetDatabase.Resolve(prefabGuid);
    } catch (const std::exception& exception) {
        AE_ERROR("PrefabSystem: asset database threw while resolving prefab GUID {}: {}", prefabGuid.value,
                  exception.what());
        return kInvalidEntity;
    } catch (...) {
        AE_ERROR("PrefabSystem: asset database threw an unknown exception while resolving prefab GUID {}",
                  prefabGuid.value);
        return kInvalidEntity;
    }
    if (path.empty()) {
        AE_ERROR("PrefabSystem: unknown prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }
    const std::optional<std::uint64_t> sourceRevision = ComputePrefabSourceRevision(path);
    if (!sourceRevision.has_value()) {
        AE_ERROR("PrefabSystem: could not compute source revision for prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }
    return InstantiateWithRevision(entityManager, sceneGraph, assetDatabase, prefabGuid, parent, *sourceRevision);
}

Entity PrefabSystem::InstantiateWithRevision(
    IEntityManager& entityManager, ISceneGraph& sceneGraph, Asset::IAssetDatabase& assetDatabase,
    Asset::AssetGuid prefabGuid, Entity parent, const std::uint64_t sourceRevision) {
    if (sourceRevision == 0U) {
        AE_ERROR("PrefabSystem: source revision must be nonzero for prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }
    if (parent != kInvalidEntity && !entityManager.IsAlive(parent)) {
        AE_ERROR("PrefabSystem: cannot instantiate prefab GUID {} under an invalid parent ({}, {})",
                  prefabGuid.value, parent.index, parent.generation);
        return kInvalidEntity;
    }
    std::filesystem::path path;
    try {
        path = assetDatabase.Resolve(prefabGuid);
    } catch (const std::exception& exception) {
        AE_ERROR("PrefabSystem: asset database threw while resolving prefab GUID {}: {}", prefabGuid.value,
                  exception.what());
        return kInvalidEntity;
    } catch (...) {
        AE_ERROR("PrefabSystem: asset database threw an unknown exception while resolving prefab GUID {}",
                  prefabGuid.value);
        return kInvalidEntity;
    }
    if (path.empty()) {
        AE_ERROR("PrefabSystem: unknown prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }

    const std::vector<Entity> roots = m_sceneSerializer.Load(entityManager, path);
    if (roots.empty()) {
        AE_ERROR("PrefabSystem: failed to instantiate prefab \"{}\" (GUID {})", path.string(),
                  prefabGuid.value);
        return kInvalidEntity;
    }

    // A prefab file always has exactly one root (SavePrefab only ever serializes one entity).
    const Entity root = roots.front();

    // The loaded root may already carry a PrefabInstanceComponent (e.g. it was itself an
    // instance of a different prefab when this one was saved) — overwrite it so the tag always
    // names the prefab this entity was *directly* instantiated from.
    if (entityManager.HasComponent<PrefabInstanceComponent>(root)) {
        entityManager.RemoveComponent<PrefabInstanceComponent>(root);
    }
    entityManager.AddComponent<PrefabInstanceComponent>(
        root, PrefabInstanceComponent{prefabGuid, {}, sourceRevision, sourceRevision});

    if (parent != kInvalidEntity) {
        const bool hasTransform = entityManager.HasComponent<TransformComponent>(root);
        const bool hasWorldTransform = entityManager.HasComponent<WorldTransformComponent>(root);
        const bool hasHierarchy = entityManager.HasComponent<HierarchyComponent>(root);
        if (!hasTransform && !hasWorldTransform && !hasHierarchy) {
            // A parented prefab must participate in the scene graph even when its authored root
            // had no transform components; preserve transform-less roots only for unparented use.
            sceneGraph.AttachTransform(entityManager, root, TransformComponent{});
        }
        sceneGraph.SetParent(entityManager, root, parent);
    }

    return root;
}

Entity PrefabSystem::InstantiatePrepared(
    IEntityManager& entityManager, ISceneGraph& sceneGraph,
    Asset::IAssetDatabase& assetDatabase, const Asset::AssetGuid prefabGuid,
    const Entity parent, const std::uint64_t sourceRevision,
    const PreparedSceneDocument& document) {
    if (sourceRevision == 0U || !document.IsValid()) {
        AE_ERROR("PrefabSystem: prepared prefab requires a nonzero revision and valid document");
        return kInvalidEntity;
    }
    if (parent != kInvalidEntity && !entityManager.IsAlive(parent)) {
        AE_ERROR("PrefabSystem: cannot instantiate prepared prefab GUID {} under an invalid parent", prefabGuid.value);
        return kInvalidEntity;
    }
    std::filesystem::path path;
    try {
        path = assetDatabase.Resolve(prefabGuid);
    } catch (const std::exception& exception) {
        AE_ERROR("PrefabSystem: asset database threw while resolving prepared prefab GUID {}: {}",
                 prefabGuid.value, exception.what());
        return kInvalidEntity;
    } catch (...) {
        AE_ERROR("PrefabSystem: asset database threw while resolving prepared prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }
    if (path.empty()) {
        AE_ERROR("PrefabSystem: unknown prepared prefab GUID {}", prefabGuid.value);
        return kInvalidEntity;
    }
    // The worker's revision check and this editor-thread restore are separated by at least
    // one frame. Recheck immediately before mutating ECS so a file replaced in that interval
    // cannot publish a stale prepared document under a newer source revision.
    const std::optional<std::uint64_t> currentRevision = ComputePrefabSourceRevision(path);
    if (!currentRevision.has_value() || *currentRevision != sourceRevision) {
        AE_WARNING("PrefabSystem: prepared prefab GUID {} changed before its document could be restored",
                   prefabGuid.value);
        return kInvalidEntity;
    }

    const std::vector<Entity> roots = m_sceneSerializer.RestorePrepared(entityManager, document);
    if (roots.size() != 1U) {
        // RestorePrepared normally rolls back a failed decode. Still clean up every published
        // root here: this API promises one prefab root and must not leak a partial result if a
        // serializer implementation returns an unexpected root set.
        for (const Entity restoredRoot : roots) {
            DestroySubtree(entityManager, sceneGraph, restoredRoot);
        }
        AE_ERROR("PrefabSystem: prepared prefab \"{}\" did not restore exactly one root", path.string());
        return kInvalidEntity;
    }

    const Entity root = roots.front();
    try {
        if (entityManager.HasComponent<PrefabInstanceComponent>(root)) {
            entityManager.RemoveComponent<PrefabInstanceComponent>(root);
        }
        entityManager.AddComponent<PrefabInstanceComponent>(
            root, PrefabInstanceComponent{prefabGuid, {}, sourceRevision, sourceRevision});
        if (parent != kInvalidEntity) {
            const bool hasTransform = entityManager.HasComponent<TransformComponent>(root);
            const bool hasWorldTransform = entityManager.HasComponent<WorldTransformComponent>(root);
            const bool hasHierarchy = entityManager.HasComponent<HierarchyComponent>(root);
            if (!hasTransform && !hasWorldTransform && !hasHierarchy) {
                sceneGraph.AttachTransform(entityManager, root, TransformComponent{});
            }
            sceneGraph.SetParent(entityManager, root, parent);
        }
    } catch (const std::exception& exception) {
        AE_ERROR("PrefabSystem: failed to finalize prepared prefab \"{}\": {}", path.string(), exception.what());
        DestroySubtree(entityManager, sceneGraph, root);
        return kInvalidEntity;
    } catch (...) {
        AE_ERROR("PrefabSystem: failed to finalize prepared prefab \"{}\" due to an unknown exception", path.string());
        DestroySubtree(entityManager, sceneGraph, root);
        return kInvalidEntity;
    }
    return root;
}

PrefabRefreshResult PrefabSystem::RefreshInstance(
    IEntityManager& entityManager, ISceneGraph& sceneGraph,
    Asset::IAssetDatabase& assetDatabase, const Entity instanceRoot, const bool forceRefresh) {
    if (!entityManager.IsAlive(instanceRoot) ||
        !entityManager.HasComponent<PrefabInstanceComponent>(instanceRoot)) {
        return {PrefabRefreshCode::InvalidInstance, instanceRoot, 0U,
                "Prefab refresh requires a live entity with a prefab instance component."};
    }

    const PrefabInstanceComponent instance =
        entityManager.GetComponent<PrefabInstanceComponent>(instanceRoot);
    std::filesystem::path path;
    try {
        path = assetDatabase.Resolve(instance.sourcePrefabGuid);
    } catch (const std::exception&) {
        return {PrefabRefreshCode::SourceUnavailable, instanceRoot, 0U,
                "Prefab refresh could not resolve the source asset."};
    } catch (...) {
        return {PrefabRefreshCode::SourceUnavailable, instanceRoot, 0U,
                "Prefab refresh could not resolve the source asset."};
    }
    const std::optional<std::uint64_t> observedRevision = ComputePrefabSourceRevision(path);
    if (path.empty() || !observedRevision.has_value()) {
        return {PrefabRefreshCode::SourceUnavailable, instanceRoot, 0U,
                "Prefab refresh could not resolve or fingerprint the source asset."};
    }

    const PrefabRevisionRefreshDecision decision =
        *observedRevision == instance.instanceRevision
            ? PrefabRevisionRefreshDecision::NoOp
            : (instance.overrides.empty() ? PrefabRevisionRefreshDecision::Refresh
                                           : PrefabRevisionRefreshDecision::MergeRequired);
    if (decision == PrefabRevisionRefreshDecision::NoOp) {
        return {PrefabRefreshCode::NoOp, instanceRoot, *observedRevision,
                "Prefab instance already matches its source revision."};
    }
    if (decision == PrefabRevisionRefreshDecision::MergeRequired && !forceRefresh) {
        return {PrefabRefreshCode::MergeRequired, instanceRoot, *observedRevision,
                "Prefab source changed while local overrides are present; merge is required."};
    }
    if (decision != PrefabRevisionRefreshDecision::Refresh &&
        !(forceRefresh && decision == PrefabRevisionRefreshDecision::MergeRequired)) {
        return {PrefabRefreshCode::SourceRevisionInvalid, instanceRoot, *observedRevision,
                "Prefab source revision cannot safely refresh this instance."};
    }

    Entity parent = kInvalidEntity;
    if (entityManager.HasComponent<HierarchyComponent>(instanceRoot)) {
        parent = entityManager.GetComponent<HierarchyComponent>(instanceRoot).parent;
    }
    const Entity replacement = InstantiateWithRevision(
        entityManager, sceneGraph, assetDatabase, instance.sourcePrefabGuid, parent, *observedRevision);
    if (replacement == kInvalidEntity) {
        return {PrefabRefreshCode::SourceUnavailable, instanceRoot, *observedRevision,
                "Prefab refresh could not load a replacement source subtree."};
    }

    DestroySubtree(entityManager, sceneGraph, instanceRoot);
    return {PrefabRefreshCode::Refreshed, replacement, *observedRevision,
            "Prefab instance refreshed from its current source revision."};
}

} // namespace AE::Scene
