// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "thread_pool.h"

#include <array>
#include <chrono>
#include <deque>
#include <exception>
#include <limits>
#include <string>
#include <utility>

#include "engine_assert.h"
#include "logging_macros.h"
#include "spin_lock.h"
#include "thread_naming.h"
#include "thread_pool_internal.h"

namespace AE::Threading {

namespace {

constexpr std::size_t kInvalidWorkerIndex = std::numeric_limits<std::size_t>::max();
thread_local ThreadPool* t_currentThreadPool = nullptr;
thread_local std::size_t t_currentWorkerIndex = kInvalidWorkerIndex;

/// Vyukov bounded lock-free MPMC ring buffer with sequence numbers per cell.
/// Zero speculative reads: a thread only touches `cell.value` after winning an atomic ticket CAS.
template <typename T, std::size_t Capacity>
class MpmcBoundedRing final {
    static_assert((Capacity & (Capacity - 1U)) == 0U && Capacity >= 2U,
                  "Capacity must be a power of two");

public:
    MpmcBoundedRing() : m_cells(std::make_unique<Cell[]>(Capacity)) {
        for (std::size_t i = 0U; i < Capacity; ++i) {
            m_cells[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] bool TryPush(T&& value) {
        std::size_t pos = m_enqueuePos.load(std::memory_order_relaxed);
        while (true) {
            Cell& cell = m_cells[pos & kMask];
            const std::size_t seq = cell.sequence.load(std::memory_order_acquire);
            const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
            if (diff == 0) {
                if (m_enqueuePos.compare_exchange_weak(pos, pos + 1U,
                                                       std::memory_order_relaxed)) {
                    cell.value = std::move(value);
                    cell.sequence.store(pos + 1U, std::memory_order_release);
                    return true;
                }
            } else if (diff < 0) {
                return false;
            } else {
                pos = m_enqueuePos.load(std::memory_order_relaxed);
            }
        }
    }

    [[nodiscard]] bool TryPop(T& outValue) {
        std::size_t pos = m_dequeuePos.load(std::memory_order_relaxed);
        while (true) {
            Cell& cell = m_cells[pos & kMask];
            const std::size_t seq = cell.sequence.load(std::memory_order_acquire);
            const auto diff =
                static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1U);
            if (diff == 0) {
                if (m_dequeuePos.compare_exchange_weak(pos, pos + 1U,
                                                       std::memory_order_relaxed)) {
                    outValue = std::move(cell.value);
                    cell.value = T{};
                    cell.sequence.store(pos + Capacity, std::memory_order_release);
                    return true;
                }
            } else if (diff < 0) {
                return false;
            } else {
                pos = m_dequeuePos.load(std::memory_order_relaxed);
            }
        }
    }

private:
    static constexpr std::size_t kMask = Capacity - 1U;
    struct Cell final {
        alignas(64) std::atomic<std::size_t> sequence{0};
        T value{};
    };

    alignas(64) std::atomic<std::size_t> m_enqueuePos{0};
    alignas(64) std::atomic<std::size_t> m_dequeuePos{0};
    std::unique_ptr<Cell[]> m_cells;
};

/// Single-producer / multi-stealer Chase-Lev circular work-stealing deque of slot indices.
/// Every ring element is atomic, so losing thieves performing speculative loads never create data races.
template <std::size_t Capacity>
class ChaseLevIndexDeque final {
    static_assert((Capacity & (Capacity - 1U)) == 0U && Capacity >= 2U,
                  "Capacity must be a power of two");

public:
    ChaseLevIndexDeque() : m_ring(std::make_unique<std::atomic<std::size_t>[]>(Capacity)) {
        for (std::size_t i = 0U; i < Capacity; ++i) {
            m_ring[i].store(0U, std::memory_order_relaxed);
        }
    }

    /// Owner-thread only: pushes `slotIndex` to the bottom (LIFO end). Returns false when full.
    [[nodiscard]] bool TryPushBottom(std::size_t slotIndex) noexcept {
        const std::ptrdiff_t b = m_bottom.load(std::memory_order_relaxed);
        const std::ptrdiff_t t = m_top.load(std::memory_order_acquire);
        if (b - t >= static_cast<std::ptrdiff_t>(Capacity)) {
            return false;
        }
        m_ring[static_cast<std::size_t>(b) & kMask].store(slotIndex, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        m_bottom.store(b + 1, std::memory_order_relaxed);
        return true;
    }

    /// Owner-thread only: pops from the bottom (LIFO) for maximum cache locality.
    [[nodiscard]] bool TryPopBottom(std::size_t& outSlotIndex) noexcept {
        const std::ptrdiff_t b = m_bottom.load(std::memory_order_relaxed) - 1;
        m_bottom.store(b, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        std::ptrdiff_t t = m_top.load(std::memory_order_relaxed);
        if (t <= b) {
            const std::size_t item =
                m_ring[static_cast<std::size_t>(b) & kMask].load(std::memory_order_relaxed);
            if (t == b) {
                if (!m_top.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                                   std::memory_order_relaxed)) {
                    m_bottom.store(b + 1, std::memory_order_relaxed);
                    return false;
                }
                m_bottom.store(b + 1, std::memory_order_relaxed);
            }
            outSlotIndex = item;
            return true;
        }
        m_bottom.store(b + 1, std::memory_order_relaxed);
        return false;
    }

    /// Any thread: steals from the top (FIFO) end.
    [[nodiscard]] bool TrySteal(std::size_t& outSlotIndex) noexcept {
        while (true) {
            std::ptrdiff_t t = m_top.load(std::memory_order_acquire);
            std::atomic_thread_fence(std::memory_order_seq_cst);
            const std::ptrdiff_t b = m_bottom.load(std::memory_order_acquire);
            if (t < b) {
                const std::size_t item =
                    m_ring[static_cast<std::size_t>(t) & kMask].load(std::memory_order_relaxed);
                if (!m_top.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                                   std::memory_order_relaxed)) {
                    continue;
                }
                outSlotIndex = item;
                return true;
            }
            return false;
        }
    }

private:
    static constexpr std::size_t kMask = Capacity - 1U;
    alignas(64) std::atomic<std::ptrdiff_t> m_top{0};
    alignas(64) std::atomic<std::ptrdiff_t> m_bottom{0};
    std::unique_ptr<std::atomic<std::size_t>[]> m_ring;
};

} // namespace

namespace Detail {

IThreadPool* CurrentWorkerThreadPool() noexcept {
    return t_currentThreadPool;
}

} // namespace Detail

struct ThreadPool::WorkerState final {
    static constexpr std::size_t kLocalDequeCapacity = 512U;
    static constexpr std::size_t kInboxCapacity = 1024U;

    WorkerState() : localSlots(kLocalDequeCapacity) {
        for (std::size_t i = 0U; i < kLocalDequeCapacity; ++i) {
            const bool pushed = freeLocalSlots.TryPush(std::size_t{i});
            AE_ASSERT(pushed);
            static_cast<void>(pushed);
        }
    }

    void PushOverflow(QueuedJob job) {
        const std::lock_guard<SpinLock> lock(overflowLock);
        overflow.push_back(std::move(job));
        overflowApproxCount.store(overflow.size(), std::memory_order_release);
    }

    [[nodiscard]] bool TryPopOverflowBack(QueuedJob& outJob) {
        if (overflowApproxCount.load(std::memory_order_acquire) == 0U) {
            return false;
        }
        const std::lock_guard<SpinLock> lock(overflowLock);
        if (overflow.empty()) {
            overflowApproxCount.store(0U, std::memory_order_release);
            return false;
        }
        outJob = std::move(overflow.back());
        overflow.pop_back();
        overflowApproxCount.store(overflow.size(), std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool TryPopOverflowFront(QueuedJob& outJob) {
        if (overflowApproxCount.load(std::memory_order_acquire) == 0U) {
            return false;
        }
        const std::lock_guard<SpinLock> lock(overflowLock);
        if (overflow.empty()) {
            overflowApproxCount.store(0U, std::memory_order_release);
            return false;
        }
        outJob = std::move(overflow.front());
        overflow.pop_front();
        overflowApproxCount.store(overflow.size(), std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool TryPushLocal(QueuedJob&& job) {
        std::size_t slotIdx = 0U;
        if (!freeLocalSlots.TryPop(slotIdx)) {
            return false;
        }
        localSlots[slotIdx] = std::move(job);
        if (!localDeque.TryPushBottom(slotIdx)) {
            job = std::move(localSlots[slotIdx]);
            localSlots[slotIdx] = QueuedJob{};
            static_cast<void>(freeLocalSlots.TryPush(std::size_t{slotIdx}));
            return false;
        }
        return true;
    }

    [[nodiscard]] bool TryPopLocal(QueuedJob& outJob) {
        std::size_t slotIdx = 0U;
        if (!localDeque.TryPopBottom(slotIdx)) {
            return false;
        }
        outJob = std::move(localSlots[slotIdx]);
        localSlots[slotIdx] = QueuedJob{};
        const bool recycled = freeLocalSlots.TryPush(std::size_t{slotIdx});
        AE_ASSERT(recycled);
        static_cast<void>(recycled);
        return true;
    }

    [[nodiscard]] bool TryStealLocal(QueuedJob& outJob) {
        std::size_t slotIdx = 0U;
        if (!localDeque.TrySteal(slotIdx)) {
            return false;
        }
        outJob = std::move(localSlots[slotIdx]);
        localSlots[slotIdx] = QueuedJob{};
        const bool recycled = freeLocalSlots.TryPush(std::size_t{slotIdx});
        AE_ASSERT(recycled);
        static_cast<void>(recycled);
        return true;
    }

    void PushExternal(QueuedJob job) {
        if (!inbox.TryPush(std::move(job))) {
            PushOverflow(std::move(job));
        }
    }

    [[nodiscard]] bool TryPopExternal(QueuedJob& outJob, const bool stealFifo) {
        if (inbox.TryPop(outJob)) {
            return true;
        }
        return stealFifo ? TryPopOverflowFront(outJob) : TryPopOverflowBack(outJob);
    }

    ChaseLevIndexDeque<kLocalDequeCapacity> localDeque;
    MpmcBoundedRing<std::size_t, kLocalDequeCapacity> freeLocalSlots;
    std::vector<QueuedJob> localSlots;
    MpmcBoundedRing<QueuedJob, kInboxCapacity> inbox;

    SpinLock overflowLock;
    std::deque<QueuedJob> overflow;
    std::atomic<std::size_t> overflowApproxCount{0};
};

ThreadPool::ThreadPool(std::size_t workerCount) {
    std::size_t resolvedWorkerCount = workerCount;
    if (resolvedWorkerCount == 0U) {
        const unsigned int detected = std::thread::hardware_concurrency();
        resolvedWorkerCount =
            (detected > 1U) ? static_cast<std::size_t>(detected - 1U) : std::size_t{1U};
    }

    m_workersState.reserve(resolvedWorkerCount);
    for (std::size_t workerIndex = 0U; workerIndex < resolvedWorkerCount; ++workerIndex) {
        m_workersState.push_back(std::make_unique<WorkerState>());
    }
    m_workers.reserve(resolvedWorkerCount);
    for (std::size_t workerIndex = 0U; workerIndex < resolvedWorkerCount; ++workerIndex) {
        m_workers.emplace_back([this, workerIndex] { WorkerLoop(workerIndex); });
    }
}

ThreadPool::~ThreadPool() {
    {
        const std::lock_guard<std::mutex> lock(m_wakeMutex);
        m_stopRequested.store(true, std::memory_order_release);
        m_wakeCv.notify_all();
    }
    for (std::thread& worker : m_workers) {
        worker.join();
    }
}

void ThreadPool::Submit(Job job) {
    SubmitInternal(QueuedJob{std::move(job), nullptr});
}

void ThreadPool::Submit(Job job, JobCounter& counter) {
    counter.Increment();
    SubmitInternal(QueuedJob{std::move(job), &counter});
}

void ThreadPool::SubmitInternal(QueuedJob job) {
    const std::size_t workerCount = m_workersState.size();
    AE_ASSERT(workerCount > 0U);

    m_pendingJobCount.fetch_add(1U, std::memory_order_acq_rel);
    if (t_currentThreadPool == this && t_currentWorkerIndex < workerCount) {
        if (!m_workersState[t_currentWorkerIndex]->TryPushLocal(std::move(job))) {
            m_workersState[t_currentWorkerIndex]->PushExternal(std::move(job));
        }
    } else {
        const std::size_t targetQueue =
            m_nextSubmitIndex.fetch_add(1U, std::memory_order_relaxed) % workerCount;
        m_workersState[targetQueue]->PushExternal(std::move(job));
    }

    NotifyOneIdleWorker();
}

void ThreadPool::NotifyOneIdleWorker() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (m_sleepingWorkers.load(std::memory_order_relaxed) > 0U) {
        const std::lock_guard<std::mutex> wakeLock(m_wakeMutex);
        m_wakeCv.notify_one();
    }
}

bool ThreadPool::TryPopOrStealForWorker(const std::size_t workerIndex, QueuedJob& outJob) {
    WorkerState& own = *m_workersState[workerIndex];
    if (own.TryPopLocal(outJob)) {
        return true;
    }
    if (own.TryPopExternal(outJob, /*stealFifo=*/false)) {
        return true;
    }

    const std::size_t queueCount = m_workersState.size();
    for (std::size_t offset = 1U; offset < queueCount; ++offset) {
        const std::size_t victimIndex = (workerIndex + offset) % queueCount;
        WorkerState& victim = *m_workersState[victimIndex];
        if (victim.TryStealLocal(outJob) || victim.TryPopExternal(outJob, /*stealFifo=*/true)) {
            m_stolenJobCount.fetch_add(1U, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool ThreadPool::TryStealFromAnyWorker(const std::size_t startIndex, QueuedJob& outJob) {
    const std::size_t queueCount = m_workersState.size();
    for (std::size_t offset = 0U; offset < queueCount; ++offset) {
        const std::size_t victimIndex = (startIndex + offset) % queueCount;
        WorkerState& victim = *m_workersState[victimIndex];
        if (victim.TryStealLocal(outJob) || victim.TryPopExternal(outJob, /*stealFifo=*/true)) {
            m_stolenJobCount.fetch_add(1U, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool ThreadPool::TryHelpOneJob() {
    QueuedJob job;
    if (t_currentThreadPool == this && t_currentWorkerIndex < m_workersState.size()) {
        if (!TryPopOrStealForWorker(t_currentWorkerIndex, job)) {
            return false;
        }
    } else {
        const std::size_t startIndex =
            m_helpVictimCursor.fetch_add(1U, std::memory_order_relaxed) % m_workersState.size();
        if (!TryStealFromAnyWorker(startIndex, job)) {
            return false;
        }
    }
    RunJob(job);
    return true;
}

void ThreadPool::WorkerLoop(std::size_t workerIndex) {
    t_currentThreadPool = this;
    t_currentWorkerIndex = workerIndex;
    // Named from inside (the portable subset — macOS offers no cross-thread naming), so every
    // platform's profiler shows AEWorkerN instead of an anonymous stack.
    static_cast<void>(SetCurrentThreadName("AEWorker" + std::to_string(workerIndex)));

    while (true) {
        QueuedJob job;
        if (TryPopOrStealForWorker(workerIndex, job)) {
            RunJob(job);
            continue;
        }

        std::unique_lock<std::mutex> wakeLock(m_wakeMutex);
        m_sleepingWorkers.fetch_add(1U, std::memory_order_seq_cst);
        if (TryPopOrStealForWorker(workerIndex, job)) {
            m_sleepingWorkers.fetch_sub(1U, std::memory_order_relaxed);
            wakeLock.unlock();
            RunJob(job);
            continue;
        }
        if (m_stopRequested.load(std::memory_order_acquire) &&
            m_pendingJobCount.load(std::memory_order_acquire) == 0U) {
            m_sleepingWorkers.fetch_sub(1U, std::memory_order_relaxed);
            t_currentThreadPool = nullptr;
            t_currentWorkerIndex = kInvalidWorkerIndex;
            return;
        }
        m_wakeCv.wait_for(wakeLock, std::chrono::microseconds(250));
        m_sleepingWorkers.fetch_sub(1U, std::memory_order_relaxed);
    }
}

void ThreadPool::RunJob(QueuedJob& job) {
    m_activeWorkerCount.fetch_add(1U, std::memory_order_relaxed);

    // A job throwing must never escape RunJob(): letting it unwind through WorkerLoop()
    // would terminate this worker thread, permanently shrinking the pool. Catch, log, move on.
    try {
        job.function();
    } catch (const std::exception& exception) {
        AE_ERROR("ThreadPool: job threw an exception: {}", exception.what());
    } catch (...) {
        AE_ERROR("ThreadPool: job threw an unknown, non-std::exception value");
    }

    // Release everything the job captured BEFORE reporting completion. A job that captured
    // shared ownership - a shared_ptr whose deleter calls back into some system, say - would
    // otherwise keep that reference alive past the point where Wait() has already returned
    // and the waiter has torn its world down. The last reference would then drop here, on this
    // worker, and the deleter would run against a destroyed object.
    //
    // That is not hypothetical: ShaderManager hands out shared_ptr<ShaderSource> whose
    // deleter holds IRenderDevice*, and its destructor drains with Wait(). With the
    // release happening after the decrement, roughly one parallel test run in five aborted in
    // __cxa_pure_virtual - a virtual call on a render device that had already been destroyed.
    //
    // Clearing it here makes Wait() mean what every caller already assumes: once it returns,
    // no worker still holds anything belonging to those jobs.
    job.function = nullptr;

    m_activeWorkerCount.fetch_sub(1U, std::memory_order_relaxed);

    if (job.counter != nullptr) {
        job.counter->DecrementAndNotify();
    }
    const std::size_t previousPending = m_pendingJobCount.fetch_sub(1U, std::memory_order_acq_rel);
    if (previousPending == 1U && m_stopRequested.load(std::memory_order_acquire)) {
        const std::lock_guard<std::mutex> wakeLock(m_wakeMutex);
        m_wakeCv.notify_all();
    }
}

std::size_t ThreadPool::GetWorkerCount() const noexcept {
    return m_workers.size();
}

std::size_t ThreadPool::GetPendingJobCount() const noexcept {
    return m_pendingJobCount.load(std::memory_order_relaxed);
}

std::size_t ThreadPool::GetActiveWorkerCount() const noexcept {
    return m_activeWorkerCount.load(std::memory_order_relaxed);
}

std::uint64_t ThreadPool::GetStolenJobCount() const noexcept {
    return m_stolenJobCount.load(std::memory_order_relaxed);
}

bool ThreadPool::IsWorkerThread() const noexcept {
    return t_currentThreadPool == this;
}

} // namespace AE::Threading
