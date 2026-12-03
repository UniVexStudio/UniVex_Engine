// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor_loading_manager.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <exception>
#include <mutex>
#include <utility>
#include <unordered_map>
#include <vector>

namespace AE::Editor {

struct EditorLoadingManager::RequestState final {
    EditorLoadRequestId id = 0U;
    EditorLoadSessionId session = 0U;
    int priority = 0;
    std::uint64_t sequence = 0U;
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    mutable std::mutex mutex;
    EditorLoadProgress progress;
    Work work;
    Completion completion;
    std::function<bool(EditorLoadResult&)> externalPoll;
    bool externalCompletionQueued = false;
    bool dispatched = false;
};

struct EditorLoadingManager::CompletionRecord final {
    std::shared_ptr<RequestState> request;
    EditorLoadResult result;
};

struct EditorLoadingManager::SharedState final {
    mutable std::mutex mutex;
    std::unordered_map<EditorLoadRequestId, std::shared_ptr<RequestState>> requests;
    std::vector<CompletionRecord> completed;
    bool shuttingDown = false;
};

void EditorLoadProgressReporter::Report(
    const EditorLoadStage stage, const float fraction, std::string message) const {
    if (m_report) {
        const float safeFraction = std::isfinite(fraction)
            ? std::clamp(fraction, 0.0F, 1.0F)
            : 0.0F;
        m_report(stage, safeFraction, std::move(message));
    }
}

EditorLoadingManager::EditorLoadingManager(
    Threading::IThreadPool& threadPool,
    const std::uint32_t maxConcurrentJobs)
    : m_threadPool(threadPool),
      m_shared(std::make_shared<SharedState>()) {
    const std::size_t workers = std::max<std::size_t>(1U, threadPool.GetWorkerCount());
    const std::size_t defaultLimit = std::max<std::size_t>(1U, workers / 2U);
    const std::size_t requestedLimit = maxConcurrentJobs == 0U
        ? defaultLimit
        : static_cast<std::size_t>(maxConcurrentJobs);
    m_maxConcurrentJobs = static_cast<std::uint32_t>(
        std::min<std::size_t>(requestedLimit, workers));
}

EditorLoadingManager::~EditorLoadingManager() {
    m_shuttingDown = true;
    CancelAll();
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->shuttingDown = true;
        for (auto& [id, request] : m_shared->requests) {
            static_cast<void>(id);
            request->cancelled->store(true, std::memory_order_release);
            std::lock_guard requestLock(request->mutex);
            request->completion = {};
        }
        m_shared->requests.clear();
        m_shared->completed.clear();
    }
    m_queued.clear();
}

EditorLoadSessionId EditorLoadingManager::CreateSession() noexcept {
    if (m_shuttingDown || m_nextSessionId == 0U) {
        return 0U;
    }
    return m_nextSessionId++;
}

EditorLoadRequestId EditorLoadingManager::Submit(
    const EditorLoadSessionId session,
    const int priority,
    Work work,
    Completion completion) {
    if (m_shuttingDown || !work) {
        return 0U;
    }

    auto request = std::make_shared<RequestState>();
    request->id = m_nextRequestId++;
    request->session = session;
    request->priority = priority;
    request->sequence = m_nextSequence++;
    request->work = std::move(work);
    request->completion = std::move(completion);

    {
        std::lock_guard lock(m_shared->mutex);
        if (m_shared->shuttingDown) {
            return 0U;
        }
        m_shared->requests.emplace(request->id, request);
    }
    m_queued.push_back(std::move(request));
    return m_queued.back()->id;
}

EditorLoadRequestId EditorLoadingManager::WatchAssetErased(
    const EditorLoadSessionId session,
    std::function<bool(EditorLoadResult&)> poll,
    Completion completion) {
    if (m_shuttingDown || !poll) {
        return 0U;
    }

    auto request = std::make_shared<RequestState>();
    request->id = m_nextRequestId++;
    request->session = session;
    request->sequence = m_nextSequence++;
    request->externalPoll = std::move(poll);
    request->completion = std::move(completion);
    request->progress.stage = EditorLoadStage::Finalizing;
    request->progress.message = "Waiting for AssetManager";

    {
        std::lock_guard lock(m_shared->mutex);
        if (m_shared->shuttingDown) {
            return 0U;
        }
        m_shared->requests.emplace(request->id, request);
    }
    return request->id;
}

void EditorLoadingManager::Cancel(const EditorLoadRequestId request) {
    std::shared_ptr<RequestState> state;
    {
        std::lock_guard lock(m_shared->mutex);
        const auto found = m_shared->requests.find(request);
        if (found == m_shared->requests.end()) {
            return;
        }
        state = found->second;
    }
    state->cancelled->store(true, std::memory_order_release);
}

void EditorLoadingManager::CancelSession(const EditorLoadSessionId session) {
    std::lock_guard lock(m_shared->mutex);
    for (const auto& [id, request] : m_shared->requests) {
        static_cast<void>(id);
        if (request->session == session) {
            request->cancelled->store(true, std::memory_order_release);
        }
    }
}

void EditorLoadingManager::CancelAll() {
    std::lock_guard lock(m_shared->mutex);
    for (const auto& [id, request] : m_shared->requests) {
        static_cast<void>(id);
        request->cancelled->store(true, std::memory_order_release);
    }
}

EditorLoadProgress EditorLoadingManager::GetProgress(
    const EditorLoadRequestId request) const {
    std::shared_ptr<RequestState> state;
    {
        std::lock_guard lock(m_shared->mutex);
        const auto found = m_shared->requests.find(request);
        if (found == m_shared->requests.end()) {
            return {};
        }
        state = found->second;
    }
    std::lock_guard lock(state->mutex);
    return state->progress;
}

void EditorLoadingManager::PublishCompletion(
    const std::shared_ptr<RequestState>& request,
    const EditorLoadResult& result) {
    Completion callback;
    {
        std::lock_guard lock(request->mutex);
        request->progress.stage = result.cancelled
            ? EditorLoadStage::Cancelled
            : (result.succeeded ? EditorLoadStage::Ready : EditorLoadStage::Failed);
        if (result.succeeded) {
            request->progress.fraction = 1.0F;
        }
        request->progress.error = result.error;
        callback = std::move(request->completion);
        request->work = {};
    }
    {
        std::lock_guard lock(m_shared->mutex);
        const auto found = m_shared->requests.find(request->id);
        if (found != m_shared->requests.end() && found->second == request) {
            m_shared->requests.erase(found);
        }
    }
    if (callback) {
        callback(result);
    }
}

std::size_t EditorLoadingManager::Update(const std::size_t maxCompletions) {
    if (m_shuttingDown) {
        return 0U;
    }

    // Poll AssetManager handles on the editor thread. This never consumes a worker and
    // never blocks while the underlying AssetManager job is running.
    std::vector<std::shared_ptr<RequestState>> assetWatches;
    {
        std::lock_guard lock(m_shared->mutex);
        assetWatches.reserve(m_shared->requests.size());
        for (const auto& [id, request] : m_shared->requests) {
            static_cast<void>(id);
            if (request->externalPoll && !request->externalCompletionQueued) {
                assetWatches.push_back(request);
            }
        }
    }
    for (const auto& request : assetWatches) {
        EditorLoadResult result;
        bool finished = request->cancelled->load(std::memory_order_acquire);
        if (finished) {
            result.cancelled = true;
        } else {
            try {
                finished = request->externalPoll(result);
            } catch (const std::exception& exception) {
                finished = true;
                result.error = exception.what();
            } catch (...) {
                finished = true;
                result.error = "Unknown exception while observing an AssetManager load.";
            }
        }
        if (finished) {
            std::lock_guard lock(m_shared->mutex);
            const auto found = m_shared->requests.find(request->id);
            if (found != m_shared->requests.end() &&
                found->second == request &&
                !request->externalCompletionQueued) {
                request->externalCompletionQueued = true;
                m_shared->completed.push_back(CompletionRecord{request, std::move(result)});
            }
        }
    }

    std::vector<CompletionRecord> completed;
    {
        std::lock_guard lock(m_shared->mutex);
        const std::size_t count = std::min(maxCompletions, m_shared->completed.size());
        completed.reserve(count);
        for (std::size_t i = 0U; i < count; ++i) {
            completed.push_back(std::move(m_shared->completed[i]));
        }
        m_shared->completed.erase(
            m_shared->completed.begin(),
            m_shared->completed.begin() + static_cast<std::ptrdiff_t>(count));
    }

    std::size_t published = 0U;
    for (const CompletionRecord& record : completed) {
        if (record.request->dispatched && m_activeJobs > 0U) {
            --m_activeJobs;
        }
        PublishCompletion(record.request, record.result);
        ++published;
    }

    std::stable_sort(
        m_queued.begin(),
        m_queued.end(),
        [](const auto& lhs, const auto& rhs) {
            if (lhs->priority != rhs->priority) {
                return lhs->priority > rhs->priority;
            }
            return lhs->sequence < rhs->sequence;
        });

    std::size_t index = 0U;
    while (index < m_queued.size() && m_activeJobs < m_maxConcurrentJobs) {
        std::shared_ptr<RequestState> request = m_queued[index];
        m_queued.erase(m_queued.begin() + static_cast<std::ptrdiff_t>(index));

        if (request->cancelled->load(std::memory_order_acquire)) {
            PublishCompletion(request, EditorLoadResult{false, true, {}});
            ++published;
            continue;
        }

        request->dispatched = true;
        ++m_activeJobs;
        {
            std::lock_guard lock(request->mutex);
            request->progress.stage = EditorLoadStage::Reading;
            request->progress.fraction = 0.0F;
            request->progress.message = "Starting";
        }

        const std::shared_ptr<SharedState> shared = m_shared;
        try {
            m_threadPool.Submit(Threading::Job{
                [shared, request]() {
                    EditorLoadResult result;
                    const EditorLoadCancellation cancellation(request->cancelled);
                    const std::weak_ptr<RequestState> weakRequest = request;
                    const EditorLoadProgressReporter reporter{
                        [weakRequest](
                            const EditorLoadStage stage,
                            const float fraction,
                            std::string message) {
                            const std::shared_ptr<RequestState> state = weakRequest.lock();
                            if (!state) {
                                return;
                            }
                            std::lock_guard lock(state->mutex);
                            if (state->cancelled->load(std::memory_order_acquire)) {
                                return;
                            }
                            state->progress.stage = stage;
                            state->progress.fraction = fraction;
                            state->progress.message = std::move(message);
                        }};

                    try {
                        if (cancellation.IsCancellationRequested()) {
                            result.cancelled = true;
                        } else {
                            request->work(cancellation, reporter);
                            result.cancelled = cancellation.IsCancellationRequested();
                            result.succeeded = !result.cancelled;
                        }
                    } catch (const std::exception& exception) {
                        result.error = exception.what();
                    } catch (...) {
                        result.error = "Unknown exception in editor loading work.";
                    }

                    std::lock_guard lock(shared->mutex);
                    if (!shared->shuttingDown) {
                        shared->completed.push_back(CompletionRecord{request, std::move(result)});
                    }
                }});
        } catch (const std::exception& exception) {
            --m_activeJobs;
            PublishCompletion(request, EditorLoadResult{false, false, exception.what()});
            ++published;
        } catch (...) {
            --m_activeJobs;
            PublishCompletion(
                request,
                EditorLoadResult{false, false, "Could not submit editor loading work."});
            ++published;
        }
    }

    // Remove cancelled queued work before invoking callbacks: callbacks may submit new requests
    // and reallocate m_queued.
    std::vector<std::shared_ptr<RequestState>> cancelledQueued;
    for (auto queued = m_queued.begin(); queued != m_queued.end();) {
        if ((*queued)->cancelled->load(std::memory_order_acquire)) {
            cancelledQueued.push_back(*queued);
            queued = m_queued.erase(queued);
        } else {
            ++queued;
        }
    }
    for (const auto& request : cancelledQueued) {
        PublishCompletion(request, EditorLoadResult{false, true, {}});
        ++published;
    }

    return published;
}

std::size_t EditorLoadingManager::GetPendingRequestCount() const noexcept {
    std::lock_guard lock(m_shared->mutex);
    return m_shared->requests.size();
}

std::size_t EditorLoadingManager::GetActiveJobCount() const noexcept {
    return m_activeJobs;
}

} // namespace AE::Editor
