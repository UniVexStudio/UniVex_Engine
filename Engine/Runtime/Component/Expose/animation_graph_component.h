// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "animation_external_instance.h"
#include "asset_guid.h"
#include "entity.h"
#include "quaternion.h"
#include "vector2.h"
#include "vector3.h"

namespace AE::Scene {

inline constexpr std::size_t kMaximumAnimationGraphNodes = 256U;
inline constexpr std::size_t kMaximumAnimationParameters = 128U;
inline constexpr std::size_t kMaximumAnimationObjectInputs = 32U;
inline constexpr std::size_t kMaximumAnimationTransitions = 128U;
/// The most shared transition rules one state machine may keep.
inline constexpr std::size_t kMaximumAnimationTransitionRules = 64U;
/// The most events one state may carry, and the fastest a state may play.
inline constexpr std::size_t kMaximumAnimationStateEvents = 16U;
inline constexpr float kMaximumAnimationStateSpeed = 16.0F;
inline constexpr std::size_t kMaximumAnimationNameBytes = 128U;
/// External nodes: the most parameters one may carry, and the longest text value.
inline constexpr std::size_t kMaximumAnimationExternalParameters = 64U;
inline constexpr std::size_t kMaximumAnimationExternalTextBytes = 512U;
inline constexpr std::size_t kMaximumAnimationTransitionConditions = 16U;
/// LayeredBlend: most bone branches one node can name.
inline constexpr std::size_t kMaximumAnimationLayerBones = 256U;
/// A transition whose From is this leaves whichever state is active: an "any state" transition.
inline constexpr std::uint32_t kAnyAnimationState = 0xFFFFFFFFU;

/// One node of an animation graph. Every kind produces a pose from its inputs; the graph's single
/// Output node's pose is what the target shows.
enum class AnimationGraphNodeKind : std::uint8_t {
    /// The result. Exactly one per graph, with one input.
    Output = 0,
    /// Plays a clip.
    Clip,
    /// Mixes two inputs by a weight: 0 is the first, 1 the second.
    Blend2,
    /// Places its animations (`blendPoints`) along a line and mixes the two either side of a
    /// parameter - walk at 1, jog at 3, run at 6, driven by speed. No inputs.
    BlendSpace1D,
    /// Lays the second input's motion on top of the first, scaled by a weight: a breathing or
    /// recoil layer that works over any base.
    Additive,
    /// Plays the second input once over the first when a trigger fires, fading in and out: an
    /// attack, a wave, a hit reaction.
    OneShot,
    /// Runs its input faster or slower.
    TimeScale,
    /// Its inputs are states; transitions move between them on conditions, crossfading.
    StateMachine,
    /// Places its animations (`blendPoints`) on a plane, joins them into triangles, and mixes the
    /// corners of the triangle a two-parameter position is in - strafing by velocity X and Z,
    /// aiming by yaw and pitch. Needs three points that make a triangle before it plays.
    BlendSpace2D,
    /// Plays the input a parameter picks (a Bool 0/1, or a Float rounded to an index), fading when
    /// the pick changes: stance by weapon, idle by mood.
    Select,
    /// Lays the second input over the first on the bones under `bones` only (each named bone and
    /// everything below it), by a weight: shoot with the upper body while the legs run.
    LayeredBlend,
    /// Jumps its input to `value` seconds when its trigger fires, then plays on from there.
    TimeSeek,
    /// Where an Motion Montage plays: its input passes through, and a montage playing on the
    /// slot named `parameter` (default "DefaultSlot") is blended over it by the montage's weight.
    Slot,
    /// Bends a two-bone chain (`bones`: root, middle, tip - upper arm, forearm, hand) so the tip
    /// reaches the effector (see `targetSource`), the middle joint bending toward `pole`, by `value`
    /// (or the Float `alphaParameter`). In the skeleton's space.
    TwoBoneIK,
    /// Moves one bone (`bones[0]`): `target` translation, `rotationDegrees` and `boneScale`, added to
    /// its pose or replacing it (`modifyMode`), in its parent's or the skeleton's space (`space`), by
    /// `value` (or `alphaParameter`).
    ModifyBone,
    /// Turns one bone (`bones[0]`) so its `pole` axis points at the target (see `targetSource`), at
    /// most `clampDegrees` from where the pose has it, by `value` (or `alphaParameter`).
    LookAt,
    /// Plays the first input while the Bool `parameter` is true, the second while it is false,
    /// fading over `fadeSeconds` toward true and `fadeBackSeconds` back.
    BlendByBool,
    /// Passes its input through and keeps the pose under the name `poseName`, so any number of Use
    /// Pose nodes (in this graph or in a state's graph) can show the same pose without a second wire.
    SavePose,
    /// Shows the pose a Save Pose node with the same `poseName` kept. No inputs. The pose is made
    /// once per step, at the weight of whoever asks first.
    UsePose,
    /// A node a plugin supplies: `externalType` names the plugin's node type, `externalParameters` configure it, and the
    /// type decides which animation plays and where in it (see animation_external_node.h). No inputs. A type nobody has
    /// registered (its plugin is not loaded) shows no pose, as a clip that is still loading does.
    External,
};

/// Where a Two Bone IK's effector or a Look At's target comes from.
enum class AnimationGraphTargetSource : std::uint8_t {
    /// `target`, as set on the node.
    Fixed = 0,
    /// The Vector3 parameter named `parameter` (a script sets it each frame).
    Parameter,
    /// Where the bone named `targetBone` is in this pose (a hand on a weapon's grip bone).
    Bone,
};

/// How a Modify Bone node applies its transform.
enum class AnimationBoneModifyMode : std::uint8_t {
    /// On top of the pose: the translation adds, the rotation turns, the scale multiplies.
    Add = 0,
    /// Instead of the pose.
    Replace,
};

/// The space a Modify Bone node's transform is in.
enum class AnimationBoneSpace : std::uint8_t {
    /// The bone's parent's (its local pose).
    Local = 0,
    /// The skeleton's.
    Component,
};

/// One bone of a montage's pose, handed to a Slot node (runtime only).
struct AnimationGraphSlotBone final {
    Math::Vector3 position{};
    Math::Quaternion rotation{};
    Math::Vector3 scale{1.0F, 1.0F, 1.0F};
    [[nodiscard]] bool operator==(const AnimationGraphSlotBone&) const = default;
};

/// What plays on one slot this step: the montage's pose (one entry per skeleton bone) and weight.
struct AnimationGraphSlotPose final {
    std::string slot;
    float weight = 0.0F;
    std::vector<AnimationGraphSlotBone> bones;
    [[nodiscard]] bool operator==(const AnimationGraphSlotPose&) const = default;
};

enum class AnimationParameterType : std::uint8_t {
    Float = 0,
    Bool,
    /// Set by a script or the Inspector; cleared by the first transition or one-shot that uses it.
    Trigger,
    /// A point or direction (`vector`): an IK effector, a look target.
    Vector3,
};

/// Who writes a parameter. Script parameters are set by scripts and the Inspector; the others are
/// written by the engine every frame from the character the graph animates (its Character
/// Controller): its ground speed, its heading against its facing in degrees (-180..180, positive to
/// the right), and whether it is off or on the ground.
enum class AnimationParameterSource : std::uint8_t {
    Script = 0,
    CharacterSpeed,
    CharacterDirection,
    CharacterInAir,
    CharacterGrounded,
};

/// A named value the graph reads - speed, grounded, attack. Scripts and the Inspector set them;
/// nodes and transitions only read them.
struct AnimationParameter final {
    std::string name;
    AnimationParameterType type = AnimationParameterType::Float;
    float value = 0.0F;
    /// Vector3 parameters: the value.
    Math::Vector3 vector{};
    AnimationParameterSource source = AnimationParameterSource::Script;

    [[nodiscard]] bool operator==(const AnimationParameter&) const = default;
};

enum class AnimationCondition : std::uint8_t {
    /// Holds always. Kept so older saves read back; a transition with no conditions is the same.
    Always = 0,
    /// When the From state's animation reaches its end.
    AtEnd,
    ParameterGreater,
    ParameterLess,
    ParameterTrue,
    ParameterFalse,
    /// When the trigger parameter fires; the trigger is consumed once the transition is taken.
    Triggered,
};

/// One test a transition makes. A transition's tests must all hold for it to be taken.
struct AnimationTransitionCondition final {
    AnimationCondition condition = AnimationCondition::ParameterTrue;
    std::string parameter;
    float threshold = 0.0F;

    [[nodiscard]] bool operator==(const AnimationTransitionCondition&) const = default;
};

/// Where the state entered starts playing.
enum class AnimationTransitionStart : std::uint8_t {
    /// From its beginning.
    Restart = 0,
    /// At the phase the state it leaves had reached, so a stride carries on through the change.
    InStep,
    /// Where it was left last time it played.
    Continue,
};

/// The shape of a crossfade's weight over its length. Inertialized transitions keep their own decay.
enum class AnimationTransitionCurve : std::uint8_t {
    Linear = 0,
    EaseIn,
    EaseOut,
    EaseInOut,
};

/// A move between two states of a StateMachine node. States are indices into the node's inputs.
/// Transitions out of a state are tried in list order, so the first is the most important.
struct AnimationGraphTransition final {
    std::uint32_t fromState = kAnyAnimationState;
    std::uint32_t toState = 0U;
    /// All must hold. None: the transition is taken as soon as it may be.
    std::vector<AnimationTransitionCondition> conditions;
    /// When set (0..1), the From state must have played at least this far through its cycle first.
    float exitPhase = -1.0F;
    AnimationTransitionStart start = AnimationTransitionStart::Restart;
    /// Crossfade length in seconds; 0 cuts.
    float fadeSeconds = 0.2F;
    AnimationTransitionCurve curve = AnimationTransitionCurve::Linear;
    /// Whether another transition may take over while this one is still fading.
    bool interruptible = true;
    /// Off: kept, but never taken.
    bool enabled = true;
    /// 0: this transition's own conditions, exit phase, start, fade, curve and interruptible. Above 0:
    /// the machine's shared rule number `rule` (counting from 1) supplies those instead, so many
    /// arrows can share one set of conditions and one crossfade.
    std::uint32_t rule = 0U;

    [[nodiscard]] bool operator==(const AnimationGraphTransition&) const = default;
};

/// A set of transition settings made once and reused by many transitions of a StateMachine.
struct AnimationTransitionRule final {
    std::string name;
    std::vector<AnimationTransitionCondition> conditions;
    float exitPhase = -1.0F;
    AnimationTransitionStart start = AnimationTransitionStart::Restart;
    float fadeSeconds = 0.2F;
    AnimationTransitionCurve curve = AnimationTransitionCurve::Linear;
    bool interruptible = true;

    [[nodiscard]] bool operator==(const AnimationTransitionRule&) const = default;
};

/// How a Blend Space turns its position into what plays.
enum class AnimationBlendMode : std::uint8_t {
    /// Mixes the points around the position: the two either side on a line, the three corners of
    /// the triangle it is in on a plane.
    Blend = 0,
    /// Plays the nearest point alone. When another point becomes clearly nearer it takes over,
    /// handed over across `fadeSeconds` (inertialized or crossfaded, as the mixer's transitions are).
    Nearest,
    /// Nearest, and the point taking over starts at the phase the last one had, so a stride carries
    /// on through the switch.
    NearestInStep,
};

/// One animation of a Blend Space, where it sits. A blend space holds its animations itself, the
/// way a Clip holds its clip: they are not graph inputs, so the graph shows the space as one box
/// and its editor shows the points.
struct AnimationBlendPoint final {
    /// On the line (1D uses x only) or the plane.
    Math::Vector2 position{};
    Asset::AssetGuid clip{};
    float speed = 1.0F;
    bool loop = true;

    [[nodiscard]] bool operator==(const AnimationBlendPoint&) const = default;
};

/// What a state of a StateMachine is. A Conduit plays nothing: it is a stop on the way, so one set
/// of conditions can guard many moves (many states lead into it, it leads on to a few).
enum class AnimationStateKind : std::uint8_t {
    State = 0,
    Conduit,
    /// Plays nothing: one box that stands for the states in `aliasOf`. A transition leaving the alias
    /// can be taken from any of them, so one arrow does the work of several. Nothing moves into it.
    Alias,
};

/// When a state runs one of its events.
enum class AnimationStateEventWhen : std::uint8_t {
    OnEnter = 0,
    OnExit,
    /// Every step the state is active.
    OnUpdate,
};

/// What a state event does to a parameter.
enum class AnimationStateEventAction : std::uint8_t {
    /// Writes `value` to a Float parameter.
    SetFloat = 0,
    /// Turns a Bool parameter on (`value` at least 0.5) or off.
    SetBool,
    /// Fires a Trigger parameter.
    Fire,
};

/// One thing a state does to a parameter when it is entered, left or updated.
struct AnimationStateEvent final {
    AnimationStateEventWhen when = AnimationStateEventWhen::OnEnter;
    AnimationStateEventAction action = AnimationStateEventAction::SetFloat;
    std::string parameter;
    float value = 0.0F;

    [[nodiscard]] bool operator==(const AnimationStateEvent&) const = default;
};

/// What a StateMachine keeps for one state besides what it plays. Kept by slot; a state with no
/// entry is a plain State at normal speed with no events.
struct AnimationStateSettings final {
    AnimationStateKind kind = AnimationStateKind::State;
    /// Playback rate of what the state plays, on top of the clips' own (1 normal, 0 freezes).
    float speed = 1.0F;
    std::vector<AnimationStateEvent> events;
    /// Alias: the states (slots) it stands for.
    std::vector<std::uint32_t> aliasOf;

    [[nodiscard]] bool operator==(const AnimationStateSettings&) const = default;
};

enum class AnimationExternalValueKind : std::uint8_t {
    Float = 0,
    Bool,
    Text,
};

/// One named setting of an External node: a number, a switch or a piece of text, as its type defines them.
struct AnimationExternalParameter final {
    std::string name;
    AnimationExternalValueKind kind = AnimationExternalValueKind::Float;
    /// Float, and Bool (at least 0.5 is on).
    float value = 0.0F;
    /// Text.
    std::string text;

    [[nodiscard]] bool operator==(const AnimationExternalParameter&) const = default;
};

struct AnimationGraphNode final {
    /// Unique within the graph and never 0; inputs refer to nodes by it.
    std::uint32_t id = 0U;
    AnimationGraphNodeKind kind = AnimationGraphNodeKind::Clip;
    std::string name;
    /// Where the graph editor draws it.
    Math::Vector2 position{};
    /// Child node ids, in the order the kind gives them meaning. 0 is an empty slot.
    std::vector<std::uint32_t> inputs;

    // Clip
    Asset::AssetGuid clip{};
    bool loop = true;
    /// Clip playback rate, and TimeScale's rate when it has no parameter.
    float speed = 1.0F;

    /// The parameter a Blend2 / BlendSpace1D / Additive weight, a TimeScale rate or a OneShot
    /// trigger reads. Empty uses `value`.
    std::string parameter;
    /// The weight or position used when there is no parameter.
    float value = 0.5F;
    /// Blend Space 1D / 2D: its animations. A 1D space keeps them in rising x.
    std::vector<AnimationBlendPoint> blendPoints;
    /// Blend Space 1D / 2D: the area its editor shows (1D uses X only). Points may sit outside it.
    Math::Vector2 areaMin{-1.0F, -1.0F};
    Math::Vector2 areaMax{1.0F, 1.0F};
    /// BlendSpace2D: the second axis's parameter, and its value when there is none.
    std::string parameterY;
    float valueY = 0.0F;
    /// Blend Space 1D / 2D: how the position picks what plays.
    AnimationBlendMode blendMode = AnimationBlendMode::Blend;
    /// Blend Space 1D / 2D: how long the position takes to follow its parameters, as the time to
    /// close half the gap (a critically damped spring, so it never overshoots). 0 follows at once.
    float smoothingSeconds = 0.0F;
    /// LayeredBlend: the bones whose branches take the layer. Empty takes the whole body.
    std::vector<std::string> bones;
    /// Select: start the picked input over from its beginning when it is picked.
    bool restart = true;
    /// OneShot fade in and out, Select's fade, and a Nearest blend space's hand-over, in seconds.
    float fadeSeconds = 0.2F;
    /// Blend / Blend Space / Additive: the inputs keep in step - the heaviest one leads, the others
    /// play at its phase, so a walk and a run blend with their feet together.
    bool sync = false;
    /// StateMachine: the state it starts in, and the moves between states.
    std::uint32_t entryState = 0U;
    std::vector<AnimationGraphTransition> transitions;
    /// StateMachine: where its state view draws each state (by slot), and its Entry and Any boxes.
    /// Fewer positions than states is fine: the rest are laid out on a grid.
    std::vector<Math::Vector2> statePositions;
    Math::Vector2 entryPosition{-240.0F, 0.0F};
    Math::Vector2 anyPosition{-240.0F, 120.0F};
    /// StateMachine: each state's name, by slot (empty: named after what it plays).
    std::vector<std::string> stateNames;
    /// StateMachine: the shared transition rules transitions may point at (`AnimationGraphTransition::rule`).
    std::vector<AnimationTransitionRule> transitionRules;
    /// StateMachine: each state's kind, speed and events, by slot (fewer than states is fine).
    std::vector<AnimationStateSettings> stateSettings;
    /// The graph the editor shows this node in when no wire says (a node not wired yet): a State
    /// Machine's id and the state's slot; 0 is the top tree. A wired node goes where its wire leads.
    std::uint32_t owner = 0U;
    std::uint32_t ownerState = 0U;
    /// Blend Space 1D / 2D: the lines its editor's grid has per axis (points snap to them when
    /// `snapToGrid`), and each axis's name (its parameter's when empty).
    std::uint32_t gridX = 4U;
    std::uint32_t gridY = 4U;
    bool snapToGrid = true;
    std::string axisNameX;
    std::string axisNameY;
    /// TwoBoneIK / LookAt: the effector or target when `targetSource` is Fixed. ModifyBone: the
    /// translation. In the skeleton's space (ModifyBone: in `space`).
    Math::Vector3 target{};
    /// TwoBoneIK: the direction the middle joint bends toward (zero: keep the pose's bend).
    /// LookAt: the bone's own axis that points at the target.
    Math::Vector3 pole{0.0F, 0.0F, 1.0F};
    /// ModifyBone: rotation (XYZ Euler, degrees) and scale.
    Math::Vector3 rotationDegrees{};
    Math::Vector3 boneScale{1.0F, 1.0F, 1.0F};
    AnimationGraphTargetSource targetSource = AnimationGraphTargetSource::Fixed;
    std::string targetBone;
    AnimationBoneModifyMode modifyMode = AnimationBoneModifyMode::Add;
    AnimationBoneSpace space = AnimationBoneSpace::Local;
    /// LookAt: the most the bone turns away from its pose.
    float clampDegrees = 180.0F;
    /// TwoBoneIK / ModifyBone / LookAt: a Float parameter for the alpha, instead of `value`.
    std::string alphaParameter;
    /// BlendByBool: seconds to fade back to the second input when the Bool turns false.
    float fadeBackSeconds = 0.2F;
    /// Clip: where in the clip it starts (and starts over), in seconds.
    float startSeconds = 0.0F;
    /// OneShot: seconds to fade back out at the shot's end (`fadeSeconds` is the fade in).
    /// Negative: the same as the fade in.
    float fadeOutSeconds = -1.0F;
    /// SavePose: the name the pose is kept under. UsePose: the name it looks for.
    std::string poseName;
    /// OneShot: fires again on its own, `autoRestartDelaySeconds` after each shot ends.
    bool autoRestart = false;
    float autoRestartDelaySeconds = 1.0F;
    /// External: the plugin's node type (for example "posedrive.pose_search") and its settings.
    std::string externalType;
    std::vector<AnimationExternalParameter> externalParameters;

    [[nodiscard]] bool operator==(const AnimationGraphNode&) const = default;
};

/// What a node remembers between steps. Kept beside the graph, index for index, and rebuilt
/// whenever the graph's shape changes; never saved.
struct AnimationGraphNodeState final {
    /// Clip: seconds into the clip.
    double timeSeconds = 0.0;
    /// StateMachine: the active state and the one fading out.
    std::uint32_t activeState = 0U;
    std::uint32_t previousState = kAnyAnimationState;
    float fadeElapsedSeconds = 0.0F;
    float fadeSeconds = 0.0F;
    /// StateMachine: the curve of the crossfade under way, whether it may be interrupted, the last
    /// transition taken (an index into `transitions`, kAnyAnimationState for none) and how long
    /// the active state has been active.
    AnimationTransitionCurve fadeCurve = AnimationTransitionCurve::Linear;
    bool fadeInterruptible = true;
    std::uint32_t lastTransition = kAnyAnimationState;
    float stateSeconds = 0.0F;
    /// OneShot: playing, and for how long.
    bool shotActive = false;
    float shotElapsedSeconds = 0.0F;
    /// OneShot with auto restart: seconds since the last shot ended (negative: no shot yet).
    float sinceShotSeconds = -1.0F;
    bool started = false;
    /// Blend Space: each point's place in its clip, and whether it has played yet.
    std::vector<double> pointTimes;
    std::vector<bool> pointStarted;
    /// Blend Space: the smoothed position and how fast it is moving; `blendAtSet` once it has one.
    Math::Vector2 blendAt{};
    Math::Vector2 blendVelocity{};
    bool blendAtSet = false;
    /// Blend Space: how much each point counted in the last step (what the editor shows).
    std::vector<float> pointWeights;
    /// Blend Space, Nearest: the point playing; kAnyAnimationState before the first step.
    std::uint32_t nearestPoint = kAnyAnimationState;
    /// Blend Space 2D: its triangles (point indices), and the points they were made from.
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<Math::Vector2> triangulatedPoints;
    /// How much this node counted in the last step's output, 0..1: what the editor shows on wires.
    float weight = 0.0F;
    /// StateMachine, inertialized transition: how far the pose that was showing is from the state
    /// just entered, per channel, fading out over `inertialSeconds`.
    std::vector<Math::Vector3> inertialPosition;
    std::vector<Math::Quaternion> inertialRotation;
    std::vector<Math::Vector3> inertialScale;
    float inertialElapsedSeconds = 0.0F;
    float inertialSeconds = 0.0F;
    /// External: what its type keeps (made on the first step), and what it is playing now and what it left.
    AnimationExternalInstanceHandle external;
    Asset::AssetGuid externalClip{};
    double externalTimeSeconds = 0.0;
    float externalSpeed = 1.0F;
    bool externalLoop = true;
    bool externalStarted = false;
    /// The animation fading out after a switch, and how far the fade has gone.
    Asset::AssetGuid externalFromClip{};
    double externalFromTimeSeconds = 0.0;
    float externalFromSpeed = 1.0F;
    bool externalFromLoop = true;
    bool externalFromStarted = false;
    float externalFadeElapsedSeconds = 0.0F;
    float externalFadeSeconds = 0.0F;

    [[nodiscard]] bool operator==(const AnimationGraphNodeState&) const = default;
};

/// AnimationGraph's own state: an animation graph evaluated every frame. What it moves, which
/// channels and whether it runs live in its AnimationDriver base (AnimationDriverComponent).
/// A comment box on the graph editor's canvas (editor only: the runtime never reads it).
struct AnimationGraphComment final {
    std::string title = "Comment";
    Math::Vector2 position{};
    Math::Vector2 size{260.0F, 160.0F};
    /// RGBA, 0..255.
    std::uint32_t color = 0x1E50822DU;
    /// The graph it is drawn in: 0 the top tree, else a State Machine's id and the state's slot.
    std::uint32_t owner = 0U;
    std::uint32_t ownerState = 0U;
    [[nodiscard]] bool operator==(const AnimationGraphComment&) const = default;
};

struct AnimationGraphComponent final {
    /// Outliner entity with AnimationSequencerComponent supplying clips to this graph.
    Entity sequencer = kInvalidEntity;
    /// Optional: the MontageSequencer whose montages play on this graph's Slot nodes. Unset, any
    /// MontageSequencer posing the same skeleton does.
    Entity montageSequencer = kInvalidEntity;
    std::vector<AnimationParameter> parameters;
    /// A new tree starts as Output fed by one Clip, so picking a clip is all it takes to play.
    std::vector<AnimationGraphNode> nodes = MakeDefaultAnimationGraph();
    /// The editor's comment boxes around groups of nodes.
    std::vector<AnimationGraphComment> comments;

    // ---- Runtime state, written by the tree; never saved ----------------------------------------
    std::vector<AnimationGraphNodeState> nodeStates;
    /// The state machine state names currently active, for the Inspector while playing.
    std::string activeStates;
    /// The root bone's ground travel over the last step, in the skeleton's space (root motion on).
    Math::Vector3 rootMotionDelta{};
    /// Clip events the last step passed, in the clips that counted most (weight at least a half).
    std::vector<std::string> firedEvents;
    /// Montages playing on this graph's Slot nodes, set by the engine before each step.
    std::vector<AnimationGraphSlotPose> slotPoses;
    /// True when the last step had a Slot node that took a montage's pose.
    bool slotUsed = false;
    /// Cached hash of node IDs/kinds/wiring from the last validated RunTree step; never saved.
    std::uint64_t topologyHash = 0U;

    [[nodiscard]] static std::vector<AnimationGraphNode> MakeDefaultAnimationGraph() {
        AnimationGraphNode output;
        output.id = 1U;
        output.kind = AnimationGraphNodeKind::Output;
        output.name = "Output";
        output.position = Math::Vector2{320.0F, 0.0F};
        output.inputs = {2U};
        AnimationGraphNode clip;
        clip.id = 2U;
        clip.kind = AnimationGraphNodeKind::Clip;
        clip.name = "Clip";
        return {output, clip};
    }

    /// Authored data only: runtime state is ignored.
    [[nodiscard]] bool HasSameSettings(const AnimationGraphComponent& other) const {
        return sequencer == other.sequencer && montageSequencer == other.montageSequencer && parameters == other.parameters &&
               nodes == other.nodes && comments == other.comments;
    }

    [[nodiscard]] bool operator==(const AnimationGraphComponent&) const = default;
};

/// Why a graph is malformed, or empty when it is not: exactly one Output, unique non-zero ids, every
/// input a real node or an empty slot (0), no node used twice or in a cycle, kind-specific input
/// counts, ascending blend-space points, transitions between real states, unique parameter names,
/// and everything within its bounds. An empty slot or a parameter name nobody declared is allowed -
/// a graph half-built in the editor is still a graph - and simply reads as no pose / its default.
[[nodiscard]] std::string DescribeAnimationGraphProblem(const AnimationGraphComponent& component);

/// DescribeAnimationGraphProblem finds nothing. False, too, if checking runs out of memory.
[[nodiscard]] bool IsAnimationGraphComponentValid(const AnimationGraphComponent& component) noexcept;

/// Older graphs fed a Blend Space's points through input slots. Moves each Clip on such a slot into
/// the space's own points (its clip, speed and loop) and removes the Clip node; any other node on a
/// slot is left in the graph, unconnected, and its point keeps its place with no animation.
/// Returns how many inputs could not be folded in (0 when all were Clips or empty).
std::size_t MigrateBlendSpaceInputs(std::vector<AnimationGraphNode>& nodes,
                                       const std::vector<std::vector<Math::Vector2>>& legacyPositions);

/// A fresh id one past the highest in use.
[[nodiscard]] std::uint32_t NextAnimationGraphNodeId(const std::vector<AnimationGraphNode>& nodes) noexcept;

} // namespace AE::Scene
