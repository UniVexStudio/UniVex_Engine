// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "asset_guid.h"
#include "vector3.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AE::Asset {

/// An Motion Montage (`.aemontage`), the standard montage: a timed piece of animation a character
/// plays on top of what it is doing - an attack, a reload, an emote.
///
///   time ->   0 ........................................................ length
///   Sections  [Start      ][Attack1          ][Attack2        ][End    ]
///   Slot      [ clip A           ][ clip B (x2)        ][ clip C        ]
///   Notifies        ^footstep          ^hit                  ^hit
///   States             [---- hit_window ----]
///   Curves    ~~~~~~~~ (a value over time the game can read)
///
/// The clips of the slot play one after another; their lengths make the montage's length.
/// Sections cut that time into named parts; each says which section follows it (or that it loops,
/// or that the montage ends there), which is how combos are made. Notifies and notify states are
/// raised to the character's script as the playhead passes them.
inline constexpr std::size_t kMaximumMontageSegments = 64U;
inline constexpr std::size_t kMaximumMontageSections = 64U;
inline constexpr std::size_t kMaximumMontageNotifies = 512U;
inline constexpr std::size_t kMaximumMontageCurves = 32U;
inline constexpr std::size_t kMaximumMontageCurveKeys = 1024U;
inline constexpr std::size_t kMaximumMontageNameBytes = 128U;

/// One clip in the slot track: the part of it [clipStart, clipEnd] (seconds of the clip; clipEnd
/// <= 0 means the clip's end), played `loops` times at `rate`.
struct MontageSegment final {
    AssetGuid clip;
    double clipStart = 0.0;
    double clipEnd = 0.0;
    double rate = 1.0;
    std::uint32_t loops = 1U;
    /// The clip's own length, kept so the montage's timing reads without loading every clip.
    double clipLength = 0.0;
    [[nodiscard]] bool operator==(const MontageSegment&) const = default;
};

/// A named part of the montage starting at `time`. `next` names the section that follows: empty
/// ends the montage at this section's end, its own name loops it.
struct MontageSection final {
    std::string name;
    double time = 0.0;
    std::string next;
    [[nodiscard]] bool operator==(const MontageSection&) const = default;
};

/// What a notify (or notify state) does when it fires, on top of telling the character's script its
/// name: nothing more (Event), or something the montage itself carries out.
enum class MontageNotifyKind : std::uint8_t {
    Event = 0,       ///< only the named event reaches the script
    Vfx = 1,         ///< plays a visual effect (`.aefx`), usually on a bone
    Sound = 2,       ///< plays a sound from the character or one of its bones
    CameraShake = 3, ///< shakes the view
};

inline constexpr std::size_t kMaximumMontageAssetPathBytes = 260U;

/// The settings of a notify's action. Only the fields of its `kind` are used (and saved).
struct MontageNotifyAction final {
    MontageNotifyKind kind = MontageNotifyKind::Event;
    /// Vfx: the `.aefx` file. Sound: the audio file. A project-relative path.
    std::string asset;
    /// Vfx and Sound: the bone it is on / heard from; empty is the character itself.
    std::string bone;
    /// Vfx and Sound: metres from there, turned with the bone (an effect keeps its size on any skeleton).
    Math::Vector3 offset{};
    /// Vfx: its turn on the bone, in degrees.
    Math::Vector3 rotationDegrees{};
    /// Vfx: keeps moving with the bone; off places it once, where the bone was.
    bool follow = true;
    /// Sound: how loud (1 is the file as it is).
    float volume = 1.0F;
    /// CameraShake: how hard (metres) and for how long (seconds).
    float shakeStrength = 0.2F;
    float shakeSeconds = 0.4F;
    [[nodiscard]] bool operator==(const MontageNotifyAction&) const = default;
};

/// A moment (`notify`) on a notify track.
struct MontageNotify final {
    std::string name;
    double time = 0.0;
    std::uint32_t track = 0U;
    /// How likely it is to be raised each time it is passed (1: always).
    float triggerChance = 1.0F;
    /// Raised only while the montage weighs at least this much (0: also while blending in or out).
    float minWeight = 0.0F;
    /// Its colour on the timeline, 0xRRGGBB (0: the track's own).
    std::uint32_t colour = 0U;
    /// What it does when the playhead passes it.
    MontageNotifyAction action;
    [[nodiscard]] bool operator==(const MontageNotify&) const = default;
};

/// A window [begin, end] on a notify track: its begin and end are both raised.
struct MontageNotifyState final {
    std::string name;
    double begin = 0.0;
    double end = 0.0;
    std::uint32_t track = 0U;
    /// What it does while the playhead is inside: a Vfx starts at `begin` and stops at `end` (or when
    /// the montage stops or starts blending out); the other kinds act once, at `begin`.
    MontageNotifyAction action;
    [[nodiscard]] bool operator==(const MontageNotifyState&) const = default;
};

struct MontageCurveKey final {
    double time = 0.0;
    float value = 0.0F;
    [[nodiscard]] bool operator==(const MontageCurveKey&) const = default;
};

/// A value over time (linear between keys) the game reads with `montage.curve(name)`.
struct MontageCurve final {
    std::string name;
    std::vector<MontageCurveKey> keys;
    [[nodiscard]] bool operator==(const MontageCurve&) const = default;
};

enum class MontageRootMotion : std::uint8_t {
    Off = 0,
    InPlace = 1,
    ApplyToTarget = 2,
};

/// The shape of a blend in or out over its time.
enum class MontageBlendCurve : std::uint8_t {
    Linear = 0,
    EaseIn,
    EaseOut,
    EaseInOut,
};

/// The weight `curve` gives at `t` (0..1, clamped) of the way through a blend.
[[nodiscard]] float MontageBlendCurveWeight(MontageBlendCurve curve, double t) noexcept;

struct MotionMontageAsset final {
    /// The slot it plays on: a Slot node of that name in the character's Anim Graph, or the whole
    /// body when the graph has none.
    std::string slot = "DefaultSlot";
    /// The entity the Motion Montage Editor previews it on (editor only; the game plays it on whoever asks).
    AssetGuid previewEntity;
    std::vector<MontageSegment> segments;
    std::vector<MontageSection> sections;
    std::vector<MontageNotify> notifies;
    std::vector<MontageNotifyState> notifyStates;
    std::vector<MontageCurve> curves;
    /// How many notify tracks the editor shows (at least every track a notify uses).
    std::uint32_t notifyTracks = 1U;
    /// The notify tracks' names, by track (a missing or empty one shows as "Notify <n>").
    std::vector<std::string> notifyTrackNames;
    double blendInSeconds = 0.25;
    double blendOutSeconds = 0.25;
    MontageBlendCurve blendInCurve = MontageBlendCurve::Linear;
    MontageBlendCurve blendOutCurve = MontageBlendCurve::Linear;
    /// When the blend-out starts, in seconds before the end; below 0 it starts blendOutSeconds before.
    double blendOutTriggerSeconds = -1.0;
    /// Off: the montage holds its last pose until stopped.
    bool autoBlendOut = true;
    double rateScale = 1.0;
    MontageRootMotion rootMotion = MontageRootMotion::Off;
    [[nodiscard]] bool operator==(const MotionMontageAsset&) const = default;
};

/// Whether `action` holds what its kind needs, in range: a Vfx names a `.aefx` file, a Sound an
/// audio file, the numbers are finite and sensible.
[[nodiscard]] bool IsMontageNotifyActionValid(const MontageNotifyAction& action) noexcept;

/// The kind's name in the file ("event", "vfx", "sound", "shake") and back; false for a name that is none of them.
[[nodiscard]] const char* MontageNotifyKindName(MontageNotifyKind kind) noexcept;
[[nodiscard]] bool TryParseMontageNotifyKind(const std::string& name, MontageNotifyKind& outKind) noexcept;

[[nodiscard]] bool IsMotionMontageAssetValid(const MotionMontageAsset& montage) noexcept;

/// Loads a `.aemontage` envelope (AssetKind::MotionMontage, JSON payload). Output is
/// published only after the payload parses and validates.
[[nodiscard]] bool LoadMotionMontageAsset(const std::filesystem::path& path, MotionMontageAsset& outMontage);

/// Saves a validated montage; fields at their default are left out of the file.
[[nodiscard]] bool SaveMotionMontageAsset(const MotionMontageAsset& montage, const std::filesystem::path& path);

} // namespace AE::Asset
