// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "network_security.h"

#include "hash_sha256.h"

#include <cstring>

namespace AE::Networking {
namespace {

[[nodiscard]] Utilities::Sha256Digest KeyedDigest(std::span<const std::uint8_t> key,
                                                  std::span<const std::uint8_t> domain,
                                                  std::span<const std::uint8_t> payload) noexcept {
    std::vector<std::uint8_t> buf;
    buf.reserve(key.size() + 1U + domain.size() + payload.size());
    buf.insert(buf.end(), key.begin(), key.end());
    buf.push_back(0x3AU);
    buf.insert(buf.end(), domain.begin(), domain.end());
    buf.insert(buf.end(), payload.begin(), payload.end());
    Utilities::Sha256 hasher;
    hasher.Update(std::as_bytes(std::span<const std::uint8_t>(buf.data(), buf.size())));
    return hasher.Finish();
}

void AppendU64Le(std::vector<std::uint8_t>& out, const std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFU));
    }
}

[[nodiscard]] std::uint64_t ReadU64Le(const std::byte* ptr) noexcept {
    std::uint64_t v = 0U;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(ptr[i])) << (i * 8);
    }
    return v;
}

[[nodiscard]] bool ConstantTimeEqual(const std::uint8_t* a, const std::uint8_t* b, const std::size_t n) noexcept {
    std::uint8_t diff = 0U;
    for (std::size_t i = 0U; i < n; ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0U;
}

void ApplyKeystream(const SessionKey& key,
                    const std::uint64_t sequence,
                    const std::byte* input,
                    std::byte* output,
                    const std::size_t length) {
    constexpr std::uint8_t kStreamDomain[] = {'A', 'E', 'N', 'S', 'T', 'R', 'M'};
    std::size_t offset = 0U;
    std::uint64_t counter = 0U;
    while (offset < length) {
        std::vector<std::uint8_t> nonce;
        nonce.reserve(16U);
        AppendU64Le(nonce, sequence);
        AppendU64Le(nonce, counter++);
        const Utilities::Sha256Digest block = KeyedDigest(key, kStreamDomain, nonce);
        const std::size_t chunk = (length - offset) < block.size() ? (length - offset) : block.size();
        for (std::size_t i = 0U; i < chunk; ++i) {
            output[offset + i] = static_cast<std::byte>(
                static_cast<std::uint8_t>(input[offset + i]) ^ block[i]);
        }
        offset += chunk;
    }
}

[[nodiscard]] std::array<std::uint8_t, kPacketAuthTagBytes> ComputePacketTag(
    const SessionKey& key,
    const std::uint64_t sequence,
    const std::byte* ciphertext,
    const std::size_t length) {
    constexpr std::uint8_t kMacDomain[] = {'A', 'E', 'N', 'M', 'A', 'C', '1'};
    std::vector<std::uint8_t> msg;
    msg.reserve(8U + length);
    AppendU64Le(msg, sequence);
    for (std::size_t i = 0U; i < length; ++i) {
        msg.push_back(static_cast<std::uint8_t>(ciphertext[i]));
    }
    const Utilities::Sha256Digest digest = KeyedDigest(key, kMacDomain, msg);
    std::array<std::uint8_t, kPacketAuthTagBytes> tag{};
    std::memcpy(tag.data(), digest.data(), kPacketAuthTagBytes);
    return tag;
}

} // namespace

HandshakeCookie GenerateHandshakeCookie(const std::span<const std::uint8_t> serverSecret,
                                          const std::string_view peerEndpoint,
                                          const std::uint64_t timeBucket) noexcept {
    constexpr std::uint8_t kDomain[] = {'A', 'E', 'C', 'O', 'O', 'K', 'I', 'E'};
    std::vector<std::uint8_t> payload;
    payload.reserve(peerEndpoint.size() + 8U);
    payload.insert(payload.end(),
                   reinterpret_cast<const std::uint8_t*>(peerEndpoint.data()),
                   reinterpret_cast<const std::uint8_t*>(peerEndpoint.data()) + peerEndpoint.size());
    AppendU64Le(payload, timeBucket);
    const Utilities::Sha256Digest digest = KeyedDigest(serverSecret, kDomain, payload);
    HandshakeCookie cookie{};
    std::memcpy(cookie.data(), digest.data(), kHandshakeCookieBytes);
    return cookie;
}

bool ValidateHandshakeCookie(const std::span<const std::uint8_t> serverSecret,
                             const std::string_view peerEndpoint,
                             const std::uint64_t nowBucket,
                             const HandshakeCookie& cookie) noexcept {
    const HandshakeCookie current = GenerateHandshakeCookie(serverSecret, peerEndpoint, nowBucket);
    if (ConstantTimeEqual(current.data(), cookie.data(), kHandshakeCookieBytes)) {
        return true;
    }
    if (nowBucket > 0U) {
        const HandshakeCookie prev = GenerateHandshakeCookie(serverSecret, peerEndpoint, nowBucket - 1U);
        if (ConstantTimeEqual(prev.data(), cookie.data(), kHandshakeCookieBytes)) {
            return true;
        }
    }
    return false;
}

SecurePacketSession::SecurePacketSession(const SessionKey& key) noexcept {
    SetSessionKey(key);
}

void SecurePacketSession::SetSessionKey(const SessionKey& key) noexcept {
    m_key = key;
    m_hasKey = true;
    m_highestSequence = 0U;
    m_replayMask = 0U;
}

bool SecurePacketSession::SealPacket(const std::uint64_t sequence,
                                     const std::span<const std::byte> plaintext,
                                     std::vector<std::byte>& outSealed) const {
    outSealed.clear();
    if (!m_hasKey || sequence == 0U) {
        return false;
    }
    outSealed.resize(kPacketHeaderBytes + plaintext.size() + kPacketAuthTagBytes);
    for (int i = 0; i < 8; ++i) {
        outSealed[static_cast<std::size_t>(i)] =
            static_cast<std::byte>((sequence >> (i * 8)) & 0xFFU);
    }
    if (!plaintext.empty()) {
        ApplyKeystream(m_key, sequence, plaintext.data(),
                       outSealed.data() + kPacketHeaderBytes, plaintext.size());
    }
    const auto tag = ComputePacketTag(m_key, sequence,
                                      outSealed.data() + kPacketHeaderBytes, plaintext.size());
    std::memcpy(outSealed.data() + kPacketHeaderBytes + plaintext.size(),
                tag.data(), kPacketAuthTagBytes);
    return true;
}

bool SecurePacketSession::AcceptSequence(const std::uint64_t sequence) noexcept {
    if (sequence == 0U) {
        return false;
    }
    if (m_highestSequence == 0U) {
        m_highestSequence = sequence;
        m_replayMask = 1ULL;
        return true;
    }
    if (sequence > m_highestSequence) {
        const std::uint64_t delta = sequence - m_highestSequence;
        if (delta >= 64U) {
            m_replayMask = 1ULL;
        } else {
            m_replayMask = (m_replayMask << delta) | 1ULL;
        }
        m_highestSequence = sequence;
        return true;
    }
    const std::uint64_t age = m_highestSequence - sequence;
    if (age >= 64U) {
        return false;
    }
    const std::uint64_t bit = 1ULL << age;
    if ((m_replayMask & bit) != 0U) {
        return false;
    }
    m_replayMask |= bit;
    return true;
}

bool SecurePacketSession::OpenPacket(const std::span<const std::byte> sealed,
                                     std::uint64_t& outSequence,
                                     std::vector<std::byte>& outPlaintext) {
    outSequence = 0U;
    outPlaintext.clear();
    if (!m_hasKey || sealed.size() < kPacketHeaderBytes + kPacketAuthTagBytes) {
        return false;
    }
    const std::uint64_t sequence = ReadU64Le(sealed.data());
    const std::size_t payloadSize = sealed.size() - kPacketHeaderBytes - kPacketAuthTagBytes;
    const std::byte* ciphertext = sealed.data() + kPacketHeaderBytes;
    const auto* receivedTag = reinterpret_cast<const std::uint8_t*>(ciphertext + payloadSize);
    const auto expectedTag = ComputePacketTag(m_key, sequence, ciphertext, payloadSize);
    if (!ConstantTimeEqual(expectedTag.data(), receivedTag, kPacketAuthTagBytes)) {
        return false;
    }
    if (!AcceptSequence(sequence)) {
        return false;
    }
    outPlaintext.resize(payloadSize);
    if (payloadSize > 0U) {
        ApplyKeystream(m_key, sequence, ciphertext, outPlaintext.data(), payloadSize);
    }
    outSequence = sequence;
    return true;
}

KeepaliveMonitor::KeepaliveMonitor(const KeepaliveConfig config) noexcept : m_config(config) {}

void KeepaliveMonitor::RecordSend(const std::uint64_t nowNs) noexcept {
    if (!m_initialized) {
        m_lastReceiveNs = nowNs;
        m_initialized = true;
    }
    m_lastSendNs = nowNs;
}

void KeepaliveMonitor::RecordReceive(const std::uint64_t nowNs) noexcept {
    if (!m_initialized) {
        m_lastSendNs = nowNs;
        m_initialized = true;
    }
    m_lastReceiveNs = nowNs;
}

bool KeepaliveMonitor::NeedsKeepalive(const std::uint64_t nowNs) const noexcept {
    if (!m_initialized || nowNs < m_lastSendNs) {
        return false;
    }
    return (nowNs - m_lastSendNs) >= m_config.intervalNs;
}

bool KeepaliveMonitor::IsTimedOut(const std::uint64_t nowNs) const noexcept {
    if (!m_initialized || nowNs < m_lastReceiveNs) {
        return false;
    }
    return (nowNs - m_lastReceiveNs) >= m_config.timeoutNs;
}

} // namespace AE::Networking
