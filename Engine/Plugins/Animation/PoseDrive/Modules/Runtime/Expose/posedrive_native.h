// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_schema.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace AE::PoseDrive::Native {

// The C++ face of PoseDrive's Rust core (Plugins/Animation/PoseDrive/Rust), which is linked into the engine's one
// Rust library. Plain data goes across the boundary and C++ owns every buffer. When the engine is built without Rust,
// every call returns `Unavailable` and nothing else happens, so callers can ask `IsAvailable()` first.

enum class Status : std::int32_t {
    Ok = 0,
    NullArgument = -1,
    BadArgument = -2,
    CapacityTooSmall = -3,
    InvalidFormat = -4,
    NonFinite = -5,
    Misaligned = -6,
    LimitExceeded = -7,
    /// The Rust core is not part of this build, or its interface does not match this header.
    Unavailable = -1000,
};

enum class Quantization : std::uint32_t {
    Float32 = 0,
    Float16 = 1,
    UInt8 = 2,
};

/// True when the Rust core is linked and its interface version and struct layouts match this header.
[[nodiscard]] bool IsAvailable() noexcept;

/// One clip resampled at the schema rate, in the space the feature channels read: the ground position and planar
/// facing of the root joint, and the position of each joint the schema names relative to the same origin.
struct ClipSamples final {
    std::uint32_t sampleCount = 0U;
    std::uint32_t jointCount = 0U;
    bool looping = false;
    /// `sampleCount * 3` values (x, y, z).
    std::span<const float> rootPosition;
    /// `sampleCount * 2` values: the unit forward vector on the ground plane (x, z).
    std::span<const float> rootForward;
    /// `sampleCount * jointCount * 3` values.
    std::span<const float> jointPosition;
};

struct ExtractedRows final {
    /// `sampleCount * dimensions` raw values, row after row. A row that could not be read is all zeros.
    std::vector<float> features;
    /// One flag per sample: 1 when the row could be read (every offset landed inside the clip or wrapped).
    std::vector<std::uint8_t> valid;
};

/// The length of one feature row for `blocks`.
[[nodiscard]] Status FeatureDimensions(std::span<const FeatureBlock> blocks, std::uint32_t& outDimensions) noexcept;

/// Extracts one row per sample. `out` is replaced on success and left empty on failure.
[[nodiscard]] Status ExtractClip(std::span<const FeatureBlock> blocks, const ClipSamples& clip, float sampleRate,
                                 ExtractedRows& out);

/// Which search index a database image carries.
enum class IndexKind : std::uint32_t {
    None = 0,
    KdTree = 1,
    VpTree = 2,
};

/// A search algorithm. `FromFile` uses whatever index the image carries (a linear scan when it has none).
enum class SearchBackend : std::uint32_t {
    FromFile = 0,
    Linear = 1,
    KdTree = 2,
    VpTree = 3,
};

/// A distance kernel. `Auto` takes the best one the CPU runs.
enum class Kernel : std::uint32_t {
    Auto = 0,
    Scalar = 1,
    Avx2 = 2,
    Neon = 3,
};

struct ImageInput final {
    std::uint32_t dimensions = 0U;
    Quantization quantization = Quantization::Float32;
    std::uint32_t clipCount = 0U;
    float sampleRate = 30.0F;
    std::uint64_t layoutHash = 0U;
    /// `sampleCount * dimensions` values, row after row: raw values, or (with `fixedNormalization`) values already in
    /// the stored space.
    std::span<const float> features;
    /// `dimensions` weights, applied after normalization.
    std::span<const float> weights;
    /// One entry per sample.
    std::span<const std::uint32_t> sampleClip;
    std::span<const float> sampleTime;
    std::span<const std::uint32_t> sampleTags;
    std::span<const std::byte> metadata;
    /// The index to store, built by `BuildIndex`; `IndexKind::None` with an empty span for none.
    IndexKind indexKind = IndexKind::None;
    std::span<const std::byte> index;
    /// When set, `features` are stored values and `means` and `stds` (one per dimension) are written to the
    /// dimension table unchanged instead of being worked out from the rows.
    bool fixedNormalization = false;
    std::span<const float> means;
    std::span<const float> stds;
};

/// What the header of a database image says. Offsets are from the start of the image.
struct ImageInfo final {
    std::uint32_t formatVersion = 0U;
    std::uint32_t sampleCount = 0U;
    std::uint32_t dimensions = 0U;
    /// Values per stored row, at least `dimensions`, padded so rows stay aligned.
    std::uint32_t stride = 0U;
    Quantization quantization = Quantization::Float32;
    std::uint32_t clipCount = 0U;
    float sampleRate = 0.0F;
    std::uint64_t layoutHash = 0U;
    std::uint64_t dimensionTableOffset = 0U;
    std::uint64_t sampleTableOffset = 0U;
    std::uint64_t featureOffset = 0U;
    std::uint64_t metadataOffset = 0U;
    std::uint64_t metadataBytes = 0U;
    std::uint64_t totalBytes = 0U;
    IndexKind indexKind = IndexKind::None;
    std::uint64_t indexOffset = 0U;
    std::uint64_t indexBytes = 0U;
};

/// The exact size of the image for these counts.
[[nodiscard]] Status ImageSize(std::uint32_t dimensions, Quantization quantization, std::uint32_t sampleCount,
                               std::uint64_t metadataBytes, IndexKind indexKind, std::uint64_t& outBytes) noexcept;

/// Writes the image into `out` (at least `ImageSize` bytes). The same input always gives the same bytes.
[[nodiscard]] Status BuildImage(const ImageInput& input, std::span<std::byte> out, std::uint64_t& outWritten) noexcept;

/// Checks the whole image: structure, checksum, tables and every stored row.
[[nodiscard]] Status ValidateImage(std::span<const std::byte> image, ImageInfo& outInfo) noexcept;

/// Decodes row `index` into `out` (at least `dimensions` values), in normalized and weighted space.
[[nodiscard]] Status ReadRow(std::span<const std::byte> image, std::uint32_t index, std::span<float> out) noexcept;

/// The bytes an index of `kind` takes for `sampleCount` rows.
[[nodiscard]] Status IndexSize(IndexKind kind, std::uint32_t sampleCount, std::uint64_t& outBytes) noexcept;

/// Builds the search index of `kind` over the rows of `image` (an image without an index, or with one: only the
/// rows are read). `out` must be exactly `IndexSize` bytes and 4-byte aligned; `scratch` needs one value per row.
[[nodiscard]] Status BuildIndex(std::span<const std::byte> image, IndexKind kind, std::span<std::byte> out,
                                std::span<float> scratch) noexcept;

/// The kernels this CPU runs: bit `static_cast<int>(kernel) - 1` is set for each.
[[nodiscard]] std::uint32_t AvailableKernels() noexcept;

struct SearchFilter final {
    /// A sample is a candidate when its tags contain all of `requireAll`, at least one of `requireAny` (ignored
    /// when zero) and none of `forbid`.
    std::uint32_t requireAll = 0U;
    std::uint32_t requireAny = 0U;
    std::uint32_t forbid = 0U;
};

inline constexpr std::uint32_t kMaximumNeighbours = 64U;

struct SearchRequest final {
    /// One value per dimension, already normalized and weighted (see `PoseDatabase::NormalizeQuery`).
    std::span<const float> query;
    std::uint32_t k = 1U;
    SearchFilter filter;
    SearchBackend backend = SearchBackend::FromFile;
    Kernel kernel = Kernel::Auto;
};

struct SearchStats final {
    std::uint32_t found = 0U;
    std::uint32_t rowsEvaluated = 0U;
    std::uint32_t nodesVisited = 0U;
    SearchBackend backendUsed = SearchBackend::Linear;
    Kernel kernelUsed = Kernel::Scalar;
};

/// The `request.k` nearest samples, best first, written to `outRows` / `outDistance` (each at least `k` long).
/// Distances are squared, in the database's normalized space; ties go to the lower sample number. The image must
/// already have passed `ValidateImage`.
[[nodiscard]] Status Search(std::span<const std::byte> image, const SearchRequest& request,
                            std::span<std::uint32_t> outRows, std::span<float> outDistance, SearchStats& outStats) noexcept;

[[nodiscard]] const char* StatusName(Status status) noexcept;

} // namespace AE::PoseDrive::Native
