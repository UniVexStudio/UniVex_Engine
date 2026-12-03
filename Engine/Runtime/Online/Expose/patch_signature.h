// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace AE::Online {

struct PatchManifestSignature final {
    std::string keyId;
    std::string manifestSha256Hex;
    std::string signatureHex; // 64-byte (128 hex chars) signature envelope
};

/// Computes a 64-byte keyed SHA-256 signature envelope over `keyId` and `manifestSha256Hex`.
[[nodiscard]] PatchManifestSignature SignPatchManifestDigest(std::span<const std::uint8_t> signingKey,
                                                             std::string_view keyId,
                                                             std::string_view manifestSha256Hex);

/// Verifies `signature` in constant time against `signingKey` and `expectedManifestSha256Hex`.
[[nodiscard]] bool VerifyPatchManifestSignature(std::span<const std::uint8_t> signingKey,
                                                std::string_view expectedManifestSha256Hex,
                                                const PatchManifestSignature& signature) noexcept;

/// Verifies a patch payload's SHA-256 digest matches `expectedSha256Hex` (case-insensitive).
[[nodiscard]] bool VerifyPatchPayloadDigest(std::span<const std::uint8_t> payload,
                                            std::string_view expectedSha256Hex) noexcept;

} // namespace AE::Online
