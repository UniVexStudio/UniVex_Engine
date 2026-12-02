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

TEST(RustBridgeTest, UntrustedHeaderParsersValidateAndDecode) {
    // AEPK 24-byte header
    std::array<std::byte, 24> aepk{};
    aepk[0] = std::byte{'A'};
    aepk[1] = std::byte{'E'};
    aepk[2] = std::byte{'P'};
    aepk[3] = std::byte{'K'};
    aepk[4] = std::byte{2};
    aepk[8] = std::byte{5};
    aepk[16] = std::byte{24};
    std::uint32_t version = 0U;
    std::uint32_t entries = 0U;
    std::uint64_t tocOffset = 0U;
    ASSERT_TRUE(ParseAepakHeader(aepk, version, entries, tocOffset));
    EXPECT_EQ(version, 2U);
    EXPECT_EQ(entries, 5U);
    EXPECT_EQ(tocOffset, 24U);
    EXPECT_FALSE(ParseAepakHeader(std::span<const std::byte>(aepk).first(12U), version, entries, tocOffset));

    // PNG signature + IHDR (13 bytes)
    std::array<std::byte, 26> png{
        std::byte{0x89}, std::byte{'P'}, std::byte{'N'}, std::byte{'G'},
        std::byte{0x0D}, std::byte{0x0A}, std::byte{0x1A}, std::byte{0x0A},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{13},
        std::byte{'I'},  std::byte{'H'},  std::byte{'D'},  std::byte{'R'},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x07}, std::byte{0x80}, // 1920
        std::byte{0x00}, std::byte{0x00}, std::byte{0x04}, std::byte{0x38}, // 1080
        std::byte{8},    std::byte{6}
    };
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::uint8_t bitDepth = 0U;
    std::uint8_t colorType = 0U;
    ASSERT_TRUE(ParsePngHeader(png, width, height, bitDepth, colorType));
    EXPECT_EQ(width, 1920U);
    EXPECT_EQ(height, 1080U);
    EXPECT_EQ(bitDepth, 8U);
    EXPECT_EQ(colorType, 6U);
    png[16] = std::byte{0};
    png[17] = std::byte{0};
    png[18] = std::byte{0};
    png[19] = std::byte{0};
    EXPECT_FALSE(ParsePngHeader(png, width, height, bitDepth, colorType));

    // Tar 512-byte ustar header with valid checksum
    std::array<std::byte, 512> tar{};
    tar[0] = std::byte{'f'};
    tar[1] = std::byte{'o'};
    tar[2] = std::byte{'o'};
    const char sizeOctal[] = "00000001000"; // 512 bytes
    for (std::size_t i = 0U; i < 11U; ++i) {
        tar[124U + i] = static_cast<std::byte>(sizeOctal[i]);
    }
    for (std::size_t i = 148U; i < 156U; ++i) {
        tar[i] = std::byte{' '};
    }
    std::uint32_t csum = 0U;
    for (const std::byte b : tar) {
        csum += static_cast<std::uint32_t>(b);
    }
    for (int i = 5; i >= 0; --i) {
        tar[148U + static_cast<std::size_t>(i)] = static_cast<std::byte>('0' + (csum & 7U));
        csum >>= 3U;
    }
    tar[154] = std::byte{0};
    tar[155] = std::byte{' '};
    std::uint64_t tarSize = 0U;
    ASSERT_TRUE(ParseTarHeader(tar, tarSize));
    EXPECT_EQ(tarSize, 512U);
    tar[0] = std::byte{'b'};
    EXPECT_FALSE(ParseTarHeader(tar, tarSize));

    // AENP network packet header
    std::array<std::byte, 13> pkt{};
    pkt[0] = std::byte{'A'};
    pkt[1] = std::byte{'E'};
    pkt[2] = std::byte{'N'};
    pkt[3] = std::byte{'P'};
    pkt[4] = std::byte{42};
    pkt[8] = std::byte{7};
    pkt[12] = std::byte{3};
    std::uint32_t seq = 0U;
    std::uint32_t ack = 0U;
    std::uint8_t ch = 0U;
    ASSERT_TRUE(ParseNetPacketHeader(pkt, seq, ack, ch));
    EXPECT_EQ(seq, 42U);
    EXPECT_EQ(ack, 7U);
    EXPECT_EQ(ch, 3U);
    EXPECT_EQ(ae_rust_parse_net_packet_header(reinterpret_cast<const std::uint8_t*>(pkt.data()),
                                              4U,
                                              &seq,
                                              &ack,
                                              &ch),
              kErrorInvalidFormat);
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
