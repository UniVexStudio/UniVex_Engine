// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "terrain_3d.h"

#include <algorithm>
#include <cmath>

#include "i_entity_manager.h"
#include "abstract_objects_3d.h"

namespace AE::Scene {

bool IsTerrain3DComponentValid(const Terrain3DComponent& value) noexcept {
    if (value.resolution < kMinimumTerrainResolution || value.resolution > kMaximumTerrainResolution) {
        return false;
    }
    if (!Math::IsFinite(value.size) || value.size.x <= 0.0F || value.size.y <= 0.0F) {
        return false;
    }
    if (!std::isfinite(value.heightScale) || value.heightScale < 0.0F) {
        return false;
    }
    const std::size_t expectedHeights = static_cast<std::size_t>(value.resolution) * value.resolution;
    if (!value.heightData.empty() && value.heightData.size() != expectedHeights) {
        return false;
    }
    if (!value.splatWeights.empty() && value.splatWeights.size() != expectedHeights * 4U) {
        return false;
    }
    return true;
}

Terrain3DComponent SanitizeTerrain3DComponent(const Terrain3DComponent& value) noexcept {
    Terrain3DComponent sanitized = value;
    sanitized.resolution = std::clamp(value.resolution, kMinimumTerrainResolution, kMaximumTerrainResolution);
    if (!Math::IsFinite(value.size) || value.size.x <= 0.0F || value.size.y <= 0.0F) {
        sanitized.size = Math::Vector2{64.0F, 64.0F};
    }
    if (!std::isfinite(value.heightScale) || value.heightScale < 0.0F) {
        sanitized.heightScale = 10.0F;
    }
    const std::size_t expectedHeights = static_cast<std::size_t>(sanitized.resolution) * sanitized.resolution;
    if (sanitized.heightData.size() != expectedHeights) {
        sanitized.heightData.assign(expectedHeights, 0.0F);
    }
    if (sanitized.splatWeights.size() != expectedHeights * 4U) {
        sanitized.splatWeights.assign(expectedHeights * 4U, 0U);
        for (std::size_t i = 0; i < expectedHeights; ++i) {
            sanitized.splatWeights[i * 4U] = 255U; // Default to base layer
        }
    }
    return sanitized;
}

bool IsTerrain3DObjectDefinitionValid(const Terrain3DObjectDefinition& value) noexcept {
    return IsTerrain3DComponentValid(value.terrain);
}

void ApplyTerrain3DObjectDefinition(IEntityManager& entityManager, const Entity entity,
                                       const Terrain3DObjectDefinition& value) {
    ApplySurfaceInstance3DBase(entityManager, entity, Terrain3DObjectDefinition::defaultName);
    entityManager.AddComponent<Terrain3DComponent>(entity, value.terrain);
}

void Terrain3D::InitializeHeightData(Terrain3DComponent& terrain) {
    terrain = SanitizeTerrain3DComponent(terrain);
}

float Terrain3D::SampleHeightLocal(const Terrain3DComponent& terrain,
                                         const float localX, const float localZ) noexcept {
    if (terrain.heightData.empty() || terrain.resolution < 2U || terrain.size.x <= 0.0F || terrain.size.y <= 0.0F) {
        return 0.0F;
    }

    const float u = std::clamp(localX / terrain.size.x + 0.5F, 0.0F, 1.0F);
    const float v = std::clamp(localZ / terrain.size.y + 0.5F, 0.0F, 1.0F);

    const float gridCoordX = u * static_cast<float>(terrain.resolution - 1U);
    const float gridCoordZ = v * static_cast<float>(terrain.resolution - 1U);

    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(gridCoordX), terrain.resolution - 1U);
    const std::uint32_t z0 = std::min(static_cast<std::uint32_t>(gridCoordZ), terrain.resolution - 1U);
    const std::uint32_t x1 = std::min(x0 + 1U, terrain.resolution - 1U);
    const std::uint32_t z1 = std::min(z0 + 1U, terrain.resolution - 1U);

    const float fx = gridCoordX - static_cast<float>(x0);
    const float fz = gridCoordZ - static_cast<float>(z0);

    const auto getHeight = [&terrain](const std::uint32_t x, const std::uint32_t z) -> float {
        const std::size_t idx = static_cast<std::size_t>(z) * terrain.resolution + x;
        return (idx < terrain.heightData.size()) ? terrain.heightData[idx] : 0.0F;
    };

    const float h00 = getHeight(x0, z0);
    const float h10 = getHeight(x1, z0);
    const float h01 = getHeight(x0, z1);
    const float h11 = getHeight(x1, z1);

    const float h0 = h00 * (1.0F - fx) + h10 * fx;
    const float h1 = h01 * (1.0F - fx) + h11 * fx;

    return (h0 * (1.0F - fz) + h1 * fz) * terrain.heightScale;
}

Math::Vector3 Terrain3D::SampleNormalLocal(const Terrain3DComponent& terrain,
                                                   const float localX, const float localZ) noexcept {
    const float stepX = terrain.size.x / static_cast<float>(std::max(terrain.resolution - 1U, 1U));
    const float stepZ = terrain.size.y / static_cast<float>(std::max(terrain.resolution - 1U, 1U));

    const float hL = SampleHeightLocal(terrain, localX - stepX, localZ);
    const float hR = SampleHeightLocal(terrain, localX + stepX, localZ);
    const float hD = SampleHeightLocal(terrain, localX, localZ - stepZ);
    const float hU = SampleHeightLocal(terrain, localX, localZ + stepZ);

    const float nx = (hL - hR) / (2.0F * stepX);
    const float ny = 1.0F;
    const float nz = (hD - hU) / (2.0F * stepZ);

    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1.0e-6F) {
        const float invLen = 1.0F / len;
        return Math::Vector3{nx * invLen, ny * invLen, nz * invLen};
    }
    return Math::Vector3{0.0F, 1.0F, 0.0F};
}

bool Terrain3D::GenerateMesh(const Terrain3DComponent& terrain,
                                   const std::uint32_t lodLevel, Asset::MeshAsset& outMesh) {
    if (!IsTerrain3DComponentValid(terrain)) {
        return false;
    }

    const std::uint32_t stride = 1U << std::min(lodLevel, 4U);
    const std::uint32_t gridCols = (terrain.resolution - 1U) / stride + 1U;
    const std::uint32_t gridRows = (terrain.resolution - 1U) / stride + 1U;

    if (gridCols < 2U || gridRows < 2U) {
        return false;
    }

    outMesh.vertices.clear();
    outMesh.indices.clear();
    outMesh.vertices.reserve(static_cast<std::size_t>(gridCols) * gridRows);
    outMesh.indices.reserve(static_cast<std::size_t>(gridCols - 1U) * (gridRows - 1U) * 6U);

    for (std::uint32_t r = 0U; r < gridRows; ++r) {
        const std::uint32_t srcZ = std::min(r * stride, terrain.resolution - 1U);
        const float v = static_cast<float>(srcZ) / static_cast<float>(terrain.resolution - 1U);
        const float posZ = (v - 0.5F) * terrain.size.y;

        for (std::uint32_t c = 0U; c < gridCols; ++c) {
            const std::uint32_t srcX = std::min(c * stride, terrain.resolution - 1U);
            const float u = static_cast<float>(srcX) / static_cast<float>(terrain.resolution - 1U);
            const float posX = (u - 0.5F) * terrain.size.x;

            const float posY = SampleHeightLocal(terrain, posX, posZ);
            const Math::Vector3 normal = SampleNormalLocal(terrain, posX, posZ);

            Asset::MeshVertex vert{};
            vert.position = Math::Vector3{posX, posY, posZ};
            vert.normal = normal;
            vert.u = u;
            vert.v = v;
            vert.tangent = Math::Vector3{1.0F, 0.0F, 0.0F};
            vert.tangentHandedness = 1.0F;

            outMesh.vertices.push_back(vert);
        }
    }

    for (std::uint32_t r = 0U; r < gridRows - 1U; ++r) {
        for (std::uint32_t c = 0U; c < gridCols - 1U; ++c) {
            const std::uint32_t i00 = r * gridCols + c;
            const std::uint32_t i10 = i00 + 1U;
            const std::uint32_t i01 = (r + 1U) * gridCols + c;
            const std::uint32_t i11 = i01 + 1U;

            // First triangle
            outMesh.indices.push_back(i00);
            outMesh.indices.push_back(i01);
            outMesh.indices.push_back(i10);

            // Second triangle
            outMesh.indices.push_back(i10);
            outMesh.indices.push_back(i01);
            outMesh.indices.push_back(i11);
        }
    }

    outMesh.localBounds = LocalBounds(terrain);
    return true;
}

bool Terrain3D::SelectCdlodNodes(const Terrain3DComponent& terrain,
                                   const Math::Vector3& localCameraPosition,
                                   const Math::Frustum& localFrustum,
                                   std::vector<TerrainCdlodNode>& outNodes,
                                   const std::uint32_t maxLodLevels,
                                   const float baseLodRangeMeters) {
    outNodes.clear();
    if (!IsTerrain3DComponentValid(terrain) || maxLodLevels == 0U ||
        !Math::IsFinite(localCameraPosition) || !std::isfinite(baseLodRangeMeters) ||
        baseLodRangeMeters <= 0.0F) {
        return false;
    }

    const std::uint32_t clampedMaxLod = std::min<std::uint32_t>(maxLodLevels, 6U);
    const auto computeNodeBounds = [&](const float minU, const float minV,
                                       const float maxU, const float maxV) noexcept {
        const float minX = (minU - 0.5F) * terrain.size.x;
        const float maxX = (maxU - 0.5F) * terrain.size.x;
        const float minZ = (minV - 0.5F) * terrain.size.y;
        const float maxZ = (maxV - 0.5F) * terrain.size.y;
        return Math::Aabb{
            Math::Vector3{minX, 0.0F, minZ},
            Math::Vector3{maxX, terrain.heightScale, maxZ},
        };
    };

    const auto lodRangeForLevel = [baseLodRangeMeters](const std::uint32_t lod) noexcept {
        return baseLodRangeMeters * static_cast<float>(1U << lod);
    };

    const auto selectRecursive = [&](auto& self, const float minU, const float minV,
                                     const float maxU, const float maxV,
                                     const std::uint32_t lodLevel) -> void {
        const Math::Aabb bounds = computeNodeBounds(minU, minV, maxU, maxV);
        if (!localFrustum.Intersects(bounds)) {
            return;
        }
        const Math::Vector3 clamped{
            std::clamp(localCameraPosition.x, bounds.min.x, bounds.max.x),
            std::clamp(localCameraPosition.y, bounds.min.y, bounds.max.y),
            std::clamp(localCameraPosition.z, bounds.min.z, bounds.max.z)};
        const float dist = Math::Length(localCameraPosition - clamped);
        const float lodRange = lodRangeForLevel(lodLevel);
        if (lodLevel > 0U && dist < lodRange * 0.55F) {
            const float midU = 0.5F * (minU + maxU);
            const float midV = 0.5F * (minV + maxV);
            const std::uint32_t childLod = lodLevel - 1U;
            self(self, minU, minV, midU, midV, childLod);
            self(self, midU, minV, maxU, midV, childLod);
            self(self, minU, midV, midU, maxV, childLod);
            self(self, midU, midV, maxU, maxV, childLod);
            return;
        }

        const float morphStart = lodRange * 0.65F;
        const float morphEnd = std::max(lodRange, morphStart + 1.0e-4F);
        const float morph = std::clamp((dist - morphStart) / (morphEnd - morphStart), 0.0F, 1.0F);

        TerrainCdlodNode node{};
        node.minU = minU;
        node.minV = minV;
        node.maxU = maxU;
        node.maxV = maxV;
        node.lodLevel = lodLevel;
        node.morphFactor = morph;
        node.localBounds = bounds;
        outNodes.push_back(node);
    };

    selectRecursive(selectRecursive, 0.0F, 0.0F, 1.0F, 1.0F, clampedMaxLod - 1U);
    return true;
}

bool Terrain3D::GeneratePatchMesh(const Terrain3DComponent& terrain,
                                    const TerrainCdlodNode& node,
                                    const std::uint32_t patchGridResolution,
                                    Asset::MeshAsset& outMesh,
                                    const float skirtDepthMeters) {
    if (!IsTerrain3DComponentValid(terrain) || patchGridResolution < 3U) {
        return false;
    }

    // Odd resolution guarantees exact 2x coarse-grid alignment for seamless CDLOD morphing.
    const std::uint32_t gridRes = (patchGridResolution % 2U == 0U)
                                      ? (patchGridResolution + 1U)
                                      : patchGridResolution;
    const std::uint32_t cells = gridRes - 1U;
    const float morph = std::clamp(node.morphFactor, 0.0F, 1.0F);
    const float safeSkirt = std::max(skirtDepthMeters, 0.0F);

    outMesh.vertices.clear();
    outMesh.indices.clear();
    const std::size_t surfaceVerts = static_cast<std::size_t>(gridRes) * gridRes;
    const std::size_t borderVerts = safeSkirt > 0.0F ? static_cast<std::size_t>(gridRes) * 4U : 0U;
    outMesh.vertices.reserve(surfaceVerts + borderVerts);
    outMesh.indices.reserve(static_cast<std::size_t>(cells) * cells * 6U +
                            (safeSkirt > 0.0F ? static_cast<std::size_t>(cells) * 4U * 6U : 0U));

    Math::Aabb bounds{};
    bool hasBounds = false;
    const auto makeVertex = [&](const std::uint32_t c, const std::uint32_t r, const float yOffset) {
        const float tx = static_cast<float>(c) / static_cast<float>(cells);
        const float tz = static_cast<float>(r) / static_cast<float>(cells);
        const std::uint32_t coarseC = (c / 2U) * 2U;
        const std::uint32_t coarseR = (r / 2U) * 2U;
        const float coarseTx = static_cast<float>(coarseC) / static_cast<float>(cells);
        const float coarseTz = static_cast<float>(coarseR) / static_cast<float>(cells);
        const float morphedTx = tx + (coarseTx - tx) * morph;
        const float morphedTz = tz + (coarseTz - tz) * morph;

        const float u = node.minU + (node.maxU - node.minU) * morphedTx;
        const float v = node.minV + (node.maxV - node.minV) * morphedTz;
        const float posX = (u - 0.5F) * terrain.size.x;
        const float posZ = (v - 0.5F) * terrain.size.y;
        const float posY = SampleHeightLocal(terrain, posX, posZ) - yOffset;
        const Math::Vector3 normal = SampleNormalLocal(terrain, posX, posZ);

        Asset::MeshVertex vert{};
        vert.position = Math::Vector3{posX, posY, posZ};
        vert.normal = normal;
        vert.u = u;
        vert.v = v;
        vert.tangent = Math::Vector3{1.0F, 0.0F, 0.0F};
        vert.tangentHandedness = 1.0F;
        if (!hasBounds) {
            bounds = Math::Aabb{vert.position, vert.position};
            hasBounds = true;
        } else {
            bounds.min.x = std::min(bounds.min.x, vert.position.x);
            bounds.min.y = std::min(bounds.min.y, vert.position.y);
            bounds.min.z = std::min(bounds.min.z, vert.position.z);
            bounds.max.x = std::max(bounds.max.x, vert.position.x);
            bounds.max.y = std::max(bounds.max.y, vert.position.y);
            bounds.max.z = std::max(bounds.max.z, vert.position.z);
        }
        return vert;
    };

    for (std::uint32_t r = 0U; r < gridRes; ++r) {
        for (std::uint32_t c = 0U; c < gridRes; ++c) {
            outMesh.vertices.push_back(makeVertex(c, r, 0.0F));
        }
    }

    for (std::uint32_t r = 0U; r < cells; ++r) {
        for (std::uint32_t c = 0U; c < cells; ++c) {
            const std::uint32_t i00 = r * gridRes + c;
            const std::uint32_t i10 = i00 + 1U;
            const std::uint32_t i01 = (r + 1U) * gridRes + c;
            const std::uint32_t i11 = i01 + 1U;
            outMesh.indices.push_back(i00);
            outMesh.indices.push_back(i01);
            outMesh.indices.push_back(i10);
            outMesh.indices.push_back(i10);
            outMesh.indices.push_back(i01);
            outMesh.indices.push_back(i11);
        }
    }

    if (safeSkirt > 0.0F) {
        const auto emitSkirtEdge = [&](const auto& indexFn) {
            const std::uint32_t skirtBase = static_cast<std::uint32_t>(outMesh.vertices.size());
            for (std::uint32_t k = 0U; k < gridRes; ++k) {
                const auto [c, r] = indexFn(k);
                outMesh.vertices.push_back(makeVertex(c, r, safeSkirt));
            }
            for (std::uint32_t k = 0U; k < cells; ++k) {
                const auto [c0, r0] = indexFn(k);
                const auto [c1, r1] = indexFn(k + 1U);
                const std::uint32_t top0 = r0 * gridRes + c0;
                const std::uint32_t top1 = r1 * gridRes + c1;
                const std::uint32_t bot0 = skirtBase + k;
                const std::uint32_t bot1 = skirtBase + k + 1U;
                outMesh.indices.push_back(top0);
                outMesh.indices.push_back(bot0);
                outMesh.indices.push_back(top1);
                outMesh.indices.push_back(top1);
                outMesh.indices.push_back(bot0);
                outMesh.indices.push_back(bot1);
            }
        };
        emitSkirtEdge([](const std::uint32_t k) { return std::pair<std::uint32_t, std::uint32_t>{k, 0U}; });
        emitSkirtEdge([cells](const std::uint32_t k) { return std::pair<std::uint32_t, std::uint32_t>{cells - k, cells}; });
        emitSkirtEdge([cells](const std::uint32_t k) { return std::pair<std::uint32_t, std::uint32_t>{0U, cells - k}; });
        emitSkirtEdge([cells](const std::uint32_t k) { return std::pair<std::uint32_t, std::uint32_t>{cells, k}; });
    }

    outMesh.localBounds = hasBounds ? bounds : LocalBounds(terrain);
    return true;
}

bool Terrain3D::GenerateCdlodMesh(const Terrain3DComponent& terrain,
                                    const Math::Vector3& localCameraPosition,
                                    const Math::Frustum& localFrustum,
                                    Asset::MeshAsset& outMesh,
                                    const std::uint32_t patchGridResolution,
                                    const std::uint32_t maxLodLevels) {
    std::vector<TerrainCdlodNode> nodes;
    if (!SelectCdlodNodes(terrain, localCameraPosition, localFrustum, nodes, maxLodLevels)) {
        return false;
    }
    outMesh.vertices.clear();
    outMesh.indices.clear();
    if (nodes.empty()) {
        outMesh.localBounds = LocalBounds(terrain);
        return true;
    }

    Asset::MeshAsset patchMesh{};
    Math::Aabb combinedBounds{};
    bool hasBounds = false;
    for (const TerrainCdlodNode& node : nodes) {
        if (!GeneratePatchMesh(terrain, node, patchGridResolution, patchMesh)) {
            return false;
        }
        const std::uint32_t vertexOffset = static_cast<std::uint32_t>(outMesh.vertices.size());
        outMesh.vertices.insert(outMesh.vertices.end(), patchMesh.vertices.begin(), patchMesh.vertices.end());
        outMesh.indices.reserve(outMesh.indices.size() + patchMesh.indices.size());
        for (const std::uint32_t idx : patchMesh.indices) {
            outMesh.indices.push_back(vertexOffset + idx);
        }
        combinedBounds = hasBounds ? combinedBounds.Union(patchMesh.localBounds) : patchMesh.localBounds;
        hasBounds = true;
    }
    outMesh.localBounds = hasBounds ? combinedBounds : LocalBounds(terrain);
    return true;
}

void Terrain3D::Sculpt(Terrain3DComponent& terrain, const float localCenterX, const float localCenterZ,
                             const float radius, const float deltaHeight, const bool flatten, const float targetHeight) {
    if (radius <= 0.0F || terrain.heightData.empty() || terrain.resolution < 2U) {
        return;
    }

    ++terrain.editRevision;
    const float normDelta = (terrain.heightScale > 0.0F) ? (deltaHeight / terrain.heightScale) : deltaHeight;
    const float normTarget = (terrain.heightScale > 0.0F) ? (targetHeight / terrain.heightScale) : targetHeight;

    for (std::uint32_t z = 0U; z < terrain.resolution; ++z) {
        const float v = static_cast<float>(z) / static_cast<float>(terrain.resolution - 1U);
        const float posZ = (v - 0.5F) * terrain.size.y;
        const float dz = posZ - localCenterZ;

        for (std::uint32_t x = 0U; x < terrain.resolution; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(terrain.resolution - 1U);
            const float posX = (u - 0.5F) * terrain.size.x;
            const float dx = posX - localCenterX;

            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist >= radius) {
                continue;
            }

            const float t = 1.0F - (dist / radius);
            const float falloff = t * t * (3.0F - 2.0F * t); // Smoothstep falloff

            const std::size_t idx = static_cast<std::size_t>(z) * terrain.resolution + x;
            if (flatten) {
                terrain.heightData[idx] = std::clamp(
                    terrain.heightData[idx] + (normTarget - terrain.heightData[idx]) * falloff, 0.0F, 1.0F);
            } else {
                terrain.heightData[idx] = std::clamp(terrain.heightData[idx] + normDelta * falloff, 0.0F, 1.0F);
            }
        }
    }
}

void Terrain3D::PaintSplat(Terrain3DComponent& terrain, const float localCenterX, const float localCenterZ,
                                 const float radius, const std::uint8_t layerIndex, const float weight) {
    if (radius <= 0.0F || terrain.splatWeights.empty() || layerIndex >= 4U || weight <= 0.0F) {
        return;
    }

    ++terrain.editRevision;
    for (std::uint32_t z = 0U; z < terrain.resolution; ++z) {
        const float v = static_cast<float>(z) / static_cast<float>(terrain.resolution - 1U);
        const float posZ = (v - 0.5F) * terrain.size.y;
        const float dz = posZ - localCenterZ;

        for (std::uint32_t x = 0U; x < terrain.resolution; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(terrain.resolution - 1U);
            const float posX = (u - 0.5F) * terrain.size.x;
            const float dx = posX - localCenterX;

            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist >= radius) {
                continue;
            }

            const float t = 1.0F - (dist / radius);
            const float falloff = t * t * (3.0F - 2.0F * t);
            const float addAmount = weight * falloff * 255.0F;

            const std::size_t baseIdx = (static_cast<std::size_t>(z) * terrain.resolution + x) * 4U;
            const float current = static_cast<float>(terrain.splatWeights[baseIdx + layerIndex]);
            const float updated = std::min(current + addAmount, 255.0F);
            terrain.splatWeights[baseIdx + layerIndex] = static_cast<std::uint8_t>(updated);
        }
    }
}

Math::Aabb Terrain3D::LocalBounds(const Terrain3DComponent& terrain) noexcept {
    const float halfX = std::max(terrain.size.x * 0.5F, 0.5F);
    const float halfZ = std::max(terrain.size.y * 0.5F, 0.5F);
    const float halfH = std::max(terrain.heightScale * 0.5F, 0.5F);

    return Math::Aabb::FromCenterExtents(
        Math::Vector3{0.0F, halfH, 0.0F},
        Math::Vector3{halfX, halfH, halfZ}
    );
}

} // namespace AE::Scene
