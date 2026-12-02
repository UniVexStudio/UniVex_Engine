// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace AE::Save {
inline constexpr std::size_t kMaximumCompressedSavePayloadBytes = 64U * 1024U * 1024U;
/// Compresses a fixed save payload when bounded RLE is smaller; otherwise wraps it in an uncompressed checksummed frame.
[[nodiscard]] std::vector<std::byte> CompressSavePayload(const std::vector<std::byte>& payload);
/// Expands a checksummed/compressed payload or copies a legacy raw payload; output is unchanged on failure.
[[nodiscard]] bool DecompressSavePayload(const std::vector<std::byte>& payload,
                                             std::vector<std::byte>& outPayload);
} // namespace AE::Save
