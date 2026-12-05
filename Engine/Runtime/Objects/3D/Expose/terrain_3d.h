// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

#include "asset_guid.h"
#include "mesh_asset.h"
#include "entity.h"
#include "aabb.h"
#include "frustum.h"
#include "vector2.h"
#include "vector3.h"

namespace AE::Scene {

class IEntityManager;

inline constexpr std::uint32_t kMinimumTerrainResolution = 4U;
inline constexpr std::uint32_t kMaximumTerrainResolution = 1024U;
inline constexpr std::uint32_t kDefaultTerrainResolution = 64U;

/// Selected CDLOD quadtree node in terrain-local space.
struct TerrainCdlodNode final {
    float minU = 0.0F;
    float minV = 0.0F;
    float maxU = 1.0F;
    float maxV = 1.0F;
    std::uint32_t lodLevel = 0U;
    float morphFactor = 0.0F;
    Math::Aabb localBounds{};
};

/// Real-time 3D Terrain component: heightfield grid, sculpting, multi-texture splatting,
/// and procedural mesh generation with multi-level LOD.
struct Terrain3DComponent final {
    /// Number of heightfield grid vertices along each axis (e.g. 64x64).
    std::uint32_t resolution = kDefaultTerrainResolution;
    /// Horizontal dimensions in meters (XZ plane).
    Math::Vector2 size{64.0F, 64.0F};
    /// Maximum vertical height extent (Y axis).
    float heightScale = 10.0F;

    /// Normalized heightfield data in [0, 1] range, sized resolution * resolution.
    std::vector<float> heightData;

    /// 4-channel texture splat weights (RGBA) for multi-layer terrain shading (e.g. grass, dirt, rock, snow),
    /// sized resolution * resolution * 4 bytes.
    std::vector<std::uint8_t> splatWeights;

    /// Surface material for terrain rendering.
    Asset::AssetGuid materialGuid{};

    /// Counts every sculpt / paint stroke so the renderer rebuilds the mesh after any edit, however small.
    std::uint64_t editRevision = 0U;

    [[nodiscard]] bool operator==(const Terrain3DComponent&) const = default;
};

[[nodiscard]] bool IsTerrain3DComponentValid(const Terrain3DComponent& value) noexcept;

[[nodiscard]] Terrain3DComponent SanitizeTerrain3DComponent(const Terrain3DComponent& value) noexcept;

struct Terrain3DObjectDefinition final {
    static constexpr std::string_view defaultName = "Terrain3D";
    Terrain3DComponent terrain{};
};

[[nodiscard]] bool IsTerrain3DObjectDefinitionValid(const Terrain3DObjectDefinition& value) noexcept;

void ApplyTerrain3DObjectDefinition(IEntityManager& entityManager, Entity entity,
                                       const Terrain3DObjectDefinition& value);

class Terrain3D final {
public:
    Terrain3D() = delete;

    /// Allocates and initializes flat heightfield and default splat weights for the configured resolution.
    static void InitializeHeightData(Terrain3DComponent& terrain);

    /// Samples the heightfield at local XZ coordinates using bilinear filtering.
    [[nodiscard]] static float SampleHeightLocal(const Terrain3DComponent& terrain,
                                                    float localX, float localZ) noexcept;

    /// Samples the surface normal at local XZ coordinates via central finite differences.
    [[nodiscard]] static Math::Vector3 SampleNormalLocal(const Terrain3DComponent& terrain,
                                                               float localX, float localZ) noexcept;

    /// Generates a triangulated 3D mesh for the terrain at the specified LOD stride.
    [[nodiscard]] static bool GenerateMesh(const Terrain3DComponent& terrain,
                                             std::uint32_t lodLevel, Asset::MeshAsset& outMesh);

    /// Selects frustum-culled CDLOD quadtree nodes in local space for `localCameraPosition`.
    [[nodiscard]] static bool SelectCdlodNodes(const Terrain3DComponent& terrain,
                                                   const Math::Vector3& localCameraPosition,
                                                   const Math::Frustum& localFrustum,
                                                   std::vector<TerrainCdlodNode>& outNodes,
                                                   std::uint32_t maxLodLevels = 4U,
                                                   float baseLodRangeMeters = 24.0F);

    /// Generates a crack-free CDLOD patch mesh with geo-morphing and edge skirts for `node`.
    [[nodiscard]] static bool GeneratePatchMesh(const Terrain3DComponent& terrain,
                                                  const TerrainCdlodNode& node,
                                                  std::uint32_t patchGridResolution,
                                                  Asset::MeshAsset& outMesh,
                                                  float skirtDepthMeters = 0.5F);

    /// Generates a combined crack-free CDLOD mesh from all visible selected nodes.
    [[nodiscard]] static bool GenerateCdlodMesh(const Terrain3DComponent& terrain,
                                                  const Math::Vector3& localCameraPosition,
                                                  const Math::Frustum& localFrustum,
                                                  Asset::MeshAsset& outMesh,
                                                  std::uint32_t patchGridResolution = 9U,
                                                  std::uint32_t maxLodLevels = 4U);

    /// Sculpt tool: applies a circular brush raising/lowering or flattening heightfield values.
    static void Sculpt(Terrain3DComponent& terrain, float localCenterX, float localCenterZ,
                          float radius, float deltaHeight, bool flatten = false, float targetHeight = 0.0F);

    /// Paint tool: paints splat weights for a specific texture layer (0..3) with a circular brush.
    static void PaintSplat(Terrain3DComponent& terrain, float localCenterX, float localCenterZ,
                              float radius, std::uint8_t layerIndex, float weight);

    /// Computes local-space axis-aligned bounding box enclosing the terrain.
    [[nodiscard]] static Math::Aabb LocalBounds(const Terrain3DComponent& terrain) noexcept;
};

} // namespace AE::Scene
