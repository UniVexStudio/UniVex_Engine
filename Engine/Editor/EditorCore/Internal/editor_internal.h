// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "all_objects_3d.h"
#include "collider_component.h"
#include "editor.h"
#include "primitive_mesh_component.h"
#include "scene_object_type.h"
#include "transform_component.h"

namespace AE::Editor {
namespace Internal {

inline constexpr float kVectorEpsilon = 0.00001F;
/// The bottom dock's default height (Default Layout puts it back).
inline constexpr float kAssetsPanelHeight = 192.0F;
/// The longest name the editor lets an object have (bytes).
inline constexpr std::size_t kMaximumEditorEntityNameBytes = 96U;
inline constexpr float kMinimumLocalScale = 0.001F;

[[nodiscard]] inline Math::Vector3 PrimitiveColliderHalfExtents(
    const Scene::PrimitiveMeshKind kind) noexcept {
    // Sourced from the object policies rather than restated here. These half-extents are the same
    // authored defaults BoxMesh3D/SphereMesh3D/PlaneMesh3D attach at creation, and a second copy
    // of them is a second place to edit: changing a primitive's collider in its definition while
    // this switch kept the old number would give an entity different collision depending on
    // whether it was created as that kind or converted to it - a difference nothing would report.
    switch (kind) {
        case Scene::PrimitiveMeshKind::Cube:
            return Scene::BoxMesh3D::DefaultColliderHalfExtents();
        case Scene::PrimitiveMeshKind::UVSphere:
            return Scene::SphereMesh3D::DefaultColliderHalfExtents();
        case Scene::PrimitiveMeshKind::Plane:
            return Scene::PlaneMesh3D::DefaultColliderHalfExtents();
        case Scene::PrimitiveMeshKind::Capsule:
        case Scene::PrimitiveMeshKind::Cylinder:
            return Math::Vector3{0.5F, 1.0F, 0.5F};
        case Scene::PrimitiveMeshKind::Quad:
            return Math::Vector3{0.5F, 0.5F, 0.01F};
        case Scene::PrimitiveMeshKind::Prism:
        case Scene::PrimitiveMeshKind::Pyramid:
        case Scene::PrimitiveMeshKind::Cone:
            return Math::Vector3{0.5F, 0.5F, 0.5F};
        case Scene::PrimitiveMeshKind::Torus:
            return Math::Vector3{0.5F, 0.15F, 0.5F};
    }
    return Scene::BoxMesh3D::DefaultColliderHalfExtents();
}

// Half-extents alone cannot describe a round shape. A capsule or cylinder collider carries radius
// and height as well, and the field defaults (radius 0.5, height 1.0) put the two capsule caps
// exactly together - a sphere with no barrel. A primitive mesh wrapped by a collider born on the
// defaults is therefore wrapped in a ball, which is why picking a Capsule mesh used to produce a
// collider that did not look like the thing on screen.
//
// One function for both paths that can create such a pairing - the mesh being changed under an
// existing collider, and a collider being added to an existing mesh - so the two cannot drift into
// different ideas of what "the size of the mesh" means.
inline void FitColliderToPrimitiveKind(Scene::ColliderComponent& collider,
                                       const Scene::PrimitiveMeshKind kind) noexcept {
    const Math::Vector3 halfExtents = PrimitiveColliderHalfExtents(kind);
    collider.halfExtents = halfExtents;
    if (collider.shapeType == Scene::ColliderShapeType::Capsule ||
        collider.shapeType == Scene::ColliderShapeType::Cylinder) {
        collider.radius = halfExtents.x;
        collider.height = halfExtents.y * 2.0F;
    } else if (collider.shapeType == Scene::ColliderShapeType::Sphere) {
        collider.radius = halfExtents.x;
    }
}

/// Square resolution rendered for each Asset Table mesh and entity thumbnail (see
/// Editor::GetMeshThumbnail), and for each material thumbnail. Several times the size a tile or
/// an Inspector slot shows: PRISM shrinks a picture by averaging the pixels under each screen pixel
/// (Canvas::resample), so the extra resolution is supersampling - smooth silhouettes, no stair steps -
/// and a Large tile or a high-DPI screen still has detail to spare.
inline constexpr int kMeshThumbnailSize = 384;
/// See kMeshThumbnailSize.
inline constexpr int kMaterialThumbnailSize = 384;

inline constexpr float kMinimum2DCanvasZoom = 0.10F;
inline constexpr float kMaximum2DCanvasZoom = 4.00F;

[[nodiscard]] inline bool IsWhitespaceOnly(const std::string_view value) noexcept {
    return std::all_of(value.begin(), value.end(), [](const char character) noexcept {
        return std::isspace(static_cast<unsigned char>(character)) != 0;
    });
}

[[nodiscard]] inline bool AreTransformsEqual(const Scene::TransformComponent& lhs,
                                             const Scene::TransformComponent& rhs) noexcept {
    return lhs.localPosition.x == rhs.localPosition.x &&
           lhs.localPosition.y == rhs.localPosition.y &&
           lhs.localPosition.z == rhs.localPosition.z &&
           lhs.localRotation.x == rhs.localRotation.x &&
           lhs.localRotation.y == rhs.localRotation.y &&
           lhs.localRotation.z == rhs.localRotation.z &&
           lhs.localRotation.w == rhs.localRotation.w && lhs.localScale.x == rhs.localScale.x &&
           lhs.localScale.y == rhs.localScale.y && lhs.localScale.z == rhs.localScale.z;
}

[[nodiscard]] inline std::filesystem::path MakeRecoveryPath(const std::filesystem::path& scenePath) {
    std::filesystem::path recoveryPath = scenePath;
    recoveryPath += ".editor-recovery";
    return recoveryPath;
}

[[nodiscard]] inline bool IsRawSourceImagePath(const std::filesystem::path& path) {
    std::string extension = path.extension().generic_string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".bmp" ||
           extension == ".tga";
}

bool DecodeRawImageThumbnailPixels(const std::filesystem::path& absolutePath,
                                   std::uint32_t& outWidth, std::uint32_t& outHeight,
                                   std::vector<std::byte>& outPixels);

[[nodiscard]] inline bool IsFinite(const float value) noexcept {
    return std::isfinite(value);
}

[[nodiscard]] inline Scene::Objects::SceneObjectKind ToSceneObjectKind(
    const EditorEntityKind kind) noexcept {
    using Kind = Scene::Objects::SceneObjectKind;
    switch (kind) {
        case EditorEntityKind::Empty:
            return Kind::Object3D;
        case EditorEntityKind::Camera:
            return Kind::Camera3D;
        case EditorEntityKind::DirectionalLight:
            return Kind::Light3D;
        case EditorEntityKind::CollisionBox:
            return Kind::Collider3D;
        case EditorEntityKind::Cube:
            return Kind::BoxMesh3D;
        case EditorEntityKind::UVSphere:
            return Kind::SphereMesh3D;
        case EditorEntityKind::Plane:
            return Kind::PlaneMesh3D;
    }
    return Kind::Object3D;
}

} // namespace Internal

template <typename Definition, typename ApplyFunc>
AE::Scene::Entity Editor::CreateObjectDefinitionEntityInternal(const Definition& definition,
                                                               ApplyFunc applyDefinition) {
    AE::Scene::Entity entity = CreateDocumentEntityShellInternal(
        MakeUniqueDocumentEntityName(definition.defaultName));
    if (entity != AE::Scene::kInvalidEntity) {
        applyDefinition(m_services->GetEntityManager(), entity, definition);
    }
    return entity;
}

} // namespace AE::Editor
