// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <optional>
#include <string>

#include "animation_graph_component.h"

namespace AE::Scene {

/// The transition as it plays: `transition` itself, or - when it points at a shared rule that
/// exists - a copy of it with the rule's conditions, exit phase, start, fade, curve and
/// interruptible. `storage` holds that copy; the result is valid while `storage` is.
[[nodiscard]] const AnimationGraphTransition& ResolveAnimationTransition(
    const AnimationGraphNode& machine, const AnimationGraphTransition& transition,
    std::optional<AnimationGraphTransition>& storage);

/// A rule holding `transition`'s own settings, named `name`.
[[nodiscard]] AnimationTransitionRule MakeAnimationTransitionRule(const AnimationGraphTransition& transition,
                                                                  std::string name);

/// Writes the settings a rule shares from `transition` into `rule`.
void StoreAnimationTransitionInRule(const AnimationGraphTransition& transition, AnimationTransitionRule& rule);

} // namespace AE::Scene
