// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#include "engine_assert.h"
#include "job_counter.h"

namespace AE::Threading {

/// Move-only callable job with fixed-size inline storage so small/medium lambdas (such as
/// ParallelFor chunks and scheduler tasks) enqueue with zero heap allocations. Callables
/// exceeding `kInlineCapacityBytes` or strict alignment/nothrow-move constraints transparently
/// fall back to heap allocation.
class Job final {
public:
    static constexpr std::size_t kInlineCapacityBytes = 96U;
    static constexpr std::size_t kInlineAlignment = alignof(std::max_align_t);

    Job() noexcept = default;
    Job(std::nullptr_t) noexcept {}

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    Job(Job&& other) noexcept { MoveFrom(other); }

    Job& operator=(Job&& other) noexcept {
        if (this != &other) {
            Reset();
            MoveFrom(other);
        }
        return *this;
    }

    Job& operator=(std::nullptr_t) noexcept {
        Reset();
        return *this;
    }

    template <typename TFunc>
        requires(!std::same_as<std::decay_t<TFunc>, Job> &&
                 !std::same_as<std::decay_t<TFunc>, std::nullptr_t> &&
                 std::invocable<std::decay_t<TFunc>&>)
    Job(TFunc&& function) { // NOLINT(google-explicit-constructor)
        using Decayed = std::decay_t<TFunc>;
        if constexpr (std::is_pointer_v<Decayed> || std::is_member_pointer_v<Decayed>) {
            if (function == nullptr) {
                return;
            }
        }
        if constexpr (sizeof(Decayed) <= kInlineCapacityBytes &&
                      alignof(Decayed) <= kInlineAlignment &&
                      std::is_nothrow_move_constructible_v<Decayed>) {
            ::new (static_cast<void*>(m_storage)) Decayed(std::forward<TFunc>(function));
            m_ops = &kInlineOps<Decayed>;
        } else {
            Decayed* const heapObject = new Decayed(std::forward<TFunc>(function));
            std::memcpy(m_storage, &heapObject, sizeof(heapObject));
            m_ops = &kHeapOps<Decayed>;
        }
    }

    ~Job() { Reset(); }

    void operator()() {
        AE_ASSERT(m_ops != nullptr);
        if (m_ops != nullptr) {
            m_ops->invoke(m_storage);
        }
    }

    [[nodiscard]] explicit operator bool() const noexcept { return m_ops != nullptr; }
    [[nodiscard]] bool IsInline() const noexcept { return m_ops != nullptr && !m_ops->heapAllocated; }

    void Reset() noexcept {
        if (m_ops != nullptr) {
            m_ops->destroy(m_storage);
            m_ops = nullptr;
        }
    }

private:
    struct Ops final {
        void (*invoke)(void* storage);
        void (*relocate)(void* destination, void* source) noexcept;
        void (*destroy)(void* storage) noexcept;
        bool heapAllocated = false;
    };

    template <typename T>
    static constexpr Ops kInlineOps{
        [](void* storage) { (*std::launder(reinterpret_cast<T*>(storage)))(); },
        [](void* destination, void* source) noexcept {
            T* const src = std::launder(reinterpret_cast<T*>(source));
            ::new (destination) T(std::move(*src));
            src->~T();
        },
        [](void* storage) noexcept { std::launder(reinterpret_cast<T*>(storage))->~T(); },
        false,
    };

    template <typename T>
    static constexpr Ops kHeapOps{
        [](void* storage) {
            T* object = nullptr;
            std::memcpy(&object, storage, sizeof(object));
            (*object)();
        },
        [](void* destination, void* source) noexcept {
            T* object = nullptr;
            std::memcpy(&object, source, sizeof(object));
            std::memcpy(destination, &object, sizeof(object));
        },
        [](void* storage) noexcept {
            T* object = nullptr;
            std::memcpy(&object, storage, sizeof(object));
            delete object;
        },
        true,
    };

    void MoveFrom(Job& other) noexcept {
        if (other.m_ops != nullptr) {
            other.m_ops->relocate(m_storage, other.m_storage);
            m_ops = other.m_ops;
            other.m_ops = nullptr;
        }
    }

    alignas(kInlineAlignment) std::byte m_storage[kInlineCapacityBytes]{};
    const Ops* m_ops = nullptr;
};

/// IThreadPool is the interface for the engine's job system. Exists so future builds
/// (dedicated server, editor, tests) can substitute a different implementation without changing
/// any call site that consumes an IThreadPool&.
/// Thread-safety: implementations must support every method being called concurrently from any
/// thread, including Submit() called from inside a currently-running job (recursive/nested
/// submission — see ThreadPool).
class IThreadPool {
public:
    virtual ~IThreadPool() = default;

    /// Submits `job` for execution on some worker thread. Fire-and-forget: there is no way to
    /// wait on this specific job via this overload — use the counter overload below if the
    /// caller needs to know when it (and/or a batch of others) has finished.
    virtual void Submit(Job job) = 0;

    /// Submits `job` for execution on some worker thread, incrementing `counter` before the job
    /// can possibly start running and decrementing it (waking anyone blocked in
    /// `counter.Wait()`) once the job finishes — whether it completed normally or threw.
    /// `counter` must outlive the job's execution.
    virtual void Submit(Job job, JobCounter& counter) = 0;

    /// Number of worker threads this pool owns.
    [[nodiscard]] virtual std::size_t GetWorkerCount() const noexcept = 0;

    /// Number of jobs accepted (via either Submit overload) but not yet finished executing.
    /// Debugging/query only.
    [[nodiscard]] virtual std::size_t GetPendingJobCount() const noexcept = 0;

    /// Number of worker threads currently executing a job (as opposed to idle/waiting/stealing).
    /// Debugging/query only; never exceeds GetWorkerCount().
    [[nodiscard]] virtual std::size_t GetActiveWorkerCount() const noexcept = 0;

    /// Total number of jobs ever picked up via the work-stealing path (as opposed to a worker
    /// popping from its own queue). Debugging/query only.
    [[nodiscard]] virtual std::uint64_t GetStolenJobCount() const noexcept = 0;

    /// True iff called from one of this pool's own worker threads.
    [[nodiscard]] virtual bool IsWorkerThread() const noexcept = 0;

    /// Attempts to execute a single queued or stealable job synchronously on the calling thread
    /// to make progress while waiting (work-helping). Returns true iff a job was executed.
    [[nodiscard]] virtual bool TryHelpOneJob() { return false; }
};

} // namespace AE::Threading
