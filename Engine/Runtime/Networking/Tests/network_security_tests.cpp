// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "network_security.h"

namespace AE::Networking::Tests {
namespace {

std::vector<std::byte> Bytes(const std::string_view text) {
    std::vector<std::byte> out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<std::byte>(c));
    }
    return out;
}

TEST(NetworkSecurityTest, HandshakeCookiesValidateCurrentAndPreviousBucketOnly) {
    const std::array<std::uint8_t, 16> secret{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const HandshakeCookie cookie = GenerateHandshakeCookie(secret, "127.0.0.1:7777", 100U);
    EXPECT_TRUE(ValidateHandshakeCookie(secret, "127.0.0.1:7777", 100U, cookie));
    EXPECT_TRUE(ValidateHandshakeCookie(secret, "127.0.0.1:7777", 101U, cookie));
    EXPECT_FALSE(ValidateHandshakeCookie(secret, "127.0.0.1:7777", 102U, cookie));
    EXPECT_FALSE(ValidateHandshakeCookie(secret, "127.0.0.2:7777", 100U, cookie));
}

TEST(NetworkSecurityTest, SecurePacketSessionSealsOpensAndRejectsReplayOrTampering) {
    SessionKey key{};
    for (std::size_t i = 0U; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(i + 1U);
    }
    SecurePacketSession sender(key);
    SecurePacketSession receiver(key);

    std::vector<std::byte> sealed1;
    ASSERT_TRUE(sender.SealPacket(1U, Bytes("hello co-op"), sealed1));

    std::uint64_t seq = 0U;
    std::vector<std::byte> plain;
    ASSERT_TRUE(receiver.OpenPacket(sealed1, seq, plain));
    EXPECT_EQ(seq, 1U);
    EXPECT_EQ(plain, Bytes("hello co-op"));

    // Replay of sequence 1 must be rejected.
    EXPECT_FALSE(receiver.OpenPacket(sealed1, seq, plain));

    // Tampered ciphertext must fail authentication.
    std::vector<std::byte> sealed2;
    ASSERT_TRUE(sender.SealPacket(2U, Bytes("second packet"), sealed2));
    sealed2[kPacketHeaderBytes] ^= std::byte{0xFF};
    EXPECT_FALSE(receiver.OpenPacket(sealed2, seq, plain));

    // Out-of-order within window (seq 5 then seq 3) succeeds once.
    std::vector<std::byte> sealed5;
    std::vector<std::byte> sealed3;
    ASSERT_TRUE(sender.SealPacket(5U, Bytes("pkt5"), sealed5));
    ASSERT_TRUE(sender.SealPacket(3U, Bytes("pkt3"), sealed3));
    ASSERT_TRUE(receiver.OpenPacket(sealed5, seq, plain));
    EXPECT_EQ(seq, 5U);
    ASSERT_TRUE(receiver.OpenPacket(sealed3, seq, plain));
    EXPECT_EQ(seq, 3U);
    EXPECT_FALSE(receiver.OpenPacket(sealed3, seq, plain));
}

TEST(NetworkSecurityTest, KeepaliveMonitorDetectsIntervalAndTimeout) {
    KeepaliveMonitor monitor(KeepaliveConfig{100U, 500U});
    monitor.RecordReceive(1000U);
    monitor.RecordSend(1000U);
    EXPECT_FALSE(monitor.NeedsKeepalive(1050U));
    EXPECT_TRUE(monitor.NeedsKeepalive(1100U));
    EXPECT_FALSE(monitor.IsTimedOut(1499U));
    EXPECT_TRUE(monitor.IsTimedOut(1500U));
}

} // namespace
} // namespace AE::Networking::Tests
