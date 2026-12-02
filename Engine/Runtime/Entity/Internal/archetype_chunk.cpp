// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "archetype_chunk.h"

#include <algorithm>
#include <cstddef>
#include <stdexcept>

#include "alignment_utils.h"
#include "engine_assert.h"

namespace AE::Scene::Detail {

namespace {
[[nodiscard]] void* Offset(void* buffer, std::size_t elementSize, std::size_t row) {
    return static_cast<std::byte*>(buffer) + (elementSize * row);
}
} // namespace

ArchetypeChunk::ArchetypeChunk(Memory::IAllocator& allocator,
                               const std::vector<std::type_index>& componentTypes,
                               const std::unordered_map<std::type_index, ComponentTypeInfo>& typeInfos)
    : m_allocator(allocator) {
    std::vector<std::type_index> sortedTypes = componentTypes;
    std::sort(sortedTypes.begin(), sortedTypes.end());
    m_columns.reserve(sortedTypes.size());

    std::size_t maxAlignment = alignof(Entity);
    std::size_t rowBytes = sizeof(Entity);
    std::size_t paddingBudget = 0U;
    for (const std::type_index& type : sortedTypes) {
        const ComponentTypeInfo& info = typeInfos.at(type);
        const std::size_t colAlign = std::max<std::size_t>(info.alignment, 1U);
        const std::size_t colSize = std::max<std::size_t>(info.size, 1U);
        maxAlignment = std::max(maxAlignment, colAlign);
        rowBytes += colSize;
        paddingBudget += colAlign - 1U;
        m_columns.push_back(Column{type, info, nullptr});
    }

    if (paddingBudget + rowBytes <= kChunkTargetBytes) {
        m_capacity = std::max<std::size_t>(1U, (kChunkTargetBytes - paddingBudget) / rowBytes);
    } else {
        m_capacity = 1U;
    }

    std::vector<std::size_t> columnOffsets;
    columnOffsets.reserve(m_columns.size());
    std::size_t cursor = sizeof(Entity) * m_capacity;
    for (const Column& column : m_columns) {
        const std::size_t colAlign = std::max<std::size_t>(column.typeInfo.alignment, 1U);
        cursor = Memory::AlignUp(cursor, colAlign);
        columnOffsets.push_back(cursor);
        cursor += std::max<std::size_t>(column.typeInfo.size, 1U) * m_capacity;
    }

    m_blockBytes = std::max<std::size_t>(cursor, 1U);
    m_block = m_allocator.Allocate(m_blockBytes, maxAlignment, __FILE__, __LINE__);
    m_entities = static_cast<Entity*>(m_block);
    for (std::size_t row = 0U; row < m_capacity; ++row) {
        m_entities[row] = kInvalidEntity;
    }
    auto* const baseBytes = static_cast<std::byte*>(m_block);
    for (std::size_t i = 0U; i < m_columns.size(); ++i) {
        m_columns[i].buffer = baseBytes + columnOffsets[i];
    }
}

ArchetypeChunk::~ArchetypeChunk() {
    for (std::size_t row = 0U; row < m_count; ++row) {
        DestroyAllColumns(row);
    }
    if (m_block != nullptr) {
        m_allocator.Deallocate(m_block);
        m_block = nullptr;
    }
}

bool ArchetypeChunk::IsFull() const noexcept {
    return m_count >= m_capacity;
}

std::size_t ArchetypeChunk::GetCount() const noexcept {
    return m_count;
}

bool ArchetypeChunk::HasColumn(std::type_index componentType) const {
    const auto it = std::lower_bound(
        m_columns.begin(), m_columns.end(), componentType,
        [](const Column& col, const std::type_index target) { return col.type < target; });
    return it != m_columns.end() && it->type == componentType;
}

const ArchetypeChunk::Column& ArchetypeChunk::GetColumn(std::type_index componentType) const {
    const auto it = std::lower_bound(
        m_columns.begin(), m_columns.end(), componentType,
        [](const Column& col, const std::type_index target) { return col.type < target; });
    AE_ASSERT(it != m_columns.end() && it->type == componentType);
    if (it == m_columns.end() || it->type != componentType) {
        throw std::out_of_range("ArchetypeChunk: component type not present in chunk");
    }
    return *it;
}

std::size_t ArchetypeChunk::ReserveRow(Entity entity) {
    AE_ASSERT(!IsFull());
    if (IsFull()) {
        AE_ERROR("ArchetypeChunk: ReserveRow called on a full chunk (capacity {})", m_capacity);
        return kInvalidRow;
    }
    const std::size_t row = m_count;
    m_entities[row] = entity;
    ++m_count;
    return row;
}

void ArchetypeChunk::ConstructDefault(std::type_index componentType, std::size_t row) {
    const Column& column = GetColumn(componentType);
    column.typeInfo.constructDefault(Offset(column.buffer, column.typeInfo.size, row));
}

void ArchetypeChunk::DestroyComponent(std::type_index componentType, std::size_t row) {
    const Column& column = GetColumn(componentType);
    column.typeInfo.destroy(Offset(column.buffer, column.typeInfo.size, row));
}

void ArchetypeChunk::DestroyAllColumns(std::size_t row) {
    for (const Column& column : m_columns) {
        column.typeInfo.destroy(Offset(column.buffer, column.typeInfo.size, row));
    }
}

Entity ArchetypeChunk::VacateRow(std::size_t row) {
    AE_ASSERT(row < m_count);
    if (row >= m_count) {
        AE_ERROR("ArchetypeChunk: VacateRow received an out-of-range row ({} >= {})", row, m_count);
        return kInvalidEntity;
    }
    const std::size_t lastRow = m_count - 1U;

    Entity movedEntity = kInvalidEntity;
    if (row != lastRow) {
        for (const Column& column : m_columns) {
            void* const destination = Offset(column.buffer, column.typeInfo.size, row);
            void* const source = Offset(column.buffer, column.typeInfo.size, lastRow);
            column.typeInfo.moveConstructAndDestroySource(destination, source);
        }
        movedEntity = m_entities[lastRow];
        m_entities[row] = movedEntity;
    }
    m_entities[lastRow] = kInvalidEntity;
    --m_count;
    return movedEntity;
}

void* ArchetypeChunk::GetComponentPointer(std::type_index componentType, std::size_t row) const {
    return GetColumnView(componentType).At(row);
}

ArchetypeChunk::ColumnView ArchetypeChunk::GetColumnView(std::type_index componentType) const {
    const Column& column = GetColumn(componentType);
    return ColumnView{column.buffer, column.typeInfo.size};
}

Entity ArchetypeChunk::GetEntityAtRow(std::size_t row) const {
    AE_ASSERT(row < m_count);
    if (row >= m_count) {
        AE_ERROR("ArchetypeChunk: GetEntityAtRow received an out-of-range row ({} >= {})", row,
                 m_count);
        return kInvalidEntity;
    }
    return m_entities[row];
}

void ArchetypeChunk::MoveComponentInto(std::type_index componentType, std::size_t sourceRow,
                                       ArchetypeChunk& destination,
                                       std::size_t destinationRow) const {
    void* const sourceSlot = GetComponentPointer(componentType, sourceRow);
    void* const destinationSlot = destination.GetComponentPointer(componentType, destinationRow);
    const Column& column = GetColumn(componentType);
    column.typeInfo.moveConstructAndDestroySource(destinationSlot, sourceSlot);
}

} // namespace AE::Scene::Detail
