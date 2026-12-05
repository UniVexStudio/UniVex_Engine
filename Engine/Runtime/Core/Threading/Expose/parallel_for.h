// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>

#include "i_thread_pool.h"
#include "job_counter.h"

namespace AE::Threading {

/// Runs `fn(i)` for every `i` in [`begin`, `end`) across the pool's workers (plus the calling
/// thread for the final chunk and work-helping), blocking until all iterations complete.
/// Nested `ParallelFor` calls over the same pool — even when outer chunks saturate every
/// worker — safely make progress through `WaitAndHelp` without deadlocking.
template <typename TFunc>
void ParallelFor(IThreadPool& pool, const std::size_t begin, const std::size_t end, TFunc&& fn,
                 const std::size_t minBatchSize = 1U) {
    if (begin >= end) {
        return;
    }
    const std::size_t items = end - begin;
    const std::size_t effectiveMinBatch = minBatchSize > 0U ? minBatchSize : 1U;
    const std::size_t maxBatchesByGrain = (items + effectiveMinBatch - 1U) / effectiveMinBatch;
    // Split into up to (workerCount + 1) chunks when > 1 batch is justified so the calling
    // thread runs one chunk locally without submit overhead while workers process the rest.
    const std::size_t maxChunks = pool.GetWorkerCount() + 1U;
    const std::size_t chunks = std::min(maxChunks, maxBatchesByGrain);
    if (chunks <= 1U) {
        for (std::size_t index = begin; index < end; ++index) {
            fn(index);
        }
        return;
    }

    JobCounter counter;
    std::size_t chunkBegin = begin;
    for (std::size_t chunk = 0U; chunk + 1U < chunks; ++chunk) {
        const std::size_t remaining = end - chunkBegin;
        const std::size_t left = chunks - chunk;
        const std::size_t take = (remaining + left - 1U) / left;
        const std::size_t chunkEnd = chunkBegin + take;
        pool.Submit(
            [chunkBegin, chunkEnd, &fn] {
                for (std::size_t index = chunkBegin; index < chunkEnd; ++index) {
                    fn(index);
                }
            },
            counter);
        chunkBegin = chunkEnd;
    }
    for (std::size_t index = chunkBegin; index < end; ++index) {
        fn(index);
    }
    counter.WaitAndHelp(pool);
}

} // namespace AE::Threading
