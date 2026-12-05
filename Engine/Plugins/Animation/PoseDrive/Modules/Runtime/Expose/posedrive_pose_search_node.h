// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "animation_external_node.h"
#include "posedrive_library.h"
#include "posedrive_search.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// The Pose Search graph node. It is an External node (see animation_external_node.h) of the type
// "posedrive.pose_search": each step it decides which clip of a pose database the character should be playing and
// where in it, and the engine plays that clip, fades between switches, and mixes root motion and events as it does
// for any clip. The node holds no pose of its own.
//
// What the node does is set by its parameters, never by code:
//   database             Text   name of a database in the `PoseDatabaseLibrary` (required)
//   bind.<channelId>     Text   the graph's Vector3 parameter that supplies that schema channel's values; for a channel
//                               with several offsets the parameters are `<name>.0`, `<name>.1`, ... (one per offset).
//                               Position and velocity channels read (x, y, z); trajectory channels read (x, z).
//                               A channel without a binding keeps the values of the pose being played (the
//                               "continuing pose"), so it never pulls a switch.
//   searchInterval       Float  seconds between searches while a clip plays (default 0.1)
//   minimumImprovement   Float  how much better (0..1, a fraction of the continuing pose's cost) a candidate must be
//                               to switch (default 0.1)
//   minimumSwitch        Float  seconds the node plays a clip before it may switch again (default 0.2)
//   neighborhood         Float  seconds either side of the playing time within the same clip that count as "already
//                               there", so the best candidate is not the pose being played (default 0.2)
//   candidates           Float  how many nearest rows are asked for (1..64, default 4)
//   blend                Float  seconds to fade on a switch (default 0.2)
//   playbackSpeed        Float  playback rate of the chosen clip (default 1)
//   requireTags / requireAnyTags / forbidTags   Text   comma separated schema tag names: hard filters applied before
//                               any ranking
//   cache                Bool   reuse recent answers (default true); cacheCapacity and cacheMaxAgeFrames (Float) size it
//
// Every choice carries a reason (`PoseSearchReason`) and the costs that decided it, read through `Explain()` or the
// instance's `LastDecision()`.

inline constexpr std::string_view kPoseSearchNodeType = "posedrive.pose_search";

/// Why the node did what it did on its last search.
enum class PoseSearchReason : std::uint8_t {
    /// It has not searched yet.
    None = 0,
    /// Nothing was playing: took the best match.
    Initial,
    /// The playing clip ran out of rows: took the best match.
    ClipEnded,
    /// A candidate beat the playing pose by the required margin.
    BetterMatch,
    /// Nothing beat the playing pose by enough, or it switched too recently.
    KeepCurrent,
    /// The playing pose was the best there was (every candidate was in its neighborhood).
    AlreadyBest,
    /// The filter let no row through.
    NoCandidate,
    /// The named database is not in the library.
    NoDatabase,
    /// The node's settings cannot be used with the database (see the message).
    InvalidSettings,
};

[[nodiscard]] std::string_view PoseSearchReasonName(PoseSearchReason reason) noexcept;

struct PoseSearchDecision final {
    PoseSearchReason reason = PoseSearchReason::None;
    /// The row the node switched to, or the row it is staying on (-1 when none).
    std::int64_t row = -1;
    std::string clipId;
    float timeSeconds = 0.0F;
    /// Squared distance of the best candidate and of the playing pose to the query (negative: not known).
    float candidateCost = -1.0F;
    float currentCost = -1.0F;
    std::uint32_t candidatesConsidered = 0U;
    std::uint32_t rowsEvaluated = 0U;
    bool fromCache = false;
    bool switched = false;
    std::string message;
};

/// The node type: register it with `RegisterPoseSearchNode`.
class PoseSearchNodeType final : public Scene::IAnimationExternalNodeType {
public:
    PoseSearchNodeType(std::shared_ptr<PoseDatabaseLibrary> library, SearchSettings defaults);
    [[nodiscard]] std::string_view TypeName() const noexcept override;
    [[nodiscard]] std::string Validate(const Scene::AnimationGraphNode& node) const override;
    [[nodiscard]] std::unique_ptr<Scene::IAnimationExternalNodeInstance> Create(const Scene::AnimationGraphNode& node) const override;

private:
    std::shared_ptr<PoseDatabaseLibrary> m_library;
    SearchSettings m_defaults;
};

/// What an instance of the node exposes beyond the engine's interface.
class PoseSearchInstance : public Scene::IAnimationExternalNodeInstance {
public:
    [[nodiscard]] virtual const PoseSearchDecision& LastDecision() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t Searches() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t CacheHits() const noexcept = 0;
};

/// Registers / removes the node type in `registry`. False when the name is taken (or, for unregister, not there).
[[nodiscard]] bool RegisterPoseSearchNode(Scene::AnimationExternalNodeRegistry& registry,
                                          std::shared_ptr<PoseDatabaseLibrary> library, const SearchSettings& defaults = {});
bool UnregisterPoseSearchNode(Scene::AnimationExternalNodeRegistry& registry);

/// The instance of node `nodeId` in `tree`, or null when it is not a Pose Search node or has not been stepped.
[[nodiscard]] const PoseSearchInstance* FindPoseSearchInstance(const Scene::AnimationGraphComponent& tree, std::uint32_t nodeId);

} // namespace AE::PoseDrive
