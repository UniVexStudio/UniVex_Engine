// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor_loading_manager.h"

#include <atomic>
#include <chrono>
#include <thread>

#include <gtest/gtest.h>

#include "thread_pool.h"

namespace AE::Editor::Tests {
namespace {

template <typename Predicate>
bool PumpUntil(EditorLoadingManager& manager, Predicate&& predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
        manager.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    manager.Update();
    return predicate();
}

TEST(EditorLoadingManagerTest, WorkRunsOnWorkerAndCompletionPublishesOnEditorThread) {
    Threading::ThreadPool pool(2U);
    EditorLoadingManager manager(pool, 1U);
    const EditorLoadSessionId session = manager.CreateSession();
    const bool editorThreadIsWorker = pool.IsWorkerThread();
    std::atomic<bool> workRanOnWorker{false};
    std::atomic<bool> completionRanOnWorker{true};
    std::atomic<bool> completed{false};
    EditorLoadResult result;

    ASSERT_NE(session, 0U);
    ASSERT_NE(manager.Submit(
        session, 10,
        [&pool, &workRanOnWorker](const EditorLoadCancellation&,
                                  const EditorLoadProgressReporter& progress) {
            workRanOnWorker.store(pool.IsWorkerThread(), std::memory_order_release);
            progress.Report(EditorLoadStage::Processing, 0.5F, "test work");
        },
        [&pool, &completionRanOnWorker, &completed, &result](const EditorLoadResult& loaded) {
            completionRanOnWorker.store(pool.IsWorkerThread(), std::memory_order_release);
            result = loaded;
            completed.store(true, std::memory_order_release);
        }), 0U);

    ASSERT_TRUE(PumpUntil(manager, [&completed] {
        return completed.load(std::memory_order_acquire);
    }));
    EXPECT_FALSE(editorThreadIsWorker);
    EXPECT_TRUE(workRanOnWorker.load(std::memory_order_acquire));
    EXPECT_FALSE(completionRanOnWorker.load(std::memory_order_acquire));
    EXPECT_TRUE(result.succeeded);
    EXPECT_FALSE(result.cancelled);
}

TEST(EditorLoadingManagerTest, CancellingQueuedRequestSkipsWorkAndPublishesCancelledResult) {
    Threading::ThreadPool pool(2U);
    EditorLoadingManager manager(pool, 1U);
    const EditorLoadSessionId session = manager.CreateSession();
    ASSERT_NE(session, 0U);

    std::atomic<bool> firstStarted{false};
    std::atomic<bool> releaseFirst{false};
    std::atomic<bool> firstCompleted{false};
    std::atomic<bool> queuedWorkRan{false};
    std::atomic<bool> queuedCompleted{false};
    EditorLoadResult queuedResult;

    const EditorLoadRequestId first = manager.Submit(
        session, 10,
        [&firstStarted, &releaseFirst](const EditorLoadCancellation& cancellation,
                                       const EditorLoadProgressReporter&) {
            firstStarted.store(true, std::memory_order_release);
            while (!releaseFirst.load(std::memory_order_acquire) &&
                   !cancellation.IsCancellationRequested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        },
        [&firstCompleted](const EditorLoadResult&) {
            firstCompleted.store(true, std::memory_order_release);
        });
    ASSERT_NE(first, 0U);
    manager.Update();

    ASSERT_TRUE(PumpUntil(manager, [&firstStarted] {
        return firstStarted.load(std::memory_order_acquire);
    }));

    const EditorLoadRequestId queued = manager.Submit(
        session, 5,
        [&queuedWorkRan](const EditorLoadCancellation&, const EditorLoadProgressReporter&) {
            queuedWorkRan.store(true, std::memory_order_release);
        },
        [&queuedCompleted, &queuedResult](const EditorLoadResult& result) {
            queuedResult = result;
            queuedCompleted.store(true, std::memory_order_release);
        });
    ASSERT_NE(queued, 0U);
    manager.Cancel(queued);
    manager.Update();

    ASSERT_TRUE(queuedCompleted.load(std::memory_order_acquire));
    EXPECT_FALSE(queuedWorkRan.load(std::memory_order_acquire));
    EXPECT_FALSE(queuedResult.succeeded);
    EXPECT_TRUE(queuedResult.cancelled);

    releaseFirst.store(true, std::memory_order_release);
    ASSERT_TRUE(PumpUntil(manager, [&firstCompleted] {
        return firstCompleted.load(std::memory_order_acquire);
    }));
}

} // namespace
} // namespace AE::Editor::Tests
