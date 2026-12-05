// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_config.h"
#include "posedrive_database.h"
#include "posedrive_schema.h"

#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace AE::Asset {
struct AnimationClipAsset;
} // namespace AE::Asset

namespace AE::PoseDrive {

// Cooks animation clips into a pose database. Each clip is resampled at the schema's rate, its skeleton is posed
// from the clip's own rest pose, the root's ground position and facing are taken from the schema's root joint, and the
// Rust core turns that into one normalized feature row per sample.

/// A span of a clip whose samples also carry `tags`, for example the frames a character is stopping.
struct TagRange final {
    float startSeconds = 0.0F;
    float endSeconds = 0.0F;
    std::uint32_t tags = 0U;
};

struct BuildClip final {
    /// Not owned; must stay alive for the call.
    const Asset::AnimationClipAsset* clip = nullptr;
    /// Whether the end of the clip leads back to its start. A looping clip's rows are never dropped at its ends.
    bool looping = false;
    /// Tags every sample of the clip carries (bit `i` for the schema's tag `i`).
    std::uint32_t tags = 0U;
    /// Tags only some samples carry.
    std::vector<TagRange> ranges;
};

/// Which search index a built database carries.
enum class IndexChoice : std::uint8_t {
    /// Build each candidate, time them on this database and keep the fastest exact one. The timing makes the choice
    /// (and so the bytes of the file) depend on the machine that built it; use a fixed choice for reproducible builds.
    Auto = 0,
    /// No index: every search scans all rows.
    Linear,
    KdTree,
    VpTree,
};

/// Lets another thread watch and stop a build. The build checks `cancel` between clips and between index candidates,
/// so a stop takes effect after the step in progress, not instantly.
struct BuildControl final {
    std::atomic<bool> cancel{false};
    /// Set by the build when it knows how many clips it will process, and counted up as each one is done.
    std::atomic<std::uint32_t> clipsTotal{0U};
    std::atomic<std::uint32_t> clipsDone{0U};
};

struct BuildOptions final {
    Native::Quantization quantization = Native::Quantization::Float32;
    /// A schema with more dimensions is refused.
    std::uint32_t maxDimensions = kMaximumFeatureDimensions;
    /// A build that would hold more samples is refused.
    std::uint64_t maxSamples = DatabaseSettings{}.maxSamples;
    /// Whether a clip must be conformed to the engine's Humanoid (the shipped content is).
    bool requireConformed = true;
    IndexChoice index = IndexChoice::Auto;
    /// Optional; must outlive the call.
    BuildControl* control = nullptr;
    /// For `IndexChoice::Auto`: how many sample searches time each candidate, and how many neighbours each asks for.
    std::uint32_t benchmarkQueries = 32U;
    std::uint32_t benchmarkNeighbours = 8U;
};

/// What timing one search backend on a database gave.
struct BackendTiming final {
    Native::SearchBackend backend = Native::SearchBackend::Linear;
    /// Median time of one search, in microseconds.
    double medianMicroseconds = 0.0;
    /// Mean samples whose distance was computed per search.
    double meanRowsEvaluated = 0.0;
    /// Whether it returned exactly what the linear scan returned for every timed query.
    bool exact = true;
    /// Seconds spent building its index.
    double buildSeconds = 0.0;
};

enum class BuildCode : std::uint8_t {
    Ok = 0,
    Unavailable,
    InvalidSchema,
    NoClips,
    TooManyClips,
    InvalidClip,
    ClipNotConformed,
    MissingJoint,
    InvalidTags,
    TooManyDimensions,
    TooManySamples,
    NoUsableSamples,
    NativeFailure,
    InvalidImage,
    /// An update names a clip the database does not hold.
    UnknownClip,
    /// An update would leave two clips with the same id.
    DuplicateClip,
    /// An update was given a database that is not loaded.
    NotLoaded,
    /// `BuildControl::cancel` was set; nothing was produced.
    Cancelled,
};

struct BuildResult final {
    BuildCode code = BuildCode::NoClips;
    /// The clip the problem is in, when it is in one.
    std::int32_t clipIndex = -1;
    std::string message;
    /// Samples written, and samples left out because an offset fell off the end of a clip that does not loop.
    std::uint32_t samples = 0U;
    std::uint32_t droppedSamples = 0U;
    /// For an update: samples carried over unchanged from the old database, and samples removed with their clips.
    std::uint32_t keptSamples = 0U;
    std::uint32_t removedSamples = 0U;
    /// For an update of an 8-bit database: the carried-over rows were requantized onto the new value ranges.
    bool requantized = false;
    /// The index the database carries, and (for `IndexChoice::Auto`) the timings that chose it.
    Native::IndexKind index = Native::IndexKind::None;
    std::vector<BackendTiming> timings;

    [[nodiscard]] bool IsOk() const noexcept {
        return code == BuildCode::Ok;
    }
};

/// The options for a platform tier under `config`.
[[nodiscard]] BuildOptions MakeBuildOptions(const PoseDriveConfig& config, const PerformanceTier& tier);

/// Builds a database. `outDatabase` is replaced only on success.
[[nodiscard]] BuildResult BuildPoseDatabase(const PoseSchema& schema, std::span<const BuildClip> clips,
                                            const BuildOptions& options, PoseDatabase& outDatabase);

/// Changes a database without extracting its other clips again: drops the samples of the clips in `removeClips` (by
/// clip id) and adds the samples of `addClips`, which are extracted with the database's own schema. `outDatabase` is
/// replaced only on success, and `existing` is not touched.
///
/// The carried-over rows keep their stored values and the database keeps its normalization (each dimension's mean,
/// spread and weight), so a search against the old and the new database measures distance the same way. Float rows are
/// carried over bit for bit; 8-bit rows are requantized onto the new value range (`BuildResult::requantized`). The
/// normalization is not refreshed to fit the added clips: rebuild from the clips when the content has drifted far from
/// what the database was first built from. The quantization of the result is the old database's (`options.quantization`
/// is ignored); `options.index` chooses the search index of the result as in a full build.
[[nodiscard]] BuildResult UpdatePoseDatabase(const PoseDatabase& existing, std::span<const BuildClip> addClips,
                                             std::span<const std::string> removeClips, const BuildOptions& options,
                                             PoseDatabase& outDatabase);

} // namespace AE::PoseDrive
