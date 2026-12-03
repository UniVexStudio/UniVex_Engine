// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "patch_signature.h"

#include "sha256.h"

#include <array>
#include <utility>
#include <vector>

namespace AE::Online {
namespace {

[[nodiscard]] std::pair<Sha256Digest, Sha256Digest> ComputeSignatureDigests(
    const std::span<const std::uint8_t> signingKey,
    const std::string_view keyId,
    const std::string_view manifestSha256Hex) {
    auto hashWithTag = [&](const std::uint8_t tag) {
        std::vector<std::uint8_t> buf;
        buf.reserve(signingKey.size() + 10U + keyId.size() + 1U + manifestSha256Hex.size());
        buf.insert(buf.end(), signingKey.begin(), signingKey.end());
        const char prefix[] = "AEPATCH1:";
        buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(prefix),
                   reinterpret_cast<const std::uint8_t*>(prefix) + 9U);
        buf.push_back(tag);
        buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(keyId.data()),
                   reinterpret_cast<const std::uint8_t*>(keyId.data()) + keyId.size());
        buf.push_back(static_cast<std::uint8_t>(':'));
        buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(manifestSha256Hex.data()),
                   reinterpret_cast<const std::uint8_t*>(manifestSha256Hex.data()) + manifestSha256Hex.size());
        Sha256 hasher;
        hasher.Update(std::as_bytes(std::span<const std::uint8_t>(buf.data(), buf.size())));
        return hasher.Finish();
    };
    return {hashWithTag(0x01U), hashWithTag(0x02U)};
}

} // namespace

PatchManifestSignature SignPatchManifestDigest(const std::span<const std::uint8_t> signingKey,
                                               const std::string_view keyId,
                                               const std::string_view manifestSha256Hex) {
    PatchManifestSignature sig{};
    sig.keyId = std::string(keyId);
    sig.manifestSha256Hex = std::string(manifestSha256Hex);
    const auto [lo, hi] = ComputeSignatureDigests(signingKey, keyId, manifestSha256Hex);
    sig.signatureHex = ToHex(lo) + ToHex(hi);
    return sig;
}

bool VerifyPatchManifestSignature(const std::span<const std::uint8_t> signingKey,
                                  const std::string_view expectedManifestSha256Hex,
                                  const PatchManifestSignature& signature) noexcept {
    if (signingKey.empty() || signature.keyId.empty() ||
        signature.manifestSha256Hex != expectedManifestSha256Hex ||
        signature.signatureHex.size() != 128U) {
        return false;
    }
    const auto [lo, hi] =
        ComputeSignatureDigests(signingKey, signature.keyId, expectedManifestSha256Hex);
    const std::string expectedHex = ToHex(lo) + ToHex(hi);
    std::uint8_t diff = 0U;
    for (std::size_t i = 0U; i < 128U; ++i) {
        diff |= static_cast<std::uint8_t>(expectedHex[i] ^ signature.signatureHex[i]);
    }
    return diff == 0U;
}

bool VerifyPatchPayloadDigest(const std::span<const std::uint8_t> payload,
                              const std::string_view expectedSha256Hex) noexcept {
    const auto parsed = ParseSha256Hex(expectedSha256Hex);
    if (!parsed.has_value()) {
        return false;
    }
    Sha256 hasher;
    hasher.Update(std::as_bytes(payload));
    const Sha256Digest actual = hasher.Finish();
    std::uint8_t diff = 0U;
    for (std::size_t i = 0U; i < actual.size(); ++i) {
        diff |= static_cast<std::uint8_t>(actual[i] ^ (*parsed)[i]);
    }
    return diff == 0U;
}

} // namespace AE::Online
