// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace AE::Networking {

inline constexpr std::size_t kSessionKeyBytes = 32U;
inline constexpr std::size_t kHandshakeCookieBytes = 16U;
inline constexpr std::size_t kPacketAuthTagBytes = 16U;
inline constexpr std::size_t kPacketHeaderBytes = 8U; // uint64_t sequence (little-endian)

using SessionKey = std::array<std::uint8_t, kSessionKeyBytes>;
using HandshakeCookie = std::array<std::uint8_t, kHandshakeCookieBytes>;

/// Generates a stateless DoS-protection handshake cookie bound to `serverSecret`, `peerEndpoint`, and `timeBucket`.
[[nodiscard]] HandshakeCookie GenerateHandshakeCookie(std::span<const std::uint8_t> serverSecret,
                                                      std::string_view peerEndpoint,
                                                      std::uint64_t timeBucket) noexcept;

/// Validates a handshake cookie against `nowBucket` or `nowBucket - 1` (clock-skew tolerance).
[[nodiscard]] bool ValidateHandshakeCookie(std::span<const std::uint8_t> serverSecret,
                                           std::string_view peerEndpoint,
                                           std::uint64_t nowBucket,
                                           const HandshakeCookie& cookie) noexcept;

/// Authenticated packet sealing + 64-packet sliding-window anti-replay protection.
class SecurePacketSession final {
public:
    SecurePacketSession() = default;
    explicit SecurePacketSession(const SessionKey& key) noexcept;

    void SetSessionKey(const SessionKey& key) noexcept;
    [[nodiscard]] bool HasSessionKey() const noexcept { return m_hasKey; }

    /// Seals `plaintext` with `sequence` (> 0) into `outSealed` (`[seq_le(8) | ciphertext | tag(16)]`).
    [[nodiscard]] bool SealPacket(std::uint64_t sequence,
                                  std::span<const std::byte> plaintext,
                                  std::vector<std::byte>& outSealed) const;

    /// Verifies MAC tag (constant-time), checks anti-replay window, and decrypts `sealed`.
    [[nodiscard]] bool OpenPacket(std::span<const std::byte> sealed,
                                  std::uint64_t& outSequence,
                                  std::vector<std::byte>& outPlaintext);

    [[nodiscard]] std::uint64_t HighestAcceptedSequence() const noexcept { return m_highestSequence; }

private:
    [[nodiscard]] bool AcceptSequence(std::uint64_t sequence) noexcept;

    SessionKey m_key{};
    bool m_hasKey = false;
    std::uint64_t m_highestSequence = 0U;
    std::uint64_t m_replayMask = 0U;
};

struct KeepaliveConfig final {
    std::uint64_t intervalNs = 5'000'000'000ULL;
    std::uint64_t timeoutNs = 20'000'000'000ULL;
};

/// Tracks connection liveness via keepalive send/receive timestamps.
class KeepaliveMonitor final {
public:
    explicit KeepaliveMonitor(KeepaliveConfig config = {}) noexcept;

    void RecordSend(std::uint64_t nowNs) noexcept;
    void RecordReceive(std::uint64_t nowNs) noexcept;

    [[nodiscard]] bool NeedsKeepalive(std::uint64_t nowNs) const noexcept;
    [[nodiscard]] bool IsTimedOut(std::uint64_t nowNs) const noexcept;

private:
    KeepaliveConfig m_config{};
    std::uint64_t m_lastSendNs = 0U;
    std::uint64_t m_lastReceiveNs = 0U;
    bool m_initialized = false;
};

} // namespace AE::Networking
