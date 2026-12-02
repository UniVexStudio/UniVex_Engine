// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_rust.h"

#include "ae_rust_c_abi.h"

namespace AE::Rust {

#if defined(AE_HAS_RUST) && AE_HAS_RUST

std::uint32_t AbiVersion() noexcept {
    return ae_rust_abi_version();
}

bool IsAvailable() noexcept {
    return ae_rust_abi_version() == kExpectedAbiVersion;
}

bool SumBytes(const std::span<const std::byte> data, std::uint64_t& sum) noexcept {
    return IsAvailable() &&
           ae_rust_sum_bytes(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), &sum) == kOk;
}

bool Fnv1a64(const std::span<const std::byte> data, std::uint64_t& hash) noexcept {
    return IsAvailable() &&
           ae_rust_fnv1a64(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), &hash) == kOk;
}

bool ParseAepakHeader(const std::span<const std::byte> data,
                      std::uint32_t& outVersion,
                      std::uint32_t& outEntryCount,
                      std::uint64_t& outTocOffset) noexcept {
    return IsAvailable() &&
           ae_rust_parse_aepak_header(reinterpret_cast<const std::uint8_t*>(data.data()),
                                      data.size(),
                                      &outVersion,
                                      &outEntryCount,
                                      &outTocOffset) == kOk;
}

bool ParsePngHeader(const std::span<const std::byte> data,
                    std::uint32_t& outWidth,
                    std::uint32_t& outHeight,
                    std::uint8_t& outBitDepth,
                    std::uint8_t& outColorType) noexcept {
    return IsAvailable() &&
           ae_rust_parse_png_header(reinterpret_cast<const std::uint8_t*>(data.data()),
                                    data.size(),
                                    &outWidth,
                                    &outHeight,
                                    &outBitDepth,
                                    &outColorType) == kOk;
}

bool ParseTarHeader(const std::span<const std::byte> data,
                    std::uint64_t& outSizeBytes) noexcept {
    return IsAvailable() &&
           ae_rust_parse_tar_header(reinterpret_cast<const std::uint8_t*>(data.data()),
                                    data.size(),
                                    &outSizeBytes) == kOk;
}

bool ParseNetPacketHeader(const std::span<const std::byte> data,
                          std::uint32_t& outSequence,
                          std::uint32_t& outAck,
                          std::uint8_t& outChannel) noexcept {
    return IsAvailable() &&
           ae_rust_parse_net_packet_header(reinterpret_cast<const std::uint8_t*>(data.data()),
                                           data.size(),
                                           &outSequence,
                                           &outAck,
                                           &outChannel) == kOk;
}

#else

std::uint32_t AbiVersion() noexcept {
    return 0U;
}

bool IsAvailable() noexcept {
    return false;
}

bool SumBytes(std::span<const std::byte>, std::uint64_t&) noexcept {
    return false;
}

bool Fnv1a64(std::span<const std::byte>, std::uint64_t&) noexcept {
    return false;
}

bool ParseAepakHeader(std::span<const std::byte>,
                      std::uint32_t&,
                      std::uint32_t&,
                      std::uint64_t&) noexcept {
    return false;
}

bool ParsePngHeader(std::span<const std::byte>,
                    std::uint32_t&,
                    std::uint32_t&,
                    std::uint8_t&,
                    std::uint8_t&) noexcept {
    return false;
}

bool ParseTarHeader(std::span<const std::byte>, std::uint64_t&) noexcept {
    return false;
}

bool ParseNetPacketHeader(std::span<const std::byte>,
                          std::uint32_t&,
                          std::uint32_t&,
                          std::uint8_t&) noexcept {
    return false;
}

#endif

} // namespace AE::Rust
