// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_database.h"

#include "posedrive_json.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <new>
#include <system_error>

namespace AE::PoseDrive {

namespace {

constexpr std::size_t kSampleEntryBytes = 16U;
constexpr std::size_t kDimensionEntryBytes = 32U;
constexpr std::size_t kMaximumClipIdBytes = 256U;

[[nodiscard]] DatabaseResult Fail(const DatabaseCode code, std::string message) {
    return DatabaseResult{code, std::move(message)};
}

template <typename T>
[[nodiscard]] T ReadAt(const std::span<const std::byte> image, const std::uint64_t offset) noexcept {
    T value{};
    std::memcpy(&value, image.data() + offset, sizeof(T));
    return value;
}

[[nodiscard]] DatabaseResult FromNative(const Native::Status status) {
    if (status == Native::Status::Unavailable) {
        return Fail(DatabaseCode::Unavailable, "The Rust core is not part of this build.");
    }
    return Fail(DatabaseCode::InvalidImage, std::string("The database image is not valid: ") + Native::StatusName(status) + ".");
}

} // namespace

void PoseDatabase::AlignedDelete::operator()(std::byte* data) const noexcept {
    ::operator delete[](data, std::align_val_t{kDatabaseAlignment});
}

std::string MakeDatabaseMetadata(const PoseSchema& schema, const std::vector<DatabaseClip>& clips) {
    Json::Value root = Json::Value::object();
    root["schema"] = Json::Value::parse(SerializePoseSchema(schema));
    Json::Value list = Json::Value::array();
    for (const DatabaseClip& clip : clips) {
        Json::Value entry = Json::Value::object();
        entry["id"] = clip.id;
        entry["looping"] = clip.looping;
        list.push_back(std::move(entry));
    }
    root["clips"] = std::move(list);
    return root.dump();
}

DatabaseResult PoseDatabase::FromImage(const std::span<const std::byte> image, PoseDatabase& outDatabase) {
    if (!Native::IsAvailable()) {
        return Fail(DatabaseCode::Unavailable, "The Rust core is not part of this build.");
    }
    Native::ImageInfo info;
    if (const Native::Status status = Native::ValidateImage(image, info); status != Native::Status::Ok) {
        return FromNative(status);
    }

    // The metadata is data from a file: parse it strictly and check it against what the header says.
    const std::string_view text(reinterpret_cast<const char*>(image.data()) + info.metadataOffset,
                                static_cast<std::size_t>(info.metadataBytes));
    Json::Value root = Json::Value::parse(text, nullptr, false);
    if (!root.is_object() || !root.contains("schema") || !root.contains("clips") || !root["clips"].is_array() ||
        root.size() != 2U) {
        return Fail(DatabaseCode::InvalidMetadata, "The database metadata is not the expected object.");
    }
    PoseDatabase result;
    if (const SchemaResult parsed = ParsePoseSchema(root["schema"].dump(), result.m_schema); !parsed.IsValid()) {
        return Fail(DatabaseCode::InvalidMetadata, "The stored schema is invalid: " + parsed.field + ": " + parsed.message);
    }
    if (const SchemaResult compiled = CompilePoseSchema(result.m_schema, result.m_compiled); !compiled.IsValid()) {
        return Fail(DatabaseCode::InvalidMetadata, "The stored schema does not compile: " + compiled.message);
    }
    if (result.m_compiled.layoutHash != info.layoutHash || result.m_compiled.dimensions != info.dimensions ||
        result.m_schema.sampleRate != info.sampleRate) {
        return Fail(DatabaseCode::SchemaMismatch, "The stored schema does not describe the stored rows.");
    }
    for (const Json::Value& entry : root["clips"]) {
        if (!entry.is_object() || entry.size() != 2U || !entry.contains("id") || !entry["id"].is_string() ||
            !entry.contains("looping") || !entry["looping"].is_boolean()) {
            return Fail(DatabaseCode::InvalidMetadata, "A stored clip entry is malformed.");
        }
        DatabaseClip clip{entry["id"].get<std::string>(), entry["looping"].get<bool>()};
        if (clip.id.empty() || clip.id.size() > kMaximumClipIdBytes) {
            return Fail(DatabaseCode::InvalidMetadata, "A stored clip id has an unusable length.");
        }
        result.m_clips.push_back(std::move(clip));
    }
    if (result.m_clips.size() != info.clipCount) {
        return Fail(DatabaseCode::InvalidMetadata, "The stored clip list does not match the header's clip count.");
    }

    const std::uint32_t tagCount = static_cast<std::uint32_t>(result.m_schema.tags.size());
    const std::uint32_t allowedTags = tagCount >= 32U ? 0xFFFFFFFFU : ((1U << tagCount) - 1U);
    for (std::uint32_t i = 0U; i < info.sampleCount; ++i) {
        const std::uint64_t at = info.sampleTableOffset + static_cast<std::uint64_t>(i) * kSampleEntryBytes;
        if (ReadAt<std::uint32_t>(image, at) >= info.clipCount || (ReadAt<std::uint32_t>(image, at + 4U) & ~allowedTags) != 0U) {
            return Fail(DatabaseCode::InvalidMetadata, "A sample names a clip or a tag the database does not have.");
        }
    }

    if (info.indexKind != Native::IndexKind::None) {
        // Every sample must appear exactly once in the index permutation. (Rust checks the numbers are in range; only
        // this side has the memory to check they are all different.)
        std::vector<bool> seen(info.sampleCount, false);
        for (std::uint32_t i = 0U; i < info.sampleCount; ++i) {
            const std::uint32_t row = ReadAt<std::uint32_t>(image, info.indexOffset + static_cast<std::uint64_t>(i) * 4U);
            if (row >= info.sampleCount || seen[row]) {
                return Fail(DatabaseCode::InvalidImage, "The search index is not a permutation of the samples.");
            }
            seen[row] = true;
        }
    }

    try {
        result.m_image.reset(new (std::align_val_t{kDatabaseAlignment}) std::byte[image.size()]);
    } catch (const std::bad_alloc&) {
        return Fail(DatabaseCode::OutOfMemory, "There is not enough memory for the database.");
    }
    std::memcpy(result.m_image.get(), image.data(), image.size());
    result.m_size = image.size();
    result.m_info = info;
    outDatabase = std::move(result);
    return Fail(DatabaseCode::Ok, {});
}

DatabaseResult PoseDatabase::Load(const std::filesystem::path& path, PoseDatabase& outDatabase) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) {
        return Fail(DatabaseCode::FileNotFound, "There is no database file at " + path.string() + ".");
    }
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        return Fail(DatabaseCode::ReadFailed, "The database file's size could not be read.");
    }
    if (size > kMaximumDatabaseFileBytes) {
        return Fail(DatabaseCode::FileTooLarge, "The database file is larger than the allowed maximum.");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return Fail(DatabaseCode::ReadFailed, "The database file could not be opened.");
    }
    std::vector<std::byte> bytes;
    try {
        bytes.resize(static_cast<std::size_t>(size));
    } catch (const std::bad_alloc&) {
        return Fail(DatabaseCode::OutOfMemory, "There is not enough memory to read the database file.");
    }
    stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (static_cast<std::size_t>(stream.gcount()) != bytes.size()) {
        return Fail(DatabaseCode::ReadFailed, "The database file could not be read in full.");
    }
    return FromImage(bytes, outDatabase);
}

DatabaseResult PoseDatabase::Save(const std::filesystem::path& path) const {
    if (!IsLoaded()) {
        return Fail(DatabaseCode::InvalidImage, "There is no database to save.");
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return Fail(DatabaseCode::WriteFailed, "The database file could not be created.");
    }
    stream.write(reinterpret_cast<const char*>(m_image.get()), static_cast<std::streamsize>(m_size));
    stream.flush();
    if (!stream) {
        return Fail(DatabaseCode::WriteFailed, "The database file could not be written.");
    }
    return Fail(DatabaseCode::Ok, {});
}

DatabaseSample PoseDatabase::Sample(const std::uint32_t index) const noexcept {
    const std::uint64_t at = m_info.sampleTableOffset + static_cast<std::uint64_t>(index) * kSampleEntryBytes;
    const std::span<const std::byte> image = Image();
    return DatabaseSample{ReadAt<std::uint32_t>(image, at), ReadAt<std::uint32_t>(image, at + 4U),
                          ReadAt<float>(image, at + 8U)};
}

DatabaseDimension PoseDatabase::Dimension(const std::uint32_t dimension) const noexcept {
    const std::uint64_t at = m_info.dimensionTableOffset + static_cast<std::uint64_t>(dimension) * kDimensionEntryBytes;
    const std::span<const std::byte> image = Image();
    return DatabaseDimension{ReadAt<float>(image, at), ReadAt<float>(image, at + 4U), ReadAt<float>(image, at + 8U)};
}

bool PoseDatabase::NormalizeQuery(const std::span<const float> raw, const std::span<float> out) const noexcept {
    if (!IsLoaded() || raw.size() != m_info.dimensions || out.size() != m_info.dimensions) {
        return false;
    }
    for (std::uint32_t d = 0U; d < m_info.dimensions; ++d) {
        if (!std::isfinite(raw[d])) {
            return false;
        }
        const DatabaseDimension dimension = Dimension(d);
        out[d] = ((raw[d] - dimension.mean) / dimension.std) * dimension.weight;
    }
    return true;
}

bool PoseDatabase::ReadRow(const std::uint32_t index, const std::span<float> out) const noexcept {
    return Native::ReadRow(Image(), index, out) == Native::Status::Ok;
}

std::span<const std::byte> PoseDatabase::RawRows() const noexcept {
    if (!IsLoaded()) {
        return {};
    }
    std::size_t bytesPerValue = sizeof(float);
    if (m_info.quantization == Native::Quantization::Float16) {
        bytesPerValue = 2U;
    } else if (m_info.quantization == Native::Quantization::UInt8) {
        bytesPerValue = 1U;
    }
    const std::size_t length = static_cast<std::size_t>(m_info.sampleCount) * m_info.stride * bytesPerValue;
    return {m_image.get() + m_info.featureOffset, length};
}

} // namespace AE::PoseDrive
