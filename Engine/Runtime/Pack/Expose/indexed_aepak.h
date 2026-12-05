// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace AE::Pack {

enum class AepakCompression : std::uint8_t {
    None = 0U,
    Rle = 1U,
};

struct AepakEntryInput final {
    std::string virtualPath;
    std::uint64_t assetGuid = 0ULL;
    std::vector<std::byte> bytes;
    AepakCompression compression = AepakCompression::Rle;
};

struct AepakTocEntry final {
    std::string virtualPath;
    std::uint64_t assetGuid = 0ULL;
    std::uint64_t dataOffset = 0ULL;
    std::uint64_t compressedSize = 0ULL;
    std::uint64_t uncompressedSize = 0ULL;
    AepakCompression compression = AepakCompression::None;
    std::array<std::uint8_t, 32U> sha256{};
};

/// Writes a binary indexed `.aepak` archive ("AEPK" v1) with per-entry SHA-256 verification
/// and a central Table of Contents for O(1) seek reads.
[[nodiscard]] bool WriteIndexedAepak(const std::filesystem::path& outputPath,
                                     std::span<const AepakEntryInput> entries,
                                     std::string* outError = nullptr);

/// O(1) indexed reader for `.aepak` archives.
class IndexedAepakReader final {
public:
    IndexedAepakReader() = default;

    [[nodiscard]] bool Open(const std::filesystem::path& archivePath,
                            std::string* outError = nullptr);
    void Close() noexcept;

    [[nodiscard]] bool IsOpen() const noexcept { return m_isOpen; }
    [[nodiscard]] std::size_t EntryCount() const noexcept { return m_entries.size(); }
    [[nodiscard]] const std::vector<AepakTocEntry>& Entries() const noexcept { return m_entries; }

    [[nodiscard]] std::optional<AepakTocEntry> FindByPath(std::string_view virtualPath) const;
    [[nodiscard]] std::optional<AepakTocEntry> FindByGuid(std::uint64_t assetGuid) const;

    /// Seeks directly to the entry payload, decompresses, and verifies SHA-256.
    [[nodiscard]] bool ReadEntry(std::string_view virtualPath,
                                 std::vector<std::byte>& outBytes,
                                 std::string* outError = nullptr) const;
    [[nodiscard]] bool ReadEntryByGuid(std::uint64_t assetGuid,
                                       std::vector<std::byte>& outBytes,
                                       std::string* outError = nullptr) const;

private:
    [[nodiscard]] bool ReadTocEntryPayload(const AepakTocEntry& entry,
                                           std::vector<std::byte>& outBytes,
                                           std::string* outError) const;

    bool m_isOpen = false;
    std::filesystem::path m_archivePath;
    std::vector<AepakTocEntry> m_entries;
    std::unordered_map<std::string, std::size_t> m_pathIndex;
    std::unordered_map<std::uint64_t, std::size_t> m_guidIndex;
};

} // namespace AE::Pack
