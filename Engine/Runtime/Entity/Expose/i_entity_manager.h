// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <typeindex>
#include <utility>
#include <vector>

#include "component_access.h"
#include "component_type_info.h"
#include "engine_assert.h"
#include "entity.h"
#include "entity_view.h"
#include "parallel_for.h"
#include "world_transform_component.h"

namespace AE::Scene {

namespace Detail {

template <typename... TComponents, typename TFunc, std::size_t... Is>
void InvokeForEachCallback(TFunc& callback, Entity entity, std::span<void* const> pointers,
                           std::index_sequence<Is...>) {
    static_cast<void>(pointers);
    callback(entity, *static_cast<TComponents*>(pointers[Is])...);
}

template <typename... TComponents, typename TFunc, std::size_t... Is>
void InvokeForEachChunkCallback(TFunc& callback, std::span<const Entity> entities,
                                std::span<void* const> bases, std::index_sequence<Is...>) {
    static_cast<void>(bases);
    callback(entities,
             std::span<TComponents>{static_cast<TComponents*>(bases[Is]), entities.size()}...);
}

} // namespace Detail

class IEntityManager;

/// Reusable cached-query helper binding an `IEntityManager&` and a fixed component type list.
template <typename... TComponents>
class EntityQuery final {
public:
    explicit EntityQuery(IEntityManager& entityManager) noexcept
        : m_entityManager(entityManager) {}

    template <typename TFunc>
    void ForEach(TFunc&& callback) const;

    template <typename TFunc>
    void ForEachChunk(TFunc&& callback) const;

    template <typename TFunc>
    void ParallelForEach(Threading::IThreadPool& pool, TFunc&& callback,
                         std::size_t minChunkBatch = 1U) const;

    [[nodiscard]] std::size_t Count() const;

private:
    IEntityManager& m_entityManager;
};

/// IEntityManager is the archetype ECS interface: entity lifecycle (create/destroy),
/// component attachment, and multi-component queries.
/// Thread-safety: structural mutations and single-threaded queries must run from the main/scene
/// thread; `ParallelForEach` dispatches read/write chunk spans across worker threads safely when
/// callbacks only touch their disjoint chunk rows and make no structural changes.
class IEntityManager {
public:
    virtual ~IEntityManager() = default;

    /// Creates a new, component-less entity and publishes EntityCreatedEvent.
    [[nodiscard]] virtual Entity CreateEntity() = 0;

    /// Destroys `entity`, destroying every component it owns and publishing EntityDestroyedEvent.
    virtual void DestroyEntity(Entity entity) = 0;

    /// True iff `entity`'s generation matches the current occupant of its index slot.
    [[nodiscard]] virtual bool IsAlive(Entity entity) const noexcept = 0;

    /// Number of currently-alive entities.
    [[nodiscard]] virtual std::size_t GetEntityCount() const noexcept = 0;

    /// Monotonically increases when a new archetype is created.
    [[nodiscard]] virtual std::uint64_t GetArchetypeVersion() const noexcept { return 0U; }

    /// Monotonically increases when HierarchyComponent structure or mutable access occurs outside SceneGraph.
    [[nodiscard]] virtual std::uint64_t GetHierarchyVersion() const noexcept { return 0U; }

    /// Returns the std::type_index of every component `entity` currently has.
    [[nodiscard]] virtual std::vector<std::type_index> GetComponentTypes(Entity entity) const = 0;

    template <typename T, typename... TArgs>
    PublicComponent<T>& AddComponent(Entity entity, TArgs&&... args) {
        void* const slot =
            AddComponentErased(entity, std::type_index(typeid(T)), MakeComponentTypeInfo<T>());
        return *(::new (slot) T(std::forward<TArgs>(args)...));
    }

    [[nodiscard]] void* AddComponent(Entity entity, std::type_index componentType,
                                     const ComponentTypeInfo& typeInfo) {
        // Runtime-derived caches are not generic authoring/serialization destinations.
        if (componentType == std::type_index(typeid(WorldTransformComponent))) {
            return nullptr;
        }
        void* const slot = AddComponentErased(entity, componentType, typeInfo);
        typeInfo.constructDefault(slot);
        return slot;
    }

    template <typename T>
    void RemoveComponent(Entity entity) {
        RemoveComponentErased(entity, std::type_index(typeid(T)));
    }

    void RemoveComponent(Entity entity, std::type_index componentType) {
        RemoveComponentErased(entity, componentType);
    }

    template <typename T>
    [[nodiscard]] bool HasComponent(Entity entity) const {
        return HasComponentErased(entity, std::type_index(typeid(T)));
    }

    [[nodiscard]] bool HasComponent(Entity entity, std::type_index componentType) const {
        return IsAlive(entity) && HasComponentErased(entity, componentType);
    }

    template <typename T>
    [[nodiscard]] PublicComponent<T>& GetComponent(Entity entity) {
        return *static_cast<PublicComponent<T>*>(
            GetComponentErased(entity, std::type_index(typeid(T))));
    }

    template <typename T>
    [[nodiscard]] T& GetSceneGraphComponent(Entity entity, SceneGraphWriteAccess) {
        return *static_cast<T*>(
            GetComponentSceneGraphErased(entity, std::type_index(typeid(T))));
    }

    template <typename T>
    [[nodiscard]] const T& GetComponent(Entity entity) const {
        return *static_cast<const T*>(
            GetComponentConstErased(entity, std::type_index(typeid(T))));
    }

    [[nodiscard]] void* GetComponentPointer(Entity entity, std::type_index componentType) {
        if (!IsAlive(entity)) {
            AE_ASSERT(IsAlive(entity));
            return nullptr;
        }
        if (!HasComponentErased(entity, componentType)) {
            AE_ASSERT(HasComponentErased(entity, componentType));
            return nullptr;
        }
        if (componentType == std::type_index(typeid(WorldTransformComponent))) {
            return nullptr;
        }
        return GetComponentErased(entity, componentType);
    }

    [[nodiscard]] const void* GetComponentPointer(Entity entity,
                                                  std::type_index componentType) const {
        if (!IsAlive(entity) || !HasComponentErased(entity, componentType)) {
            AE_ASSERT(IsAlive(entity) && HasComponentErased(entity, componentType));
            return nullptr;
        }
        return GetComponentConstErased(entity, componentType);
    }

    /// Invokes `callback(Entity, TComponents&...)` once per matching entity with zero heap query allocations.
    template <typename... TComponents, typename TFunc>
    void ForEach(TFunc&& callback) {
        const std::array<std::type_index, sizeof...(TComponents)> types{
            std::type_index(typeid(TComponents))...};
        ForEachSpanErased(
            types,
            [&callback](Entity entity, std::span<void* const> pointers) {
                Detail::InvokeForEachCallback<PublicComponent<TComponents>...>(
                    callback, entity, pointers, std::index_sequence_for<TComponents...>{});
            },
            /*isSceneGraphAccess=*/false);
    }

    /// Same stable-archetype iteration rule, with SceneGraph authority (never invalidates SceneGraph cache).
    template <typename... TComponents, typename TFunc>
    void ForEachSceneGraph(SceneGraphWriteAccess, TFunc&& callback) {
        const std::array<std::type_index, sizeof...(TComponents)> types{
            std::type_index(typeid(TComponents))...};
        ForEachSpanErased(
            types,
            [&callback](Entity entity, std::span<void* const> pointers) {
                Detail::InvokeForEachCallback<TComponents...>(
                    callback, entity, pointers, std::index_sequence_for<TComponents...>{});
            },
            /*isSceneGraphAccess=*/true);
    }

    /// Direct contiguous SoA chunk iteration: invokes `callback(std::span<const Entity>, std::span<T>...)`.
    template <typename... TComponents, typename TFunc>
    void ForEachChunk(TFunc&& callback) {
        const std::array<std::type_index, sizeof...(TComponents)> types{
            std::type_index(typeid(TComponents))...};
        ForEachChunkSpanErased(
            types, [&callback](std::span<const Entity> entities, std::span<void* const> bases) {
                Detail::InvokeForEachChunkCallback<PublicComponent<TComponents>...>(
                    callback, entities, bases, std::index_sequence_for<TComponents...>{});
            });
    }

    /// Dispatches chunk-level iteration across `pool` worker threads via `Threading::ParallelFor`.
    template <typename... TComponents, typename TFunc>
    void ParallelForEach(Threading::IThreadPool& pool, TFunc&& callback,
                         const std::size_t minChunkBatch = 1U) {
        struct ChunkSlice final {
            std::span<const Entity> entities;
            std::array<void*, sizeof...(TComponents)> bases{};
        };
        std::vector<ChunkSlice> slices;
        const std::array<std::type_index, sizeof...(TComponents)> types{
            std::type_index(typeid(TComponents))...};
        ForEachChunkSpanErased(types, [&slices](std::span<const Entity> entities,
                                                std::span<void* const> bases) {
            ChunkSlice slice;
            slice.entities = entities;
            for (std::size_t i = 0U; i < sizeof...(TComponents); ++i) {
                slice.bases[i] = bases[i];
            }
            slices.push_back(slice);
        });
        Threading::ParallelFor(
            pool, 0U, slices.size(),
            [&slices, &callback](const std::size_t chunkIdx) {
                const ChunkSlice& slice = slices[chunkIdx];
                for (std::size_t row = 0U; row < slice.entities.size(); ++row) {
                    const std::array<void*, sizeof...(TComponents)> rowPtrs = [&]<std::size_t... Is>(
                        std::index_sequence<Is...>) {
                        return std::array<void*, sizeof...(TComponents)>{
                            static_cast<void*>(static_cast<PublicComponent<TComponents>*>(
                                                   slice.bases[Is]) +
                                               row)...};
                    }(std::index_sequence_for<TComponents...>{});
                    Detail::InvokeForEachCallback<PublicComponent<TComponents>...>(
                        callback, slice.entities[row], rowPtrs,
                        std::index_sequence_for<TComponents...>{});
                }
            },
            minChunkBatch);
    }

    template <typename... TComponents>
    [[nodiscard]] EntityQuery<TComponents...> CreateQuery() noexcept {
        return EntityQuery<TComponents...>{*this};
    }

    template <typename... TComponents>
    [[nodiscard]] EntityView<TComponents...> View() {
        std::vector<typename EntityView<TComponents...>::Row> rows;
        const std::array<std::type_index, sizeof...(TComponents)> types{
            std::type_index(typeid(TComponents))...};
        ForEachSpanErased(
            types,
            [&rows](const Entity entity, std::span<void* const> pointers) {
                std::vector<void*> ptrVec(pointers.begin(), pointers.end());
                rows.push_back(Detail::MakeViewRow<TComponents...>(
                    entity, ptrVec, std::index_sequence_for<TComponents...>{}));
            },
            /*isSceneGraphAccess=*/false);
        return EntityView<TComponents...>{std::move(rows)};
    }

protected:
    [[nodiscard]] virtual void* AddComponentErased(Entity entity, std::type_index componentType,
                                                   const ComponentTypeInfo& typeInfo) = 0;
    virtual void RemoveComponentErased(Entity entity, std::type_index componentType) = 0;
    [[nodiscard]] virtual bool HasComponentErased(Entity entity, std::type_index componentType) const = 0;
    [[nodiscard]] virtual void* GetComponentErased(Entity entity, std::type_index componentType) = 0;

    [[nodiscard]] virtual const void* GetComponentConstErased(Entity entity,
                                                              std::type_index componentType) const {
        return const_cast<IEntityManager*>(this)->GetComponentErased(entity, componentType);
    }

    [[nodiscard]] virtual void* GetComponentSceneGraphErased(Entity entity,
                                                             std::type_index componentType) {
        return GetComponentErased(entity, componentType);
    }

    virtual void ForEachErased(
        const std::vector<std::type_index>& componentTypes,
        const std::function<void(Entity, const std::vector<void*>&)>& callback) = 0;

    virtual void ForEachSpanErased(
        std::span<const std::type_index> componentTypes,
        const std::function<void(Entity, std::span<void* const>)>& callback,
        bool /*isSceneGraphAccess*/) {
        std::vector<std::type_index> types(componentTypes.begin(), componentTypes.end());
        ForEachErased(types, [&callback](Entity entity, const std::vector<void*>& pointers) {
            callback(entity, std::span<void* const>{pointers.data(), pointers.size()});
        });
    }

    virtual void ForEachChunkSpanErased(
        std::span<const std::type_index> /*componentTypes*/,
        const std::function<void(std::span<const Entity>, std::span<void* const>)>& /*callback*/) {}
};

template <typename... TComponents>
template <typename TFunc>
void EntityQuery<TComponents...>::ForEach(TFunc&& callback) const {
    m_entityManager.ForEach<TComponents...>(std::forward<TFunc>(callback));
}

template <typename... TComponents>
template <typename TFunc>
void EntityQuery<TComponents...>::ForEachChunk(TFunc&& callback) const {
    m_entityManager.ForEachChunk<TComponents...>(std::forward<TFunc>(callback));
}

template <typename... TComponents>
template <typename TFunc>
void EntityQuery<TComponents...>::ParallelForEach(Threading::IThreadPool& pool, TFunc&& callback,
                                                  const std::size_t minChunkBatch) const {
    m_entityManager.ParallelForEach<TComponents...>(pool, std::forward<TFunc>(callback),
                                                    minChunkBatch);
}

template <typename... TComponents>
std::size_t EntityQuery<TComponents...>::Count() const {
    std::size_t total = 0U;
    ForEachChunk([&total](std::span<const Entity> entities, auto...) { total += entities.size(); });
    return total;
}

} // namespace AE::Scene
