// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "audio_stream.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <system_error>
#include <limits>
#include <utility>
#include <vector>

#include "audio_asset.h"
#include "ae_file_envelope.h"
#include "logging_macros.h"
#include "binary_buffer.h"

namespace AE::Audio {

namespace {

/// Payload header of a `.aeaudio` asset: `uint32` schema version, `uint16` channels, `uint32`
/// sampleRate, `uint64` sampleCount, all little-endian, immediately followed by the samples.
constexpr std::size_t kAudioPayloadHeaderBytes =
    sizeof(std::uint32_t) + sizeof(std::uint16_t) + sizeof(std::uint32_t) + sizeof(std::uint64_t);

/// Little-endian `float` from four raw bytes. Built from bytes rather than memcpy'd so the reader is
/// correct on any host, not only on the little-endian targets the engine ships for today.
[[nodiscard]] float DecodeFloatLe(const std::byte* const bytes) noexcept {
    const auto byte = [bytes](const std::size_t index) {
        return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index]));
    };
    const std::uint32_t bits = byte(0U) | (byte(1U) << 8U) | (byte(2U) << 16U) | (byte(3U) << 24U);
    return std::bit_cast<float>(bits);
}

} // namespace

AudioStreamRingBuffer::AudioStreamRingBuffer(AudioStreamRingBuffer&& other) noexcept
    : m_samples(std::move(other.m_samples)),
      m_capacity(other.m_capacity),
      m_channels(other.m_channels),
      m_writeIndex(other.m_writeIndex.load(std::memory_order_relaxed)),
      m_readIndex(other.m_readIndex.load(std::memory_order_relaxed)) {
    other.m_capacity = 0U;
    other.m_channels = 0U;
    other.m_writeIndex.store(0U, std::memory_order_relaxed);
    other.m_readIndex.store(0U, std::memory_order_relaxed);
}

AudioStreamRingBuffer& AudioStreamRingBuffer::operator=(AudioStreamRingBuffer&& other) noexcept {
    if (this != &other) {
        m_samples = std::move(other.m_samples);
        m_capacity = other.m_capacity;
        m_channels = other.m_channels;
        m_writeIndex.store(other.m_writeIndex.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
        m_readIndex.store(other.m_readIndex.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        other.m_capacity = 0U;
        other.m_channels = 0U;
        other.m_writeIndex.store(0U, std::memory_order_relaxed);
        other.m_readIndex.store(0U, std::memory_order_relaxed);
    }
    return *this;
}

void AudioStreamRingBuffer::Configure(const std::size_t capacityFrames, const std::uint32_t channels) noexcept {
    m_capacity = 0U;
    m_channels = 0U;
    m_writeIndex.store(0U, std::memory_order_relaxed);
    m_readIndex.store(0U, std::memory_order_relaxed);
    if (capacityFrames == 0U || capacityFrames > kMaximumAudioStreamRingFrames || channels == 0U ||
        channels > kMaximumAudioStreamChannels) {
        m_samples.clear();
        m_samples.shrink_to_fit();
        return;
    }
    m_capacity = capacityFrames;
    m_channels = channels;
    m_samples.assign(capacityFrames * static_cast<std::size_t>(channels), 0.0F);
}

std::size_t AudioStreamRingBuffer::Write(const float* const interleavedFrames,
                                         const std::size_t frameCount) noexcept {
    if (!IsConfigured() || interleavedFrames == nullptr || frameCount == 0U) {
        return 0U;
    }
    const std::size_t written = m_writeIndex.load(std::memory_order_relaxed);
    const std::size_t read = m_readIndex.load(std::memory_order_acquire);
    const std::size_t freeFrames = m_capacity - (written - read);
    const std::size_t frames = std::min(frameCount, freeFrames);
    if (frames == 0U) {
        return 0U;
    }
    const std::size_t channels = static_cast<std::size_t>(m_channels);
    const std::size_t writePos = written % m_capacity;
    const std::size_t firstRun = std::min(frames, m_capacity - writePos);
    std::memcpy(m_samples.data() + writePos * channels, interleavedFrames, firstRun * channels * sizeof(float));
    if (frames > firstRun) {
        std::memcpy(m_samples.data(), interleavedFrames + firstRun * channels,
                    (frames - firstRun) * channels * sizeof(float));
    }
    m_writeIndex.store(written + frames, std::memory_order_release);
    return frames;
}

std::size_t AudioStreamRingBuffer::Read(float* const outInterleavedFrames, const std::size_t frameCount) noexcept {
    if (!IsConfigured() || outInterleavedFrames == nullptr || frameCount == 0U) {
        return 0U;
    }
    const std::size_t written = m_writeIndex.load(std::memory_order_acquire);
    const std::size_t read = m_readIndex.load(std::memory_order_relaxed);
    const std::size_t buffered = written - read;
    const std::size_t frames = std::min(frameCount, buffered);
    if (frames == 0U) {
        return 0U;
    }
    const std::size_t channels = static_cast<std::size_t>(m_channels);
    const std::size_t readPos = read % m_capacity;
    const std::size_t firstRun = std::min(frames, m_capacity - readPos);
    std::memcpy(outInterleavedFrames, m_samples.data() + readPos * channels, firstRun * channels * sizeof(float));
    if (frames > firstRun) {
        std::memcpy(outInterleavedFrames + firstRun * channels, m_samples.data(),
                    (frames - firstRun) * channels * sizeof(float));
    }
    m_readIndex.store(read + frames, std::memory_order_release);
    return frames;
}

bool AudioStreamRingBuffer::PeekFrame(const std::size_t offset, float* const outFrame) const noexcept {
    if (!IsConfigured() || outFrame == nullptr) {
        return false;
    }
    const std::size_t written = m_writeIndex.load(std::memory_order_acquire);
    const std::size_t read = m_readIndex.load(std::memory_order_relaxed);
    const std::size_t buffered = written - read;
    if (offset >= buffered) {
        return false;
    }
    const std::size_t channels = static_cast<std::size_t>(m_channels);
    const std::size_t index = (read + offset) % m_capacity;
    std::memcpy(outFrame, m_samples.data() + index * channels, channels * sizeof(float));
    return true;
}

void AudioStreamRingBuffer::Consume(const std::size_t frameCount) noexcept {
    if (!IsConfigured() || frameCount == 0U) {
        return;
    }
    const std::size_t written = m_writeIndex.load(std::memory_order_acquire);
    const std::size_t read = m_readIndex.load(std::memory_order_relaxed);
    const std::size_t buffered = written - read;
    const std::size_t frames = std::min(frameCount, buffered);
    m_readIndex.store(read + frames, std::memory_order_release);
}

void AudioStreamRingBuffer::Clear() noexcept {
    m_readIndex.store(0U, std::memory_order_relaxed);
    m_writeIndex.store(0U, std::memory_order_relaxed);
}

struct AudioFileStreamSource::Impl {
    std::filesystem::path path;
    std::ifstream file;
    AudioStreamFormat format{};
    std::size_t frameCount = 0U;
    std::size_t nextFrame = 0U;
    /// First payload byte of the first sample; every read seeks from here, so the file is never
    /// copied into memory.
    std::streamoff dataOffset = 0;
    std::vector<std::byte> scratch;
    bool open = false;
};

AudioFileStreamSource::AudioFileStreamSource(std::filesystem::path path)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->path = std::move(path);
}

AudioFileStreamSource::~AudioFileStreamSource() = default;

bool AudioFileStreamSource::Open() {
    Close();
    Impl& impl = *m_impl;
    impl.file.open(impl.path, std::ios::binary);
    if (!impl.file.is_open()) {
        AE_ERROR("AudioFileStreamSource: failed to open \"{}\" for streaming", impl.path.string());
        return false;
    }

    std::vector<std::byte> header(Asset::kAeFileEnvelopeHeaderBytes + kAudioPayloadHeaderBytes);
    impl.file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (static_cast<std::size_t>(impl.file.gcount()) != header.size()) {
        AE_ERROR("AudioFileStreamSource: \"{}\" is too short to hold an audio header", impl.path.string());
        Close();
        return false;
    }

    // The four magic bytes are checked here rather than by ReadUint32LeFromBuffer, which would
    // happily read them as the version field and shift every field after it by four bytes.
    constexpr std::array<char, 4> kMagic{'A', 'E', '\0', '\0'};
    if (std::memcmp(header.data(), kMagic.data(), kMagic.size()) != 0) {
        AE_ERROR("AudioFileStreamSource: \"{}\" is not a .aee file", impl.path.string());
        Close();
        return false;
    }

    std::size_t offset = kMagic.size();
    std::uint32_t envelopeVersion = 0U;
    std::uint32_t assetType = 0U;
    std::uint32_t compressionMethod = 0U;
    std::uint64_t payloadLength = 0U;
    if (!Utilities::ReadUint32LeFromBuffer(header, offset, envelopeVersion) ||
        !Utilities::ReadUint32LeFromBuffer(header, offset, assetType) ||
        !Utilities::ReadUint32LeFromBuffer(header, offset, compressionMethod) ||
        !Utilities::ReadUint64LeFromBuffer(header, offset, payloadLength) ||
        envelopeVersion != 1U || static_cast<std::uint32_t>(Asset::AssetKind::Audio) != assetType ||
        compressionMethod != 0U) {
        AE_ERROR("AudioFileStreamSource: \"{}\" is not an uncompressed audio asset", impl.path.string());
        Close();
        return false;
    }
    std::uint32_t version = 0U;
    std::uint16_t channels = 0U;
    std::uint32_t sampleRate = 0U;
    std::uint64_t sampleCount = 0U;
    if (!Utilities::ReadUint32LeFromBuffer(header, offset, version) ||
        !Utilities::ReadUint16LeFromBuffer(header, offset, channels) ||
        !Utilities::ReadUint32LeFromBuffer(header, offset, sampleRate) ||
        !Utilities::ReadUint64LeFromBuffer(header, offset, sampleCount) ||
        version != Asset::kAudioAssetPayloadVersion || sampleCount == 0U) {
        AE_ERROR("AudioFileStreamSource: \"{}\" has an unsupported or empty audio payload", impl.path.string());
        Close();
        return false;
    }

    const AudioStreamFormat format{sampleRate, static_cast<std::uint32_t>(channels)};
    const std::uint64_t expectedPayload = static_cast<std::uint64_t>(kAudioPayloadHeaderBytes) +
                                          sampleCount * sizeof(float);
    if (!IsAudioStreamSourceFormatValid(format) || sampleCount % format.channels != 0U ||
        sampleCount > std::numeric_limits<std::size_t>::max() || payloadLength != expectedPayload) {
        AE_ERROR("AudioFileStreamSource: \"{}\" declares an unusable format or a truncated body",
                  impl.path.string());
        Close();
        return false;
    }

    // The declared length has to match the bytes actually on disk, or every later window would be
    // a short read discovered one frame block late - and a half-present file must not look playable.
    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(impl.path, sizeError);
    const std::uint64_t declaredSize = static_cast<std::uint64_t>(offset) + sampleCount * sizeof(float);
    if (sizeError || static_cast<std::uint64_t>(fileSize) != declaredSize) {
        AE_ERROR("AudioFileStreamSource: \"{}\" declares {} bytes but the file does not hold them",
                  impl.path.string(), declaredSize);
        Close();
        return false;
    }

    impl.format = format;
    impl.frameCount = static_cast<std::size_t>(sampleCount) / static_cast<std::size_t>(format.channels);
    impl.nextFrame = 0U;
    impl.dataOffset = static_cast<std::streamoff>(offset);
    impl.open = true;
    return true;
}

void AudioFileStreamSource::Close() noexcept {
    Impl& impl = *m_impl;
    if (impl.file.is_open()) {
        impl.file.close();
    }
    impl.open = false;
    impl.frameCount = 0U;
    impl.nextFrame = 0U;
    impl.dataOffset = 0;
    impl.format = AudioStreamFormat{};
}

bool AudioFileStreamSource::IsOpen() const noexcept {
    return m_impl->open;
}

AudioStreamFormat AudioFileStreamSource::GetFormat() const noexcept {
    return m_impl->format;
}

std::size_t AudioFileStreamSource::GetFrameCount() const noexcept {
    return m_impl->frameCount;
}

std::size_t AudioFileStreamSource::ReadFrames(const std::size_t requestedFrames,
                                                     std::vector<float>& outFrames) {
    outFrames.clear();
    Impl& impl = *m_impl;
    if (!impl.open || requestedFrames == 0U || impl.nextFrame >= impl.frameCount) {
        return 0U;
    }

    const std::size_t channels = static_cast<std::size_t>(impl.format.channels);
    const std::size_t frames = std::min(requestedFrames, impl.frameCount - impl.nextFrame);
    const std::size_t samples = frames * channels;
    // One seek per window: the file stays on disk and only this window is ever resident.
    const std::streamoff sampleOffset =
        impl.dataOffset + static_cast<std::streamoff>(impl.nextFrame * channels * sizeof(float));
    impl.scratch.resize(samples * sizeof(float));
    impl.file.clear();
    impl.file.seekg(sampleOffset, std::ios::beg);
    if (!impl.file) {
        AE_ERROR("AudioFileStreamSource: \"{}\" could not seek to frame {}", impl.path.string(),
                  impl.nextFrame);
        return 0U;
    }
    impl.file.read(reinterpret_cast<char*>(impl.scratch.data()),
                   static_cast<std::streamsize>(impl.scratch.size()));
    if (static_cast<std::size_t>(impl.file.gcount()) != impl.scratch.size()) {
        AE_ERROR("AudioFileStreamSource: \"{}\" ended inside a sample window at frame {}", impl.path.string(),
                  impl.nextFrame);
        return 0U;
    }

    outFrames.resize(samples);
    for (std::size_t index = 0U; index < samples; ++index) {
        const float sample = DecodeFloatLe(impl.scratch.data() + index * sizeof(float));
        if (!std::isfinite(sample) || sample < -1.0F || sample > 1.0F) {
            // A corrupt payload must not reach the mixer; the caller sees end of stream.
            AE_ERROR("AudioFileStreamSource: \"{}\" holds a non-finite or out-of-range sample", impl.path.string());
            outFrames.clear();
            return 0U;
        }
        outFrames[index] = sample;
    }
    impl.nextFrame += frames;
    return frames;
}

bool AudioFileStreamSource::SeekToFrame(const std::size_t frame) {
    if (!m_impl->open || frame > m_impl->frameCount) {
        return false;
    }
    m_impl->nextFrame = frame;
    return true;
}

} // namespace AE::Audio
