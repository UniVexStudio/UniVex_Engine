// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "animation_clip.h"
#include "animation_graph_component.h"
#include "animation_state_machine.h"
#include "pose_graph.h"

namespace AE::Scene {

/// Converts an `AE::Core::PoseGraph` DAG into a tree-structured `AnimationGraphComponent`,
/// cloning multiply-referenced subtrees so the resulting scene graph passes topology validation
/// while preserving clip bindings (via `resolveClip`), parameters, blend weights, and transitions.
[[nodiscard]] bool ConvertCorePoseGraphToAnimationGraph(
    const Core::PoseGraph& source,
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    AnimationGraphComponent& outGraph);

/// Converts an `AE::Core::AnimationStateMachine` into an `AnimationGraphComponent`
/// (`Output -> StateMachine -> Clip[]`), preserving priority-ordered transitions, exit phases,
/// crossfade durations, clip speeds, and matching `syncGroupId` phase continuity (`InStep`).
[[nodiscard]] bool ConvertCoreStateMachineToAnimationGraph(
    const Core::AnimationStateMachine& machine,
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    AnimationGraphComponent& outGraph);

/// Converts an `AnimationGraphComponent` subtree rooted at `Output` into a validated
/// `AE::Core::PoseGraph` using `describeClip` and caller-supplied `clips` for headless evaluation.
[[nodiscard]] bool ConvertAnimationGraphToCorePoseGraph(
    const AnimationGraphComponent& source,
    const std::function<std::string(Asset::AssetGuid)>& describeClip,
    const std::vector<Core::AnimationClip>& clips, Core::PoseGraph& outGraph);

} // namespace AE::Scene
