// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "voice_chat.h"

namespace AE::Networking {
namespace {

TEST(VoiceChatTest, ImaAdpcmRoundTripPreservesWaveformAndCompresses4To1) {
    ImaAdpcmVoiceCodec codec;
    std::vector<float> input(kDefaultVoiceFrameSamples);
    for (std::size_t i = 0U; i < input.size(); ++i) {
        input[i] = 0.45F * std::sin(2.0F * 3.14159265F * 440.0F * static_cast<float>(i) / 16000.0F);
    }

    std::vector<std::uint8_t> encoded;
    codec.EncodeFrame(input, encoded);
    EXPECT_LE(encoded.size(), input.size() / 2U + 6U);

    std::vector<float> decoded;
    codec.DecodeFrame(encoded, input.size(), decoded);
    ASSERT_EQ(decoded.size(), input.size());

    double errSq = 0.0;
    for (std::size_t i = 0U; i < input.size(); ++i) {
        const double d = static_cast<double>(decoded[i] - input[i]);
        errSq += d * d;
    }
    const double rmse = std::sqrt(errSq / static_cast<double>(input.size()));
    EXPECT_LT(rmse, 0.05);
}

TEST(VoiceChatTest, VadPttJitterBufferReorderingAndSessionRoundTrip) {
    VoiceChatSession sender(7U);
    VoiceChatSession receiver(2U);

    // Silence rejected by VAD.
    std::vector<float> silence(kDefaultVoiceFrameSamples, 0.0F);
    VoiceFramePacket pkt{};
    EXPECT_FALSE(sender.CaptureAndEncode(silence, kDefaultVoiceSampleRateHz, pkt));

    // Active speech accepted, serialized, reordered, and recovered in order by jitter buffer.
    std::vector<float> speech(kDefaultVoiceFrameSamples);
    for (std::size_t i = 0U; i < speech.size(); ++i) {
        speech[i] = 0.35F * std::sin(0.15F * static_cast<float>(i));
    }

    std::vector<VoiceFramePacket> txPackets;
    for (int f = 0; f < 4; ++f) {
        VoiceFramePacket tx{};
        ASSERT_TRUE(sender.CaptureAndEncode(speech, kDefaultVoiceSampleRateHz, tx));
        const auto wire = SerializeVoicePacket(tx);
        VoiceFramePacket rx{};
        ASSERT_TRUE(DeserializeVoicePacket(wire, rx));
        EXPECT_EQ(rx.peerId, 7U);
        EXPECT_EQ(rx.sequence, static_cast<std::uint32_t>(f));
        txPackets.push_back(std::move(rx));
    }

    // Deliver out of order: 2, 0, 1, 3.
    receiver.ReceivePacket(txPackets[2]);
    receiver.ReceivePacket(txPackets[0]);
    receiver.ReceivePacket(txPackets[1]);
    receiver.ReceivePacket(txPackets[3]);
    EXPECT_EQ(receiver.ActivePeerCount(), 1U);

    for (int f = 0; f < 4; ++f) {
        std::vector<float> pcm;
        ASSERT_TRUE(receiver.PopPeerPlaybackPcm(7U, pcm));
        EXPECT_EQ(pcm.size(), kDefaultVoiceFrameSamples);
    }
}

TEST(VoiceChatTest, JitterBufferHandlesSequenceWraparound) {
    VoiceJitterBuffer buffer(3U, 16U);
    auto makePkt = [](const std::uint32_t seq) {
        VoiceFramePacket pkt{};
        pkt.peerId = 1U;
        pkt.sequence = seq;
        pkt.sampleCount = static_cast<std::uint16_t>(kDefaultVoiceFrameSamples);
        pkt.payload = {1U, 2U, 3U, 4U};
        return pkt;
    };

    buffer.PushPacket(makePkt(0xFFFFFFFFU));
    buffer.PushPacket(makePkt(0U));
    buffer.PushPacket(makePkt(0xFFFFFFFEU));
    buffer.PushPacket(makePkt(1U));

    std::vector<std::uint32_t> poppedSequences;
    VoiceFramePacket out{};
    while (buffer.TryPopNext(out)) {
        poppedSequences.push_back(out.sequence);
    }
    EXPECT_EQ(poppedSequences,
              (std::vector<std::uint32_t>{0xFFFFFFFEU, 0xFFFFFFFFU, 0U, 1U}));
    EXPECT_EQ(buffer.DroppedPackets(), 0U);
}

TEST(VoiceChatTest, DecodeAndReceiveRejectOversizedSampleCounts) {
    ImaAdpcmVoiceCodec codec;
    const std::vector<std::uint8_t> encoded(16U, 0U);
    std::vector<float> decoded{1.0F};
    codec.DecodeFrame(encoded, kMaximumVoiceFrameSamples + 1U, decoded);
    EXPECT_TRUE(decoded.empty());

    VoiceChatSession session(1U);
    VoiceFramePacket bad{};
    bad.peerId = 42U;
    bad.sampleCount = static_cast<std::uint16_t>(kMaximumVoiceFrameSamples + 1U);
    bad.payload = encoded;
    session.ReceivePacket(std::move(bad));
    EXPECT_EQ(session.ActivePeerCount(), 0U);
}

TEST(VoiceChatTest, SessionCapsActivePeersAtMaximumPeers) {
    VoiceChatSession session(1U);
    for (std::uint32_t peerId = 1U; peerId <= static_cast<std::uint32_t>(kMaximumVoicePeers + 8U);
         ++peerId) {
        VoiceFramePacket pkt{};
        pkt.peerId = peerId;
        pkt.sequence = 0U;
        pkt.sampleCount = static_cast<std::uint16_t>(kDefaultVoiceFrameSamples);
        pkt.payload = {1U, 2U, 3U, 4U};
        session.ReceivePacket(std::move(pkt));
    }
    EXPECT_EQ(session.ActivePeerCount(), kMaximumVoicePeers);
}

} // namespace
} // namespace AE::Networking
