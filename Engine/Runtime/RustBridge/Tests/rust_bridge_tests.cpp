// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <array>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "ae_rust.h"
#include "ae_rust_c_abi.h"

namespace AE::Rust {
namespace {

std::vector<std::byte> Bytes(const std::string_view text) {
    std::vector<std::byte> out(text.size());
    for (std::size_t i = 0U; i < text.size(); ++i) {
        out[i] = static_cast<std::byte>(text[i]);
    }
    return out;
}

/// The same FNV-1a, in C++: the two implementations must agree on every input.
std::uint64_t ReferenceFnv1a64(const std::vector<std::byte>& data) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const std::byte byte : data) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

TEST(RustBridgeTest, WhenRustIsRequiredItIsThere) {
    // CI builds with AEBT_REQUIRE_RUST=1, which turns a missing library into a build error: this says so for a test run
    // that was started with the variable set but linked without the library.
    if (std::getenv("AEBT_REQUIRE_RUST") != nullptr) {
        EXPECT_TRUE(IsAvailable());
    }
}

#if defined(AE_HAS_RUST) && AE_HAS_RUST

TEST(RustBridgeTest, TheLibraryReportsTheInterfaceVersionTheEngineExpects) {
    EXPECT_EQ(AbiVersion(), kExpectedAbiVersion);
    EXPECT_TRUE(IsAvailable());
}

TEST(RustBridgeTest, ASumAddsEveryByte) {
    std::uint64_t sum = 99U;
    ASSERT_TRUE(SumBytes({}, sum));
    EXPECT_EQ(sum, 0U);
    ASSERT_TRUE(SumBytes(Bytes("abc"), sum));
    EXPECT_EQ(sum, 97U + 98U + 99U);
    const std::vector<std::byte> big(1U << 20U, std::byte{200});
    ASSERT_TRUE(SumBytes(big, sum));
    EXPECT_EQ(sum, 200ULL * (1ULL << 20U));
}

TEST(RustBridgeTest, Fnv1aMatchesThePublishedValuesAndTheCppReference) {
    std::uint64_t hash = 0U;
    ASSERT_TRUE(Fnv1a64(Bytes(""), hash));
    EXPECT_EQ(hash, 0xcbf29ce484222325ULL);
    ASSERT_TRUE(Fnv1a64(Bytes("hello"), hash));
    EXPECT_EQ(hash, 0xa430d84680aabd0bULL);
    // Many inputs of many lengths: Rust and C++ never disagree.
    std::vector<std::byte> data;
    std::uint32_t state = 12345U;
    for (std::size_t length = 0U; length < 600U; ++length) {
        state = state * 1664525U + 1013904223U;
        data.push_back(static_cast<std::byte>(state >> 24U));
        ASSERT_TRUE(Fnv1a64(data, hash));
        ASSERT_EQ(hash, ReferenceFnv1a64(data)) << "length " << length;
    }
}

TEST(RustBridgeTest, BadPointersAreRefusedWithAStatusCodeAndWriteNothing) {
    std::uint64_t out = 7U;
    EXPECT_EQ(ae_rust_sum_bytes(nullptr, 5U, &out), kErrorNullData);
    EXPECT_EQ(out, 7U);
    const std::array<std::uint8_t, 1> one{1U};
    EXPECT_EQ(ae_rust_sum_bytes(one.data(), one.size(), nullptr), kErrorNullOut);
    EXPECT_EQ(ae_rust_fnv1a64(nullptr, 5U, &out), kErrorNullData);
    EXPECT_EQ(out, 7U);
    EXPECT_EQ(ae_rust_fnv1a64(nullptr, 0U, &out), kOk) << "an empty buffer may have a null pointer";
    EXPECT_EQ(out, 0xcbf29ce484222325ULL);
}

#else

TEST(RustBridgeTest, WithoutTheLibraryEverythingSaysNotAvailable) {
    std::uint64_t value = 0U;
    EXPECT_FALSE(IsAvailable());
    EXPECT_EQ(AbiVersion(), 0U);
    EXPECT_FALSE(SumBytes(Bytes("abc"), value));
    EXPECT_FALSE(Fnv1a64(Bytes("abc"), value));
}

#endif

} // namespace
} // namespace AE::Rust
