// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_native.h"
#include "posedrive_schema.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// A cooked pose database: the feature rows of every sample of every clip it was built from, with the schema that says
// what the rows mean. The bytes are one image (see Rust/database.rs for the format) held in a 64-byte aligned buffer,
// so search code can read rows with vector loads. Loading checks the whole image, so everything read from a loaded
// database is already known to be in range.

enum class DatabaseCode : std::uint8_t {
    Ok = 0,
    Unavailable,
    FileNotFound,
    FileTooLarge,
    ReadFailed,
    WriteFailed,
    InvalidImage,
    InvalidMetadata,
    SchemaMismatch,
    OutOfMemory,
};

struct DatabaseResult final {
    DatabaseCode code = DatabaseCode::InvalidImage;
    std::string message;

    [[nodiscard]] bool IsOk() const noexcept {
        return code == DatabaseCode::Ok;
    }
};

inline constexpr std::size_t kDatabaseAlignment = 64U;
inline constexpr std::uint64_t kMaximumDatabaseFileBytes = 1ULL << 31;

/// A clip as recorded in a database.
struct DatabaseClip final {
    std::string id;
    bool looping = false;

    [[nodiscard]] bool operator==(const DatabaseClip&) const noexcept = default;
};

/// What one sample is: where it came from and which tags it carries.
struct DatabaseSample final {
    std::uint32_t clip = 0U;
    /// Bit `i` is set for the schema's tag `i`.
    std::uint32_t tags = 0U;
    /// Seconds from the start of its clip.
    float time = 0.0F;
};

/// Per-dimension normalization: a stored value is `((raw - mean) / std) * weight`.
struct DatabaseDimension final {
    float mean = 0.0F;
    float std = 1.0F;
    float weight = 1.0F;
};

class PoseDatabase final {
public:
    PoseDatabase() = default;
    PoseDatabase(PoseDatabase&&) noexcept = default;
    PoseDatabase& operator=(PoseDatabase&&) noexcept = default;
    PoseDatabase(const PoseDatabase&) = delete;
    PoseDatabase& operator=(const PoseDatabase&) = delete;

    /// Takes a copy of `image` after checking it end to end. `outDatabase` is replaced only on success.
    [[nodiscard]] static DatabaseResult FromImage(std::span<const std::byte> image, PoseDatabase& outDatabase);
    [[nodiscard]] static DatabaseResult Load(const std::filesystem::path& path, PoseDatabase& outDatabase);
    [[nodiscard]] DatabaseResult Save(const std::filesystem::path& path) const;

    [[nodiscard]] bool IsLoaded() const noexcept {
        return m_image != nullptr;
    }
    [[nodiscard]] std::span<const std::byte> Image() const noexcept {
        return m_image ? std::span<const std::byte>(m_image.get(), m_size) : std::span<const std::byte>();
    }
    [[nodiscard]] const Native::ImageInfo& Info() const noexcept {
        return m_info;
    }
    [[nodiscard]] const PoseSchema& Schema() const noexcept {
        return m_schema;
    }
    [[nodiscard]] const CompiledSchema& Compiled() const noexcept {
        return m_compiled;
    }
    [[nodiscard]] const std::vector<DatabaseClip>& Clips() const noexcept {
        return m_clips;
    }
    [[nodiscard]] std::uint32_t SampleCount() const noexcept {
        return m_info.sampleCount;
    }
    [[nodiscard]] std::uint32_t Dimensions() const noexcept {
        return m_info.dimensions;
    }
    /// Values between the starts of two stored rows (at least `Dimensions()`).
    [[nodiscard]] std::uint32_t Stride() const noexcept {
        return m_info.stride;
    }
    [[nodiscard]] std::uint64_t LayoutHash() const noexcept {
        return m_info.layoutHash;
    }

    /// The sample's clip, tags and time. `index` must be below `SampleCount()`.
    [[nodiscard]] DatabaseSample Sample(std::uint32_t index) const noexcept;
    /// The normalization of dimension `dimension` (below `Dimensions()`).
    [[nodiscard]] DatabaseDimension Dimension(std::uint32_t dimension) const noexcept;
    /// The search index the database carries (`None` means searches scan every row).
    [[nodiscard]] Native::IndexKind Index() const noexcept {
        return m_info.indexKind;
    }
    /// Turns a raw feature vector (the values a schema's channels produce) into the database's normalized, weighted
    /// space, which is what `Search` compares. `raw` and `out` must both hold `Dimensions()` values and be finite.
    [[nodiscard]] bool NormalizeQuery(std::span<const float> raw, std::span<float> out) const noexcept;
    /// Decodes row `index` into `out` (`Dimensions()` values, normalized and weighted). False when out of range.
    [[nodiscard]] bool ReadRow(std::uint32_t index, std::span<float> out) const noexcept;

    /// The stored feature rows as written, for code that searches them in place. Only meaningful for the
    /// quantization in `Info()`.
    [[nodiscard]] std::span<const std::byte> RawRows() const noexcept;

private:
    struct AlignedDelete final {
        void operator()(std::byte* data) const noexcept;
    };

    std::unique_ptr<std::byte[], AlignedDelete> m_image;
    std::size_t m_size = 0U;
    Native::ImageInfo m_info;
    PoseSchema m_schema;
    CompiledSchema m_compiled;
    std::vector<DatabaseClip> m_clips;
};

/// The JSON a database stores beside its rows: the schema it was built from and the clips it holds.
[[nodiscard]] std::string MakeDatabaseMetadata(const PoseSchema& schema, const std::vector<DatabaseClip>& clips);

} // namespace AE::PoseDrive
