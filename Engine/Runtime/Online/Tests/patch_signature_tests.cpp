// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "patch_signature.h"
#include "sha256.h"

namespace AE::Online::Tests {
namespace {

TEST(PatchSignatureTest, SignsAndVerifiesPatchManifestAndPayload) {
    const std::vector<std::uint8_t> payload{'A', 'E', 'P', 'A', 'T', 'C', 'H'};
    Sha256 hasher;
    hasher.Update(std::as_bytes(std::span<const std::uint8_t>(payload)));
    const std::string digestHex = ToHex(hasher.Finish());
    EXPECT_TRUE(VerifyPatchPayloadDigest(payload, digestHex));

    std::vector<std::uint8_t> tamperedPayload = payload;
    tamperedPayload[0] = 'X';
    EXPECT_FALSE(VerifyPatchPayloadDigest(tamperedPayload, digestHex));

    const std::array<std::uint8_t, 16> key{9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 11, 22, 33, 44, 55, 66};
    PatchManifestSignature sig = SignPatchManifestDigest(key, "prod-2026-01", digestHex);
    EXPECT_EQ(sig.signatureHex.size(), 128U);
    EXPECT_TRUE(VerifyPatchManifestSignature(key, digestHex, sig));

    sig.signatureHex[0] = sig.signatureHex[0] == 'a' ? 'b' : 'a';
    EXPECT_FALSE(VerifyPatchManifestSignature(key, digestHex, sig));
}

} // namespace
} // namespace AE::Online::Tests
