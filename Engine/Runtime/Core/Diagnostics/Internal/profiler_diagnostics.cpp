// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "profiler_diagnostics.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace AE::Core {
namespace {

constexpr std::size_t kMaximumThreadSlots = 64U;
constexpr std::size_t kSpanRingCapacity = 256U;
constexpr std::size_t kCounterRingCapacity = 128U;
constexpr std::size_t kInvalidRingSlot = std::numeric_limits<std::size_t>::max();

std::atomic<std::uint64_t> g_nextCaptureInstanceId{1U};
std::atomic<std::uint64_t> g_nextWriterThreadTag{1U};

[[nodiscard]] std::uint64_t LocalWriterThreadTag() noexcept {
    thread_local const std::uint64_t tag =
        g_nextWriterThreadTag.fetch_add(1U, std::memory_order_relaxed);
    return tag;
}

[[nodiscard]] bool IsValidCategory(DiagnosticCategory category) noexcept {
    return static_cast<std::uint8_t>(category) <
           static_cast<std::uint8_t>(DiagnosticCategory::Count);
}

[[nodiscard]] bool IsValidLimits(const DiagnosticCaptureLimits& limits) noexcept {
    return limits.maximumSpans > 0U &&
           limits.maximumSpans <= DiagnosticCaptureLimits::kMaximumSpans &&
           limits.maximumCounters > 0U &&
           limits.maximumCounters <= DiagnosticCaptureLimits::kMaximumCounters &&
           limits.maximumBreadcrumbs > 0U &&
           limits.maximumBreadcrumbs <= DiagnosticCaptureLimits::kMaximumBreadcrumbs;
}

[[nodiscard]] DiagnosticCaptureResult MakeResult(DiagnosticCaptureCode code,
                                                 const char* message) {
    return DiagnosticCaptureResult{code, message};
}

struct FastSpanEntry final {
    std::array<char, ProfilerCapture::kMaximumNameBytes> name{};
    std::uint64_t sessionEpoch = 0U;
    std::uint64_t beginNs = 0U;
    std::uint64_t endNs = 0U;
    std::uint64_t threadId = 0U;
    std::uint64_t frameNumber = 0U;
    DiagnosticCategory category = DiagnosticCategory::Cpu;
    std::uint8_t nameLength = 0U;
};

struct FastCounterEntry final {
    std::array<char, ProfilerCapture::kMaximumNameBytes> name{};
    std::uint64_t sessionEpoch = 0U;
    std::uint64_t timestampNs = 0U;
    double value = 0.0;
    std::uint64_t threadId = 0U;
    std::uint64_t frameNumber = 0U;
    DiagnosticCategory category = DiagnosticCategory::Cpu;
    std::uint8_t nameLength = 0U;
};

struct ThreadRing final {
    alignas(64) std::atomic<std::size_t> spanWrite{0U};
    alignas(64) std::atomic<std::size_t> spanRead{0U};
    std::array<FastSpanEntry, kSpanRingCapacity> spans{};

    alignas(64) std::atomic<std::size_t> counterWrite{0U};
    alignas(64) std::atomic<std::size_t> counterRead{0U};
    std::array<FastCounterEntry, kCounterRingCapacity> counters{};
};

struct ThreadSlot final {
    std::atomic<std::uint64_t> ownerTag{0U};
    std::atomic<ThreadRing*> ring{nullptr};
};

} // namespace

struct ProfilerCapture::ThreadRingBank final {
    std::array<ThreadSlot, kMaximumThreadSlots> slots{};
    std::atomic<std::size_t> droppedSpans{0U};
    std::atomic<std::size_t> droppedCounters{0U};
    mutable std::atomic_flag snapshotBusy = ATOMIC_FLAG_INIT;
    std::atomic<bool> hasFastSnapshot{false};
    DiagnosticRuntimeSnapshot fastSnapshot{};
    std::atomic<std::uint64_t> fastSnapshotEpoch{0U};

    ~ThreadRingBank() {
        for (ThreadSlot& slot : slots) {
            delete slot.ring.load(std::memory_order_acquire);
        }
    }

    [[nodiscard]] ThreadRing* ResolveRingForCurrentThread(const std::uint64_t captureId) noexcept {
        struct TlsCacheEntry final {
            std::uint64_t captureId = 0U;
            ThreadRing* ring = nullptr;
            bool saturated = false;
        };
        thread_local std::array<TlsCacheEntry, 4> tlsCache{};
        thread_local std::size_t tlsClock = 0U;

        for (const TlsCacheEntry& entry : tlsCache) {
            if (entry.captureId == captureId) {
                return entry.saturated ? nullptr : entry.ring;
            }
        }

        const std::uint64_t myTag = LocalWriterThreadTag();
        ThreadRing* resolved = nullptr;
        for (std::size_t i = 0U; i < kMaximumThreadSlots; ++i) {
            const std::uint64_t owner = slots[i].ownerTag.load(std::memory_order_acquire);
            if (owner == myTag) {
                resolved = slots[i].ring.load(std::memory_order_acquire);
                break;
            }
        }
        if (resolved == nullptr) {
            for (std::size_t i = 0U; i < kMaximumThreadSlots; ++i) {
                std::uint64_t expectedZero = 0U;
                if (slots[i].ownerTag.compare_exchange_strong(expectedZero, myTag,
                                                              std::memory_order_acq_rel)) {
                    auto* const allocated = new ThreadRing();
                    slots[i].ring.store(allocated, std::memory_order_release);
                    resolved = allocated;
                    break;
                }
            }
        }

        TlsCacheEntry& cacheSlot = tlsCache[tlsClock++ % tlsCache.size()];
        cacheSlot.captureId = captureId;
        cacheSlot.ring = resolved;
        cacheSlot.saturated = (resolved == nullptr);
        return resolved;
    }
};

namespace {
std::atomic<ProfilerCapture*> g_globalCapture{nullptr};
} // namespace

void ProfilerCapture::SetGlobalCapture(ProfilerCapture* const capture) noexcept {
    g_globalCapture.store(capture, std::memory_order_release);
}

ProfilerCapture* ProfilerCapture::GetGlobalCapture() noexcept {
    return g_globalCapture.load(std::memory_order_acquire);
}

ProfilerCapture::ProfilerCapture()
    : m_instanceId(g_nextCaptureInstanceId.fetch_add(1U, std::memory_order_relaxed)),
      m_ringBank(std::make_unique<ThreadRingBank>()) {}

ProfilerCapture::~ProfilerCapture() {
    ProfilerCapture* expected = this;
    static_cast<void>(g_globalCapture.compare_exchange_strong(expected, nullptr,
                                                              std::memory_order_acq_rel));
    m_activeAtomic.store(false, std::memory_order_release);
}

void ProfilerCapture::ResetThreadRingsLocked() {
    if (!m_ringBank) {
        return;
    }
    const std::uint64_t newEpoch = m_sessionEpoch.fetch_add(1U, std::memory_order_acq_rel) + 1U;
    static_cast<void>(newEpoch);
    m_ringBank->droppedSpans.store(0U, std::memory_order_relaxed);
    m_ringBank->droppedCounters.store(0U, std::memory_order_relaxed);
    m_ringBank->hasFastSnapshot.store(false, std::memory_order_relaxed);
    for (ThreadSlot& slot : m_ringBank->slots) {
        ThreadRing* const ring = slot.ring.load(std::memory_order_acquire);
        if (ring == nullptr) {
            continue;
        }
        ring->spanRead.store(ring->spanWrite.load(std::memory_order_acquire),
                             std::memory_order_release);
        ring->counterRead.store(ring->counterWrite.load(std::memory_order_acquire),
                                std::memory_order_release);
    }
}

void ProfilerCapture::DrainThreadRingsLocked() const {
    if (!m_ringBank) {
        return;
    }
    const std::uint64_t currentEpoch = m_sessionEpoch.load(std::memory_order_acquire);
    for (const ThreadSlot& slot : m_ringBank->slots) {
        ThreadRing* const ring = slot.ring.load(std::memory_order_acquire);
        if (ring == nullptr) {
            continue;
        }
        std::size_t sRead = ring->spanRead.load(std::memory_order_relaxed);
        const std::size_t sWrite = ring->spanWrite.load(std::memory_order_acquire);
        while (sRead != sWrite) {
            const FastSpanEntry& src = ring->spans[sRead & (kSpanRingCapacity - 1U)];
            if (src.sessionEpoch == currentEpoch) {
                if (m_bundle.spans.size() >= m_limits.maximumSpans) {
                    ++m_bundle.droppedSpanCount;
                } else {
                    m_bundle.spans.push_back(DiagnosticSpan{
                        src.category,
                        std::string(src.name.data(), src.nameLength),
                        src.beginNs,
                        src.endNs,
                        src.threadId,
                        src.frameNumber,
                    });
                }
            }
            ++sRead;
        }
        ring->spanRead.store(sRead, std::memory_order_release);

        std::size_t cRead = ring->counterRead.load(std::memory_order_relaxed);
        const std::size_t cWrite = ring->counterWrite.load(std::memory_order_acquire);
        while (cRead != cWrite) {
            const FastCounterEntry& src = ring->counters[cRead & (kCounterRingCapacity - 1U)];
            if (src.sessionEpoch == currentEpoch) {
                if (m_bundle.counters.size() >= m_limits.maximumCounters) {
                    ++m_bundle.droppedCounterCount;
                } else {
                    m_bundle.counters.push_back(DiagnosticCounter{
                        src.category,
                        std::string(src.name.data(), src.nameLength),
                        src.timestampNs,
                        src.value,
                        src.threadId,
                        src.frameNumber,
                    });
                }
            }
            ++cRead;
        }
        ring->counterRead.store(cRead, std::memory_order_release);
    }

    m_bundle.droppedSpanCount +=
        m_ringBank->droppedSpans.exchange(0U, std::memory_order_relaxed);
    m_bundle.droppedCounterCount +=
        m_ringBank->droppedCounters.exchange(0U, std::memory_order_relaxed);
    while (m_ringBank->snapshotBusy.test_and_set(std::memory_order_acquire)) {
    }
    if (m_ringBank->hasFastSnapshot.load(std::memory_order_relaxed) &&
        m_ringBank->fastSnapshotEpoch.load(std::memory_order_relaxed) == currentEpoch) {
        m_bundle.runtimeSnapshot = m_ringBank->fastSnapshot;
    }
    m_ringBank->snapshotBusy.clear(std::memory_order_release);
}

DiagnosticCaptureResult ProfilerCapture::Begin(
    std::string_view sessionId, std::uint64_t beginTimestampNanoseconds,
    DiagnosticCaptureLimits limits) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_active) {
        return MakeResult(DiagnosticCaptureCode::AlreadyActive,
                          "diagnostic capture session is already active");
    }
    if (sessionId.empty() || sessionId.size() > kMaximumSessionIdBytes) {
        return MakeResult(DiagnosticCaptureCode::InvalidSession,
                          "diagnostic capture session identifier is empty or too long");
    }
    if (!IsValidLimits(limits)) {
        return MakeResult(DiagnosticCaptureCode::InvalidLimits,
                          "diagnostic capture limits are outside bounded capacity");
    }

    m_activeAtomic.store(false, std::memory_order_release);
    ResetThreadRingsLocked();

    m_limits = limits;
    m_bundle = DiagnosticCaptureBundle{};
    m_bundle.sessionId = sessionId;
    m_bundle.beginTimestampNanoseconds = beginTimestampNanoseconds;
    m_nextBreadcrumbSequence = 0U;
    m_active = true;
    m_activeAtomic.store(true, std::memory_order_release);
    return MakeResult(DiagnosticCaptureCode::Accepted, "accepted");
}

DiagnosticCaptureResult ProfilerCapture::RecordSpan(
    DiagnosticCategory category, std::string_view name, std::uint64_t beginTimestampNanoseconds,
    std::uint64_t endTimestampNanoseconds, std::uint64_t threadId, std::uint64_t frameNumber) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) {
        return MakeResult(DiagnosticCaptureCode::NotActive,
                          "diagnostic capture session is not active");
    }
    if (!IsValidCategory(category)) {
        return MakeResult(DiagnosticCaptureCode::InvalidCategory,
                          "diagnostic span category is invalid");
    }
    if (name.empty() || name.size() > kMaximumNameBytes) {
        return MakeResult(DiagnosticCaptureCode::InvalidName,
                          "diagnostic span name is empty or too long");
    }
    if (endTimestampNanoseconds < beginTimestampNanoseconds) {
        return MakeResult(DiagnosticCaptureCode::InvalidTimestamp,
                          "diagnostic span end precedes its begin timestamp");
    }
    DrainThreadRingsLocked();
    if (m_bundle.spans.size() >= m_limits.maximumSpans) {
        ++m_bundle.droppedSpanCount;
        return MakeResult(DiagnosticCaptureCode::CapacityExceeded,
                          "diagnostic span capacity exceeded; event was dropped");
    }

    m_bundle.spans.push_back(DiagnosticSpan{category, std::string(name),
                                            beginTimestampNanoseconds,
                                            endTimestampNanoseconds, threadId, frameNumber});
    return MakeResult(DiagnosticCaptureCode::Accepted, "accepted");
}

DiagnosticCaptureResult ProfilerCapture::RecordCounter(
    DiagnosticCategory category, std::string_view name, std::uint64_t timestampNanoseconds,
    double value, std::uint64_t threadId, std::uint64_t frameNumber) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) {
        return MakeResult(DiagnosticCaptureCode::NotActive,
                          "diagnostic capture session is not active");
    }
    if (!IsValidCategory(category)) {
        return MakeResult(DiagnosticCaptureCode::InvalidCategory,
                          "diagnostic counter category is invalid");
    }
    if (name.empty() || name.size() > kMaximumNameBytes) {
        return MakeResult(DiagnosticCaptureCode::InvalidName,
                          "diagnostic counter name is empty or too long");
    }
    if (!std::isfinite(value)) {
        return MakeResult(DiagnosticCaptureCode::InvalidValue,
                          "diagnostic counter value must be finite");
    }
    DrainThreadRingsLocked();
    if (m_bundle.counters.size() >= m_limits.maximumCounters) {
        ++m_bundle.droppedCounterCount;
        return MakeResult(DiagnosticCaptureCode::CapacityExceeded,
                          "diagnostic counter capacity exceeded; event was dropped");
    }

    m_bundle.counters.push_back(DiagnosticCounter{category, std::string(name),
                                                  timestampNanoseconds, value, threadId,
                                                  frameNumber});
    return MakeResult(DiagnosticCaptureCode::Accepted, "accepted");
}

void ProfilerCapture::EmitSpanFast(
    const DiagnosticCategory category, const std::string_view name,
    const std::uint64_t beginTimestampNanoseconds, const std::uint64_t endTimestampNanoseconds,
    const std::uint64_t threadId, const std::uint64_t frameNumber) noexcept {
    if (!m_activeAtomic.load(std::memory_order_acquire) || !m_ringBank) {
        return;
    }
    if (!IsValidCategory(category) || name.empty() || name.size() > kMaximumNameBytes ||
        endTimestampNanoseconds < beginTimestampNanoseconds) {
        return;
    }
    ThreadRing* const ring = m_ringBank->ResolveRingForCurrentThread(m_instanceId);
    if (ring == nullptr) {
        m_ringBank->droppedSpans.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
    const std::size_t writeIdx = ring->spanWrite.load(std::memory_order_relaxed);
    const std::size_t readIdx = ring->spanRead.load(std::memory_order_acquire);
    if (writeIdx - readIdx >= kSpanRingCapacity) {
        m_ringBank->droppedSpans.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
    FastSpanEntry& dst = ring->spans[writeIdx & (kSpanRingCapacity - 1U)];
    dst.sessionEpoch = m_sessionEpoch.load(std::memory_order_acquire);
    dst.category = category;
    dst.nameLength = static_cast<std::uint8_t>(name.size());
    std::memcpy(dst.name.data(), name.data(), dst.nameLength);
    dst.beginNs = beginTimestampNanoseconds;
    dst.endNs = endTimestampNanoseconds;
    dst.threadId = threadId;
    dst.frameNumber = frameNumber;
    ring->spanWrite.store(writeIdx + 1U, std::memory_order_release);
}

void ProfilerCapture::EmitCounterFast(
    const DiagnosticCategory category, const std::string_view name,
    const std::uint64_t timestampNanoseconds, const double value, const std::uint64_t threadId,
    const std::uint64_t frameNumber) noexcept {
    if (!m_activeAtomic.load(std::memory_order_acquire) || !m_ringBank) {
        return;
    }
    if (!IsValidCategory(category) || name.empty() || name.size() > kMaximumNameBytes ||
        !std::isfinite(value)) {
        return;
    }
    ThreadRing* const ring = m_ringBank->ResolveRingForCurrentThread(m_instanceId);
    if (ring == nullptr) {
        m_ringBank->droppedCounters.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
    const std::size_t writeIdx = ring->counterWrite.load(std::memory_order_relaxed);
    const std::size_t readIdx = ring->counterRead.load(std::memory_order_acquire);
    if (writeIdx - readIdx >= kCounterRingCapacity) {
        m_ringBank->droppedCounters.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
    FastCounterEntry& dst = ring->counters[writeIdx & (kCounterRingCapacity - 1U)];
    dst.sessionEpoch = m_sessionEpoch.load(std::memory_order_acquire);
    dst.category = category;
    dst.nameLength = static_cast<std::uint8_t>(name.size());
    std::memcpy(dst.name.data(), name.data(), dst.nameLength);
    dst.timestampNs = timestampNanoseconds;
    dst.value = value;
    dst.threadId = threadId;
    dst.frameNumber = frameNumber;
    ring->counterWrite.store(writeIdx + 1U, std::memory_order_release);
}

DiagnosticCaptureResult ProfilerCapture::RecordBreadcrumb(
    DiagnosticCategory category, std::string_view message, std::uint64_t timestampNanoseconds,
    std::uint64_t threadId, std::uint64_t frameNumber) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) {
        return MakeResult(DiagnosticCaptureCode::NotActive,
                          "diagnostic capture session is not active");
    }
    if (!IsValidCategory(category)) {
        return MakeResult(DiagnosticCaptureCode::InvalidCategory,
                          "diagnostic breadcrumb category is invalid");
    }
    if (message.empty() || message.size() > kMaximumMessageBytes) {
        return MakeResult(DiagnosticCaptureCode::InvalidMessage,
                          "diagnostic breadcrumb message is empty or too long");
    }
    if (m_bundle.breadcrumbs.size() >= m_limits.maximumBreadcrumbs) {
        ++m_bundle.droppedBreadcrumbCount;
        return MakeResult(DiagnosticCaptureCode::CapacityExceeded,
                          "diagnostic breadcrumb capacity exceeded; event was dropped");
    }

    m_bundle.breadcrumbs.push_back(DiagnosticBreadcrumb{
        m_nextBreadcrumbSequence++, category, std::string(message), timestampNanoseconds,
        threadId, frameNumber});
    return MakeResult(DiagnosticCaptureCode::Accepted, "accepted");
}

DiagnosticCaptureResult ProfilerCapture::SetRuntimeSnapshot(
    DiagnosticRuntimeSnapshot snapshot) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) {
        return MakeResult(DiagnosticCaptureCode::NotActive,
                          "diagnostic capture session is not active");
    }
    m_bundle.runtimeSnapshot = snapshot;
    if (m_ringBank) {
        m_ringBank->hasFastSnapshot.store(false, std::memory_order_relaxed);
    }
    return MakeResult(DiagnosticCaptureCode::Accepted, "accepted");
}

void ProfilerCapture::SetRuntimeSnapshotFast(
    const DiagnosticRuntimeSnapshot& snapshot) noexcept {
    if (!m_activeAtomic.load(std::memory_order_acquire) || !m_ringBank) {
        return;
    }
    const std::uint64_t epoch = m_sessionEpoch.load(std::memory_order_acquire);
    while (m_ringBank->snapshotBusy.test_and_set(std::memory_order_acquire)) {
    }
    m_ringBank->fastSnapshotEpoch.store(epoch, std::memory_order_relaxed);
    m_ringBank->fastSnapshot = snapshot;
    m_ringBank->hasFastSnapshot.store(true, std::memory_order_relaxed);
    m_ringBank->snapshotBusy.clear(std::memory_order_release);
}

DiagnosticCaptureStopResult ProfilerCapture::End(
    std::uint64_t endTimestampNanoseconds) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_active) {
        return DiagnosticCaptureStopResult{DiagnosticCaptureCode::NotActive, {},
                                             "diagnostic capture session is not active"};
    }
    if (endTimestampNanoseconds < m_bundle.beginTimestampNanoseconds) {
        return DiagnosticCaptureStopResult{DiagnosticCaptureCode::InvalidTimestamp, {},
                                             "diagnostic capture end precedes begin timestamp"};
    }

    m_activeAtomic.store(false, std::memory_order_release);
    DrainThreadRingsLocked();
    m_bundle.endTimestampNanoseconds = endTimestampNanoseconds;
    DiagnosticCaptureBundle completedBundle = std::move(m_bundle);
    m_bundle = DiagnosticCaptureBundle{};
    m_active = false;
    m_nextBreadcrumbSequence = 0U;
    return DiagnosticCaptureStopResult{DiagnosticCaptureCode::Accepted,
                                         std::move(completedBundle), "accepted"};
}

DiagnosticCaptureBundle ProfilerCapture::Snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    DrainThreadRingsLocked();
    return m_bundle;
}

} // namespace AE::Core
