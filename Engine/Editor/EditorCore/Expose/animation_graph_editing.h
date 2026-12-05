// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "animation_graph_component.h"

namespace AE::Editor {

/// The Anim Graph's editing operations on an AnimationGraph's nodes, as pure functions so they are
/// testable without a window. Every one leaves a valid graph valid: it refuses what would break it
/// (a cycle, a second Output, deleting the Output) rather than repairing afterwards.

/// A graph the editor shows: the top tree (machine 0), or the graph of a State Machine's state.
struct AnimationGraphScope final {
    std::uint32_t machine = 0U;
    std::uint32_t state = 0U;
    [[nodiscard]] bool operator==(const AnimationGraphScope&) const = default;
};

/// Where a node is shown: the state its wires lead into (up to the first State Machine), else
/// where it was put (`owner`), else the top tree.
[[nodiscard]] AnimationGraphScope AnimationGraphScopeOf(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                              std::uint32_t id);

/// The nodes shown in `scope`, in graph order.
[[nodiscard]] std::vector<std::uint32_t> AnimationGraphScopeNodes(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                                     AnimationGraphScope scope);

/// Everything inside a node: a State Machine's states' nodes, and theirs (nested machines). Empty
/// for other kinds.
[[nodiscard]] std::vector<std::uint32_t> AnimationGraphNodesInside(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                                      std::uint32_t id);

/// A state's name: its own, else what it plays, else "State N".
[[nodiscard]] std::string AnimationStateName(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                const Scene::AnimationGraphNode& machine, std::size_t slot);

/// What a kind is called in the editor ("Blend Space" for BlendSpace1D...).
[[nodiscard]] const char* AnimationGraphKindLabel(Scene::AnimationGraphNodeKind kind) noexcept;

/// One line on what a kind does, for tooltips and the Add Object search.
[[nodiscard]] const char* AnimationGraphKindHelp(Scene::AnimationGraphNodeKind kind) noexcept;

/// What input `slot` of a kind means: "A"/"B", "Base"/"Layer", "State 2"...
[[nodiscard]] std::string AnimationGraphSlotLabel(Scene::AnimationGraphNodeKind kind, std::size_t slot);

/// Adds a node of `kind` at `position` with the empty input slots the kind needs (two for Blend,
/// Additive, One Shot, Select and Layered Blend; one for Time Scale, Time Seek and State Machine).
/// A Blend Space starts with no points and no inputs: its editor adds them. Returns its id, or 0
/// for Output (a graph has exactly one) or a full graph.
std::uint32_t AddAnimationGraphNode(std::vector<Scene::AnimationGraphNode>& nodes,
                                       Scene::AnimationGraphNodeKind kind, Math::Vector2 position);

/// True when `source` can feed input `slot` of `target`: both exist, the slot exists, the source is
/// not the Output nor the target itself, and the target is not already upstream of the source (the
/// wire would close a cycle).
[[nodiscard]] bool CanConnectAnimationGraphNodes(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                    std::uint32_t target, std::size_t slot, std::uint32_t source);

/// Why a wire from `source` into input `slot` of `target` is refused, or empty when it is fine. `target` 0 stands
/// for a state's Output Pose (which has no node of its own): anything that plays a pose may feed it. A pose feeds
/// one input only, so a source that already feeds another input is refused with that said.
[[nodiscard]] std::string AnimationGraphWireProblem(const std::vector<Scene::AnimationGraphNode>& nodes,
                                                       std::uint32_t source, std::uint32_t target, std::size_t slot);

/// Wires `source` into input `slot` of `target`. A node feeds one slot only, so a source already
/// wired elsewhere moves here. Returns false, changing nothing, when CanConnect says no.
bool ConnectAnimationGraphNodes(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t target,
                                   std::size_t slot, std::uint32_t source);

/// Empties input `slot` of `target`. False when there is no such slot or it is already empty.
bool DisconnectAnimationGraphInput(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t target,
                                      std::size_t slot);

/// Removes the nodes (never the Output), emptying every slot that read them. Returns how many went.
std::size_t DeleteAnimationGraphNodes(std::vector<Scene::AnimationGraphNode>& nodes,
                                         const std::vector<std::uint32_t>& ids);

/// Copies the nodes (never the Output) with new ids, offset by `offset`. Wires between copied
/// nodes follow the copies; wires to nodes outside the set are left empty, since a node feeds one
/// slot only. Returns the new ids, in the order given.
std::vector<std::uint32_t> DuplicateAnimationGraphNodes(std::vector<Scene::AnimationGraphNode>& nodes,
                                                           const std::vector<std::uint32_t>& ids,
                                                           Math::Vector2 offset);

/// Adds an empty input slot to a Select or a State Machine.
/// False for other kinds or at the input limit.
bool AddAnimationGraphInputSlot(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t target);

/// Removes input `slot` of a Select or State Machine, keeping one. A State Machine's
/// transitions touching that state go, later states shift down, and the entry state stays in range.
bool RemoveAnimationGraphInputSlot(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t target,
                                      std::size_t slot);

// ---- State Machines: states, their places in the state view, and transitions ------------------------

/// Where the state view draws state `slot`: where it was put, or a grid place when it never was.
[[nodiscard]] Math::Vector2 AnimationStatePosition(const Scene::AnimationGraphNode& machine, std::size_t slot);

/// Puts state `slot` at `position` in the state view. False for a bad machine or slot.
bool SetAnimationStatePosition(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                  std::size_t slot, Math::Vector2 position);

/// Adds a state at `position` in the view, played by a new Clip node wired into it (a new machine's
/// empty first state is used instead of adding one). Returns its slot, or nothing when full.
std::optional<std::size_t> AddAnimationState(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                                Math::Vector2 position);

/// Applies `change` to transition `index` of `machine` the way the transition plays: when it uses a
/// shared rule, the rule's settings are what `change` sees and what it changes (so every transition
/// using the rule follows), while On/Off and the states stay the transition's own. False for a bad index.
bool EditAnimationTransitionSettings(Scene::AnimationGraphNode& machine, std::size_t index,
                                        const std::function<void(Scene::AnimationGraphTransition&)>& change);

/// Makes a shared rule from transition `index`'s settings and points the transition at it. Returns
/// the rule's number (from 1), or nothing when the machine already has the most.
std::optional<std::uint32_t> MakeSharedAnimationTransitionRule(std::vector<Scene::AnimationGraphNode>& nodes,
                                                                std::uint32_t machine, std::size_t index);

/// Points transition `index` at rule `rule` (from 1), or at its own settings with 0 - which keeps what
/// it plays now, so nothing changes until it is edited. False for a bad machine, transition or rule.
bool SetAnimationTransitionRule(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine, std::size_t index,
                                  std::uint32_t rule);

/// Deletes rule `rule` (from 1): the transitions using it keep its settings as their own.
bool RemoveAnimationTransitionRule(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                     std::uint32_t rule);

/// Adds a conduit state at `position`: it plays nothing, and many moves can route through it.
/// Returns its slot, or nothing when full.
std::optional<std::size_t> AddAnimationConduit(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                                  Math::Vector2 position);

/// Adds an alias state at `position`: one box standing for several states, so a transition leaving it
/// can be taken from any of them. Returns its slot, or nothing when full.
std::optional<std::size_t> AddAnimationAlias(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                                Math::Vector2 position);

/// Makes `member` (a plain state) one of the states alias `alias` stands for, or not. False for a bad
/// machine, an `alias` that is not an alias, or a `member` that is not a plain state.
bool SetAnimationAliasMember(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine, std::size_t alias,
                                std::uint32_t member, bool on);

/// Sets how fast state `slot` plays (0 freezes it). False for a bad machine or slot, or a speed
/// that is negative, not finite or above the maximum.
bool SetAnimationStateSpeed(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine, std::size_t slot,
                               float speed);

/// Adds an event to state `slot` (False when it has no parameter name, or the state has the most).
bool AddAnimationStateEvent(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine, std::size_t slot,
                               const Scene::AnimationStateEvent& event);

/// Removes event `index` of state `slot`.
bool RemoveAnimationStateEvent(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine, std::size_t slot,
                                  std::size_t index);

/// Adds a transition `from` (a state, or kAnyAnimationState) `to` a state, last in priority and
/// with no conditions. Refuses a state to itself. Returns its index.
std::optional<std::size_t> AddAnimationTransition(std::vector<Scene::AnimationGraphNode>& nodes,
                                                     std::uint32_t machine, std::uint32_t from, std::uint32_t to);

bool RemoveAnimationTransition(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                  std::size_t index);

/// Moves transition `index` to `newIndex` in the list: earlier is tried first.
bool MoveAnimationTransition(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t machine,
                                std::size_t index, std::size_t newIndex);

/// One line on what a transition waits for: "speed > 0.5 and grounded", "state finished, after 75%",
/// "always". "(off)" when it is switched off.
[[nodiscard]] std::string DescribeAnimationTransition(const Scene::AnimationGraphTransition& transition);

// ---- Blend Spaces hold their animations as points, not graph inputs ----------------------------

/// Adds a point at `position` playing `clip` (empty: pick it later). A 1D space uses x only and
/// keeps its points rising, so the point lands in order. Returns its index, or nothing when
/// `space` is not a blend space, is full, or a point is already there.
std::optional<std::size_t> AddBlendSpacePoint(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t space,
                                                 Math::Vector2 position, Asset::AssetGuid clip);

/// Removes point `slot`. False for a bad slot.
bool RemoveBlendSpacePoint(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t space, std::size_t slot);

/// Moves point `slot` to `position`. A 1D point stays between its neighbours; a 2D point may not
/// land on another. Returns false, changing nothing, when it cannot move there.
bool MoveBlendSpacePoint(std::vector<Scene::AnimationGraphNode>& nodes, std::uint32_t space, std::size_t slot,
                            Math::Vector2 position);

/// The parameter a node is driven by: which field holds its name, and its type. Every node but
/// Output and Slot has one (Godot's `parameters/<node>`): the gameplay (a Blueprint Class, a script)
/// sets the node by that name.
struct AnimationNodeParameter final {
    std::string Scene::AnimationGraphNode::*field = nullptr;
    Scene::AnimationParameterType type = Scene::AnimationParameterType::Float;
};
[[nodiscard]] std::optional<AnimationNodeParameter> NodeParameterOf(Scene::AnimationGraphNodeKind kind);
/// A node's name as a parameter name: its words run together ("Blend Space 2D" -> "BlendSpace2D").
[[nodiscard]] std::string ParameterNameForNode(const std::string& nodeName);
/// `base`, or base2, base3 ... whichever no parameter of `graph` has.
[[nodiscard]] std::string UniqueParameterName(const Scene::AnimationGraphComponent& graph, const std::string& base);
/// Renames a parameter and every use of it (the nodes it drives, the transition conditions that read
/// it; a Slot's name is not a parameter). False when `to` is empty or taken.
bool RenameGraphParameter(Scene::AnimationGraphComponent& graph, const std::string& from, const std::string& to);
/// Gives node `id` its parameter, named after the node, of the node's type, set to its current value
/// and bound to it. Nothing for a node that has none or is already bound.
void BindNewNodeParameters(Scene::AnimationGraphComponent& graph, std::uint32_t id);

} // namespace AE::Editor
