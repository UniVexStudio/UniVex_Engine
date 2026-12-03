// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "world_partition_streaming.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AE::World {

WorldPartitionGrid::WorldPartitionGrid(const float cellSizeMeters,
                                       const float loadRadiusMeters,
                                       const float hlodRadiusMeters,
                                       const std::size_t memoryBudgetBytes) noexcept
    : m_cellSizeMeters(std::max(1.0F, cellSizeMeters)),
      m_loadRadiusMeters(std::max(0.0F, loadRadiusMeters)),
      m_hlodRadiusMeters(std::max(loadRadiusMeters, hlodRadiusMeters)),
      m_memoryBudgetBytes(memoryBudgetBytes) {}

void WorldPartitionGrid::RegisterCell(WorldPartitionCellDesc desc) {
    const PartitionCellCoord coord = desc.coord;
    m_cells.insert_or_assign(coord, CellRuntime{std::move(desc), PartitionCellResidency::Unloaded, 0ULL});
}

PartitionCellCoord WorldPartitionGrid::WorldToCell(const Math::Vector3& worldPos) const noexcept {
    return PartitionCellCoord{
        static_cast<std::int32_t>(std::floor(worldPos.x / m_cellSizeMeters)),
        static_cast<std::int32_t>(std::floor(worldPos.z / m_cellSizeMeters)),
    };
}

PartitionCellResidency WorldPartitionGrid::GetResidency(const PartitionCellCoord& coord) const noexcept {
    const auto it = m_cells.find(coord);
    return it != m_cells.end() ? it->second.residency : PartitionCellResidency::Unloaded;
}

void WorldPartitionGrid::MarkCellLoaded(const PartitionCellCoord& coord, const std::uint64_t frameIndex) {
    const auto it = m_cells.find(coord);
    if (it != m_cells.end()) {
        it->second.residency = PartitionCellResidency::Loaded;
        it->second.lastTouchedFrame = frameIndex;
    }
}

WorldPartitionStepResult WorldPartitionGrid::Evaluate(const Math::Vector3& viewerWorldPos,
                                                      const std::uint64_t frameIndex) {
    WorldPartitionStepResult result;
    const float loadRadiusSq = m_loadRadiusMeters * m_loadRadiusMeters;
    const float hlodRadiusSq = m_hlodRadiusMeters * m_hlodRadiusMeters;

    std::size_t residentBytes = 0U;
    std::vector<PartitionCellCoord> loadedCells;

    for (auto& [coord, cell] : m_cells) {
        const float cx = (static_cast<float>(coord.x) + 0.5F) * m_cellSizeMeters;
        const float cz = (static_cast<float>(coord.z) + 0.5F) * m_cellSizeMeters;
        const float dx = cx - viewerWorldPos.x;
        const float dz = cz - viewerWorldPos.z;
        const float distSq = dx * dx + dz * dz;

        if (distSq <= loadRadiusSq) {
            cell.lastTouchedFrame = frameIndex;
            if (cell.residency != PartitionCellResidency::Loaded) {
                result.cellsToLoad.push_back(coord);
            } else {
                residentBytes += cell.desc.estimatedMemoryBytes;
                loadedCells.push_back(coord);
            }
        } else if (distSq <= hlodRadiusSq && !cell.desc.hlodAssetPath.empty()) {
            if (cell.residency == PartitionCellResidency::Loaded) {
                result.cellsToEvict.push_back(coord);
                cell.residency = PartitionCellResidency::HlodOnly;
            } else if (cell.residency == PartitionCellResidency::Unloaded) {
                cell.residency = PartitionCellResidency::HlodOnly;
                result.cellsToShowHlod.push_back(coord);
            }
        } else {
            if (cell.residency != PartitionCellResidency::Unloaded) {
                result.cellsToEvict.push_back(coord);
                cell.residency = PartitionCellResidency::Unloaded;
            }
        }
    }

    // LRU memory budget eviction if loaded cells exceed m_memoryBudgetBytes.
    if (m_memoryBudgetBytes > 0U && residentBytes > m_memoryBudgetBytes && !loadedCells.empty()) {
        std::sort(loadedCells.begin(), loadedCells.end(),
                  [&](const PartitionCellCoord& a, const PartitionCellCoord& b) {
                      return m_cells.at(a).lastTouchedFrame < m_cells.at(b).lastTouchedFrame;
                  });
        for (const PartitionCellCoord& coord : loadedCells) {
            if (residentBytes <= m_memoryBudgetBytes) {
                break;
            }
            CellRuntime& cell = m_cells.at(coord);
            residentBytes = residentBytes > cell.desc.estimatedMemoryBytes
                                ? residentBytes - cell.desc.estimatedMemoryBytes
                                : 0U;
            cell.residency = cell.desc.hlodAssetPath.empty() ? PartitionCellResidency::Unloaded
                                                             : PartitionCellResidency::HlodOnly;
            result.cellsToEvict.push_back(coord);
        }
    }

    result.residentMemoryBytes = residentBytes;
    return result;
}

} // namespace AE::World
