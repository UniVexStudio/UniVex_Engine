// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "state_machine_conduit.h"

#include "state_machine_events.h"

namespace AE::Scene {

bool IsAnimationConduit(const AnimationGraphNode& machine, const std::uint32_t state) noexcept {
    return AnimationStateSettingsOf(machine, state).kind == AnimationStateKind::Conduit;
}

std::optional<AnimationConduitRoute> ResolveAnimationConduitRoute(
    const AnimationGraphNode& machine, const std::size_t first, const std::uint32_t active,
    const std::function<bool(const AnimationGraphTransition&)>& ready) {
    if (first >= machine.transitions.size()) {
        return std::nullopt;
    }
    AnimationConduitRoute route;
    route.transitions.push_back(first);
    std::uint32_t current = machine.transitions[first].toState;
    for (std::size_t hops = 0U; IsAnimationConduit(machine, current); ++hops) {
        if (hops >= kMaximumConduitHops) {
            return std::nullopt;
        }
        std::optional<std::size_t> onward;
        for (std::size_t index = 0U; index < machine.transitions.size() && !onward.has_value(); ++index) {
            const AnimationGraphTransition& candidate = machine.transitions[index];
            if (candidate.fromState == current && candidate.enabled && ready(candidate)) {
                onward = index;
            }
        }
        if (!onward.has_value()) {
            return std::nullopt;
        }
        route.transitions.push_back(*onward);
        current = machine.transitions[*onward].toState;
    }
    if (current == active) {
        return std::nullopt;
    }
    route.toState = current;
    return route;
}

} // namespace AE::Scene
