// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <cstddef>
#include <span>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "i_allocator.h"
#include "component_type_info.h"
#include "entity.h"

namespace AE::Scene::Detail {

/// Target contiguous chunk allocation size (16 KB, L1/L2 cache-friendly). When a single entity
/// row exceeds 16 KB, one chunk expands cleanly to hold a single row.
inline constexpr std::size_t kChunkTargetBytes = 16384U;

/// Sentinel row returned by ReserveRow() if called on a full chunk.
inline constexpr std::size_t kInvalidRow = static_cast<std::size_t>(-1);

/// ArchetypeChunk stores a packed SoA block of entities + component columns inside ONE single
/// contiguous `IAllocator::Allocate()` slab (~16 KB). Eliminates per-column heap allocations and
/// per-chunk unordered_map bucket overhead.
/// Thread-safety: not thread-safe — owned entirely by its Archetype on the main/scene thread.
class ArchetypeChunk final {
public:
    ArchetypeChunk(Memory::IAllocator& allocator, const std::vector<std::type_index>& componentTypes,
                   const std::unordered_map<std::type_index, ComponentTypeInfo>& typeInfos);
    ~ArchetypeChunk();

    ArchetypeChunk(const ArchetypeChunk&) = delete;
    ArchetypeChunk& operator=(const ArchetypeChunk&) = delete;
    ArchetypeChunk(ArchetypeChunk&&) = delete;
    ArchetypeChunk& operator=(ArchetypeChunk&&) = delete;

    [[nodiscard]] bool IsFull() const noexcept;
    [[nodiscard]] std::size_t GetCount() const noexcept;
    [[nodiscard]] std::size_t GetCapacity() const noexcept { return m_capacity; }
    [[nodiscard]] std::size_t GetAllocatedBlockBytes() const noexcept { return m_blockBytes; }
    [[nodiscard]] bool HasColumn(std::type_index componentType) const;

    [[nodiscard]] std::span<const Entity> GetEntities() const noexcept {
        return {m_entities, m_count};
    }

    [[nodiscard]] std::size_t ReserveRow(Entity entity);

    void ConstructDefault(std::type_index componentType, std::size_t row);
    void DestroyComponent(std::type_index componentType, std::size_t row);
    void DestroyAllColumns(std::size_t row);
    [[nodiscard]] Entity VacateRow(std::size_t row);

    [[nodiscard]] void* GetComponentPointer(std::type_index componentType, std::size_t row) const;

    struct ColumnView final {
        void* base = nullptr;
        std::size_t stride = 0U;

        [[nodiscard]] void* At(std::size_t row) const noexcept {
            return static_cast<std::byte*>(base) + (stride * row);
        }
    };

    [[nodiscard]] ColumnView GetColumnView(std::type_index componentType) const;
    [[nodiscard]] Entity GetEntityAtRow(std::size_t row) const;
    void MoveComponentInto(std::type_index componentType, std::size_t sourceRow, ArchetypeChunk& destination,
                           std::size_t destinationRow) const;

private:
    struct Column {
        std::type_index type{typeid(void)};
        ComponentTypeInfo typeInfo{};
        void* buffer = nullptr;
    };

    [[nodiscard]] const Column& GetColumn(std::type_index componentType) const;

    Memory::IAllocator& m_allocator;
    void* m_block = nullptr;
    std::size_t m_blockBytes = 0U;
    std::size_t m_capacity = 0U;
    Entity* m_entities = nullptr;
    std::vector<Column> m_columns;
    std::size_t m_count = 0U;
};

} // namespace AE::Scene::Detail
