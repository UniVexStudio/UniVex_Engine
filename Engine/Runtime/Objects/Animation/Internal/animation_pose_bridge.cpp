// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "animation_pose_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

#include "animation_graph.h"

namespace AE::Scene {
namespace {

[[nodiscard]] const Core::PoseGraphNode* FindCoreNode(const Core::PoseGraph& tree,
                                                      const std::uint32_t id) noexcept {
    const auto it = std::find_if(tree.nodes.cbegin(), tree.nodes.cend(),
                                 [id](const Core::PoseGraphNode& node) { return node.id == id; });
    return it == tree.nodes.cend() ? nullptr : &*it;
}

[[nodiscard]] const AnimationGraphNode* FindSceneNode(const AnimationGraphComponent& graph,
                                                        const std::uint32_t id) noexcept {
    const auto it = std::find_if(graph.nodes.cbegin(), graph.nodes.cend(),
                                 [id](const AnimationGraphNode& node) { return node.id == id; });
    return it == graph.nodes.cend() ? nullptr : &*it;
}

[[nodiscard]] std::string SanitizeNodeName(std::string_view candidate,
                                           std::string_view fallback) {
    if (!candidate.empty()) {
        return std::string(candidate);
    }
    return std::string(fallback);
}

[[nodiscard]] Asset::AssetGuid SafeResolveClip(
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    const std::string_view clipId) {
    if (!resolveClip || clipId.empty()) {
        return Asset::kInvalidAssetGuid;
    }
    return resolveClip(clipId);
}

[[nodiscard]] std::string SafeDescribeClip(
    const std::function<std::string(Asset::AssetGuid)>& describeClip,
    const Asset::AssetGuid guid) {
    if (!describeClip || guid == Asset::kInvalidAssetGuid) {
        return {};
    }
    return describeClip(guid);
}

[[nodiscard]] std::uint32_t CloneCoreSubtreeToScene(
    const Core::PoseGraph& source, const std::uint32_t coreNodeId, const bool syncScope,
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    AnimationGraphComponent& outGraph, std::uint32_t& nextId,
    std::unordered_set<std::string>& declaredParams, std::size_t depth) {
    if (depth > Core::PoseGraph::kMaximumNodes) {
        return 0U;
    }
    const Core::PoseGraphNode* const coreNode = FindCoreNode(source, coreNodeId);
    if (coreNode == nullptr) {
        return 0U;
    }

    const auto ensureParameter = [&](const std::string& paramName, const AnimationParameterType type,
                                     const float defaultValue) {
        if (paramName.empty() || !declaredParams.insert(paramName).second) {
            return;
        }
        AnimationParameter param{};
        param.name = paramName;
        param.type = type;
        param.value = std::isfinite(defaultValue) ? defaultValue : 0.0F;
        outGraph.parameters.push_back(std::move(param));
    };

    const bool childSync = syncScope || coreNode->kind == Core::PoseGraphNodeKind::Sync;
    const auto allocateId = [&nextId]() noexcept {
        return nextId++;
    };

    switch (coreNode->kind) {
    case Core::PoseGraphNodeKind::ClipPlayer: {
        AnimationGraphNode clipNode{};
        clipNode.id = allocateId();
        clipNode.kind = AnimationGraphNodeKind::Clip;
        clipNode.name = SanitizeNodeName(coreNode->name, "Clip");
        clipNode.clip = SafeResolveClip(resolveClip, coreNode->clipId);
        clipNode.loop = true;
        clipNode.speed = 1.0F;
        outGraph.nodes.push_back(std::move(clipNode));
        return outGraph.nodes.back().id;
    }
    case Core::PoseGraphNodeKind::Blend: {
        const std::uint32_t left = CloneCoreSubtreeToScene(
            source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        const std::uint32_t right = CloneCoreSubtreeToScene(
            source, coreNode->inputB, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        if (left == 0U || right == 0U) {
            return 0U;
        }
        AnimationGraphNode blendNode{};
        blendNode.id = allocateId();
        blendNode.kind = AnimationGraphNodeKind::Blend2;
        blendNode.name = SanitizeNodeName(coreNode->name, "Blend2");
        blendNode.inputs = {left, right};
        blendNode.value = std::clamp(std::isfinite(coreNode->weight) ? coreNode->weight : 0.5F, 0.0F, 1.0F);
        blendNode.sync = childSync;
        if (!coreNode->parameterId.empty()) {
            blendNode.parameter = coreNode->parameterId;
            ensureParameter(coreNode->parameterId, AnimationParameterType::Float, blendNode.value);
        }
        outGraph.nodes.push_back(std::move(blendNode));
        return outGraph.nodes.back().id;
    }
    case Core::PoseGraphNodeKind::Transition: {
        // Core::Transition evaluates inputB when param > 0.5F and inputA otherwise;
        // Scene::BlendByBool uses input 0 when bool param >= 0.5F and input 1 otherwise.
        const std::uint32_t whenFalse = CloneCoreSubtreeToScene(
            source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        const std::uint32_t whenTrue = CloneCoreSubtreeToScene(
            source, coreNode->inputB, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        if (whenFalse == 0U || whenTrue == 0U) {
            return 0U;
        }
        AnimationGraphNode branchNode{};
        branchNode.id = allocateId();
        branchNode.kind = AnimationGraphNodeKind::BlendByBool;
        branchNode.name = SanitizeNodeName(coreNode->name, "Transition");
        branchNode.inputs = {whenTrue, whenFalse};
        branchNode.parameter = coreNode->parameterId;
        branchNode.fadeSeconds = 0.0F;
        branchNode.fadeBackSeconds = 0.0F;
        ensureParameter(coreNode->parameterId, AnimationParameterType::Bool, 0.0F);
        outGraph.nodes.push_back(std::move(branchNode));
        return outGraph.nodes.back().id;
    }
    case Core::PoseGraphNodeKind::OneShot: {
        const std::uint32_t base = CloneCoreSubtreeToScene(
            source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        const std::uint32_t shot = coreNode->inputB != 0U
            ? CloneCoreSubtreeToScene(source, coreNode->inputB, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U)
            : CloneCoreSubtreeToScene(source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        if (base == 0U || shot == 0U) {
            return 0U;
        }
        AnimationGraphNode shotNode{};
        shotNode.id = allocateId();
        shotNode.kind = AnimationGraphNodeKind::OneShot;
        shotNode.name = SanitizeNodeName(coreNode->name, "OneShot");
        shotNode.inputs = {base, shot};
        shotNode.parameter = coreNode->parameterId;
        ensureParameter(coreNode->parameterId, AnimationParameterType::Trigger, 0.0F);
        outGraph.nodes.push_back(std::move(shotNode));
        return outGraph.nodes.back().id;
    }
    case Core::PoseGraphNodeKind::TimeScale:
    case Core::PoseGraphNodeKind::Parameter:
    case Core::PoseGraphNodeKind::State:
    case Core::PoseGraphNodeKind::Sync:
    case Core::PoseGraphNodeKind::Subtree:
    case Core::PoseGraphNodeKind::PoseCache: {
        const std::uint32_t child = CloneCoreSubtreeToScene(
            source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        AnimationGraphNode passNode{};
        passNode.id = allocateId();
        passNode.kind = AnimationGraphNodeKind::TimeScale;
        passNode.name = SanitizeNodeName(coreNode->name, "Pass");
        passNode.inputs = {child};
        passNode.speed = coreNode->kind == Core::PoseGraphNodeKind::TimeScale &&
                                 std::isfinite(coreNode->timeScale) && coreNode->timeScale >= 0.0F
                             ? coreNode->timeScale
                             : 1.0F;
        if (!coreNode->parameterId.empty() && coreNode->kind == Core::PoseGraphNodeKind::TimeScale) {
            passNode.parameter = coreNode->parameterId;
            ensureParameter(coreNode->parameterId, AnimationParameterType::Float, passNode.speed);
        }
        outGraph.nodes.push_back(std::move(passNode));
        return outGraph.nodes.back().id;
    }
    case Core::PoseGraphNodeKind::OutputPose: {
        const std::uint32_t child = CloneCoreSubtreeToScene(
            source, coreNode->inputA, childSync, resolveClip, outGraph, nextId, declaredParams, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        AnimationGraphNode outNode{};
        outNode.id = allocateId();
        outNode.kind = AnimationGraphNodeKind::Output;
        outNode.name = SanitizeNodeName(coreNode->name, "Output");
        outNode.inputs = {child};
        outGraph.nodes.push_back(std::move(outNode));
        return outGraph.nodes.back().id;
    }
    }
    return 0U;
}

[[nodiscard]] std::uint32_t ConvertSceneSubtreeToCore(
    const AnimationGraphComponent& source, const std::uint32_t sceneNodeId,
    const std::function<std::string(Asset::AssetGuid)>& describeClip, Core::PoseGraph& outGraph,
    std::uint32_t& nextId, std::size_t depth) {
    if (depth > 256U) {
        return 0U;
    }
    const AnimationGraphNode* const node = FindSceneNode(source, sceneNodeId);
    if (node == nullptr) {
        return 0U;
    }

    const auto findClipInOutGraph = [&outGraph](const std::string_view clipId) {
        return std::any_of(outGraph.clips.cbegin(), outGraph.clips.cend(),
                           [clipId](const Core::AnimationClip& clip) { return clip.clipId == clipId; });
    };

    const auto makeClipPlayer = [&](const std::string& clipId, const std::string& name) -> std::uint32_t {
        if (clipId.empty() || !findClipInOutGraph(clipId)) {
            return 0U;
        }
        Core::PoseGraphNode player{};
        player.id = nextId++;
        player.kind = Core::PoseGraphNodeKind::ClipPlayer;
        player.name = SanitizeNodeName(name, "Clip");
        player.clipId = clipId;
        outGraph.nodes.push_back(std::move(player));
        return outGraph.nodes.back().id;
    };

    switch (node->kind) {
    case AnimationGraphNodeKind::Clip:
        return makeClipPlayer(SafeDescribeClip(describeClip, node->clip), node->name);
    case AnimationGraphNodeKind::Blend2:
    case AnimationGraphNodeKind::Additive:
    case AnimationGraphNodeKind::LayeredBlend: {
        if (node->inputs.size() < 2U) {
            return 0U;
        }
        const std::uint32_t left = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        const std::uint32_t right = ConvertSceneSubtreeToCore(source, node->inputs[1], describeClip, outGraph, nextId, depth + 1U);
        if (left == 0U || right == 0U) {
            return 0U;
        }
        Core::PoseGraphNode blend{};
        blend.id = nextId++;
        blend.kind = Core::PoseGraphNodeKind::Blend;
        blend.name = SanitizeNodeName(node->name, "Blend");
        blend.inputA = left;
        blend.inputB = right;
        blend.weight = std::clamp(std::isfinite(node->value) ? node->value : 0.5F, 0.0F, 1.0F);
        outGraph.nodes.push_back(std::move(blend));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::BlendSpace1D:
    case AnimationGraphNodeKind::BlendSpace2D: {
        if (node->blendPoints.empty()) {
            return 0U;
        }
        std::vector<float> weights;
        if (node->kind == AnimationGraphNodeKind::BlendSpace1D) {
            std::vector<float> coords;
            coords.reserve(node->blendPoints.size());
            for (const AnimationBlendPoint& pt : node->blendPoints) {
                coords.push_back(pt.position.x);
            }
            weights = AnimationBlendSpace1DWeights(coords, node->value);
        } else {
            std::vector<Math::Vector2> pts;
            pts.reserve(node->blendPoints.size());
            for (const AnimationBlendPoint& pt : node->blendPoints) {
                pts.push_back(pt.position);
            }
            const auto tris = TriangulateBlendSpace(pts);
            weights = tris.empty() ? std::vector<float>{} : AnimationBlendSpace2DWeights(pts, tris, Math::Vector2{node->value, node->valueY});
            if (weights.size() != node->blendPoints.size()) {
                weights.assign(node->blendPoints.size(), 0.0F);
                weights[0] = 1.0F;
            }
        }
        std::uint32_t accumNode = 0U;
        float accumWeight = 0.0F;
        for (std::size_t i = 0U; i < node->blendPoints.size(); ++i) {
            const float w = i < weights.size() ? weights[i] : 0.0F;
            if (w <= 1.0e-5F && accumNode != 0U) {
                continue;
            }
            const std::uint32_t ptNode = makeClipPlayer(
                SafeDescribeClip(describeClip, node->blendPoints[i].clip),
                SanitizeNodeName(node->name, "BlendPt") + "_" + std::to_string(i));
            if (ptNode == 0U) {
                continue;
            }
            if (accumNode == 0U) {
                accumNode = ptNode;
                accumWeight = std::max(w, 1.0e-5F);
            } else {
                accumWeight += w;
                Core::PoseGraphNode blend{};
                blend.id = nextId++;
                blend.kind = Core::PoseGraphNodeKind::Blend;
                blend.name = SanitizeNodeName(node->name, "BlendSpace") + "_" + std::to_string(i);
                blend.inputA = accumNode;
                blend.inputB = ptNode;
                blend.weight = std::clamp(w / accumWeight, 0.0F, 1.0F);
                outGraph.nodes.push_back(std::move(blend));
                accumNode = outGraph.nodes.back().id;
            }
        }
        return accumNode;
    }
    case AnimationGraphNodeKind::BlendByBool: {
        if (node->inputs.size() < 2U) {
            return 0U;
        }
        const std::uint32_t whenTrue = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        const std::uint32_t whenFalse = ConvertSceneSubtreeToCore(source, node->inputs[1], describeClip, outGraph, nextId, depth + 1U);
        if (whenTrue == 0U || whenFalse == 0U) {
            return 0U;
        }
        Core::PoseGraphNode tr{};
        tr.id = nextId++;
        tr.kind = Core::PoseGraphNodeKind::Transition;
        tr.name = SanitizeNodeName(node->name, "Transition");
        tr.parameterId = node->parameter;
        tr.inputA = whenFalse;
        tr.inputB = whenTrue;
        outGraph.nodes.push_back(std::move(tr));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::OneShot: {
        if (node->inputs.size() < 2U) {
            return 0U;
        }
        const std::uint32_t base = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        if (base == 0U) {
            return 0U;
        }
        Core::PoseGraphNode shot{};
        shot.id = nextId++;
        shot.kind = Core::PoseGraphNodeKind::OneShot;
        shot.name = SanitizeNodeName(node->name, "OneShot");
        shot.parameterId = node->parameter;
        shot.inputA = base;
        outGraph.nodes.push_back(std::move(shot));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::TimeScale: {
        if (node->inputs.empty()) {
            return 0U;
        }
        const std::uint32_t child = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        Core::PoseGraphNode scale{};
        scale.id = nextId++;
        scale.kind = Core::PoseGraphNodeKind::TimeScale;
        scale.name = SanitizeNodeName(node->name, "TimeScale");
        scale.inputA = child;
        scale.timeScale = std::isfinite(node->speed) && node->speed >= 0.0F ? node->speed : 1.0F;
        outGraph.nodes.push_back(std::move(scale));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::StateMachine:
    case AnimationGraphNodeKind::Select: {
        if (node->inputs.empty()) {
            return 0U;
        }
        const std::size_t picked =
            node->entryState < node->inputs.size() ? static_cast<std::size_t>(node->entryState) : 0U;
        const std::uint32_t child = ConvertSceneSubtreeToCore(source, node->inputs[picked], describeClip, outGraph, nextId, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        Core::PoseGraphNode st{};
        st.id = nextId++;
        st.kind = Core::PoseGraphNodeKind::State;
        st.name = SanitizeNodeName(node->name, "State");
        st.inputA = child;
        outGraph.nodes.push_back(std::move(st));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::Output: {
        if (node->inputs.empty()) {
            return 0U;
        }
        const std::uint32_t child = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        Core::PoseGraphNode out{};
        out.id = nextId++;
        out.kind = Core::PoseGraphNodeKind::OutputPose;
        out.name = SanitizeNodeName(node->name, "Output");
        out.inputA = child;
        outGraph.nodes.push_back(std::move(out));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::TimeSeek:
    case AnimationGraphNodeKind::SavePose:
    case AnimationGraphNodeKind::Slot:
    case AnimationGraphNodeKind::TwoBoneIK:
    case AnimationGraphNodeKind::ModifyBone:
    case AnimationGraphNodeKind::LookAt: {
        if (node->inputs.empty()) {
            return 0U;
        }
        const std::uint32_t child = ConvertSceneSubtreeToCore(source, node->inputs[0], describeClip, outGraph, nextId, depth + 1U);
        if (child == 0U) {
            return 0U;
        }
        Core::PoseGraphNode sub{};
        sub.id = nextId++;
        sub.kind = Core::PoseGraphNodeKind::Subtree;
        sub.name = SanitizeNodeName(node->name, "Subtree");
        sub.inputA = child;
        outGraph.nodes.push_back(std::move(sub));
        return outGraph.nodes.back().id;
    }
    case AnimationGraphNodeKind::UsePose:
        // Reads a pose kept elsewhere in the graph: the core pose graph is a tree and cannot say so.
        return 0U;
    case AnimationGraphNodeKind::External:
        // A plugin's node: the core pose graph has no such kind, so the subtree cannot be converted.
        return 0U;
    }
    return 0U;
}

} // namespace

bool ConvertCorePoseGraphToAnimationGraph(
    const Core::PoseGraph& source,
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    AnimationGraphComponent& outGraph) {
    if (!Core::ValidatePoseGraph(source).IsValid()) {
        return false;
    }
    const auto outIt = std::find_if(source.nodes.cbegin(), source.nodes.cend(),
                                    [](const Core::PoseGraphNode& node) {
                                        return node.kind == Core::PoseGraphNodeKind::OutputPose;
                                    });
    if (outIt == source.nodes.cend()) {
        return false;
    }

    AnimationGraphComponent converted{};
    converted.nodes.clear();
    std::uint32_t nextId = 1U;
    std::unordered_set<std::string> declaredParams;
    const std::uint32_t rootId = CloneCoreSubtreeToScene(
        source, outIt->id, false, resolveClip, converted, nextId, declaredParams, 0U);
    if (rootId == 0U) {
        return false;
    }
    if (!IsAnimationGraphComponentValid(converted)) {
        return false;
    }
    ResetAnimationGraph(converted);
    outGraph = std::move(converted);
    return true;
}

bool ConvertCoreStateMachineToAnimationGraph(
    const Core::AnimationStateMachine& machine,
    const std::function<Asset::AssetGuid(std::string_view)>& resolveClip,
    AnimationGraphComponent& outGraph) {
    if (!Core::ValidateAnimationStateMachine(machine).IsValid() || machine.states.empty()) {
        return false;
    }

    AnimationGraphComponent converted{};
    converted.nodes.clear();

    AnimationGraphNode outputNode{};
    outputNode.id = 1U;
    outputNode.kind = AnimationGraphNodeKind::Output;
    outputNode.name = "Output";
    outputNode.inputs = {2U};

    AnimationGraphNode smNode{};
    smNode.id = 2U;
    smNode.kind = AnimationGraphNodeKind::StateMachine;
    smNode.name = "StateMachine";

    std::unordered_map<std::string, std::uint32_t> stateSlotById;
    std::vector<AnimationGraphNode> clipNodes;
    clipNodes.reserve(machine.states.size());
    std::uint32_t nextId = 3U;
    for (std::size_t i = 0U; i < machine.states.size(); ++i) {
        const Core::AnimationState& state = machine.states[i];
        stateSlotById.emplace(state.stateId, static_cast<std::uint32_t>(i));

        AnimationGraphNode clipNode{};
        clipNode.id = nextId++;
        clipNode.kind = AnimationGraphNodeKind::Clip;
        clipNode.name = SanitizeNodeName(state.stateId, "StateClip");
        clipNode.clip = SafeResolveClip(resolveClip, state.clipId);
        clipNode.loop = true;
        clipNode.speed = std::isfinite(state.speed) && state.speed >= 0.0F ? state.speed : 1.0F;
        clipNode.owner = smNode.id;
        clipNode.ownerState = static_cast<std::uint32_t>(i);

        smNode.inputs.push_back(clipNode.id);
        smNode.stateNames.push_back(state.stateId);
        clipNodes.push_back(std::move(clipNode));
    }

    const auto entryIt = stateSlotById.find(machine.initialStateId);
    if (entryIt == stateSlotById.end()) {
        return false;
    }
    smNode.entryState = entryIt->second;

    std::vector<Core::AnimationTransition> sortedTransitions = machine.transitions;
    std::stable_sort(sortedTransitions.begin(), sortedTransitions.end(),
                     [](const Core::AnimationTransition& a, const Core::AnimationTransition& b) {
                         if (a.priority != b.priority) {
                             return a.priority > b.priority;
                         }
                         return a.transitionId < b.transitionId;
                     });

    for (const Core::AnimationTransition& tr : sortedTransitions) {
        const auto fromIt = stateSlotById.find(tr.sourceStateId);
        const auto toIt = stateSlotById.find(tr.targetStateId);
        if (fromIt == stateSlotById.end() || toIt == stateSlotById.end()) {
            continue;
        }
        const Core::AnimationState& fromState = machine.states[fromIt->second];
        const Core::AnimationState& toState = machine.states[toIt->second];
        const bool sameGroup =
            !fromState.syncGroupId.empty() && fromState.syncGroupId == toState.syncGroupId;

        AnimationGraphTransition sceneTr{};
        sceneTr.fromState = fromIt->second;
        sceneTr.toState = toIt->second;
        sceneTr.exitPhase = tr.exitTime >= 0.0F ? std::clamp(tr.exitTime, 0.0F, 1.0F) : -1.0F;
        sceneTr.fadeSeconds = std::max(0.0F, tr.durationSeconds);
        sceneTr.start = sameGroup ? AnimationTransitionStart::InStep : AnimationTransitionStart::Restart;
        sceneTr.interruptible = tr.interruption != Core::AnimationInterruptionPolicy::None;
        sceneTr.enabled = true;
        smNode.transitions.push_back(std::move(sceneTr));
    }

    converted.nodes.push_back(std::move(outputNode));
    converted.nodes.push_back(std::move(smNode));
    for (AnimationGraphNode& clipNode : clipNodes) {
        converted.nodes.push_back(std::move(clipNode));
    }

    if (!IsAnimationGraphComponentValid(converted)) {
        return false;
    }
    ResetAnimationGraph(converted);
    outGraph = std::move(converted);
    return true;
}

bool ConvertAnimationGraphToCorePoseGraph(
    const AnimationGraphComponent& source,
    const std::function<std::string(Asset::AssetGuid)>& describeClip,
    const std::vector<Core::AnimationClip>& clips, Core::PoseGraph& outGraph) {
    if (!IsAnimationGraphComponentValid(source)) {
        return false;
    }
    const auto outIt = std::find_if(source.nodes.cbegin(), source.nodes.cend(),
                                    [](const AnimationGraphNode& node) {
                                        return node.kind == AnimationGraphNodeKind::Output;
                                    });
    if (outIt == source.nodes.cend()) {
        return false;
    }

    Core::PoseGraph converted{};
    converted.clips = clips;
    std::uint32_t nextId = 1U;
    if (ConvertSceneSubtreeToCore(source, outIt->id, describeClip, converted, nextId, 0U) == 0U) {
        return false;
    }
    if (!Core::ValidatePoseGraph(converted).IsValid()) {
        return false;
    }
    outGraph = std::move(converted);
    return true;
}

} // namespace AE::Scene
