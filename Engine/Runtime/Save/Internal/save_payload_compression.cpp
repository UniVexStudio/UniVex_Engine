// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "save_payload_compression.h"
#include "binary_buffer.h"
#include "hash.h"
#include <cstring>
#include <iterator>
#include <utility>
namespace AE::Save {
namespace {
constexpr std::byte kLegacyMagic[] = {std::byte{'U'}, std::byte{'V'}, std::byte{'S'}, std::byte{'C'}};
constexpr std::byte kChecksummedMagic[] = {std::byte{'U'}, std::byte{'V'}, std::byte{'S'}, std::byte{'2'}};
constexpr std::byte kUncompressedChecksummedMagic[] = {std::byte{'U'}, std::byte{'V'}, std::byte{'S'}, std::byte{'3'}};
constexpr std::size_t kLegacyHeaderBytes = sizeof(kLegacyMagic) + sizeof(std::uint64_t);
constexpr std::size_t kChecksummedHeaderBytes = kLegacyHeaderBytes + sizeof(std::uint64_t);
[[nodiscard]] bool HasMagic(const std::vector<std::byte>& payload, const std::byte (&magic)[4]) noexcept {
    return payload.size() >= sizeof(magic) && std::memcmp(payload.data(), magic, sizeof(magic)) == 0;
}
[[nodiscard]] std::uint64_t ComputeSavePayloadFingerprint(const std::vector<std::byte>& payload) noexcept {
    // The checksum is embedded in every compressed save, so its values are a format: the legacy
    // transposed seed is preserved deliberately (see kFnv1a64LegacyOffsetBasis). Old saves
    // keep verifying bit-for-bit.
    // (An empty payload hashes from a null data pointer with a zero size, which the hasher
    // defines as a no-op — matching the old loop, which simply never iterated.)
    return Utilities::HashBytes(payload.data(), payload.size(),
                                   Utilities::kFnv1a64LegacyOffsetBasis);
}
} // namespace
std::vector<std::byte> CompressSavePayload(const std::vector<std::byte>& payload) {
    if (payload.size() > kMaximumCompressedSavePayloadBytes) {
        return {};
    }
    const std::uint64_t fingerprint = ComputeSavePayloadFingerprint(payload);
    std::vector<std::byte> compressed;
    compressed.reserve(kChecksummedHeaderBytes + payload.size());
    compressed.insert(compressed.end(), std::begin(kChecksummedMagic), std::end(kChecksummedMagic));
    // Little-endian by format: byte-identical to the old host-order writes on every
    // little-endian target (all of them), so old saves keep loading unchanged.
    Utilities::AppendUint64Le(compressed, payload.size());
    Utilities::AppendUint64Le(compressed, fingerprint);
    for (std::size_t offset = 0U; offset < payload.size();) {
        const std::byte value = payload[offset];
        std::size_t runLength = 1U;
        while (offset + runLength < payload.size() && payload[offset + runLength] == value && runLength < 255U) {
            ++runLength;
        }
        compressed.push_back(static_cast<std::byte>(runLength));
        compressed.push_back(value);
        offset += runLength;
    }
    if (compressed.size() >= payload.size()) {
        std::vector<std::byte> framed;
        framed.reserve(kChecksummedHeaderBytes + payload.size());
        framed.insert(framed.end(), std::begin(kUncompressedChecksummedMagic),
                      std::end(kUncompressedChecksummedMagic));
        Utilities::AppendUint64Le(framed, payload.size());
        Utilities::AppendUint64Le(framed, fingerprint);
        framed.insert(framed.end(), payload.begin(), payload.end());
        return framed;
    }
    return compressed;
}
bool DecompressSavePayload(const std::vector<std::byte>& payload,
                              std::vector<std::byte>& outPayload) {
    const bool uncompressedChecksummed = HasMagic(payload, kUncompressedChecksummedMagic);
    const bool checksummed = HasMagic(payload, kChecksummedMagic);
    const bool legacyCompressed = HasMagic(payload, kLegacyMagic);
    if (!uncompressedChecksummed && !checksummed && !legacyCompressed) {
        if (payload.size() > kMaximumCompressedSavePayloadBytes) {
            return false;
        }
        outPayload = payload;
        return true;
    }
    const std::size_t headerBytes =
        (checksummed || uncompressedChecksummed) ? kChecksummedHeaderBytes : kLegacyHeaderBytes;
    if (payload.size() < headerBytes) {
        return false;
    }
    std::uint64_t expectedSize = 0U;
    // The old local reader took its offset by value; the shared reader advances it, so each
    // fixed-offset read gets a throwaway cursor. Same bytes, same values.
    std::size_t sizeOffset = sizeof(kChecksummedMagic);
    if (!Utilities::ReadUint64LeFromBuffer(payload, sizeOffset, expectedSize) ||
        expectedSize > kMaximumCompressedSavePayloadBytes) {
        return false;
    }
    std::uint64_t expectedFingerprint = 0U;
    std::size_t fingerprintOffset = kLegacyHeaderBytes;
    if ((checksummed || uncompressedChecksummed) &&
        !Utilities::ReadUint64LeFromBuffer(payload, fingerprintOffset, expectedFingerprint)) {
        return false;
    }
    if (uncompressedChecksummed) {
        if (payload.size() - headerBytes != static_cast<std::size_t>(expectedSize)) {
            return false;
        }
        std::vector<std::byte> raw(payload.begin() + static_cast<std::ptrdiff_t>(headerBytes), payload.end());
        if (ComputeSavePayloadFingerprint(raw) != expectedFingerprint) {
            return false;
        }
        outPayload = std::move(raw);
        return true;
    }
    std::vector<std::byte> expanded;
    expanded.reserve(static_cast<std::size_t>(expectedSize));
    for (std::size_t offset = headerBytes; offset < payload.size();) {
        if (offset + 2U > payload.size()) {
            return false;
        }
        const std::size_t runLength = std::to_integer<std::uint8_t>(payload[offset]);
        if (runLength == 0U || expanded.size() > static_cast<std::size_t>(expectedSize) - runLength) {
            return false;
        }
        expanded.insert(expanded.end(), runLength, payload[offset + 1U]);
        offset += 2U;
    }
    if (expanded.size() != static_cast<std::size_t>(expectedSize) ||
        (checksummed && ComputeSavePayloadFingerprint(expanded) != expectedFingerprint)) {
        return false;
    }
    outPayload = std::move(expanded);
    return true;
}
} // namespace AE::Save
