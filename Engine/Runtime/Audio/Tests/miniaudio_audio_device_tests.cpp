// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "miniaudio_audio_device.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "audio_asset.h"

namespace AE::Audio::Tests {
namespace {

// Tests exercise the real backend end to end (context, device, audio-thread mixer, callback)
// through miniaudio's own timer-driven null backend, so the whole suite runs on machines without
// any audio hardware - including CI. Device startup is slow-ish (real context + thread), so one
// process-wide device underneath a shared fixture is deliberately not used: each test pays its
// own ~ms-scale setup and gets a pristine voice table instead.
[[nodiscard]] MiniaudioAudioDevice::Options TestOptions() {
    MiniaudioAudioDevice::Options options;
    options.useNullBackendForTesting = true;
    options.outputSampleRate = 48000U;
    return options;
}

[[nodiscard]] std::filesystem::path ScratchAeAudio(const char* name) {
    return std::filesystem::path{std::string{name} + ".miniaudio_tests.aeaudio"};
}

void RemoveScratch(std::initializer_list<std::filesystem::path> paths) {
    for (const auto& path : paths) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
}

/// Writes a real .aeaudio asset through the engine's own envelope writer - the exact format
/// CreateVoice() will load back.
[[nodiscard]] std::filesystem::path WriteTestClip(
    const char* name, const std::vector<float>& interleavedSamples, const std::uint16_t channels = 1U,
    const std::uint32_t sampleRate = 8000U) {
    Asset::AudioAsset clip;
    clip.channels = channels;
    clip.sampleRate = sampleRate;
    clip.samples = interleavedSamples;
    const std::filesystem::path path = ScratchAeAudio(name);
    RemoveScratch({path});
    EXPECT_TRUE(Asset::SaveAudioAsset(clip, path));
    return path;
}

[[nodiscard]] std::vector<float> ConstantClip(const std::size_t frames, const float value,
                                                 const std::uint16_t channels = 1U) {
    return std::vector<float>(frames * channels, value);
}

/// Polls a predicate with a generous bounded timeout. The null backend advances on a wall-clock
/// timer, so clip completion is inherently timing-based; 5 s is far beyond any scheduling jitter
/// a loaded CI runner realistically produces for the millisecond-scale clips used here.
template <typename TPredicate>
[[nodiscard]] bool WaitFor(TPredicate&& predicate,
                              const std::chrono::milliseconds timeout = std::chrono::milliseconds{5000}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return predicate();
}

TEST(MiniaudioAudioDeviceTest, Create_StartsRealDeviceStackOnForcedNullBackend) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    EXPECT_TRUE(device->GetBackendName().starts_with("miniaudio/"));
}

TEST(MiniaudioAudioDeviceTest, CreateVoice_MissingAssetReturnsInvalidHandle) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    AudioVoiceDesc desc;
    desc.audioAssetPath = "definitely_missing_clip.miniaudio_tests.aeaudio";
    EXPECT_EQ(device->CreateVoice(desc), kInvalidVoiceHandle);
}

TEST(MiniaudioAudioDeviceTest, VoiceLifecycle_PlacesCorrectStatesAndRejectsUnknownHandles) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("lifecycle", ConstantClip(64U, 0.25F));
    ASSERT_FALSE(path.empty());

    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Stopped);

    EXPECT_TRUE(device->Play(voice));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Playing);

    AudioVoiceParams params;
    params.gain = 0.5F;
    params.pitch = 1.25F;
    EXPECT_TRUE(device->SetVoiceParams(voice, params));
    params.gain = 2.0F; // outside the validated [0, 1] contract
    EXPECT_FALSE(device->SetVoiceParams(voice, params));

    EXPECT_TRUE(device->Stop(voice));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Stopped);

    device->DestroyVoice(voice);
    EXPECT_FALSE(device->Play(voice));
    EXPECT_FALSE(device->Stop(voice));
    EXPECT_FALSE(device->SetVoiceParams(voice, AudioVoiceParams{}));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Stopped); // logged miss, not a crash
    RemoveScratch({path});
}

TEST(MiniaudioAudioDeviceTest, NonLoopingVoice_AutoStopsAtClipEnd) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    // 8 ms of audio at 8 kHz against the 48 kHz output rate: finishes almost immediately.
    const auto path = WriteTestClip("autostop", ConstantClip(64U, 0.5F));
    ASSERT_FALSE(path.empty());

    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    desc.looping = false;
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);
    ASSERT_TRUE(device->Play(voice));

    EXPECT_TRUE(WaitFor([&] { return device->GetVoiceState(voice) == VoicePlaybackState::Stopped; }))
        << "non-looping voice should transition itself to Stopped at clip end";

    // Restart semantics: Play on a finished voice starts it over (it will auto-stop again).
    ASSERT_TRUE(device->Play(voice));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Playing);
    EXPECT_TRUE(WaitFor([&] { return device->GetVoiceState(voice) == VoicePlaybackState::Stopped; }));
    device->DestroyVoice(voice);
    RemoveScratch({path});
}

TEST(MiniaudioAudioDeviceTest, LoopingVoice_KeepsPlayingPastMultipleClipDurations) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("looping", ConstantClip(32U, -0.5F));
    ASSERT_FALSE(path.empty());

    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    desc.looping = true;
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);
    ASSERT_TRUE(device->Play(voice));

    // 32 frames @ 8 kHz = 4 ms per loop; 200 ms spans ~50 loops - comfortably many, short enough
    // to stay cheap on loaded runners.
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Playing);
    EXPECT_TRUE(device->Stop(voice));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Stopped);
    device->DestroyVoice(voice);
    RemoveScratch({path});
}

TEST(MiniaudioAudioDeviceTest, EmptyAssetPath_CreatesCliplessVoiceThatStaysPlayingUntilStopped) {
    // The engine's clip-less source contract: AudioSystem issues empty-path voices for
    // stream-scheduled and PCM-effect sources - the real device must accept them, keep them
    // Playing on demand, and never auto-stop them (no clip end exists to reach).
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);

    AudioVoiceDesc desc; // deliberately empty audioAssetPath
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);
    ASSERT_TRUE(device->Play(voice));
    std::this_thread::sleep_for(std::chrono::milliseconds{100}); // ~hundreds of mixer callbacks
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Playing);
    EXPECT_TRUE(device->Stop(voice));
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Stopped);
    device->DestroyVoice(voice);
}

TEST(MiniaudioAudioDeviceTest, CreateVoice_RejectsMalformedAssetChannels) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    Asset::AudioAsset weird;
    weird.channels = 4U; // unsupported by the v1 mixer (documented: only 1-2 channels)
    weird.sampleRate = 8000U;
    weird.samples = std::vector<float>(8U, 0.0F);
    const auto path = ScratchAeAudio("malformed");
    RemoveScratch({path});
    ASSERT_TRUE(Asset::SaveAudioAsset(weird, path));

    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    EXPECT_EQ(device->CreateVoice(desc), kInvalidVoiceHandle);
    RemoveScratch({path});
}

TEST(MiniaudioAudioDeviceTest, CreateStreamVoice_RejectsAnInvalidFormat) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    EXPECT_EQ(device->CreateStreamVoice(AudioStreamFormat{0U, 1U}), kInvalidVoiceHandle);
    EXPECT_EQ(device->CreateStreamVoice(AudioStreamFormat{48000U, 3U}), kInvalidVoiceHandle);
}

TEST(MiniaudioAudioDeviceTest, StreamingVoice_PlaysFromTheRingAndStopsWhenTheStreamEnds) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const VoiceHandle voice = device->CreateStreamVoice(AudioStreamFormat{48000U, 1U});
    ASSERT_NE(voice, kInvalidVoiceHandle);
    EXPECT_EQ(device->GetStreamBufferedFrames(voice), 0U);
    EXPECT_EQ(device->GetStreamFreeFrames(voice), kAudioStreamRingFrames);

    // Ten milliseconds at the output rate: long enough that the callback really consumes it, short
    // enough that the whole case is a few timer ticks.
    const std::vector<float> frames(480U, 0.25F);
    ASSERT_EQ(device->PushStreamFrames(voice, frames), 480U);
    EXPECT_EQ(device->GetStreamBufferedFrames(voice), 480U);
    ASSERT_TRUE(device->Play(voice));
    ASSERT_TRUE(device->EndStream(voice));

    // The audio thread drains the ring; once it is empty the ended voice stops itself, which is
    // the whole contract - the mixer must not leave a finished stream "playing" forever.
    EXPECT_TRUE(WaitFor([&device, voice] {
        return device->GetVoiceState(voice) == VoicePlaybackState::Stopped;
    }));
    EXPECT_EQ(device->GetStreamBufferedFrames(voice), 0U);
    device->DestroyVoice(voice);
}

TEST(MiniaudioAudioDeviceTest, ClipVoicesRejectEveryStreamOperation) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("stream_reject", ConstantClip(64U, 0.5F));
    ASSERT_FALSE(path.empty());
    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    const VoiceHandle clip = device->CreateVoice(desc);
    ASSERT_NE(clip, kInvalidVoiceHandle);

    const std::vector<float> frames(2U, 0.5F);
    EXPECT_EQ(device->PushStreamFrames(clip, frames), 0U);
    EXPECT_EQ(device->GetStreamBufferedFrames(clip), 0U);
    EXPECT_EQ(device->GetStreamFreeFrames(clip), 0U);
    EXPECT_FALSE(device->EndStream(clip));
    RemoveScratch({path});
}


TEST(MiniaudioAudioDeviceTest, AnOccludedVoiceStillDrainsAndStops) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const VoiceHandle voice = device->CreateStreamVoice(AudioStreamFormat{48000U, 1U});
    ASSERT_NE(voice, kInvalidVoiceHandle);

    const std::vector<float> frames(480U, 0.25F);
    ASSERT_EQ(device->PushStreamFrames(voice, frames), 480U);
    ASSERT_TRUE(device->Play(voice));

    // Heavily occluded: quiet and muffled. The end-of-stream contract must not change because the
    // filter is engaged - the drain still stops the voice.
    AudioVoiceParams params;
    params.gain = 0.2F;
    params.lowPassCutoffHz = 400.0F;
    ASSERT_TRUE(device->SetVoiceParams(voice, params));
    ASSERT_TRUE(device->EndStream(voice));

    EXPECT_TRUE(WaitFor([&device, voice] {
        return device->GetVoiceState(voice) == VoicePlaybackState::Stopped;
    }));
    device->DestroyVoice(voice);
}

TEST(MiniaudioAudioDeviceTest, MovingTheLowPassCornerBetweenFramesIsSafe) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("lowpass_sweep", ConstantClip(48000U, 0.4F));
    ASSERT_FALSE(path.empty());
    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    desc.looping = true;
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);
    ASSERT_TRUE(device->Play(voice));

    // Sweep the corner the way a source crossing an occluder would, then bypass it again.
    for (int step = 0; step <= 10; ++step) {
        AudioVoiceParams params;
        params.gain = 0.5F;
        params.lowPassCutoffHz = step == 0 ? 0.0F : 200.0F + static_cast<float>(step) * 800.0F;
        EXPECT_TRUE(device->SetVoiceParams(voice, params));
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    EXPECT_EQ(device->GetVoiceState(voice), VoicePlaybackState::Playing);
    EXPECT_TRUE(device->Stop(voice));
    RemoveScratch({path});
}


TEST(MiniaudioAudioDeviceTest, TheMeterReportsWhatTheVoiceContributed) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("meter_constant", ConstantClip(48000U, 0.5F));
    ASSERT_FALSE(path.empty());
    AudioVoiceDesc desc;
    desc.audioAssetPath = path.string();
    desc.looping = true;
    const VoiceHandle voice = device->CreateVoice(desc);
    ASSERT_NE(voice, kInvalidVoiceHandle);

    AudioVoiceParams params;
    params.gain = 0.5F;
    ASSERT_TRUE(device->SetVoiceParams(voice, params));
    ASSERT_TRUE(device->Play(voice));

    // A looping half-scale mono clip at gain 0.5 contributes 0.25: measured after gain and pan,
    // which is exactly what makes the number trustworthy in a mixer. The peak shows on the first
    // block; the average needs a few windows to converge, which is the point of averaging at all.
    ASSERT_TRUE(WaitFor([&device, voice] {
        const AudioMeterReading reading = device->ReadVoiceMeter(voice);
        return reading.peak > 0.2F && reading.rms > 0.235F; // 95 % of the way through the window
    }));
    const AudioMeterReading meter = device->ReadVoiceMeter(voice);
    EXPECT_NEAR(meter.peak, 0.25F, 0.02F);
    EXPECT_NEAR(meter.rms, 0.25F, 0.02F);
    EXPECT_FALSE(IsAudioMeterClipping(meter));

    // Reading is idempotent, so a panel drawing the same voice twice per frame sees one reading.
    EXPECT_EQ(device->ReadVoiceMeter(voice), meter);

    ASSERT_TRUE(device->Stop(voice));
    // The peak releases instead of freezing: a stopped voice falls back to silence on its own, so
    // a mixer does not show a level for something that is no longer playing.
    ASSERT_TRUE(WaitFor([&device, voice] {
        return device->ReadVoiceMeter(voice).peak < 0.05F;
    }));
    device->DestroyVoice(voice);
    RemoveScratch({path});
}

TEST(MiniaudioAudioDeviceTest, TheMeterOfAnUnknownVoiceIsSilence) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    EXPECT_EQ(device->ReadVoiceMeter(VoiceHandle{4242U}), kSilentAudioMeter);
}

TEST(MiniaudioAudioDeviceTest, ConcurrentVoiceCreateDestroyAndParamSweepIsRaceFree) {
    const auto device = MiniaudioAudioDevice::Create(TestOptions());
    ASSERT_NE(device, nullptr);
    const auto path = WriteTestClip("lockfree_stress", ConstantClip(4800U, 0.25F));
    ASSERT_FALSE(path.empty());

    std::vector<VoiceHandle> persistentVoices;
    for (int i = 0; i < 16; ++i) {
        AudioVoiceDesc desc;
        desc.audioAssetPath = path.string();
        desc.looping = true;
        const VoiceHandle v = device->CreateVoice(desc);
        ASSERT_NE(v, kInvalidVoiceHandle);
        ASSERT_TRUE(device->Play(v));
        persistentVoices.push_back(v);
    }

    for (int iter = 0; iter < 150; ++iter) {
        for (std::size_t idx = 0U; idx < persistentVoices.size(); ++idx) {
            AudioVoiceParams params;
            params.gain = 0.25F + 0.5F * (static_cast<float>((iter + static_cast<int>(idx)) % 4) / 3.0F);
            params.pitch = 0.75F + 0.5F * (static_cast<float>(iter % 3) / 2.0F);
            params.pan = -1.0F + 2.0F * (static_cast<float>(idx) / 15.0F);
            params.lowPassCutoffHz = (iter % 2 == 0) ? 0.0F : 1200.0F;
            EXPECT_TRUE(device->SetVoiceParams(persistentVoices[idx], params));
            static_cast<void>(device->ReadVoiceMeter(persistentVoices[idx]));
        }

        const VoiceHandle tempStream = device->CreateStreamVoice(AudioStreamFormat{48000U, 1U});
        ASSERT_NE(tempStream, kInvalidVoiceHandle);
        const std::vector<float> block(64U, 0.2F);
        EXPECT_EQ(device->PushStreamFrames(tempStream, block), 64U);
        EXPECT_TRUE(device->Play(tempStream));
        EXPECT_TRUE(device->EndStream(tempStream));
        device->DestroyVoice(tempStream);
    }

    for (const VoiceHandle v : persistentVoices) {
        EXPECT_EQ(device->GetVoiceState(v), VoicePlaybackState::Playing);
        device->DestroyVoice(v);
    }
    RemoveScratch({path});
}

} // namespace
} // namespace AE::Audio::Tests
