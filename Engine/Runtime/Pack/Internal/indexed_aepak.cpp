// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "indexed_aepak.h"

#include <cstring>
#include <fstream>
#include <utility>

#include "hash_sha256.h"

namespace AE::Pack {
namespace {

[[nodiscard]] Utilities::Sha256Digest ComputeSha256(const std::span<const std::byte> data) noexcept {
    Utilities::Sha256 hasher;
    hasher.Update(data);
    return hasher.Finish();
}

constexpr std::array<char, 4U> kAepakMagic{'A', 'E', 'P', 'K'};
constexpr std::uint32_t kAepakVersion = 1U;
constexpr std::size_t kHeaderSizeBytes = 24U; // magic(4) + version(4) + count(4) + reserved(4) + tocOffset(8)

template <typename T>
void WritePod(std::ostream& out, const T& val) {
    out.write(reinterpret_cast<const char*>(&val), sizeof(T));
}

template <typename T>
bool ReadPod(std::istream& in, T& val) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&val), sizeof(T)));
}

[[nodiscard]] std::vector<std::byte> CompressRle(const std::span<const std::byte> src) {
    std::vector<std::byte> out;
    out.reserve(src.size());
    std::size_t i = 0U;
    while (i < src.size()) {
        std::size_t run = 1U;
        while (i + run < src.size() && run < 127U && src[i + run] == src[i]) {
            ++run;
        }
        if (run >= 3U) {
            out.push_back(static_cast<std::byte>(0x80U | static_cast<std::uint8_t>(run)));
            out.push_back(src[i]);
            i += run;
        } else {
            const std::size_t litStart = i;
            std::size_t litLen = 0U;
            while (i < src.size() && litLen < 127U) {
                std::size_t lookahead = 1U;
                while (i + lookahead < src.size() && lookahead < 3U && src[i + lookahead] == src[i]) {
                    ++lookahead;
                }
                if (lookahead >= 3U) {
                    break;
                }
                ++i;
                ++litLen;
            }
            out.push_back(static_cast<std::byte>(static_cast<std::uint8_t>(litLen)));
            out.insert(out.end(), src.begin() + static_cast<std::ptrdiff_t>(litStart),
                       src.begin() + static_cast<std::ptrdiff_t>(litStart + litLen));
        }
    }
    return out;
}

[[nodiscard]] bool DecompressRle(const std::span<const std::byte> src,
                                 const std::uint64_t expectedSize,
                                 std::vector<std::byte>& out) {
    out.clear();
    out.reserve(static_cast<std::size_t>(expectedSize));
    std::size_t i = 0U;
    while (i < src.size()) {
        const std::uint8_t header = std::to_integer<std::uint8_t>(src[i++]);
        if ((header & 0x80U) != 0U) {
            const std::size_t run = header & 0x7FU;
            if (run == 0U || i >= src.size()) {
                return false;
            }
            const std::byte b = src[i++];
            out.insert(out.end(), run, b);
        } else {
            const std::size_t lit = header;
            if (lit == 0U || i + lit > src.size()) {
                return false;
            }
            out.insert(out.end(), src.begin() + static_cast<std::ptrdiff_t>(i),
                       src.begin() + static_cast<std::ptrdiff_t>(i + lit));
            i += lit;
        }
        if (out.size() > expectedSize) {
            return false;
        }
    }
    return out.size() == expectedSize;
}

} // namespace

bool WriteIndexedAepak(const std::filesystem::path& outputPath,
                       const std::span<const AepakEntryInput> entries,
                       std::string* const outError) {
    std::error_code ec;
    if (outputPath.has_parent_path()) {
        std::filesystem::create_directories(outputPath.parent_path(), ec);
    }
    std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (outError != nullptr) {
            *outError = "Failed to open output archive: " + outputPath.string();
        }
        return false;
    }

    // Reserve header space.
    std::array<std::byte, kHeaderSizeBytes> zeros{};
    out.write(reinterpret_cast<const char*>(zeros.data()), zeros.size());

    std::vector<AepakTocEntry> toc;
    toc.reserve(entries.size());

    for (const AepakEntryInput& entry : entries) {
        AepakTocEntry tocEntry;
        tocEntry.virtualPath = entry.virtualPath;
        tocEntry.assetGuid = entry.assetGuid;
        tocEntry.uncompressedSize = entry.bytes.size();
        tocEntry.sha256 = ComputeSha256(entry.bytes);
        tocEntry.dataOffset = static_cast<std::uint64_t>(out.tellp());

        std::vector<std::byte> payload;
        if (entry.compression == AepakCompression::Rle && !entry.bytes.empty()) {
            std::vector<std::byte> rle = CompressRle(entry.bytes);
            if (rle.size() < entry.bytes.size()) {
                tocEntry.compression = AepakCompression::Rle;
                payload = std::move(rle);
            } else {
                tocEntry.compression = AepakCompression::None;
                payload = entry.bytes;
            }
        } else {
            tocEntry.compression = AepakCompression::None;
            payload = entry.bytes;
        }

        tocEntry.compressedSize = payload.size();
        if (!payload.empty()) {
            out.write(reinterpret_cast<const char*>(payload.data()),
                      static_cast<std::streamsize>(payload.size()));
        }
        toc.push_back(std::move(tocEntry));
    }

    const std::uint64_t tocOffset = static_cast<std::uint64_t>(out.tellp());
    for (const AepakTocEntry& t : toc) {
        const std::uint32_t pathLen = static_cast<std::uint32_t>(t.virtualPath.size());
        WritePod(out, pathLen);
        out.write(t.virtualPath.data(), static_cast<std::streamsize>(pathLen));
        WritePod(out, t.assetGuid);
        WritePod(out, t.dataOffset);
        WritePod(out, t.compressedSize);
        WritePod(out, t.uncompressedSize);
        const std::uint8_t codec = static_cast<std::uint8_t>(t.compression);
        WritePod(out, codec);
        out.write(reinterpret_cast<const char*>(t.sha256.data()), t.sha256.size());
    }

    out.seekp(0, std::ios::beg);
    out.write(kAepakMagic.data(), kAepakMagic.size());
    WritePod(out, kAepakVersion);
    const std::uint32_t count = static_cast<std::uint32_t>(toc.size());
    WritePod(out, count);
    const std::uint32_t reserved = 0U;
    WritePod(out, reserved);
    WritePod(out, tocOffset);
    out.flush();

    if (!out) {
        if (outError != nullptr) {
            *outError = "I/O error while writing archive: " + outputPath.string();
        }
        return false;
    }
    return true;
}

bool IndexedAepakReader::Open(const std::filesystem::path& archivePath, std::string* const outError) {
    Close();
    std::ifstream in(archivePath, std::ios::binary);
    if (!in) {
        if (outError != nullptr) {
            *outError = "Failed to open archive: " + archivePath.string();
        }
        return false;
    }

    std::array<char, 4U> magic{};
    std::uint32_t version = 0U;
    std::uint32_t count = 0U;
    std::uint32_t reserved = 0U;
    std::uint64_t tocOffset = 0U;
    if (!in.read(magic.data(), magic.size()) || magic != kAepakMagic ||
        !ReadPod(in, version) || version != kAepakVersion ||
        !ReadPod(in, count) || !ReadPod(in, reserved) || !ReadPod(in, tocOffset)) {
        if (outError != nullptr) {
            *outError = "Invalid .aepak header";
        }
        return false;
    }

    in.seekg(static_cast<std::streamoff>(tocOffset), std::ios::beg);
    if (!in) {
        if (outError != nullptr) {
            *outError = "Invalid .aepak TOC offset";
        }
        return false;
    }

    m_entries.reserve(count);
    for (std::uint32_t i = 0U; i < count; ++i) {
        std::uint32_t pathLen = 0U;
        if (!ReadPod(in, pathLen) || pathLen > 4096U) {
            Close();
            if (outError != nullptr) {
                *outError = "Corrupt TOC path length";
            }
            return false;
        }
        AepakTocEntry entry;
        entry.virtualPath.resize(pathLen);
        if (pathLen > 0U && !in.read(entry.virtualPath.data(), static_cast<std::streamsize>(pathLen))) {
            Close();
            return false;
        }
        std::uint8_t codec = 0U;
        if (!ReadPod(in, entry.assetGuid) || !ReadPod(in, entry.dataOffset) ||
            !ReadPod(in, entry.compressedSize) || !ReadPod(in, entry.uncompressedSize) ||
            !ReadPod(in, codec) ||
            !in.read(reinterpret_cast<char*>(entry.sha256.data()), entry.sha256.size())) {
            Close();
            if (outError != nullptr) {
                *outError = "Truncated TOC entry";
            }
            return false;
        }
        entry.compression = static_cast<AepakCompression>(codec);
        const std::size_t idx = m_entries.size();
        m_pathIndex.emplace(entry.virtualPath, idx);
        if (entry.assetGuid != 0ULL) {
            m_guidIndex.emplace(entry.assetGuid, idx);
        }
        m_entries.push_back(std::move(entry));
    }

    m_archivePath = archivePath;
    m_isOpen = true;
    return true;
}

void IndexedAepakReader::Close() noexcept {
    m_isOpen = false;
    m_archivePath.clear();
    m_entries.clear();
    m_pathIndex.clear();
    m_guidIndex.clear();
}

std::optional<AepakTocEntry> IndexedAepakReader::FindByPath(const std::string_view virtualPath) const {
    const auto it = m_pathIndex.find(std::string(virtualPath));
    if (it == m_pathIndex.end()) {
        return std::nullopt;
    }
    return m_entries[it->second];
}

std::optional<AepakTocEntry> IndexedAepakReader::FindByGuid(const std::uint64_t assetGuid) const {
    const auto it = m_guidIndex.find(assetGuid);
    if (it == m_guidIndex.end()) {
        return std::nullopt;
    }
    return m_entries[it->second];
}

bool IndexedAepakReader::ReadEntry(const std::string_view virtualPath,
                                   std::vector<std::byte>& outBytes,
                                   std::string* const outError) const {
    const auto found = FindByPath(virtualPath);
    if (!found.has_value()) {
        if (outError != nullptr) {
            *outError = "Archive entry not found";
        }
        return false;
    }
    return ReadTocEntryPayload(*found, outBytes, outError);
}

bool IndexedAepakReader::ReadEntryByGuid(const std::uint64_t assetGuid,
                                         std::vector<std::byte>& outBytes,
                                         std::string* const outError) const {
    const auto found = FindByGuid(assetGuid);
    if (!found.has_value()) {
        if (outError != nullptr) {
            *outError = "Archive GUID not found";
        }
        return false;
    }
    return ReadTocEntryPayload(*found, outBytes, outError);
}

bool IndexedAepakReader::ReadTocEntryPayload(const AepakTocEntry& entry,
                                             std::vector<std::byte>& outBytes,
                                             std::string* const outError) const {
    if (!m_isOpen) {
        return false;
    }
    std::ifstream in(m_archivePath, std::ios::binary);
    if (!in) {
        return false;
    }
    in.seekg(static_cast<std::streamoff>(entry.dataOffset), std::ios::beg);
    std::vector<std::byte> raw(static_cast<std::size_t>(entry.compressedSize));
    if (!raw.empty() &&
        !in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
        if (outError != nullptr) {
            *outError = "Failed reading archive payload";
        }
        return false;
    }

    if (entry.compression == AepakCompression::Rle) {
        if (!DecompressRle(raw, entry.uncompressedSize, outBytes)) {
            if (outError != nullptr) {
                *outError = "Failed RLE decompression";
            }
            return false;
        }
    } else {
        if (raw.size() != entry.uncompressedSize) {
            return false;
        }
        outBytes = std::move(raw);
    }

    if (ComputeSha256(outBytes) != entry.sha256) {
        outBytes.clear();
        if (outError != nullptr) {
            *outError = "SHA-256 verification failed";
        }
        return false;
    }
    return true;
}

} // namespace AE::Pack
