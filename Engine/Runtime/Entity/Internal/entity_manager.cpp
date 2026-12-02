// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "entity_manager.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <utility>

#include "archetype.h"
#include "archetype_chunk.h"
#include "archetype_signature.h"
#include "engine_assert.h"
#include "entity_lifecycle_events.h"
#include "hash.h"
#include "hierarchy_component.h"

namespace AE::Scene {

namespace {

/// Where one alive entity currently lives: which archetype, which of its chunks, which row.
struct EntityRecord {
    std::uint32_t generation = 0;
    bool alive = false;
    bool destroying = false;
    Detail::Archetype* archetype = nullptr;
    std::size_t chunkIndex = 0;
    std::size_t row = 0;
};

struct CachedQueryEntry final {
    std::vector<std::type_index> sortedTypes;
    std::uint64_t builtArchetypeVersion = 0U;
    std::vector<Detail::Archetype*> matchingArchetypes;
};

[[nodiscard]] std::size_t HashSortedTypes(const std::span<const std::type_index> sorted) noexcept {
    std::size_t combined = 0U;
    for (const std::type_index& type : sorted) {
        Utilities::HashCombine(combined, type.hash_code());
    }
    return combined;
}

} // namespace

struct EntityManager::Impl {
    Impl(Memory::IAllocator& allocatorIn, Events::IEventSystem& eventSystemIn)
        : allocator(allocatorIn), eventSystem(eventSystemIn),
          hierarchyTypeIndex(typeid(HierarchyComponent)) {}

    Memory::IAllocator& allocator;
    Events::IEventSystem& eventSystem;
    std::type_index hierarchyTypeIndex;
    std::unordered_map<std::type_index, ComponentTypeInfo> typeInfos;
    std::vector<EntityRecord> records;
    std::vector<std::uint32_t> freeIndices;
    std::unordered_map<Detail::ArchetypeSignature, std::unique_ptr<Detail::Archetype>> archetypes;
    std::unordered_map<std::size_t, std::vector<CachedQueryEntry>> queryCache;
    std::size_t liveEntityCount = 0U;
    std::uint64_t archetypeVersion = 1U;
    std::uint64_t hierarchyVersion = 1U;

    [[nodiscard]] Detail::Archetype& FindOrCreateArchetype(const Detail::ArchetypeSignature& signature) {
        const auto archetypeIt = archetypes.find(signature);
        if (archetypeIt != archetypes.end()) {
            return *archetypeIt->second;
        }
        auto archetype = std::make_unique<Detail::Archetype>(signature, allocator, typeInfos);
        Detail::Archetype& archetypeRef = *archetype;
        archetypes.emplace(signature, std::move(archetype));
        ++archetypeVersion;
        return archetypeRef;
    }

    void MaybeBumpHierarchyVersion(std::span<const std::type_index> componentTypes,
                                   const bool isSceneGraphAccess) noexcept {
        if (isSceneGraphAccess) {
            return;
        }
        for (const std::type_index& type : componentTypes) {
            if (type == hierarchyTypeIndex) {
                ++hierarchyVersion;
                return;
            }
        }
    }

    [[nodiscard]] const std::vector<Detail::Archetype*>& ResolveMatchingArchetypes(
        std::span<const std::type_index> componentTypes) {
        std::array<std::type_index, 16U> stackSorted{
            typeid(void), typeid(void), typeid(void), typeid(void), typeid(void), typeid(void),
            typeid(void), typeid(void), typeid(void), typeid(void), typeid(void), typeid(void),
            typeid(void), typeid(void), typeid(void), typeid(void)};
        std::vector<std::type_index> heapSorted;
        std::span<std::type_index> sortedSpan;
        if (componentTypes.size() <= stackSorted.size()) {
            std::copy(componentTypes.begin(), componentTypes.end(), stackSorted.begin());
            sortedSpan = std::span<std::type_index>{stackSorted.data(), componentTypes.size()};
        } else {
            heapSorted.assign(componentTypes.begin(), componentTypes.end());
            sortedSpan = heapSorted;
        }
        std::sort(sortedSpan.begin(), sortedSpan.end());

        const std::size_t hash = HashSortedTypes(sortedSpan);
        std::vector<CachedQueryEntry>& bucket = queryCache[hash];
        for (CachedQueryEntry& entry : bucket) {
            if (entry.sortedTypes.size() == sortedSpan.size() &&
                std::equal(sortedSpan.begin(), sortedSpan.end(), entry.sortedTypes.begin())) {
                if (entry.builtArchetypeVersion != archetypeVersion) {
                    const Detail::ArchetypeSignature requested(entry.sortedTypes);
                    entry.matchingArchetypes.clear();
                    for (auto& [sig, archetype] : archetypes) {
                        static_cast<void>(sig);
                        if (archetype->GetSignature().IsSupersetOf(requested)) {
                            entry.matchingArchetypes.push_back(archetype.get());
                        }
                    }
                    entry.builtArchetypeVersion = archetypeVersion;
                }
                return entry.matchingArchetypes;
            }
        }

        CachedQueryEntry created;
        created.sortedTypes.assign(sortedSpan.begin(), sortedSpan.end());
        const Detail::ArchetypeSignature requested(created.sortedTypes);
        for (auto& [sig, archetype] : archetypes) {
            static_cast<void>(sig);
            if (archetype->GetSignature().IsSupersetOf(requested)) {
                created.matchingArchetypes.push_back(archetype.get());
            }
        }
        created.builtArchetypeVersion = archetypeVersion;
        bucket.push_back(std::move(created));
        return bucket.back().matchingArchetypes;
    }
};

EntityManager::EntityManager(Memory::IAllocator& allocator, Events::IEventSystem& eventSystem)
    : m_impl(std::make_unique<Impl>(allocator, eventSystem)) {}

EntityManager::~EntityManager() = default;

Entity EntityManager::CreateEntity() {
    std::uint32_t index;
    if (!m_impl->freeIndices.empty()) {
        index = m_impl->freeIndices.back();
        m_impl->freeIndices.pop_back();
    } else {
        index = static_cast<std::uint32_t>(m_impl->records.size());
        m_impl->records.emplace_back();
    }

    EntityRecord& record = m_impl->records[index];
    record.alive = true;
    const Entity entity{index, record.generation};

    Detail::Archetype& emptyArchetype = m_impl->FindOrCreateArchetype(Detail::ArchetypeSignature{});
    const Detail::Archetype::Location location = emptyArchetype.ReserveEntity(entity);
    record.archetype = &emptyArchetype;
    record.chunkIndex = location.chunkIndex;
    record.row = location.row;
    ++m_impl->liveEntityCount;

    m_impl->eventSystem.Publish(EntityCreatedEvent{entity});
    return entity;
}

void EntityManager::DestroyEntity(Entity entity) {
    if (!IsAlive(entity)) {
        AE_ASSERT(IsAlive(entity));
        return;
    }
    if (m_impl->records[entity.index].destroying) {
        return;
    }
    m_impl->records[entity.index].destroying = true;

    m_impl->eventSystem.Publish(EntityDestroyedEvent{entity});

    if (!IsAlive(entity)) {
        return;
    }
    EntityRecord& record = m_impl->records[entity.index];
    if (record.archetype->GetSignature().Contains(m_impl->hierarchyTypeIndex)) {
        ++m_impl->hierarchyVersion;
    }
    const Detail::Archetype::Location location{record.chunkIndex, record.row};
    const Entity movedEntity = record.archetype->DestroyEntityAt(location);
    if (movedEntity != kInvalidEntity) {
        m_impl->records[movedEntity.index].row = record.row;
    }

    record.alive = false;
    record.destroying = false;
    record.archetype = nullptr;
    ++record.generation;
    m_impl->freeIndices.push_back(entity.index);
    if (m_impl->liveEntityCount > 0U) {
        --m_impl->liveEntityCount;
    }
}

bool EntityManager::IsAlive(Entity entity) const noexcept {
    if (entity.index >= m_impl->records.size()) {
        return false;
    }
    const EntityRecord& record = m_impl->records[entity.index];
    return record.alive && record.generation == entity.generation;
}

std::size_t EntityManager::GetEntityCount() const noexcept {
    return m_impl->liveEntityCount;
}

std::uint64_t EntityManager::GetArchetypeVersion() const noexcept {
    return m_impl->archetypeVersion;
}

std::uint64_t EntityManager::GetHierarchyVersion() const noexcept {
    return m_impl->hierarchyVersion;
}

std::vector<std::type_index> EntityManager::GetComponentTypes(Entity entity) const {
    if (!IsAlive(entity)) {
        AE_ASSERT(IsAlive(entity));
        return {};
    }
    return m_impl->records[entity.index].archetype->GetSignature().GetTypes();
}

void* EntityManager::AddComponentErased(Entity entity, std::type_index componentType,
                                        const ComponentTypeInfo& typeInfo) {
    AE_ASSERT(IsAlive(entity));
    EntityRecord& record = m_impl->records[entity.index];
    Detail::Archetype& oldArchetype = *record.archetype;
    AE_ASSERT(!oldArchetype.GetSignature().Contains(componentType));

    m_impl->typeInfos.emplace(componentType, typeInfo);
    if (componentType == m_impl->hierarchyTypeIndex) {
        ++m_impl->hierarchyVersion;
    }

    const Detail::ArchetypeSignature newSignature = oldArchetype.GetSignature().With(componentType);
    Detail::Archetype& newArchetype = m_impl->FindOrCreateArchetype(newSignature);

    const Detail::Archetype::Location oldLocation{record.chunkIndex, record.row};
    const Detail::Archetype::Location newLocation = newArchetype.ReserveEntity(entity);
    Detail::ArchetypeChunk& oldChunk = oldArchetype.GetChunk(oldLocation.chunkIndex);
    Detail::ArchetypeChunk& newChunk = newArchetype.GetChunk(newLocation.chunkIndex);

    for (const std::type_index& type : oldArchetype.GetSignature().GetTypes()) {
        oldChunk.MoveComponentInto(type, oldLocation.row, newChunk, newLocation.row);
    }

    const Entity movedEntity = oldArchetype.VacateWithoutDestroy(oldLocation);
    if (movedEntity != kInvalidEntity) {
        m_impl->records[movedEntity.index].row = oldLocation.row;
    }

    record.archetype = &newArchetype;
    record.chunkIndex = newLocation.chunkIndex;
    record.row = newLocation.row;

    return newChunk.GetComponentPointer(componentType, newLocation.row);
}

void EntityManager::RemoveComponentErased(Entity entity, std::type_index componentType) {
    if (!IsAlive(entity)) {
        AE_ASSERT(IsAlive(entity));
        return;
    }
    EntityRecord& record = m_impl->records[entity.index];
    Detail::Archetype& oldArchetype = *record.archetype;
    if (!oldArchetype.GetSignature().Contains(componentType)) {
        AE_ASSERT(oldArchetype.GetSignature().Contains(componentType));
        return;
    }
    if (componentType == m_impl->hierarchyTypeIndex) {
        ++m_impl->hierarchyVersion;
    }

    const Detail::ArchetypeSignature newSignature = oldArchetype.GetSignature().Without(componentType);
    Detail::Archetype& newArchetype = m_impl->FindOrCreateArchetype(newSignature);

    const Detail::Archetype::Location oldLocation{record.chunkIndex, record.row};
    const Detail::Archetype::Location newLocation = newArchetype.ReserveEntity(entity);
    Detail::ArchetypeChunk& oldChunk = oldArchetype.GetChunk(oldLocation.chunkIndex);
    Detail::ArchetypeChunk& newChunk = newArchetype.GetChunk(newLocation.chunkIndex);

    for (const std::type_index& type : newSignature.GetTypes()) {
        oldChunk.MoveComponentInto(type, oldLocation.row, newChunk, newLocation.row);
    }
    oldChunk.DestroyComponent(componentType, oldLocation.row);

    const Entity movedEntity = oldArchetype.VacateWithoutDestroy(oldLocation);
    if (movedEntity != kInvalidEntity) {
        m_impl->records[movedEntity.index].row = oldLocation.row;
    }

    record.archetype = &newArchetype;
    record.chunkIndex = newLocation.chunkIndex;
    record.row = newLocation.row;
}

bool EntityManager::HasComponentErased(Entity entity, std::type_index componentType) const {
    if (!IsAlive(entity)) {
        AE_ASSERT(IsAlive(entity));
        return false;
    }
    return m_impl->records[entity.index].archetype->GetSignature().Contains(componentType);
}

void* EntityManager::GetComponentErased(Entity entity, std::type_index componentType) {
    AE_ASSERT(IsAlive(entity));
    if (componentType == m_impl->hierarchyTypeIndex) {
        ++m_impl->hierarchyVersion;
    }
    const EntityRecord& record = m_impl->records[entity.index];
    AE_ASSERT(record.archetype->GetSignature().Contains(componentType));
    return record.archetype->GetChunk(record.chunkIndex).GetComponentPointer(componentType, record.row);
}

const void* EntityManager::GetComponentConstErased(Entity entity,
                                                   std::type_index componentType) const {
    AE_ASSERT(IsAlive(entity));
    const EntityRecord& record = m_impl->records[entity.index];
    AE_ASSERT(record.archetype->GetSignature().Contains(componentType));
    return record.archetype->GetChunk(record.chunkIndex).GetComponentPointer(componentType, record.row);
}

void* EntityManager::GetComponentSceneGraphErased(Entity entity, std::type_index componentType) {
    AE_ASSERT(IsAlive(entity));
    const EntityRecord& record = m_impl->records[entity.index];
    AE_ASSERT(record.archetype->GetSignature().Contains(componentType));
    return record.archetype->GetChunk(record.chunkIndex).GetComponentPointer(componentType, record.row);
}

void EntityManager::ForEachErased(
    const std::vector<std::type_index>& componentTypes,
    const std::function<void(Entity, const std::vector<void*>&)>& callback) {
    std::vector<void*> pointers(componentTypes.size());
    ForEachSpanErased(
        componentTypes,
        [&callback, &pointers](Entity entity, std::span<void* const> spanPtrs) {
            for (std::size_t i = 0U; i < spanPtrs.size(); ++i) {
                pointers[i] = spanPtrs[i];
            }
            callback(entity, pointers);
        },
        /*isSceneGraphAccess=*/false);
}

void EntityManager::ForEachSpanErased(
    const std::span<const std::type_index> componentTypes,
    const std::function<void(Entity, std::span<void* const>)>& callback,
    const bool isSceneGraphAccess) {
    m_impl->MaybeBumpHierarchyVersion(componentTypes, isSceneGraphAccess);
    const std::vector<Detail::Archetype*>& matches = m_impl->ResolveMatchingArchetypes(componentTypes);
    if (matches.empty()) {
        return;
    }

    // Snapshot matching Archetype* pointers in case a callback mutates queries indirectly.
    std::array<Detail::Archetype*, 32U> stackArchetypes{};
    std::vector<Detail::Archetype*> heapArchetypes;
    std::span<Detail::Archetype* const> activeMatches;
    if (matches.size() <= stackArchetypes.size()) {
        std::copy(matches.begin(), matches.end(), stackArchetypes.begin());
        activeMatches = std::span<Detail::Archetype* const>{stackArchetypes.data(), matches.size()};
    } else {
        heapArchetypes = matches;
        activeMatches = heapArchetypes;
    }

    std::array<Detail::ArchetypeChunk::ColumnView, 16U> stackViews{};
    std::array<void*, 16U> stackPointers{};
    std::vector<Detail::ArchetypeChunk::ColumnView> heapViews;
    std::vector<void*> heapPointers;
    Detail::ArchetypeChunk::ColumnView* views = nullptr;
    void** pointers = nullptr;
    if (componentTypes.size() <= stackViews.size()) {
        views = stackViews.data();
        pointers = stackPointers.data();
    } else {
        heapViews.resize(componentTypes.size());
        heapPointers.resize(componentTypes.size());
        views = heapViews.data();
        pointers = heapPointers.data();
    }

    const std::size_t typeCount = componentTypes.size();
    const std::span<void* const> pointerSpan{pointers, typeCount};
    for (Detail::Archetype* const archetype : activeMatches) {
        archetype->ForEachChunk([&](Detail::ArchetypeChunk& chunk, const std::size_t count) {
            for (std::size_t i = 0U; i < typeCount; ++i) {
                views[i] = chunk.GetColumnView(componentTypes[i]);
            }
            const std::span<const Entity> entities = chunk.GetEntities();
            for (std::size_t row = 0U; row < count; ++row) {
                for (std::size_t i = 0U; i < typeCount; ++i) {
                    pointers[i] = views[i].At(row);
                }
                callback(entities[row], pointerSpan);
            }
        });
    }
}

void EntityManager::ForEachChunkSpanErased(
    const std::span<const std::type_index> componentTypes,
    const std::function<void(std::span<const Entity>, std::span<void* const>)>& callback) {
    m_impl->MaybeBumpHierarchyVersion(componentTypes, /*isSceneGraphAccess=*/false);
    const std::vector<Detail::Archetype*>& matches = m_impl->ResolveMatchingArchetypes(componentTypes);
    if (matches.empty()) {
        return;
    }

    std::vector<Detail::Archetype*> activeMatches = matches;
    std::array<void*, 16U> stackBases{};
    std::vector<void*> heapBases;
    void** bases = nullptr;
    if (componentTypes.size() <= stackBases.size()) {
        bases = stackBases.data();
    } else {
        heapBases.resize(componentTypes.size());
        bases = heapBases.data();
    }
    const std::size_t typeCount = componentTypes.size();
    const std::span<void* const> baseSpan{bases, typeCount};
    for (Detail::Archetype* const archetype : activeMatches) {
        archetype->ForEachChunk([&](Detail::ArchetypeChunk& chunk, const std::size_t /*count*/) {
            for (std::size_t i = 0U; i < typeCount; ++i) {
                bases[i] = chunk.GetColumnView(componentTypes[i]).base;
            }
            callback(chunk.GetEntities(), baseSpan);
        });
    }
}

} // namespace AE::Scene
