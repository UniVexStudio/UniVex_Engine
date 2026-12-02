// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "i_thread_pool.h"

namespace AE::Threading {

/// ThreadPool is the concrete, engine-standard implementation of IThreadPool: a fixed-size pool of
/// worker threads with per-worker lock-free Chase-Lev work-stealing deques (LIFO owner pushes/pops
/// for L1 cache locality on nested jobs), lock-free bounded MPMC submission inboxes (with spinlock
/// overflow fallback), and work-helping support via TryHelpOneJob().
/// Thread-safety: thread-safe. Every public method may be called concurrently from any thread,
/// including from inside a currently-running job.
class ThreadPool final : public IThreadPool {
public:
    /// Spawns `workerCount` worker threads immediately. `0` (the default) means "auto":
    /// `max(1, hardware_concurrency() - 1)`, reserving one core for the calling/main thread.
    explicit ThreadPool(std::size_t workerCount = 0);

    /// Requests every worker to stop, then joins them all after draining queued and child work.
    ~ThreadPool() override;

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void Submit(Job job) override;
    void Submit(Job job, JobCounter& counter) override;

    [[nodiscard]] std::size_t GetWorkerCount() const noexcept override;
    [[nodiscard]] std::size_t GetPendingJobCount() const noexcept override;
    [[nodiscard]] std::size_t GetActiveWorkerCount() const noexcept override;
    [[nodiscard]] std::uint64_t GetStolenJobCount() const noexcept override;
    [[nodiscard]] bool IsWorkerThread() const noexcept override;
    [[nodiscard]] bool TryHelpOneJob() override;

private:
    struct WorkerState;
    struct QueuedJob {
        Job function;
        JobCounter* counter = nullptr;
    };

    void SubmitInternal(QueuedJob job);
    void WorkerLoop(std::size_t workerIndex);
    void RunJob(QueuedJob& job);
    [[nodiscard]] bool TryPopOrStealForWorker(std::size_t workerIndex, QueuedJob& outJob);
    [[nodiscard]] bool TryStealFromAnyWorker(std::size_t startIndex, QueuedJob& outJob);
    void NotifyOneIdleWorker();

    std::vector<std::unique_ptr<WorkerState>> m_workersState;
    std::vector<std::thread> m_workers;

    std::mutex m_wakeMutex;
    std::condition_variable m_wakeCv;
    std::atomic<bool> m_stopRequested{false};
    std::atomic<std::size_t> m_sleepingWorkers{0};

    std::atomic<std::size_t> m_nextSubmitIndex{0};
    std::atomic<std::size_t> m_helpVictimCursor{0};
    std::atomic<std::uint64_t> m_stolenJobCount{0};
    std::atomic<std::size_t> m_pendingJobCount{0};
    std::atomic<std::size_t> m_activeWorkerCount{0};
};

} // namespace AE::Threading
