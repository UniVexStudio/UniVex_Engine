// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace AE::Audio {

/// Bounded window of interleaved normalized PCM a streaming voice keeps in memory. 8192 frames is
/// a little under a fifth of a second at 48 kHz - deep enough that a 60 Hz pump never underruns it,
/// small enough that a hundred simultaneous streams still cost a few megabytes instead of a few
/// gigabytes. This is the whole point of streaming: the number below is the ceiling on what one
/// long clip can cost.
inline constexpr std::size_t kAudioStreamRingFrames = 8192U;
/// Hard ceiling a caller may ask for. Beyond this a "ring" is just a decoded clip with extra steps.
inline constexpr std::size_t kMaximumAudioStreamRingFrames = 1U << 20U;
/// Channels a DEVICE stream voice may carry. Mono is upmixed by the backend exactly like a mono
/// clip, and stereo is played straight, because the device's output is two channels by definition.
inline constexpr std::uint32_t kMaximumAudioStreamChannels = 2U;
/// Channels a SOURCE may carry. Wider than a voice on purpose: a decoder can sit between the two,
/// and the first-order ambisonic adapter (ambisonic_stream_source_ae.h) is exactly that case -
/// four AmbiX channels in, two decoded channels out. A source this wide cannot be handed to a device
/// directly; CreateStreamingSource() refuses its format with the same predicates a backend uses.
inline constexpr std::uint32_t kMaximumAudioStreamSourceChannels = 4U;
/// Sample rates a stream may declare, matching the DSP chain's accepted device range.
inline constexpr std::uint32_t kMinimumAudioStreamSampleRate = 8000U;
inline constexpr std::uint32_t kMaximumAudioStreamSampleRate = 384000U;

/// What a streaming voice's samples mean: frames per second and interleaved channels per frame.
struct AudioStreamFormat final {
    std::uint32_t sampleRate = 48000U;
    std::uint32_t channels = 2U;
    [[nodiscard]] bool operator==(const AudioStreamFormat&) const noexcept = default;
};

/// Device-facing format check: what a stream voice may carry.
[[nodiscard]] constexpr bool IsAudioStreamFormatValid(const AudioStreamFormat& format) noexcept {
    return format.channels >= 1U && format.channels <= kMaximumAudioStreamChannels &&
           format.sampleRate >= kMinimumAudioStreamSampleRate &&
           format.sampleRate <= kMaximumAudioStreamSampleRate;
}

/// Source-facing format check: what a stream SOURCE may carry before any decoder. Everything a
/// device accepts is also a valid source (the stereo path is the special case with no decoder), so
/// a caller never has to check both.
[[nodiscard]] constexpr bool IsAudioStreamSourceFormatValid(const AudioStreamFormat& format) noexcept {
    return format.channels >= 1U && format.channels <= kMaximumAudioStreamSourceChannels &&
           format.sampleRate >= kMinimumAudioStreamSampleRate &&
           format.sampleRate <= kMaximumAudioStreamSampleRate;
}

/// Fixed-capacity FIFO of interleaved frames: one writer (the main-thread pump) and one reader (a
/// backend's audio callback), never both at once on the same frame. The class itself is not
/// thread-safe; each backend serializes it with the same lock it already takes for its voices, so
/// the ring never needs its own synchronization and the audio callback never allocates.
///
/// Every operation is O(1) and allocation-free after Configure(); a full ring accepts a partial
/// write and reports exactly how much it took, because dropping the newest frames is how a stream
/// under producer pressure is supposed to degrade.
class AudioStreamRingBuffer final {
public:
    AudioStreamRingBuffer() = default;
    AudioStreamRingBuffer(std::size_t capacityFrames, std::uint32_t channels) noexcept {
        Configure(capacityFrames, channels);
    }
    AudioStreamRingBuffer(const AudioStreamRingBuffer&) = delete;
    AudioStreamRingBuffer& operator=(const AudioStreamRingBuffer&) = delete;
    AudioStreamRingBuffer(AudioStreamRingBuffer&& other) noexcept;
    AudioStreamRingBuffer& operator=(AudioStreamRingBuffer&& other) noexcept;

    /// Allocates the storage and empties the ring. A zero capacity or channel count leaves it
    /// unconfigured (every operation then reports nothing), which is the "not a streaming voice"
    /// state rather than a hard error.
    void Configure(std::size_t capacityFrames, std::uint32_t channels) noexcept;

    /// Appends up to `frameCount` frames, returning how many were actually written.
    [[nodiscard]] std::size_t Write(const float* interleavedFrames, std::size_t frameCount) noexcept;

    /// Copies out up to `frameCount` frames, returning how many were actually read.
    [[nodiscard]] std::size_t Read(float* outInterleavedFrames, std::size_t frameCount) noexcept;

    /// Copies the frame `offset` places ahead of the read cursor into `outFrame` (`channels`
    /// floats) WITHOUT consuming it. This is what the mixer uses to interpolate between two frames
    /// while resampling at a fractional step.
    [[nodiscard]] bool PeekFrame(std::size_t offset, float* outFrame) const noexcept;

    /// Drops `frameCount` frames from the front. Values beyond what is buffered are ignored.
    void Consume(std::size_t frameCount) noexcept;

    void Clear() noexcept;

    [[nodiscard]] std::size_t GetBufferedFrames() const noexcept {
        if (!IsConfigured()) {
            return 0U;
        }
        const std::size_t written = m_writeIndex.load(std::memory_order_acquire);
        const std::size_t read = m_readIndex.load(std::memory_order_acquire);
        return written - read;
    }
    [[nodiscard]] std::size_t GetFreeFrames() const noexcept {
        return IsConfigured() ? m_capacity - GetBufferedFrames() : 0U;
    }
    [[nodiscard]] std::size_t GetCapacityFrames() const noexcept { return m_capacity; }
    [[nodiscard]] std::uint32_t GetChannels() const noexcept { return m_channels; }
    [[nodiscard]] bool IsConfigured() const noexcept { return m_capacity != 0U && m_channels != 0U; }

private:
    std::vector<float> m_samples;
    std::size_t m_capacity = 0U;
    std::uint32_t m_channels = 0U;
    alignas(64) std::atomic<std::size_t> m_writeIndex{0U};
    alignas(64) std::atomic<std::size_t> m_readIndex{0U};
};

/// A pull-based source of PCM for a streaming voice. The system asks for exactly as many frames as
/// the device can accept, on the main thread, once per frame - so an implementation may read from
/// disk, decode a window, or synthesize, and the audio callback never touches it.
class IAudioStreamSource {
public:
    virtual ~IAudioStreamSource() = default;

    /// Never changes for the life of the stream; the voice is created from it.
    [[nodiscard]] virtual AudioStreamFormat GetFormat() const noexcept = 0;

    /// Total frames in the stream, or 0 when the length is unknown (a live feed).
    [[nodiscard]] virtual std::size_t GetFrameCount() const noexcept = 0;

    /// Clears `outFrames` and appends up to `requestedFrames` interleaved frames, returning how many
    /// were appended. Fewer than requested means end of stream; 0 means already at the end.
    [[nodiscard]] virtual std::size_t ReadFrames(std::size_t requestedFrames,
                                                    std::vector<float>& outFrames) = 0;

    /// Restarts at `frame`. Returns false when the source cannot seek (a live feed), which is also
    /// the answer a looping stream is refused with.
    [[nodiscard]] virtual bool SeekToFrame(std::size_t frame) = 0;
};

/// A `.aeaudio` envelope read straight off disk, one bounded window at a time. Carries up to
/// kMaximumAudioStreamSourceChannels channels, which is what lets a four-channel ambisonic bed
/// be read as windows instead of being decoded whole.
///
/// The full clip is never resident: the header is parsed once (magic, asset kind, version, channels,
/// rate, frame count) and each ReadFrames() seeks to the requested frame and reads only that
/// window. Memory therefore stays at one window plus the ring, regardless of clip length - which is
/// what makes a ten-minute music bed affordable.
///
/// Every window is validated before it is published: a short read, a non-finite sample or one
/// outside [-1, 1] fails the read and leaves the caller's vector cleared, so a corrupt file can
/// never push garbage into the mixer.
class AudioFileStreamSource final : public IAudioStreamSource {
public:
    explicit AudioFileStreamSource(std::filesystem::path path);
    ~AudioFileStreamSource() override;

    AudioFileStreamSource(const AudioFileStreamSource&) = delete;
    AudioFileStreamSource& operator=(const AudioFileStreamSource&) = delete;

    /// Reads and validates the header and positions at frame 0. Returns false (logging the reason)
    /// for a missing file, a wrong asset kind, an unsupported payload version, or a truncated body.
    [[nodiscard]] bool Open();
    void Close() noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;

    [[nodiscard]] AudioStreamFormat GetFormat() const noexcept override;
    [[nodiscard]] std::size_t GetFrameCount() const noexcept override;
    [[nodiscard]] std::size_t ReadFrames(std::size_t requestedFrames,
                                            std::vector<float>& outFrames) override;
    [[nodiscard]] bool SeekToFrame(std::size_t frame) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace AE::Audio
