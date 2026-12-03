// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>
#include <cstdint>

// The C ABI of the Rust library (Engine/Rust/ae_rust/src/lib.rs). Every function returns a status code (0 is success)
// and writes its result through an out pointer; C++ owns every buffer. Declared here for the code that links the
// library; C++ code outside this module uses the wrappers in ae_rust.h.
extern "C" {

/// The version of this interface the library implements.
std::uint32_t ae_rust_abi_version();

/// Adds up every byte of `data` into `*out`.
int ae_rust_sum_bytes(const std::uint8_t* data, std::size_t len, std::uint64_t* out);

/// The FNV-1a 64-bit hash of `data` into `*out`.
int ae_rust_fnv1a64(const std::uint8_t* data, std::size_t len, std::uint64_t* out);

/// Parses a 24-byte "AEPK" archive header safely.
int ae_rust_parse_aepak_header(const std::uint8_t* data,
                               std::size_t len,
                               std::uint32_t* out_version,
                               std::uint32_t* out_entry_count,
                               std::uint64_t* out_toc_offset);

/// Parses a PNG signature + IHDR chunk (first 26 bytes) safely.
int ae_rust_parse_png_header(const std::uint8_t* data,
                             std::size_t len,
                             std::uint32_t* out_width,
                             std::uint32_t* out_height,
                             std::uint8_t* out_bit_depth,
                             std::uint8_t* out_color_type);

/// Validates a 512-byte ustar tar header checksum and parses its octal file size safely.
int ae_rust_parse_tar_header(const std::uint8_t* data,
                             std::size_t len,
                             std::uint64_t* out_size_bytes);

/// Parses a 12-byte "AENP" network packet header safely.
int ae_rust_parse_net_packet_header(const std::uint8_t* data,
                                    std::size_t len,
                                    std::uint32_t* out_sequence,
                                    std::uint32_t* out_ack,
                                    std::uint8_t* out_channel);

} // extern "C"

namespace AE::Rust {

/// Status codes the library returns.
inline constexpr int kOk = 0;
inline constexpr int kErrorNullOut = -1;
inline constexpr int kErrorNullData = -2;
inline constexpr int kErrorInvalidFormat = -3;

/// The interface version this engine was written against: the library must report the same one.
inline constexpr std::uint32_t kExpectedAbiVersion = 1U;

} // namespace AE::Rust
