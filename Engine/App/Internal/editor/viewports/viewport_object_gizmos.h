// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>

#include "entity.h"
#include "ae/gizmo/gizmo_geometry.h"

namespace AE::Scene {
class IEntityManager;
}

namespace AE::App::Viewports {

struct ViewportObjectGizmoBuildResult final {
    ae::gizmo::GizmoMesh mesh;
    /// Index in `mesh.lines` where depth-occluded collider wireframes begin.
    std::size_t colliderLinesStart = 0U;
};

/// Stateless spatial gizmo mesh builders for interactive 3D authoring viewports
/// (`LevelViewport` and `EntityViewport`).
class ViewportObjectGizmos final {
public:
    ViewportObjectGizmos() = delete;

    [[nodiscard]] static ae::gizmo::GizmoMesh BuildCameraFrustumMesh(Scene::IEntityManager& entityManager,
                                                                            Scene::Entity hideEntity,
                                                                            float aspectRatio);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildLightDirectionMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildFogVolumeMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildReflectionProbeMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildWorldPartitionMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildVisibilityRegionMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildOccluderMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildColliderMesh(Scene::IEntityManager& entityManager);
    [[nodiscard]] static ae::gizmo::GizmoMesh BuildSpatialObjectGizmosMesh(
        Scene::IEntityManager& entityManager,
        bool includeSpotCones);

    /// Builds the combined spatial gizmo overlay for one authoring frame. When
    /// `hostDrawsPrimaryGlyphs` is true, camera frustums, directional lights, and spot light cones
    /// are omitted because the PRISM shell draws its own glyphs for them.
    [[nodiscard]] static ViewportObjectGizmoBuildResult BuildAllObjectGizmos(
        Scene::IEntityManager& entityManager,
        Scene::Entity hideCameraEntity,
        float aspectRatio,
        bool hostDrawsPrimaryGlyphs);
};

} // namespace AE::App::Viewports
