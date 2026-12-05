// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_native.h"

#include <limits>

#if defined(AE_HAS_RUST) && AE_HAS_RUST

// The C ABI of Plugins/Animation/PoseDrive/Rust/ffi.rs. These structs must match it field for field; `IsAvailable`
// compares their sizes with what the library reports.
extern "C" {

struct PdFeatureBlock {
    std::uint32_t kind;
    std::uint32_t joint;
    std::int32_t offset_samples;
    float weight;
};

struct PdClipView {
    std::uint32_t sample_count;
    std::uint32_t joint_count;
    std::uint32_t looping;
    std::uint32_t reserved;
    const float* root_position;
    const float* root_forward;
    const float* joint_position;
};

struct PdBuildInput {
    std::uint32_t dims;
    std::uint32_t quantization;
    std::uint32_t sample_count;
    std::uint32_t clip_count;
    float sample_rate;
    std::uint32_t flags;
    std::uint64_t layout_hash;
    std::uint64_t metadata_len;
    const float* features;
    const float* weights;
    const std::uint32_t* sample_clip;
    const float* sample_time;
    const std::uint32_t* sample_tags;
    const std::uint8_t* metadata;
    const std::uint8_t* index;
    std::uint64_t index_len;
    std::uint32_t index_kind;
    std::uint32_t index_reserved;
    const float* means;
    const float* stds;
};

constexpr std::uint32_t kBuildPrenormalized = 1U;

struct PdDatabaseInfo {
    std::uint32_t format_version;
    std::uint32_t sample_count;
    std::uint32_t dims;
    std::uint32_t stride;
    std::uint32_t quantization;
    std::uint32_t clip_count;
    float sample_rate;
    std::uint32_t reserved;
    std::uint64_t layout_hash;
    std::uint64_t dim_offset;
    std::uint64_t sample_offset;
    std::uint64_t feature_offset;
    std::uint64_t metadata_offset;
    std::uint64_t metadata_bytes;
    std::uint64_t total_bytes;
    std::uint32_t index_kind;
    std::uint32_t index_reserved;
    std::uint64_t index_offset;
    std::uint64_t index_bytes;
};

struct PdSearchRequest {
    const float* query;
    std::uint32_t* out_rows;
    float* out_distance;
    std::uint32_t query_len;
    std::uint32_t k;
    std::uint32_t require_all;
    std::uint32_t require_any;
    std::uint32_t forbid;
    std::uint32_t backend;
    std::uint32_t kernel;
    std::uint32_t reserved;
};

struct PdSearchStats {
    std::uint32_t found;
    std::uint32_t rows_evaluated;
    std::uint32_t nodes_visited;
    std::uint32_t backend_used;
    std::uint32_t kernel_used;
    std::uint32_t reserved;
};

std::uint32_t pd_abi_version();
int pd_struct_sizes(std::uint64_t* out_sizes, std::size_t capacity);
int pd_feature_dimensions(const PdFeatureBlock* blocks, std::size_t count, std::uint32_t* out_dims);
int pd_extract_clip(const PdFeatureBlock* blocks, std::size_t block_count, const PdClipView* clip, float sample_rate,
                    float* out_features, std::size_t feature_capacity, std::uint8_t* out_valid,
                    std::size_t valid_capacity);
int pd_database_image_size(std::uint32_t dims, std::uint32_t quantization, std::uint32_t sample_count,
                           std::uint64_t metadata_len, std::uint32_t index_kind, std::uint64_t* out_size);
int pd_database_build(const PdBuildInput* input, std::uint8_t* out_image, std::size_t capacity,
                      std::uint64_t* out_written);
int pd_database_validate(const std::uint8_t* data, std::size_t len, PdDatabaseInfo* out_info);
int pd_database_read_row(const std::uint8_t* data, std::size_t len, std::uint32_t row_index, float* out,
                         std::size_t capacity);
int pd_available_kernels(std::uint32_t* out_mask);
int pd_index_build(const std::uint8_t* data, std::size_t len, std::uint32_t kind, std::uint8_t* out_index,
                   std::size_t out_len, float* scratch, std::size_t scratch_len);
int pd_index_size(std::uint32_t kind, std::uint32_t rows, std::uint64_t* out_size);
int pd_database_search(const std::uint8_t* data, std::size_t len, const PdSearchRequest* request,
                       PdSearchStats* out_stats);
}

static_assert(sizeof(PdFeatureBlock) == 16U);
static_assert(sizeof(PdClipView) == 40U);
static_assert(sizeof(PdBuildInput) == 128U);
static_assert(sizeof(PdDatabaseInfo) == 112U);
static_assert(sizeof(PdSearchRequest) == 56U);
static_assert(sizeof(PdSearchStats) == 24U);

#endif

namespace AE::PoseDrive::Native {

#if defined(AE_HAS_RUST) && AE_HAS_RUST

namespace {

constexpr std::uint32_t kExpectedAbiVersion = 3U;

[[nodiscard]] Status FromCode(const int code) noexcept {
    return code >= -7 && code <= 0 ? static_cast<Status>(code) : Status::BadArgument;
}

[[nodiscard]] const std::uint8_t* Bytes(const std::byte* data) noexcept {
    return reinterpret_cast<const std::uint8_t*>(data);
}

[[nodiscard]] std::vector<PdFeatureBlock> ToC(const std::span<const FeatureBlock> blocks) {
    std::vector<PdFeatureBlock> out;
    out.reserve(blocks.size());
    for (const FeatureBlock& block : blocks) {
        out.push_back({static_cast<std::uint32_t>(block.kind), block.jointIndex, block.offsetSamples, block.weight});
    }
    return out;
}

[[nodiscard]] bool FitsU32(const std::size_t value) noexcept {
    return value <= std::numeric_limits<std::uint32_t>::max();
}

} // namespace

bool IsAvailable() noexcept {
    if (pd_abi_version() != kExpectedAbiVersion) {
        return false;
    }
    std::uint64_t sizes[6]{};
    if (pd_struct_sizes(sizes, 6U) != 0) {
        return false;
    }
    return sizes[0] == sizeof(PdFeatureBlock) && sizes[1] == sizeof(PdClipView) && sizes[2] == sizeof(PdBuildInput) &&
           sizes[3] == sizeof(PdDatabaseInfo) &&
           sizes[4] == sizeof(PdSearchRequest) && sizes[5] == sizeof(PdSearchStats);
}

Status FeatureDimensions(const std::span<const FeatureBlock> blocks, std::uint32_t& outDimensions) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    try {
        const std::vector<PdFeatureBlock> list = ToC(blocks);
        std::uint32_t dimensions = 0U;
        const Status status = FromCode(pd_feature_dimensions(list.data(), list.size(), &dimensions));
        if (status == Status::Ok) {
            outDimensions = dimensions;
        }
        return status;
    } catch (...) {
        return Status::LimitExceeded;
    }
}

Status ExtractClip(const std::span<const FeatureBlock> blocks, const ClipSamples& clip, const float sampleRate,
                   ExtractedRows& out) {
    out = {};
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    std::uint32_t dimensions = 0U;
    Status status = FeatureDimensions(blocks, dimensions);
    if (status != Status::Ok) {
        return status;
    }
    const std::vector<PdFeatureBlock> list = ToC(blocks);
    const PdClipView view{clip.sampleCount, clip.jointCount, clip.looping ? 1U : 0U, 0U,
                          clip.rootPosition.data(), clip.rootForward.data(), clip.jointPosition.data()};
    const std::size_t count = clip.sampleCount;
    ExtractedRows rows;
    try {
        rows.features.assign(count * dimensions, 0.0F);
        rows.valid.assign(count, 0U);
    } catch (...) {
        return Status::LimitExceeded;
    }
    status = FromCode(pd_extract_clip(list.data(), list.size(), &view, sampleRate, rows.features.data(),
                                      rows.features.size(), rows.valid.data(), rows.valid.size()));
    if (status == Status::Ok) {
        out = std::move(rows);
    }
    return status;
}

Status ImageSize(const std::uint32_t dimensions, const Quantization quantization, const std::uint32_t sampleCount,
                 const std::uint64_t metadataBytes, const IndexKind indexKind, std::uint64_t& outBytes) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    return FromCode(pd_database_image_size(dimensions, static_cast<std::uint32_t>(quantization), sampleCount,
                                           metadataBytes, static_cast<std::uint32_t>(indexKind), &outBytes));
}

Status BuildImage(const ImageInput& input, const std::span<std::byte> out, std::uint64_t& outWritten) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    const std::size_t samples = input.sampleClip.size();
    if (!FitsU32(samples) || input.sampleTime.size() != samples || input.sampleTags.size() != samples ||
        input.weights.size() != input.dimensions || input.features.size() != samples * input.dimensions) {
        return Status::BadArgument;
    }
    if (input.fixedNormalization && (input.means.size() != input.dimensions || input.stds.size() != input.dimensions)) {
        return Status::BadArgument;
    }
    const PdBuildInput raw{input.dimensions, static_cast<std::uint32_t>(input.quantization),
                           static_cast<std::uint32_t>(samples), input.clipCount, input.sampleRate,
                           input.fixedNormalization ? kBuildPrenormalized : 0U,
                           input.layoutHash, input.metadata.size(), input.features.data(), input.weights.data(),
                           input.sampleClip.data(), input.sampleTime.data(), input.sampleTags.data(),
                           Bytes(input.metadata.data()), Bytes(input.index.data()), input.index.size(),
                           static_cast<std::uint32_t>(input.indexKind), 0U,
                           input.fixedNormalization ? input.means.data() : nullptr,
                           input.fixedNormalization ? input.stds.data() : nullptr};
    return FromCode(pd_database_build(&raw, reinterpret_cast<std::uint8_t*>(out.data()), out.size(), &outWritten));
}

Status ValidateImage(const std::span<const std::byte> image, ImageInfo& outInfo) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    PdDatabaseInfo raw{};
    const Status status = FromCode(pd_database_validate(Bytes(image.data()), image.size(), &raw));
    if (status != Status::Ok) {
        return status;
    }
    outInfo = ImageInfo{raw.format_version, raw.sample_count, raw.dims, raw.stride,
                        static_cast<Quantization>(raw.quantization), raw.clip_count, raw.sample_rate, raw.layout_hash,
                        raw.dim_offset, raw.sample_offset, raw.feature_offset, raw.metadata_offset,
                        raw.metadata_bytes, raw.total_bytes, static_cast<IndexKind>(raw.index_kind),
                        raw.index_offset, raw.index_bytes};
    return Status::Ok;
}

Status ReadRow(const std::span<const std::byte> image, const std::uint32_t index, const std::span<float> out) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    return FromCode(pd_database_read_row(Bytes(image.data()), image.size(), index, out.data(), out.size()));
}

Status IndexSize(const IndexKind kind, const std::uint32_t sampleCount, std::uint64_t& outBytes) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    return FromCode(pd_index_size(static_cast<std::uint32_t>(kind), sampleCount, &outBytes));
}

Status BuildIndex(const std::span<const std::byte> image, const IndexKind kind, const std::span<std::byte> out,
                  const std::span<float> scratch) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    return FromCode(pd_index_build(Bytes(image.data()), image.size(), static_cast<std::uint32_t>(kind),
                                   reinterpret_cast<std::uint8_t*>(out.data()), out.size(), scratch.data(),
                                   scratch.size()));
}

std::uint32_t AvailableKernels() noexcept {
    std::uint32_t mask = 0U;
    if (!IsAvailable() || pd_available_kernels(&mask) != 0) {
        return 0U;
    }
    return mask;
}

Status Search(const std::span<const std::byte> image, const SearchRequest& request,
              const std::span<std::uint32_t> outRows, const std::span<float> outDistance,
              SearchStats& outStats) noexcept {
    if (!IsAvailable()) {
        return Status::Unavailable;
    }
    if (!FitsU32(request.query.size()) || outRows.size() < request.k || outDistance.size() < request.k) {
        return Status::BadArgument;
    }
    const PdSearchRequest raw{request.query.data(),       outRows.data(),
                              outDistance.data(),         static_cast<std::uint32_t>(request.query.size()),
                              request.k,                  request.filter.requireAll,
                              request.filter.requireAny,  request.filter.forbid,
                              static_cast<std::uint32_t>(request.backend), static_cast<std::uint32_t>(request.kernel),
                              0U};
    PdSearchStats stats{};
    const Status status = FromCode(pd_database_search(Bytes(image.data()), image.size(), &raw, &stats));
    if (status == Status::Ok) {
        outStats = SearchStats{stats.found, stats.rows_evaluated, stats.nodes_visited,
                               static_cast<SearchBackend>(stats.backend_used), static_cast<Kernel>(stats.kernel_used)};
    }
    return status;
}

#else

bool IsAvailable() noexcept {
    return false;
}

Status FeatureDimensions(std::span<const FeatureBlock>, std::uint32_t&) noexcept {
    return Status::Unavailable;
}

Status ExtractClip(std::span<const FeatureBlock>, const ClipSamples&, float, ExtractedRows& out) {
    out = {};
    return Status::Unavailable;
}

Status ImageSize(std::uint32_t, Quantization, std::uint32_t, std::uint64_t, IndexKind, std::uint64_t&) noexcept {
    return Status::Unavailable;
}

Status BuildImage(const ImageInput&, std::span<std::byte>, std::uint64_t&) noexcept {
    return Status::Unavailable;
}

Status ValidateImage(std::span<const std::byte>, ImageInfo&) noexcept {
    return Status::Unavailable;
}

Status ReadRow(std::span<const std::byte>, std::uint32_t, std::span<float>) noexcept {
    return Status::Unavailable;
}

Status IndexSize(IndexKind, std::uint32_t, std::uint64_t&) noexcept {
    return Status::Unavailable;
}

Status BuildIndex(std::span<const std::byte>, IndexKind, std::span<std::byte>, std::span<float>) noexcept {
    return Status::Unavailable;
}

std::uint32_t AvailableKernels() noexcept {
    return 0U;
}

Status Search(std::span<const std::byte>, const SearchRequest&, std::span<std::uint32_t>, std::span<float>,
              SearchStats&) noexcept {
    return Status::Unavailable;
}

#endif

const char* StatusName(const Status status) noexcept {
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::NullArgument:
        return "null argument";
    case Status::BadArgument:
        return "bad argument";
    case Status::CapacityTooSmall:
        return "capacity too small";
    case Status::InvalidFormat:
        return "invalid format";
    case Status::NonFinite:
        return "non-finite value";
    case Status::Misaligned:
        return "misaligned data";
    case Status::LimitExceeded:
        return "limit exceeded";
    case Status::Unavailable:
        return "rust core unavailable";
    }
    return "unknown";
}

} // namespace AE::PoseDrive::Native
