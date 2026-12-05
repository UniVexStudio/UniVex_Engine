// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "job_counter.h"

#include <chrono>

#include "engine_assert.h"
#include "i_thread_pool.h"
#include "thread_pool_internal.h"

namespace AE::Threading {

void JobCounter::Increment() {
    const std::lock_guard<std::mutex> lock(m_mutex);
    ++m_pendingCount;
}

void JobCounter::DecrementAndNotify() {
    const std::lock_guard<std::mutex> lock(m_mutex);
    AE_ASSERT(m_pendingCount > 0);
    if (m_pendingCount <= 0) {
        AE_ERROR("JobCounter: DecrementAndNotify called more times than Increment "
                 "(double-decrement bug) — ignoring to avoid a permanent Wait() hang");
    } else {
        --m_pendingCount;
    }
    // notify_all() must happen while still holding m_mutex, not after releasing it: the moment
    // the count reaches zero, a blocked Wait() is free to return (its own std::condition_variable
    // predicate check reacquires m_mutex, sees zero, and returns without needing to have been
    // woken by this exact call) as soon as this lock is released - and the caller that owns this
    // JobCounter (e.g. a stack-allocated one, or one embedded in a JobGraph about to be
    // destroyed) is then free to destroy it. If notify_all() were called after unlocking, that
    // destruction could tear down m_condVar concurrently with this thread still calling
    // notify_all() on it - a real, observed (via ThreadSanitizer, under JobGraph's own stress
    // test) destroyed-object race. Notifying under the lock closes that window: Wait() cannot
    // resume past its own lock acquisition until this function has both updated the count AND
    // notified, i.e. until this function is about to return with nothing left to touch on `this`.
    m_condVar.notify_all();
}

void JobCounter::Wait() {
    if (IThreadPool* const workerPool = Detail::CurrentWorkerThreadPool(); workerPool != nullptr) {
        WaitAndHelp(*workerPool);
        return;
    }
    std::unique_lock<std::mutex> lock(m_mutex);
    m_condVar.wait(lock, [this] { return m_pendingCount == 0; });
}

void JobCounter::WaitAndHelp(IThreadPool& helpingPool) {
    while (true) {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_pendingCount == 0) {
                return;
            }
        }
        if (helpingPool.TryHelpOneJob()) {
            continue;
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_pendingCount == 0) {
            return;
        }
        m_condVar.wait_for(lock, std::chrono::microseconds(200),
                           [this] { return m_pendingCount == 0; });
    }
}

} // namespace AE::Threading
