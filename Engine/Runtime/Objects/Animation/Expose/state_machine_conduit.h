// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "animation_graph_component.h"

namespace AE::Scene {

/// The most conduits one move may pass through, so a ring of conduits cannot hang the machine.
inline constexpr std::size_t kMaximumConduitHops = 8U;

/// Where a move that goes into a conduit really ends, and the transitions it takes on the way
/// (the one that was tried first, then each conduit's).
struct AnimationConduitRoute final {
    std::uint32_t toState = 0U;
    std::vector<std::size_t> transitions;
};

[[nodiscard]] bool IsAnimationConduit(const AnimationGraphNode& machine, std::uint32_t state) noexcept;

/// Follows transition `first` of `machine` to the state it really reaches: its own target when that
/// is a plain state, otherwise through the conduits - at each, the first transition leaving it that
/// `ready` accepts. None when a conduit has no way on, a ring is found, or the end is `active` (a
/// move to the state already playing is ignored). The fade and curve of the move are `first`'s.
[[nodiscard]] std::optional<AnimationConduitRoute> ResolveAnimationConduitRoute(
    const AnimationGraphNode& machine, std::size_t first, std::uint32_t active,
    const std::function<bool(const AnimationGraphTransition&)>& ready);

} // namespace AE::Scene
