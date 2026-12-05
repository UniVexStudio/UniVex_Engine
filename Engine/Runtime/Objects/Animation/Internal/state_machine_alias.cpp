// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "state_machine_alias.h"

#include <algorithm>

#include "state_machine_events.h"

namespace AE::Scene {

bool IsAnimationAlias(const AnimationGraphNode& machine, const std::uint32_t state) noexcept {
    return AnimationStateSettingsOf(machine, state).kind == AnimationStateKind::Alias;
}

bool AnimationTransitionLeavesFrom(const AnimationGraphNode& machine, const std::uint32_t from,
                                   const std::uint32_t active) noexcept {
    if (from == kAnyAnimationState || from == active) {
        return true;
    }
    if (!IsAnimationAlias(machine, from)) {
        return false;
    }
    const std::vector<std::uint32_t>& members = AnimationStateSettingsOf(machine, from).aliasOf;
    return std::ranges::find(members, active) != members.end();
}

} // namespace AE::Scene
