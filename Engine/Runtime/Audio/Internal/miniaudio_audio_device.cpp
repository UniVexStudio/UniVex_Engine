// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "miniaudio_audio_device.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <miniaudio.h>

#include "audio_asset.h"
#include "audio_occlusion.h"
#include "audio_spatialization.h"
#include "logging_macros.h"

namespace AE::Audio {

constexpr std::uint32_t kOutputChannels = 2U;

namespace {

constexpr std::size_t kMaximumVoices = 1024U;
constexpr std::size_t kCommandQueueCapacity = 16384U;

/// One voice's measurement for one mixed block. Accumulated frame by frame as the voice is summed
/// (so it is what the voice really added, not what its settings say it should have), then folded
/// into the voice's held reading once per block.
struct BlockMeter final {
    float peak = 0.0F;
    float sumSquares = 0.0F;
    std::uint32_t samples = 0U;

    void Add(const float left, const float right) noexcept {
        peak = std::max({peak, std::abs(left), std::abs(right)});
        sumSquares += left * left + right * right;
        samples += 2U;
    }

    [[nodiscard]] float MeanSquare() const noexcept {
        return samples == 0U ? 0.0F : sumSquares / static_cast<float>(samples);
    }
};

[[nodiscard]] std::uint64_t PackState(const std::uint32_t epoch,
                                      const VoicePlaybackState state) noexcept {
    return (static_cast<std::uint64_t>(epoch) << 32U) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(state));
}

[[nodiscard]] VoicePlaybackState UnpackPlaybackState(const std::uint64_t packed) noexcept {
    return static_cast<VoicePlaybackState>(static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL));
}

[[nodiscard]] std::uint64_t PackMeter(const AudioMeterReading meter) noexcept {
    const std::uint32_t peakBits = std::bit_cast<std::uint32_t>(meter.peak);
    const std::uint32_t rmsBits = std::bit_cast<std::uint32_t>(meter.rms);
    return (static_cast<std::uint64_t>(rmsBits) << 32U) | static_cast<std::uint64_t>(peakBits);
}

[[nodiscard]] AudioMeterReading UnpackMeter(const std::uint64_t packed) noexcept {
    const std::uint32_t peakBits = static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL);
    const std::uint32_t rmsBits = static_cast<std::uint32_t>(packed >> 32U);
    return AudioMeterReading{std::bit_cast<float>(peakBits), std::bit_cast<float>(rmsBits)};
}

/// Immutable clip PCM buffer or lock-free SPSC stream ring owned by the main thread until
/// acknowledged retired by the audio thread via `completedCommandSeq`.
struct VoicePayload final {
    std::vector<float> samples; // interleaved normalized PCM, `channels` wide
    std::uint32_t channels = 0U;
    std::uint32_t sampleRate = 0U;
    bool looping = false;
    AudioStreamRingBuffer stream;
};

struct alignas(64) SharedVoiceChannel final {
    std::atomic<std::uint64_t> packedState{PackState(0U, VoicePlaybackState::Stopped)};
    std::atomic<std::uint64_t> packedMeter{0ULL};
    std::atomic<std::uint32_t> streamEnded{0U};
    std::atomic<float> gain{1.0F};
    std::atomic<float> pitch{1.0F};
    std::atomic<float> pan{0.0F};
    std::atomic<float> lowPassCutoffHz{0.0F};
    std::atomic<std::uint32_t> paramsVersion{0U};
};

struct MainVoiceSlot final {
    bool occupied = false;
    std::uint32_t generation = 0U;
    std::uint32_t stateEpoch = 0U;
    std::uint32_t sampleRate = 0U;
    std::uint32_t channels = 0U;
    bool isStreaming = false;
    bool streamEnded = false;
    float position[3] = {0.0F, 0.0F, 0.0F};
    std::unique_ptr<VoicePayload> payload;
};

struct AudioThreadVoice final {
    bool active = false;
    std::uint32_t generation = 0U;
    std::uint32_t stateEpoch = 0U;
    VoicePlaybackState state = VoicePlaybackState::Stopped;
    const VoicePayload* clipPayload = nullptr;
    VoicePayload* mutablePayload = nullptr; // used exclusively as single consumer for `stream`
    double cursorFrames = 0.0;
    double stepPerOutputFrame = 0.0;
    std::uint32_t lastAppliedParamsVersion = 0U;
    float gain = 1.0F;
    float pitch = 1.0F;
    float pan = 0.0F;
    /// Occlusion muffling. Mutated exclusively on the audio thread.
    AudioVoiceLowPass lowPass;
    float lastLowPassCutoffHz = 0.0F;
    AudioMeterReading meter{};
};

enum class VoiceCommandKind : std::uint8_t {
    Activate = 0,
    SetState,
    Deactivate,
};

struct VoiceCommand final {
    VoiceCommandKind kind = VoiceCommandKind::Activate;
    std::uint32_t slotIndex = 0U;
    std::uint32_t generation = 0U;
    std::uint32_t stateEpoch = 0U;
    VoicePlaybackState targetState = VoicePlaybackState::Stopped;
    VoicePayload* payload = nullptr;
    std::uint64_t sequence = 0U;
};

struct RetiredVoicePayload final {
    std::uint64_t retiredAtSeq = 0U;
    std::unique_ptr<VoicePayload> payload;
};

struct CooldownSlot final {
    std::uint32_t index = 0U;
    std::uint64_t retiredAtSeq = 0U;
};

} // namespace

struct MiniaudioAudioDevice::Impl {
    ma_context context{};
    ma_device device{};
    bool contextInitialized = false;
    bool deviceInitialized = false;
    ma_uint32 outputSampleRate = 0U;
    std::string backendName;

    // Serializes main-thread API callers as the single SPSC producer (never taken inside OnAudioFrames).
    mutable std::mutex producerMutex;

    std::array<SharedVoiceChannel, kMaximumVoices> sharedChannels{};
    std::array<MainVoiceSlot, kMaximumVoices> mainSlots{};
    std::array<AudioThreadVoice, kMaximumVoices> audioVoices{};

    std::size_t allocatedSlots = 0U;
    std::vector<std::uint32_t> freeSlots;
    std::deque<CooldownSlot> cooldownSlots;
    std::deque<RetiredVoicePayload> retiredPayloads;
    std::uint64_t nextCommandSeq = 0U;

    // Single-producer (main thread under producerMutex) -> Single-consumer (OnAudioFrames thread) ring.
    std::array<VoiceCommand, kCommandQueueCapacity> commandRing{};
    alignas(64) std::atomic<std::size_t> cmdWriteIndex{0U};
    alignas(64) std::atomic<std::size_t> cmdReadIndex{0U};
    alignas(64) std::atomic<std::uint64_t> completedCommandSeq{0U};

    // High-water active slot count maintained monotonically across the audio thread.
    std::uint32_t audioMaxSlot = 0U;

    void ReclaimRetiredResourcesLocked() {
        const std::uint64_t done = completedCommandSeq.load(std::memory_order_acquire);
        while (!retiredPayloads.empty() && retiredPayloads.front().retiredAtSeq <= done) {
            retiredPayloads.pop_front();
        }
        while (!cooldownSlots.empty() && cooldownSlots.front().retiredAtSeq <= done) {
            freeSlots.push_back(cooldownSlots.front().index);
            cooldownSlots.pop_front();
        }
    }

    [[nodiscard]] bool EnqueueCommandLocked(VoiceCommand cmd) {
        cmd.sequence = ++nextCommandSeq;
        for (int attempt = 0; attempt < 1000; ++attempt) {
            const std::size_t write = cmdWriteIndex.load(std::memory_order_relaxed);
            const std::size_t read = cmdReadIndex.load(std::memory_order_acquire);
            if ((write - read) < kCommandQueueCapacity) {
                commandRing[write % kCommandQueueCapacity] = cmd;
                cmdWriteIndex.store(write + 1U, std::memory_order_release);
                return true;
            }
            if (!deviceInitialized) {
                return false;
            }
            std::this_thread::yield();
        }
        return false;
    }

    [[nodiscard]] VoiceHandle AcquireSlotLocked(std::unique_ptr<VoicePayload> payload,
                                                const bool isStreaming) {
        ReclaimRetiredResourcesLocked();
        std::uint32_t slotIndex = UINT32_MAX;
        if (!freeSlots.empty()) {
            slotIndex = freeSlots.back();
            freeSlots.pop_back();
        } else if (allocatedSlots < kMaximumVoices) {
            slotIndex = static_cast<std::uint32_t>(allocatedSlots++);
        } else if (!cooldownSlots.empty() && deviceInitialized) {
            for (int spin = 0; spin < 1000; ++spin) {
                std::this_thread::yield();
                ReclaimRetiredResourcesLocked();
                if (!freeSlots.empty()) {
                    slotIndex = freeSlots.back();
                    freeSlots.pop_back();
                    break;
                }
            }
        }
        if (slotIndex == UINT32_MAX) {
            AE_ERROR("MiniaudioAudioDevice: voice table exhausted ({} max voices)", kMaximumVoices);
            return kInvalidVoiceHandle;
        }

        MainVoiceSlot& mainSlot = mainSlots[slotIndex];
        const std::uint32_t nextGen = VoiceHandle::NextGeneration(mainSlot.generation);
        const std::uint32_t nextEpoch = mainSlot.stateEpoch + 1U;

        SharedVoiceChannel& shared = sharedChannels[slotIndex];
        shared.streamEnded.store(0U, std::memory_order_relaxed);
        shared.gain.store(1.0F, std::memory_order_relaxed);
        shared.pitch.store(1.0F, std::memory_order_relaxed);
        shared.pan.store(0.0F, std::memory_order_relaxed);
        shared.lowPassCutoffHz.store(0.0F, std::memory_order_relaxed);
        shared.paramsVersion.store(0U, std::memory_order_relaxed);
        shared.packedMeter.store(0ULL, std::memory_order_relaxed);
        shared.packedState.store(PackState(nextEpoch, VoicePlaybackState::Stopped),
                                 std::memory_order_release);

        mainSlot.occupied = true;
        mainSlot.generation = nextGen;
        mainSlot.stateEpoch = nextEpoch;
        mainSlot.sampleRate = payload->sampleRate;
        mainSlot.channels = payload->channels;
        mainSlot.isStreaming = isStreaming;
        mainSlot.streamEnded = false;
        mainSlot.position[0] = 0.0F;
        mainSlot.position[1] = 0.0F;
        mainSlot.position[2] = 0.0F;
        mainSlot.payload = std::move(payload);

        VoiceCommand cmd{};
        cmd.kind = VoiceCommandKind::Activate;
        cmd.slotIndex = slotIndex;
        cmd.generation = nextGen;
        cmd.stateEpoch = nextEpoch;
        cmd.targetState = VoicePlaybackState::Stopped;
        cmd.payload = mainSlot.payload.get();
        if (!EnqueueCommandLocked(cmd)) {
            mainSlot.occupied = false;
            mainSlot.payload.reset();
            freeSlots.push_back(slotIndex);
            return kInvalidVoiceHandle;
        }
        return VoiceHandle::FromIndexAndGeneration(slotIndex, nextGen);
    }

    [[nodiscard]] MainVoiceSlot* FindMainSlotLocked(const VoiceHandle voice) noexcept {
        if (voice == kInvalidVoiceHandle) {
            return nullptr;
        }
        const std::uint32_t idx = voice.Index();
        if (idx >= allocatedSlots) {
            return nullptr;
        }
        MainVoiceSlot& slot = mainSlots[idx];
        if (!slot.occupied || slot.generation != voice.Generation()) {
            return nullptr;
        }
        return &slot;
    }

    [[nodiscard]] const MainVoiceSlot* FindMainSlotLocked(const VoiceHandle voice) const noexcept {
        if (voice == kInvalidVoiceHandle) {
            return nullptr;
        }
        const std::uint32_t idx = voice.Index();
        if (idx >= allocatedSlots) {
            return nullptr;
        }
        const MainVoiceSlot& slot = mainSlots[idx];
        if (!slot.occupied || slot.generation != voice.Generation()) {
            return nullptr;
        }
        return &slot;
    }

    void DrainCommandsAudioThread() noexcept {
        const std::size_t write = cmdWriteIndex.load(std::memory_order_acquire);
        std::size_t read = cmdReadIndex.load(std::memory_order_relaxed);
        std::uint64_t lastSeq = completedCommandSeq.load(std::memory_order_relaxed);
        const float rate = static_cast<float>(outputSampleRate == 0U ? 48000U : outputSampleRate);

        while (read != write) {
            const VoiceCommand& cmd = commandRing[read % kCommandQueueCapacity];
            ++read;
            lastSeq = cmd.sequence;
            if (cmd.slotIndex >= kMaximumVoices) {
                continue;
            }
            AudioThreadVoice& av = audioVoices[cmd.slotIndex];
            switch (cmd.kind) {
            case VoiceCommandKind::Activate: {
                audioMaxSlot = std::max(audioMaxSlot, cmd.slotIndex + 1U);
                av.active = true;
                av.generation = cmd.generation;
                av.stateEpoch = cmd.stateEpoch;
                av.state = cmd.targetState;
                av.clipPayload = cmd.payload;
                av.mutablePayload = cmd.payload;
                av.cursorFrames = 0.0;
                av.gain = 1.0F;
                av.pitch = 1.0F;
                av.pan = 0.0F;
                av.lastAppliedParamsVersion = 0U;
                av.lastLowPassCutoffHz = 0.0F;
                av.lowPass.Reset();
                av.meter = kSilentAudioMeter;
                av.stepPerOutputFrame =
                    cmd.payload != nullptr && rate > 0.0F
                        ? static_cast<double>(cmd.payload->sampleRate) / static_cast<double>(rate)
                        : 0.0;
                break;
            }
            case VoiceCommandKind::SetState: {
                if (av.active && av.generation == cmd.generation) {
                    if (cmd.targetState == VoicePlaybackState::Playing &&
                        av.state == VoicePlaybackState::Stopped) {
                        av.cursorFrames = 0.0;
                    }
                    av.stateEpoch = cmd.stateEpoch;
                    av.state = cmd.targetState;
                }
                break;
            }
            case VoiceCommandKind::Deactivate: {
                if (av.active && av.generation == cmd.generation) {
                    av.active = false;
                    av.state = VoicePlaybackState::Stopped;
                    av.clipPayload = nullptr;
                    av.mutablePayload = nullptr;
                    av.cursorFrames = 0.0;
                    av.meter = kSilentAudioMeter;
                }
                break;
            }
            }
        }
        cmdReadIndex.store(read, std::memory_order_release);
        completedCommandSeq.store(lastSeq, std::memory_order_release);
    }

    static void MixStream(AudioThreadVoice& voice, SharedVoiceChannel& shared, float* out,
                          ma_uint32 frameCount, float blockSeconds) noexcept;

    // Runs on miniaudio's real-time audio callback thread: zero mutex locks, zero allocations,
    // zero deallocations. Drains the lock-free SPSC command ring, syncs atomic parameters per slot,
    // and mixes all playing voices into `output`.
    static void OnAudioFrames(ma_device* device, void* output, const void* /*input*/,
                              ma_uint32 frameCount) {
        auto* impl = static_cast<Impl*>(device->pUserData);
        float* out = static_cast<float*>(output);
        std::memset(out, 0, frameCount * kOutputChannels * sizeof(float));

        impl->DrainCommandsAudioThread();

        const float outRate =
            static_cast<float>(impl->outputSampleRate == 0U ? 48000U : impl->outputSampleRate);
        const float blockSeconds = static_cast<float>(frameCount) / outRate;
        const std::uint32_t limit = impl->audioMaxSlot;

        for (std::uint32_t slotIndex = 0U; slotIndex < limit; ++slotIndex) {
            AudioThreadVoice& voice = impl->audioVoices[slotIndex];
            if (!voice.active || voice.clipPayload == nullptr) {
                continue;
            }
            SharedVoiceChannel& shared = impl->sharedChannels[slotIndex];

            const std::uint32_t paramsVersion = shared.paramsVersion.load(std::memory_order_acquire);
            if (paramsVersion != voice.lastAppliedParamsVersion) {
                voice.gain = shared.gain.load(std::memory_order_relaxed);
                voice.pitch = shared.pitch.load(std::memory_order_relaxed);
                voice.pan = shared.pan.load(std::memory_order_relaxed);
                const float cutoff = shared.lowPassCutoffHz.load(std::memory_order_relaxed);
                voice.stepPerOutputFrame =
                    (static_cast<double>(voice.clipPayload->sampleRate) /
                     static_cast<double>(impl->outputSampleRate)) *
                    static_cast<double>(voice.pitch);
                if (cutoff != voice.lastLowPassCutoffHz) {
                    const bool wasBypassed = voice.lastLowPassCutoffHz <= 0.0F;
                    const bool nowBypassed = cutoff <= 0.0F;
                    voice.lowPass.Configure(cutoff, outRate);
                    if (wasBypassed || nowBypassed) {
                        voice.lowPass.Reset();
                    }
                    voice.lastLowPassCutoffHz = cutoff;
                }
                voice.lastAppliedParamsVersion = paramsVersion;
            }

            if (voice.state != VoicePlaybackState::Playing) {
                voice.meter = IntegrateAudioMeter(voice.meter, 0.0F, 0.0F, blockSeconds);
                shared.packedMeter.store(PackMeter(voice.meter), std::memory_order_release);
                continue;
            }

            if (voice.clipPayload->channels == 0U) {
                voice.meter = IntegrateAudioMeter(voice.meter, 0.0F, 0.0F, blockSeconds);
                shared.packedMeter.store(PackMeter(voice.meter), std::memory_order_release);
                continue;
            }

            if (voice.clipPayload->stream.IsConfigured()) {
                MixStream(voice, shared, out, frameCount, blockSeconds);
                continue;
            }

            const std::vector<float>& samples = voice.clipPayload->samples;
            const std::uint32_t channels = voice.clipPayload->channels;
            const std::size_t totalFrames = samples.size() / channels;
            const AudioPanGains panGains = ComputeAudioPanGains(voice.pan);
            BlockMeter blockMeter;
            for (ma_uint32 frame = 0U; frame < frameCount; ++frame) {
                const std::size_t frameIndex = static_cast<std::size_t>(voice.cursorFrames);
                if (frameIndex >= totalFrames) {
                    break;
                }
                const float fraction =
                    static_cast<float>(voice.cursorFrames - static_cast<double>(frameIndex));
                const std::size_t nextIndex =
                    voice.clipPayload->looping ? ((frameIndex + 1U) % totalFrames)
                                               : std::min(frameIndex + 1U, totalFrames - 1U);
                float mixedFrame[kOutputChannels] = {0.0F, 0.0F};
                for (std::uint32_t channel = 0U; channel < kOutputChannels; ++channel) {
                    const std::uint32_t sourceChannel =
                        channels == 1U ? 0U : std::min(channel, channels - 1U);
                    const float sampleA = samples[frameIndex * channels + sourceChannel];
                    const float sampleB = samples[nextIndex * channels + sourceChannel];
                    mixedFrame[channel] = sampleA + (sampleB - sampleA) * fraction;
                }
                voice.lowPass.Process(mixedFrame[0], mixedFrame[1]);
                float contribution[kOutputChannels] = {0.0F, 0.0F};
                for (std::uint32_t channel = 0U; channel < kOutputChannels; ++channel) {
                    const float panGain = channel == 0U ? panGains.left : panGains.right;
                    contribution[channel] = mixedFrame[channel] * voice.gain * panGain;
                    out[frame * kOutputChannels + channel] += contribution[channel];
                }
                blockMeter.Add(contribution[0], contribution[1]);
                voice.cursorFrames += voice.stepPerOutputFrame;
                if (voice.cursorFrames >= static_cast<double>(totalFrames)) {
                    if (voice.clipPayload->looping) {
                        voice.cursorFrames =
                            std::fmod(voice.cursorFrames, static_cast<double>(totalFrames));
                    } else {
                        voice.cursorFrames = static_cast<double>(totalFrames);
                        voice.state = VoicePlaybackState::Stopped;
                        std::uint64_t expected =
                            PackState(voice.stateEpoch, VoicePlaybackState::Playing);
                        shared.packedState.compare_exchange_strong(
                            expected, PackState(voice.stateEpoch, VoicePlaybackState::Stopped),
                            std::memory_order_release, std::memory_order_relaxed);
                        break;
                    }
                }
            }
            voice.meter =
                IntegrateAudioMeter(voice.meter, blockMeter.peak, blockMeter.MeanSquare(), blockSeconds);
            shared.packedMeter.store(PackMeter(voice.meter), std::memory_order_release);
        }
    }
};

void MiniaudioAudioDevice::Impl::MixStream(AudioThreadVoice& voice, SharedVoiceChannel& shared,
                                           float* const out, const ma_uint32 frameCount,
                                           const float blockSeconds) noexcept {
    AudioStreamRingBuffer& stream = voice.mutablePayload->stream;
    const std::size_t channels = static_cast<std::size_t>(stream.GetChannels());
    if (channels == 0U) {
        return;
    }
    const AudioPanGains panGains = ComputeAudioPanGains(voice.pan);
    float frameA[kMaximumAudioStreamChannels] = {0.0F, 0.0F};
    float frameB[kMaximumAudioStreamChannels] = {0.0F, 0.0F};
    BlockMeter blockMeter;
    const bool ended = shared.streamEnded.load(std::memory_order_acquire) != 0U;
    for (ma_uint32 frame = 0U; frame < frameCount; ++frame) {
        const std::size_t index = static_cast<std::size_t>(voice.cursorFrames);
        if (!stream.PeekFrame(index, frameA)) {
            if (ended) {
                voice.state = VoicePlaybackState::Stopped;
                voice.cursorFrames = 0.0;
                std::uint64_t expected = PackState(voice.stateEpoch, VoicePlaybackState::Playing);
                shared.packedState.compare_exchange_strong(
                    expected, PackState(voice.stateEpoch, VoicePlaybackState::Stopped),
                    std::memory_order_release, std::memory_order_relaxed);
            }
            break;
        }
        if (!stream.PeekFrame(index + 1U, frameB)) {
            if (!ended) {
                break;
            }
            std::copy(frameA, frameA + channels, frameB);
        }
        const float fraction = static_cast<float>(voice.cursorFrames - static_cast<double>(index));
        float mixedFrame[kOutputChannels] = {0.0F, 0.0F};
        for (std::uint32_t channel = 0U; channel < kOutputChannels; ++channel) {
            const std::size_t sourceChannel =
                channels == 1U ? 0U : std::min(static_cast<std::size_t>(channel), channels - 1U);
            mixedFrame[channel] =
                frameA[sourceChannel] + (frameB[sourceChannel] - frameA[sourceChannel]) * fraction;
        }
        voice.lowPass.Process(mixedFrame[0], mixedFrame[1]);
        float contribution[kOutputChannels] = {0.0F, 0.0F};
        for (std::uint32_t channel = 0U; channel < kOutputChannels; ++channel) {
            const float panGain = channel == 0U ? panGains.left : panGains.right;
            contribution[channel] = mixedFrame[channel] * voice.gain * panGain;
            out[frame * kOutputChannels + channel] += contribution[channel];
        }
        blockMeter.Add(contribution[0], contribution[1]);
        voice.cursorFrames += voice.stepPerOutputFrame;
        const std::size_t consumed = static_cast<std::size_t>(voice.cursorFrames);
        if (consumed > 0U) {
            stream.Consume(consumed);
            voice.cursorFrames -= static_cast<double>(consumed);
        }
        if (ended && stream.GetBufferedFrames() == 0U) {
            voice.state = VoicePlaybackState::Stopped;
            voice.cursorFrames = 0.0;
            std::uint64_t expected = PackState(voice.stateEpoch, VoicePlaybackState::Playing);
            shared.packedState.compare_exchange_strong(
                expected, PackState(voice.stateEpoch, VoicePlaybackState::Stopped),
                std::memory_order_release, std::memory_order_relaxed);
            break;
        }
    }
    voice.meter =
        IntegrateAudioMeter(voice.meter, blockMeter.peak, blockMeter.MeanSquare(), blockSeconds);
    shared.packedMeter.store(PackMeter(voice.meter), std::memory_order_release);
}

MiniaudioAudioDevice::MiniaudioAudioDevice(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl)) {}

MiniaudioAudioDevice::~MiniaudioAudioDevice() {
    if (m_impl->deviceInitialized) {
        ma_device_stop(&m_impl->device);
        ma_device_uninit(&m_impl->device);
        m_impl->deviceInitialized = false;
    }
    if (m_impl->contextInitialized) {
        ma_context_uninit(&m_impl->context);
        m_impl->contextInitialized = false;
    }
    m_impl->retiredPayloads.clear();
    for (MainVoiceSlot& slot : m_impl->mainSlots) {
        slot.payload.reset();
    }
}

std::unique_ptr<MiniaudioAudioDevice> MiniaudioAudioDevice::Create() {
    return Create(Options{});
}

std::unique_ptr<MiniaudioAudioDevice> MiniaudioAudioDevice::Create(const Options& options) {
    auto impl = std::make_unique<Impl>();

    const ma_backend forcedBackend = ma_backend_null;
    const ma_backend* backends = options.useNullBackendForTesting ? &forcedBackend : nullptr;
    const ma_uint32 backendCount = options.useNullBackendForTesting ? 1U : 0U;

    if (ma_context_init(backends, backendCount, nullptr, &impl->context) != MA_SUCCESS) {
        AE_ERROR("MiniaudioAudioDevice: ma_context_init failed (no usable audio backend found)");
        return nullptr;
    }
    impl->contextInitialized = true;

    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_playback);
    deviceConfig.playback.format = ma_format_f32;
    deviceConfig.playback.channels = kOutputChannels;
    deviceConfig.sampleRate = options.outputSampleRate;
    deviceConfig.dataCallback = &Impl::OnAudioFrames;
    deviceConfig.pUserData = impl.get();

    if (ma_device_init(&impl->context, &deviceConfig, &impl->device) != MA_SUCCESS) {
        AE_ERROR("MiniaudioAudioDevice: ma_device_init failed (no usable output device on backend '{}')",
                 ma_get_backend_name(impl->context.backend));
        ma_context_uninit(&impl->context);
        return nullptr;
    }
    impl->deviceInitialized = true;
    impl->outputSampleRate = impl->device.sampleRate;

    if (ma_device_start(&impl->device) != MA_SUCCESS) {
        AE_ERROR("MiniaudioAudioDevice: ma_device_start failed on backend '{}'",
                 ma_get_backend_name(impl->context.backend));
        ma_device_uninit(&impl->device);
        ma_context_uninit(&impl->context);
        return nullptr;
    }

    impl->backendName = std::string{"miniaudio/"} + ma_get_backend_name(impl->context.backend);
    AE_INFO("MiniaudioAudioDevice: started on backend '{}', {} Hz, {} channel(s)", impl->backendName,
            impl->outputSampleRate, kOutputChannels);
    return std::unique_ptr<MiniaudioAudioDevice>(new MiniaudioAudioDevice(std::move(impl)));
}

VoiceHandle MiniaudioAudioDevice::CreateVoice(const AudioVoiceDesc& desc) {
    if (desc.audioAssetPath.empty()) {
        auto payload = std::make_unique<VoicePayload>();
        payload->channels = 0U;
        payload->sampleRate = m_impl->outputSampleRate;
        payload->looping = desc.looping;
        std::lock_guard<std::mutex> lock(m_impl->producerMutex);
        return m_impl->AcquireSlotLocked(std::move(payload), false);
    }

    Asset::AudioAsset asset;
    if (!Asset::LoadAudioAsset(desc.audioAssetPath, asset)) {
        AE_ERROR("MiniaudioAudioDevice: CreateVoice could not load audio asset '{}' - returning "
                 "an invalid handle",
                 desc.audioAssetPath);
        return kInvalidVoiceHandle;
    }
    if ((asset.channels != 1U && asset.channels != 2U) || asset.sampleRate == 0U ||
        asset.samples.empty() || (asset.samples.size() % asset.channels) != 0U) {
        AE_ERROR("MiniaudioAudioDevice: CreateVoice rejected malformed audio asset '{}' "
                 "(channels={}, sampleRate={}, samples={})",
                 desc.audioAssetPath, asset.channels, asset.sampleRate, asset.samples.size());
        return kInvalidVoiceHandle;
    }

    auto payload = std::make_unique<VoicePayload>();
    payload->samples = std::move(asset.samples);
    payload->channels = asset.channels;
    payload->sampleRate = asset.sampleRate;
    payload->looping = desc.looping;

    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    return m_impl->AcquireSlotLocked(std::move(payload), false);
}

void MiniaudioAudioDevice::DestroyVoice(VoiceHandle voice) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: DestroyVoice called with an unknown or already-destroyed "
                 "handle ({})",
                 voice.value);
        return;
    }
    const std::uint32_t idx = voice.Index();
    const std::uint32_t gen = slot->generation;
    slot->occupied = false;
    slot->stateEpoch += 1U;
    m_impl->sharedChannels[idx].packedState.store(
        PackState(slot->stateEpoch, VoicePlaybackState::Stopped), std::memory_order_release);

    VoiceCommand cmd{};
    cmd.kind = VoiceCommandKind::Deactivate;
    cmd.slotIndex = idx;
    cmd.generation = gen;
    cmd.stateEpoch = slot->stateEpoch;
    static_cast<void>(m_impl->EnqueueCommandLocked(cmd));

    const std::uint64_t retireSeq = m_impl->nextCommandSeq;
    if (slot->payload != nullptr) {
        m_impl->retiredPayloads.push_back(RetiredVoicePayload{retireSeq, std::move(slot->payload)});
    }
    m_impl->cooldownSlots.push_back(CooldownSlot{idx, retireSeq});
    m_impl->ReclaimRetiredResourcesLocked();
}

bool MiniaudioAudioDevice::Play(VoiceHandle voice) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: Play called with an unknown handle ({})", voice.value);
        return false;
    }
    const std::uint32_t idx = voice.Index();
    slot->stateEpoch += 1U;
    m_impl->sharedChannels[idx].packedState.store(
        PackState(slot->stateEpoch, VoicePlaybackState::Playing), std::memory_order_release);

    VoiceCommand cmd{};
    cmd.kind = VoiceCommandKind::SetState;
    cmd.slotIndex = idx;
    cmd.generation = slot->generation;
    cmd.stateEpoch = slot->stateEpoch;
    cmd.targetState = VoicePlaybackState::Playing;
    return m_impl->EnqueueCommandLocked(cmd);
}

bool MiniaudioAudioDevice::Stop(VoiceHandle voice) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: Stop called with an unknown handle ({})", voice.value);
        return false;
    }
    const std::uint32_t idx = voice.Index();
    slot->stateEpoch += 1U;
    m_impl->sharedChannels[idx].packedState.store(
        PackState(slot->stateEpoch, VoicePlaybackState::Stopped), std::memory_order_release);

    VoiceCommand cmd{};
    cmd.kind = VoiceCommandKind::SetState;
    cmd.slotIndex = idx;
    cmd.generation = slot->generation;
    cmd.stateEpoch = slot->stateEpoch;
    cmd.targetState = VoicePlaybackState::Stopped;
    return m_impl->EnqueueCommandLocked(cmd);
}

bool MiniaudioAudioDevice::SetVoiceParams(VoiceHandle voice, const AudioVoiceParams& params) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: SetVoiceParams called with an unknown handle ({})", voice.value);
        return false;
    }
    if (!ValidateAudioVoiceParams(params)) {
        AE_ERROR("MiniaudioAudioDevice: SetVoiceParams received invalid parameters for handle ({})",
                 voice.value);
        return false;
    }
    slot->position[0] = params.position.x;
    slot->position[1] = params.position.y;
    slot->position[2] = params.position.z;

    SharedVoiceChannel& shared = m_impl->sharedChannels[voice.Index()];
    shared.gain.store(params.gain, std::memory_order_relaxed);
    shared.pitch.store(params.pitch, std::memory_order_relaxed);
    shared.pan.store(params.pan, std::memory_order_relaxed);
    shared.lowPassCutoffHz.store(params.lowPassCutoffHz, std::memory_order_relaxed);
    shared.paramsVersion.fetch_add(1U, std::memory_order_release);
    return true;
}

VoiceHandle MiniaudioAudioDevice::CreateStreamVoice(const AudioStreamFormat& format) {
    if (!IsAudioStreamFormatValid(format)) {
        AE_ERROR("MiniaudioAudioDevice: CreateStreamVoice rejected an invalid format ({} Hz, {} channels)",
                 format.sampleRate, format.channels);
        return kInvalidVoiceHandle;
    }
    auto payload = std::make_unique<VoicePayload>();
    payload->stream.Configure(kAudioStreamRingFrames, format.channels);
    payload->channels = format.channels;
    payload->sampleRate = format.sampleRate;
    payload->looping = false;

    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    return m_impl->AcquireSlotLocked(std::move(payload), true);
}

std::size_t MiniaudioAudioDevice::PushStreamFrames(const VoiceHandle voice,
                                                   const std::span<const float> interleavedFrames) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: PushStreamFrames called with an unknown handle ({})", voice.value);
        return 0U;
    }
    if (!slot->isStreaming || slot->payload == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: PushStreamFrames called on a clip voice ({})", voice.value);
        return 0U;
    }
    if (slot->streamEnded) {
        AE_ERROR("MiniaudioAudioDevice: PushStreamFrames called after EndStream ({})", voice.value);
        return 0U;
    }
    const std::size_t channels = static_cast<std::size_t>(slot->payload->stream.GetChannels());
    if (channels == 0U || interleavedFrames.size() % channels != 0U) {
        AE_ERROR("MiniaudioAudioDevice: PushStreamFrames received {} samples, not a whole number of frames",
                 interleavedFrames.size());
        return 0U;
    }
    return slot->payload->stream.Write(interleavedFrames.data(), interleavedFrames.size() / channels);
}

bool MiniaudioAudioDevice::EndStream(const VoiceHandle voice) {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr || !slot->isStreaming || slot->payload == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: EndStream called with an unknown handle or a clip voice ({})",
                 voice.value);
        return false;
    }
    const std::uint32_t idx = voice.Index();
    slot->streamEnded = true;
    m_impl->sharedChannels[idx].streamEnded.store(1U, std::memory_order_release);
    if (slot->payload->stream.GetBufferedFrames() == 0U) {
        slot->stateEpoch += 1U;
        m_impl->sharedChannels[idx].packedState.store(
            PackState(slot->stateEpoch, VoicePlaybackState::Stopped), std::memory_order_release);
        VoiceCommand cmd{};
        cmd.kind = VoiceCommandKind::SetState;
        cmd.slotIndex = idx;
        cmd.generation = slot->generation;
        cmd.stateEpoch = slot->stateEpoch;
        cmd.targetState = VoicePlaybackState::Stopped;
        static_cast<void>(m_impl->EnqueueCommandLocked(cmd));
    }
    return true;
}

std::size_t MiniaudioAudioDevice::GetStreamBufferedFrames(const VoiceHandle voice) const {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    const MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    return slot != nullptr && slot->isStreaming && slot->payload != nullptr
               ? slot->payload->stream.GetBufferedFrames()
               : 0U;
}

std::size_t MiniaudioAudioDevice::GetStreamFreeFrames(const VoiceHandle voice) const {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    const MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    return slot != nullptr && slot->isStreaming && slot->payload != nullptr
               ? slot->payload->stream.GetFreeFrames()
               : 0U;
}

VoicePlaybackState MiniaudioAudioDevice::GetVoiceState(VoiceHandle voice) const {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    const MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        AE_ERROR("MiniaudioAudioDevice: GetVoiceState called with an unknown handle ({})", voice.value);
        return VoicePlaybackState::Stopped;
    }
    return UnpackPlaybackState(
        m_impl->sharedChannels[voice.Index()].packedState.load(std::memory_order_acquire));
}

AudioMeterReading MiniaudioAudioDevice::ReadVoiceMeter(const VoiceHandle voice) const {
    std::lock_guard<std::mutex> lock(m_impl->producerMutex);
    const MainVoiceSlot* const slot = m_impl->FindMainSlotLocked(voice);
    if (slot == nullptr) {
        return kSilentAudioMeter;
    }
    return UnpackMeter(
        m_impl->sharedChannels[voice.Index()].packedMeter.load(std::memory_order_acquire));
}

std::string_view MiniaudioAudioDevice::GetBackendName() const noexcept {
    return m_impl->backendName;
}

} // namespace AE::Audio
