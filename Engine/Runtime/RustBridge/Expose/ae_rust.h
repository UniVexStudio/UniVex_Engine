// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace AE::Rust {

/// Whether this build has the Rust library (it was built, and its interface version is the one the engine expects).
[[nodiscard]] bool IsAvailable() noexcept;

/// The interface version of the linked library, or 0 when there is none.
[[nodiscard]] std::uint32_t AbiVersion() noexcept;

/// Adds up every byte of `data`. False when the library is not available.
[[nodiscard]] bool SumBytes(std::span<const std::byte> data, std::uint64_t& sum) noexcept;

/// The FNV-1a 64-bit hash of `data`. False when the library is not available.
[[nodiscard]] bool Fnv1a64(std::span<const std::byte> data, std::uint64_t& hash) noexcept;

/// Parses a 24-byte "AEPK" archive header in Rust. False on invalid format or unavailable library.
[[nodiscard]] bool ParseAepakHeader(std::span<const std::byte> data,
                                    std::uint32_t& outVersion,
                                    std::uint32_t& outEntryCount,
                                    std::uint64_t& outTocOffset) noexcept;

/// Parses a PNG signature + IHDR chunk (first 26 bytes) in Rust. False on invalid format or unavailable library.
[[nodiscard]] bool ParsePngHeader(std::span<const std::byte> data,
                                  std::uint32_t& outWidth,
                                  std::uint32_t& outHeight,
                                  std::uint8_t& outBitDepth,
                                  std::uint8_t& outColorType) noexcept;

/// Validates a 512-byte ustar tar header checksum and parses its octal size in Rust.
[[nodiscard]] bool ParseTarHeader(std::span<const std::byte> data,
                                  std::uint64_t& outSizeBytes) noexcept;

/// Parses a 12-byte "AENP" network packet header in Rust. False on invalid format or unavailable library.
[[nodiscard]] bool ParseNetPacketHeader(std::span<const std::byte> data,
                                        std::uint32_t& outSequence,
                                        std::uint32_t& outAck,
                                        std::uint8_t& outChannel) noexcept;

} // namespace AE::Rust
