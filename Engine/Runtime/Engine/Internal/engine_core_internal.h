// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "adaptive_render_resolution.h"
#include "engine_config.h"
#include "i_entity_manager.h"
#include "i_scene_graph.h"
#include "presentation_layout.h"
#include "process_component.h"

namespace AE::Core::Internal {

#if defined(__ANDROID__)
inline constexpr Window::AdaptiveRenderResolutionLimits kAdaptiveRenderResolutionLimits{
    Window::kMaximumAndroidSurfaceAxis, Window::kMaximumAndroidRenderTargetPixels};
#else
// Keep large desktop displays sharp up to 4K while bounding worst-case offscreen allocations.
inline constexpr Window::AdaptiveRenderResolutionLimits kAdaptiveRenderResolutionLimits{
    8192U, 3840ULL * 2160ULL};
#endif

[[nodiscard]] inline Window::PresentationLayout ComputeWindowPresentationLayout(
    const EngineConfig& config, const std::uint32_t framebufferWidth,
    const std::uint32_t framebufferHeight) noexcept {
    return Window::ComputePresentationLayout(framebufferWidth, framebufferHeight, config.windowWidth,
                                             config.windowHeight, config.aspectPolicy,
                                             config.integerOnlyScaling);
}

/// The process mode the scene graph resolved for `entity` on its last update, or the hierarchy
/// default for an entity it has not seen yet (created since, or not a scene-graph object). Asking the
/// scene graph rather than the entity's own ProcessComponent is what makes an entity with no
/// component inherit its ancestors' answer instead of silently ignoring it.
[[nodiscard]] inline Scene::TickMode ResolvedTickMode(const Scene::ISceneGraph& sceneGraph,
                                                      const Scene::Entity entity) {
    const std::optional<Scene::ResolvedObjectModes> modes =
        sceneGraph.TryGetResolvedObjectModes(entity);
    return modes.has_value() ? modes->process : Scene::TickMode::Running;
}

/// An entity's own ordering key, or 0 when it carries no ProcessComponent. Priorities are
/// authored per entity and deliberately NOT inherited: a whole subtree sharing its root's priority
/// would make it impossible to order anything inside it.
[[nodiscard]] inline Scene::ProcessComponent ProcessSettings(
    const Scene::IEntityManager& entityManager, const Scene::Entity entity) {
    return entityManager.HasComponent<Scene::ProcessComponent>(entity)
               ? entityManager.GetComponent<Scene::ProcessComponent>(entity)
               : Scene::ProcessComponent{};
}

/// The entities holding ComponentT whose fixed-step work runs this step, in physicsPriority order.
///
/// A fixed step is evaluated as "not paused" whichever way it came about - normal running, or the
/// single step the editor requests while paused - because either way it IS the simulation
/// advancing. So a fixed step skips only Disabled and PausedOnly entities; the latter never advance
/// physics, because physics does not step while paused.
///
/// Ties keep the ECS iteration order these systems used before priority existed (stable_sort over
/// that order), so a scene that sets no priorities steps in exactly the order it always did.
template <typename ComponentT>
[[nodiscard]] inline std::vector<Scene::Entity> CollectFixedStepOrder(
    Scene::IEntityManager& entityManager, const Scene::ISceneGraph& sceneGraph) {
    std::vector<std::pair<std::int32_t, Scene::Entity>> ordered;
    entityManager.ForEach<ComponentT>([&](const Scene::Entity entity, ComponentT&) {
        if (!Scene::IsTicking(ResolvedTickMode(sceneGraph, entity), /*simulationPaused=*/false)) {
            return;
        }
        ordered.emplace_back(ProcessSettings(entityManager, entity).physicsPriority, entity);
    });
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const auto& left, const auto& right) { return left.first < right.first; });
    std::vector<Scene::Entity> entities;
    entities.reserve(ordered.size());
    for (const auto& [priority, entity] : ordered) {
        static_cast<void>(priority);
        entities.push_back(entity);
    }
    return entities;
}

} // namespace AE::Core::Internal
