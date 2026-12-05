// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "animation_graph_component.h"

namespace AE::Scene {

/// The settings kept for `state` of `machine`: a plain State at normal speed when it has none.
[[nodiscard]] const AnimationStateSettings& AnimationStateSettingsOf(const AnimationGraphNode& machine,
                                                                       std::uint32_t state) noexcept;

/// Runs the events `state` has for `when`, in the order they are listed, on `parameters`. An event
/// naming a parameter that does not exist is skipped. Returns how many were applied.
std::size_t RunAnimationStateEvents(const AnimationGraphNode& machine, std::uint32_t state,
                                    AnimationStateEventWhen when, std::vector<AnimationParameter>& parameters);

} // namespace AE::Scene
