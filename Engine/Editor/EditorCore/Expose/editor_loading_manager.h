// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "asset_handle.h"
#include "i_thread_pool.h"

namespace AE::Editor {

using EditorLoadRequestId = std::uint64_t;
using EditorLoadSessionId = std::uint64_t;

/// Observable stages for editor-owned background work. GPU upload is intentionally not
/// represented as complete until a renderer-owned upload adapter is integrated.
enum class EditorLoadStage : std::uint8_t {
    Queued,
    Reading,
    Decoding,
    Processing,
    Finalizing,
    Ready,
    Failed,
    Cancelled,
};

struct EditorLoadProgress final {
    EditorLoadStage stage = EditorLoadStage::Queued;
    float fraction = 0.0F;
    std::string message;
    std::string error;
};

struct EditorLoadResult final {
    bool succeeded = false;
    bool cancelled = false;
    std::string error;
};

/// Cooperative cancellation state. Work functions must check this between expensive stages.
class EditorLoadCancellation final {
public:
    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        return m_cancelled != nullptr && m_cancelled->load(std::memory_order_acquire);
    }

private:
    friend class EditorLoadingManager;
    explicit EditorLoadCancellation(std::shared_ptr<std::atomic_bool> cancelled) noexcept
        : m_cancelled(std::move(cancelled)) {}

    std::shared_ptr<std::atomic_bool> m_cancelled;
};

/// Thread-safe progress reporting supplied to a worker function.
class EditorLoadProgressReporter final {
public:
    void Report(EditorLoadStage stage, float fraction, std::string message = {}) const;

private:
    friend class EditorLoadingManager;
    explicit EditorLoadProgressReporter(
        std::function<void(EditorLoadStage, float, std::string)> report)
        : m_report(std::move(report)) {}

    std::function<void(EditorLoadStage, float, std::string)> m_report;
};

/// Shared editor-side scheduler layered on the engine's existing thread pool.
/// Submit, Cancel, CancelSession, CancelAll and Update are editor-thread operations.
/// GetProgress is safe to call from another thread. Worker functions must own their inputs
/// and must not capture Editor, EditorShell, or other session-owned objects by raw pointer.
class EditorLoadingManager final {
public:
    using Work = std::function<void(
        const EditorLoadCancellation&, const EditorLoadProgressReporter&)>;
    using Completion = std::function<void(const EditorLoadResult&)>;

    explicit EditorLoadingManager(
        Threading::IThreadPool& threadPool,
        std::uint32_t maxConcurrentJobs = 0U);
    ~EditorLoadingManager();

    EditorLoadingManager(const EditorLoadingManager&) = delete;
    EditorLoadingManager& operator=(const EditorLoadingManager&) = delete;
    EditorLoadingManager(EditorLoadingManager&&) = delete;
    EditorLoadingManager& operator=(EditorLoadingManager&&) = delete;

    /// Allocates a distinct lifetime token for one editor window or document session.
    [[nodiscard]] EditorLoadSessionId CreateSession() noexcept;

    [[nodiscard]] EditorLoadRequestId Submit(
        EditorLoadSessionId session,
        int priority,
        Work work,
        Completion completion = {});

    /// Tracks an AssetManager-owned asynchronous load without occupying another worker.
    /// The handle is retained until the editor-thread completion callback is published.
    template <typename T>
    [[nodiscard]] EditorLoadRequestId WatchAsset(
        EditorLoadSessionId session,
        Asset::AssetHandle<T> handle,
        Completion completion = {}) {
        auto retainedHandle = std::make_shared<Asset::AssetHandle<T>>(std::move(handle));
        return WatchAssetErased(
            session,
            [retainedHandle](EditorLoadResult& result) {
                if (retainedHandle->IsReady()) {
                    result.succeeded = true;
                    return true;
                }
                if (retainedHandle->HasFailed()) {
                    result.error = retainedHandle->GetFailureReason();
                    if (result.error.empty()) {
                        result.error = "AssetManager failed to load the requested asset.";
                    }
                    return true;
                }
                return false;
            },
            std::move(completion));
    }

    /// Registers a path in the project AssetDatabase, starts/reuses its typed AssetManager
    /// load, then tracks that handle through the shared editor completion lifecycle.
    template <typename T>
    [[nodiscard]] EditorLoadRequestId LoadAsset(
        EditorLoadSessionId session,
        const std::filesystem::path& path,
        Asset::IAssetManager& assetManager,
        Asset::IAssetDatabase& assetDatabase,
        Completion completion = {}) {
        const Asset::AssetGuid guid = assetDatabase.Register(path);
        return WatchAsset<T>(
            session,
            assetManager.Load<T>(guid, assetDatabase),
            std::move(completion));
    }

    void Cancel(EditorLoadRequestId request);
    void CancelSession(EditorLoadSessionId session);
    void CancelAll();

    [[nodiscard]] EditorLoadProgress GetProgress(EditorLoadRequestId request) const;

    /// Dispatches queued work and publishes completed callbacks on the calling (editor) thread.
    /// Call once per editor frame. Returns the number of completion callbacks published.
    std::size_t Update(std::size_t maxCompletions = 64U);

    [[nodiscard]] std::size_t GetPendingRequestCount() const noexcept;
    [[nodiscard]] std::size_t GetActiveJobCount() const noexcept;

private:
    struct SharedState;
    struct RequestState;
    struct CompletionRecord;

    void PublishCompletion(
        const std::shared_ptr<RequestState>& request,
        const EditorLoadResult& result);

    [[nodiscard]] EditorLoadRequestId WatchAssetErased(
        EditorLoadSessionId session,
        std::function<bool(EditorLoadResult&)> poll,
        Completion completion);

    Threading::IThreadPool& m_threadPool;
    std::shared_ptr<SharedState> m_shared;
    std::vector<std::shared_ptr<RequestState>> m_queued;
    std::uint64_t m_nextRequestId = 1U;
    EditorLoadSessionId m_nextSessionId = 1U;
    std::uint64_t m_nextSequence = 1U;
    std::size_t m_activeJobs = 0U;
    std::uint32_t m_maxConcurrentJobs = 1U;
    bool m_shuttingDown = false;
};

} // namespace AE::Editor
