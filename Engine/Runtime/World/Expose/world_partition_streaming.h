// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "vector3.h"

namespace AE::World {

struct PartitionCellCoord final {
    std::int32_t x = 0;
    std::int32_t z = 0;

    [[nodiscard]] bool operator==(const PartitionCellCoord&) const = default;
};

struct PartitionCellCoordHash final {
    [[nodiscard]] std::size_t operator()(const PartitionCellCoord& c) const noexcept {
        const std::uint64_t ux = static_cast<std::uint32_t>(c.x);
        const std::uint64_t uz = static_cast<std::uint32_t>(c.z);
        return std::hash<std::uint64_t>{}((ux << 32U) | uz);
    }
};

enum class PartitionCellResidency : std::uint8_t {
    Unloaded = 0U,
    HlodOnly = 1U,
    Loaded = 2U,
};

struct WorldPartitionCellDesc final {
    PartitionCellCoord coord{};
    std::string scenePath;
    std::string hlodAssetPath;
    std::size_t estimatedMemoryBytes = 0U;
};

struct WorldPartitionStepResult final {
    std::vector<PartitionCellCoord> cellsToLoad;
    std::vector<PartitionCellCoord> cellsToShowHlod;
    std::vector<PartitionCellCoord> cellsToEvict;
    std::size_t residentMemoryBytes = 0U;
};

/// Spatial cell grid for open-world streaming with HLOD fallback and LRU memory budget eviction.
class WorldPartitionGrid final {
public:
    explicit WorldPartitionGrid(float cellSizeMeters = 128.0F,
                                float loadRadiusMeters = 256.0F,
                                float hlodRadiusMeters = 512.0F,
                                std::size_t memoryBudgetBytes = 64U * 1024U * 1024U) noexcept;

    void RegisterCell(WorldPartitionCellDesc desc);
    [[nodiscard]] PartitionCellCoord WorldToCell(const Math::Vector3& worldPos) const noexcept;

    /// Evaluates active cells around `viewerWorldPos`, updates LRU stamps, and enforces `memoryBudgetBytes`.
    [[nodiscard]] WorldPartitionStepResult Evaluate(const Math::Vector3& viewerWorldPos,
                                                    std::uint64_t frameIndex);

    [[nodiscard]] PartitionCellResidency GetResidency(const PartitionCellCoord& coord) const noexcept;
    void MarkCellLoaded(const PartitionCellCoord& coord, std::uint64_t frameIndex);

private:
    struct CellRuntime final {
        WorldPartitionCellDesc desc;
        PartitionCellResidency residency = PartitionCellResidency::Unloaded;
        std::uint64_t lastTouchedFrame = 0ULL;
    };

    float m_cellSizeMeters = 128.0F;
    float m_loadRadiusMeters = 256.0F;
    float m_hlodRadiusMeters = 512.0F;
    std::size_t m_memoryBudgetBytes = 64U * 1024U * 1024U;
    std::unordered_map<PartitionCellCoord, CellRuntime, PartitionCellCoordHash> m_cells;
};

} // namespace AE::World
