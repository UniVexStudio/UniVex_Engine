// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_async_build.h"

#include "i_thread_pool.h"

#include <new>
#include <utility>

namespace AE::PoseDrive {

namespace {

[[nodiscard]] std::vector<BuildClip> ViewOf(const std::vector<AsyncClip>& clips) {
    std::vector<BuildClip> view;
    view.reserve(clips.size());
    for (const AsyncClip& entry : clips) {
        view.push_back(BuildClip{entry.clip.get(), entry.looping, entry.tags, entry.ranges});
    }
    return view;
}

} // namespace

std::shared_ptr<DatabaseBuildJob> DatabaseBuildJob::StartBuild(Threading::IThreadPool& pool, PoseSchema schema,
                                                               std::vector<AsyncClip> clips, BuildOptions options) {
    std::shared_ptr<DatabaseBuildJob> job(new DatabaseBuildJob());
    job->m_schema = std::move(schema);
    job->m_clips = std::move(clips);
    job->m_options = std::move(options);
    job->m_options.control = &job->m_control;
    pool.Submit(Threading::Job([job] { job->Run(); }));
    return job;
}

std::shared_ptr<DatabaseBuildJob> DatabaseBuildJob::StartUpdate(Threading::IThreadPool& pool,
                                                                std::shared_ptr<const PoseDatabase> existing,
                                                                std::vector<AsyncClip> addClips,
                                                                std::vector<std::string> removeClips,
                                                                BuildOptions options) {
    std::shared_ptr<DatabaseBuildJob> job(new DatabaseBuildJob());
    job->m_existing = std::move(existing);
    job->m_clips = std::move(addClips);
    job->m_remove = std::move(removeClips);
    job->m_options = std::move(options);
    job->m_options.control = &job->m_control;
    job->m_isUpdate = true;
    pool.Submit(Threading::Job([job] { job->Run(); }));
    return job;
}

void DatabaseBuildJob::Run() {
    {
        std::lock_guard lock(m_mutex);
        if (m_control.cancel.load(std::memory_order_relaxed)) {
            // Cancelled while queued: it never starts.
            m_result.code = BuildCode::Cancelled;
            m_result.message = "The build was cancelled.";
            m_state = JobState::Cancelled;
            m_finished.notify_all();
            return;
        }
        m_state = JobState::Running;
    }
    BuildResult result;
    PoseDatabase database;
    try {
        const std::vector<BuildClip> view = ViewOf(m_clips);
        if (m_isUpdate) {
            if (m_existing == nullptr) {
                result.code = BuildCode::NotLoaded;
                result.message = "There is no database to update.";
            } else {
                result = UpdatePoseDatabase(*m_existing, view, m_remove, m_options, database);
            }
        } else {
            result = BuildPoseDatabase(m_schema, view, m_options, database);
        }
    } catch (const std::bad_alloc&) {
        result = BuildResult{};
        result.code = BuildCode::NativeFailure;
        result.message = "There is not enough memory to build the database.";
    }
    Finish(std::move(result), std::move(database));
}

void DatabaseBuildJob::Finish(BuildResult result, PoseDatabase database) {
    std::lock_guard lock(m_mutex);
    m_state = result.IsOk() ? JobState::Succeeded
                            : (result.code == BuildCode::Cancelled ? JobState::Cancelled : JobState::Failed);
    m_result = std::move(result);
    m_database = std::move(database);
    // The inputs are not needed any more; let go of the clips and the old database.
    m_clips.clear();
    m_existing.reset();
    m_finished.notify_all();
}

JobProgress DatabaseBuildJob::Progress() const {
    JobProgress progress;
    {
        std::lock_guard lock(m_mutex);
        progress.state = m_state;
    }
    progress.clipsDone = m_control.clipsDone.load(std::memory_order_relaxed);
    progress.clipsTotal = m_control.clipsTotal.load(std::memory_order_relaxed);
    return progress;
}

bool DatabaseBuildJob::IsFinished() const {
    std::lock_guard lock(m_mutex);
    return m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
}

void DatabaseBuildJob::Cancel() noexcept {
    m_control.cancel.store(true, std::memory_order_relaxed);
}

void DatabaseBuildJob::Wait() {
    std::unique_lock lock(m_mutex);
    m_finished.wait(lock, [this] {
        return m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
    });
}

bool DatabaseBuildJob::Take(BuildResult& outResult, PoseDatabase& outDatabase) {
    std::lock_guard lock(m_mutex);
    const bool finished = m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
    if (!finished || m_taken) {
        return false;
    }
    m_taken = true;
    outResult = std::move(m_result);
    outDatabase = std::move(m_database);
    return true;
}

} // namespace AE::PoseDrive
