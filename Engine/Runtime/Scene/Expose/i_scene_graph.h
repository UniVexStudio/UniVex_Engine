// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "auto_translate_component.h"
#include "process_component.h"
#include "thread_group_component.h"
#include "transform_component.h"
#include "entity.h"
#include "i_entity_manager.h"

namespace AE::Scene {

/// The three inherited object modes as resolved for one entity by the most recent Update().
/// Always fully resolved - never Inherit - so a consumer uses the value as-is.
struct ResolvedObjectModes final {
    TickMode process = TickMode::Running;
    ThreadGroupMode threadGroup = ThreadGroupMode::MainThread;
    LocalizeMode autoTranslate = LocalizeMode::Localized;

    [[nodiscard]] bool operator==(const ResolvedObjectModes&) const = default;
};

/// ISceneGraph is the hierarchical-transform-tree interface: parent/child relationships and
/// dirty-flag-propagated world-space transforms, built on top of IEntityManager's
/// TransformComponent/HierarchyComponent/WorldTransformComponent rather than a
/// separate tree structure (see docs — "Object3D is a thin handle over ECS data"). Stateless:
/// every method takes the IEntityManager it operates on explicitly, so a conforming
/// implementation has no ordering dependency on any specific manager instance's construction.
/// Thread-safety: not thread-safe — every method must be called only from the main/scene
/// thread, matching IEntityManager's own contract.
class ISceneGraph {
public:
    virtual ~ISceneGraph() = default;

    /// Makes `entity` a scene-graph object: adds TransformComponent (set to `localTransform`),
    /// WorldTransformComponent (dirty), and HierarchyComponent (parent = invalid) in one
    /// call, so callers never have to remember all three individually. Debug builds assert that
    /// `entity` is alive, has no scene-graph components, and receives a valid transform; release
    /// builds return without mutation when any precondition is invalid.
    virtual void AttachTransform(IEntityManager& entityManager, Entity entity,
                                     const TransformComponent& localTransform) = 0;

    /// Overwrites `entity`'s authored local transform and marks its WorldTransformComponent
    /// dirty. Debug builds assert that the entity and transform are valid; release builds return
    /// without mutation when the preconditions fail.
    virtual void SetLocalTransform(IEntityManager& entityManager, Entity entity,
                                       const TransformComponent& localTransform) = 0;

    /// Validated discontinuous local placement. Unlike ordinary motion, resets interpolation
    /// for this entity and descendants, so the next Update seeds at the new authoritative pose.
    /// Invalid entity/component/transform input returns false without changing authored data.
    [[nodiscard]] bool TryTeleportLocalTransform(IEntityManager& entityManager, Entity entity,
                                                    const TransformComponent& localTransform);
    /// Discards smoothing history for a live subtree without changing transforms or authored
    /// modes. Base fallback builds a temporary children index; SceneGraph overrides in O(subtree).
    /// Does not invalidate explicit `GetIndexedChildren()` borrows.
    /// The next valid Update seeds both poses even when the transform itself stayed unchanged.
    [[nodiscard]] virtual bool ResetInterpolationSubtree(IEntityManager& entityManager,
                                                         Entity root);

    /// Reparents `child` under `newParent` (or makes it a root if `newParent ==
    /// kInvalidEntity`), marking `child` dirty. A child that changes parent goes after its new
    /// siblings; one given the parent it already has keeps its place. Debug builds assert valid entities/components and
    /// a cycle-free parent chain; release builds return without mutation for invalid input rather
    /// than silently corrupting the hierarchy.
    virtual void SetParent(IEntityManager& entityManager, Entity child, Entity newParent) = 0;

    /// The dirty-flag-propagation pass: recomputes every scene-graph entity's
    /// WorldTransformComponent from its parent chain, root-first. A processed parent's
    /// recomputation unconditionally forces every direct child to recompute too, even if the
    /// child's own dirty flag was false — the correct semantics for propagation, not just
    /// per-entity dirty tracking. Called once per frame by EngineCore::Update().
    virtual void Update(IEntityManager& entityManager) = 0;

    /// Returns every entity whose HierarchyComponent::parent equals `parent`, in sibling order
    /// (HierarchyComponent::siblingOrder; the entity handle breaks a tie).
    [[nodiscard]] virtual std::vector<Entity> GetChildren(IEntityManager& entityManager,
                                                                 Entity parent) = 0;

    /// Non-allocating O(1) view of `parent`'s current children in sibling order. Borrowed span
    /// remains valid until the next hierarchy mutation or `IEntityManager` instance switch.
    [[nodiscard]] virtual std::span<const Entity> GetCachedChildren(IEntityManager& entityManager,
                                                                    Entity parent) {
        m_fallbackChildrenScratch = GetChildren(entityManager, parent);
        return std::span<const Entity>{m_fallbackChildrenScratch};
    }

    /// `entity`'s position among its parent's children (or among the roots), or nothing for an
    /// entity outside the scene graph.
    [[nodiscard]] virtual std::optional<std::size_t> GetSiblingIndex(IEntityManager& entityManager,
                                                                         Entity entity) = 0;

    /// Moves `entity` to position `index` among its siblings, the others keeping their order
    /// around it; an index past the end means last. Returns false, changing nothing, for an
    /// entity outside the scene graph.
    [[nodiscard]] virtual bool SetSiblingIndex(IEntityManager& entityManager, Entity entity,
                                                  std::size_t index) = 0;

    /// The inherited object modes Update() resolved for `entity`, or nothing when the entity was
    /// not part of the last update (not a scene-graph object, or created since).
    ///
    /// WHY CONSUMERS ASK HERE RATHER THAN READING THE COMPONENT. The resolved answer is written
    /// onto a ProcessComponent / AutoTranslateComponent only when the entity carries one.
    /// An entity without the component still HAS an answer - inherited from its ancestors - and a
    /// consumer that read only the component would ignore it: a label with no Auto Translate
    /// component under a Disabled menu would still be translated, which is exactly the
    /// inheritance the mode promises. This returns the answer for every object, carrier or not.
    [[nodiscard]] virtual std::optional<ResolvedObjectModes> TryGetResolvedObjectModes(
        Entity entity) const = 0;

protected:
    [[nodiscard]] static SceneGraphWriteAccess GetCacheWriteAccess() noexcept { return {}; }

private:
    std::vector<Entity> m_fallbackChildrenScratch;
};

} // namespace AE::Scene
