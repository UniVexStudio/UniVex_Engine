// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>

#include "animation_graph_component.h"

namespace AE::Scene {

[[nodiscard]] bool IsAnimationAlias(const AnimationGraphNode& machine, std::uint32_t state) noexcept;

/// Whether a transition that leaves `from` may be taken while `active` plays: `from` is `active`,
/// any state, or an alias that stands for `active`.
[[nodiscard]] bool AnimationTransitionLeavesFrom(const AnimationGraphNode& machine, std::uint32_t from,
                                                 std::uint32_t active) noexcept;

} // namespace AE::Scene
