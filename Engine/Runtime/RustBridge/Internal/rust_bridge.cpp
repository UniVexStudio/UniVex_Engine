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

#endif

} // namespace AE::Rust
