// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation_graph_component.h"
#include "asset_guid.h"

namespace AE::Scene {

// The seam through which a plugin supplies a graph node. An External node names a type; the type, registered here by
// the plugin that owns it, decides each step which animation the node plays and where in it. The engine does the rest
// the way it does for a Clip node: it samples the clip, conforms it to the skeleton, mixes root motion, fires the clip's
// events and fades from the animation it leaves. A plugin therefore never touches bones or poses, and the engine does
// not know what any type means.

/// What a type is told each step.
struct AnimationExternalContext final {
    const AnimationGraphNode& node;
    /// The graph's parameters (read only; the type reads what its settings name).
    const std::vector<AnimationParameter>& parameters;
    float deltaSeconds = 0.0F;
    /// What the node is playing now; an invalid guid before it has played anything.
    Asset::AssetGuid playingClip{};
    double playingTimeSeconds = 0.0;
    bool playing = false;
};

/// What a type asks the node to play. Returned only when it wants a change; no answer means "keep going".
struct AnimationExternalPlayback final {
    Asset::AssetGuid clip{};
    /// Where in the clip to be, in seconds.
    double timeSeconds = 0.0;
    float speed = 1.0F;
    bool loop = true;
    /// How long to fade from what was playing (0 cuts).
    float fadeSeconds = 0.2F;
};

/// One node's live state and decisions.
class IAnimationExternalNodeInstance : public IAnimationExternalInstance {
public:
    /// Called once per graph step. Returns the animation to switch to, or nothing to carry on with the current one.
    [[nodiscard]] virtual std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) = 0;
    /// Why the node is doing what it is, in a line, for tools. Empty when it has nothing to say.
    [[nodiscard]] virtual std::string Explain() const {
        return {};
    }
};

/// A kind of External node. Registered by the plugin that provides it.
class IAnimationExternalNodeType {
public:
    virtual ~IAnimationExternalNodeType() = default;
    /// The name nodes refer to it by (`AnimationGraphNode::externalType`).
    [[nodiscard]] virtual std::string_view TypeName() const noexcept = 0;
    /// Why `node`'s settings are not usable, or empty when they are.
    [[nodiscard]] virtual std::string Validate(const AnimationGraphNode& node) const = 0;
    /// A new instance for `node`, or null when it cannot be made (the node then shows no pose).
    [[nodiscard]] virtual std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode& node) const = 0;
};

/// The types plugins have registered. Thread-safe.
class AnimationExternalNodeRegistry final {
public:
    /// False when a type of that name is registered already or the name is empty.
    [[nodiscard]] bool Register(std::shared_ptr<const IAnimationExternalNodeType> type);
    /// Removes the type with this name; false when there is none.
    bool Unregister(std::string_view typeName);
    [[nodiscard]] std::shared_ptr<const IAnimationExternalNodeType> Find(std::string_view typeName) const;
    [[nodiscard]] std::size_t Count() const;

private:
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::shared_ptr<const IAnimationExternalNodeType>> m_types;
};

/// The registry graphs evaluate against.
[[nodiscard]] AnimationExternalNodeRegistry& AnimationExternalNodes();

/// Why an External node's settings are unusable according to its registered type; empty when they are fine, and
/// also when no type of that name is registered (a graph authored with a plugin that is not loaded is not broken).
[[nodiscard]] std::string ValidateAnimationExternalNode(const AnimationGraphNode& node);

/// The explanation the node's instance gives, or empty (not External, not stepped yet, or nothing to say).
[[nodiscard]] std::string ExplainAnimationExternalNode(const AnimationGraphComponent& tree, std::uint32_t nodeId);

} // namespace AE::Scene
