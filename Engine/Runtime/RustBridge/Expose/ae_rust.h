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

} // namespace AE::Rust
