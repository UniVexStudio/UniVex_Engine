// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_database_builder.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace AE::Threading {
class IThreadPool;
} // namespace AE::Threading

namespace AE::PoseDrive {

// Builds and updates pose databases on the engine's thread pool, so a large cook does not stall the caller. One job
// runs on one worker (the build itself is single threaded; the pool's other workers stay free). The job owns what it
// reads: clips are shared, the schema and options are copied, so the caller may drop its own references at once.

/// A clip handed to a job. Shared so it stays alive for as long as the job needs it.
struct AsyncClip final {
    std::shared_ptr<const Asset::AnimationClipAsset> clip;
    bool looping = false;
    std::uint32_t tags = 0U;
    std::vector<TagRange> ranges;
};

enum class JobState : std::uint8_t {
    /// Queued, not yet picked up by a worker.
    Pending = 0,
    Running,
    /// Finished and produced a database (see `DatabaseBuildJob::Take`).
    Succeeded,
    /// Finished with an error (the result says which).
    Failed,
    /// Stopped by `Cancel()` before it produced anything.
    Cancelled,
};

struct JobProgress final {
    JobState state = JobState::Pending;
    std::uint32_t clipsDone = 0U;
    std::uint32_t clipsTotal = 0U;
};

class DatabaseBuildJob final : public std::enable_shared_from_this<DatabaseBuildJob> {
public:
    DatabaseBuildJob(const DatabaseBuildJob&) = delete;
    DatabaseBuildJob& operator=(const DatabaseBuildJob&) = delete;

    /// Queues a full build of `clips` under `schema`.
    [[nodiscard]] static std::shared_ptr<DatabaseBuildJob> StartBuild(Threading::IThreadPool& pool, PoseSchema schema,
                                                                       std::vector<AsyncClip> clips,
                                                                       BuildOptions options);
    /// Queues an update of `existing` (see `UpdatePoseDatabase`); the job keeps `existing` alive.
    [[nodiscard]] static std::shared_ptr<DatabaseBuildJob> StartUpdate(Threading::IThreadPool& pool,
                                                                        std::shared_ptr<const PoseDatabase> existing,
                                                                        std::vector<AsyncClip> addClips,
                                                                        std::vector<std::string> removeClips,
                                                                        BuildOptions options);

    [[nodiscard]] JobProgress Progress() const;
    [[nodiscard]] bool IsFinished() const;
    /// Asks the job to stop. A job still queued never starts; a running one stops after the step it is in.
    void Cancel() noexcept;
    /// Blocks until the job has finished.
    void Wait();
    /// Once finished: moves the database and the result out. False while the job is still running, or when they
    /// were taken already. A failed or cancelled job gives its result and an unloaded database.
    [[nodiscard]] bool Take(BuildResult& outResult, PoseDatabase& outDatabase);

private:
    DatabaseBuildJob() = default;
    void Run();
    void Finish(BuildResult result, PoseDatabase database);

    mutable std::mutex m_mutex;
    std::condition_variable m_finished;
    JobState m_state = JobState::Pending;
    BuildResult m_result;
    PoseDatabase m_database;
    bool m_taken = false;

    BuildControl m_control;
    BuildOptions m_options;
    PoseSchema m_schema;
    std::vector<AsyncClip> m_clips;
    std::shared_ptr<const PoseDatabase> m_existing;
    std::vector<std::string> m_remove;
    bool m_isUpdate = false;
};

} // namespace AE::PoseDrive
