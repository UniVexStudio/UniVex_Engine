// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

// Feeds a ragdoll's collider fit with the model it belongs to: the skinned mesh under the model, its joints matched to
// the skeleton's bones by name, in metres. The fit itself (Scene::FitRagdollBonesToMesh) and the per-joint regions
// (Asset::TryCollectJointRegions) are pure and tested; this is the glue that finds the mesh and the scale.

#include "editor.h"

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "hierarchy_component.h"
#include "mesh_component.h"
#include "mesh_skinning.h"
#include "ragdoll_3d.h"
#include "world_transform_component.h"

namespace UVE::Editor {

std::string Editor::FitRagdollToModel(const Scene::Entity ragdollEntity) {
    Scene::IEntityManager& entities = m_services->GetEntityManager();
    if (!entities.IsAlive(ragdollEntity) || !entities.HasComponent<Scene::Ragdoll3DComponent>(ragdollEntity)) {
        return {};
    }
    Scene::Ragdoll3DComponent& ragdoll = entities.GetComponent<Scene::Ragdoll3DComponent>(ragdollEntity);
    if (!entities.IsAlive(ragdoll.skeleton) || !entities.HasComponent<Scene::Skeleton3DComponent>(ragdoll.skeleton)) {
        return {};
    }
    const Scene::Skeleton3DComponent& skeleton = entities.GetComponent<Scene::Skeleton3DComponent>(ragdoll.skeleton);
    const std::string kept = "Kept the preset capsule sizes: ";

    // The skinned mesh that hangs under the model the skeleton animates.
    const Scene::Entity model = Scene::ResolveRagdollDriveTarget(entities, ragdoll.skeleton);
    if (model == Scene::kInvalidEntity) return kept + "no model with a mesh was found.";
    const auto isUnderModel = [&](Scene::Entity cursor) {
        for (std::uint32_t hops = 0U; hops < 64U && cursor != Scene::kInvalidEntity; ++hops) {
            if (cursor == model) return true;
            cursor = entities.HasComponent<Scene::HierarchyComponent>(cursor)
                         ? entities.GetComponent<Scene::HierarchyComponent>(cursor).parent
                         : Scene::kInvalidEntity;
        }
        return false;
    };
    std::vector<Scene::Entity> candidates;
    entities.ForEach<Scene::MeshComponent>([&](const Scene::Entity entity, const Scene::MeshComponent&) {
        if (isUnderModel(entity)) candidates.push_back(entity);
    });
    Asset::MeshJointRegions regions;
    Asset::MeshAsset mesh;
    Scene::Entity meshEntity = Scene::kInvalidEntity;
    for (const Scene::Entity candidate : candidates) {
        std::optional<Asset::MeshAsset> loaded = LoadEntityMeshAsset(candidate);
        if (loaded.has_value() && Asset::TryCollectJointRegions(*loaded, 0.5F, 2048U, regions)) {
            meshEntity = candidate;
            mesh = std::move(*loaded);
            break;
        }
    }
    if (meshEntity == Scene::kInvalidEntity) return kept + "the model has no skinned mesh.";

    // The mesh is in its own units; the ragdoll works in metres.
    float scale = 1.0F;
    if (entities.HasComponent<Scene::WorldTransformComponent>(meshEntity)) {
        const Scene::WorldTransformComponent& world = entities.GetComponent<Scene::WorldTransformComponent>(meshEntity);
        scale = (std::fabs(world.worldScale.x) + std::fabs(world.worldScale.y) + std::fabs(world.worldScale.z)) / 3.0F;
    }
    std::vector<std::string> jointNames;
    jointNames.reserve(mesh.joints.size());
    for (const Asset::MeshJoint& joint : mesh.joints) jointNames.push_back(joint.name);
    std::size_t fitted = 0U;
    if (!Scene::FitRagdollBonesToJointRegions(ragdoll.bones, skeleton.bones, jointNames, regions.points,
                                              regions.bindPositions, scale, 0.9F, fitted)) {
        return kept + "the mesh's joints do not match this skeleton.";
    }
    ragdoll.initialized = false;
    return fitted == 0U ? kept + "no bone had enough of the mesh around it."
                        : "Fitted " + std::to_string(fitted) + " capsules to the mesh.";
}

} // namespace UVE::Editor
