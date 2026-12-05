// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_async_build.h"

#include "animation_clip_asset.h"
#include "thread_pool.h"

#include <cmath>
#include <cstring>
#include <future>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

using Asset::AnimationAssetBoneTrack;
using Asset::AnimationAssetPose;
using Asset::AnimationAssetRestBone;
using Asset::AnimationClipAsset;

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

std::shared_ptr<const AnimationClipAsset> MakeClip(const std::string& id, const float speed) {
    auto clip = std::make_shared<AnimationClipAsset>();
    clip->clipId = id;
    clip->durationSeconds = 3.0;
    clip->conformed = true;
    clip->rest = {AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                  AnimationAssetRestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const AnimationAssetPose start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const AnimationAssetPose end{{0.0F, 1.0F, 3.0F * speed}, {}, {1.0F, 1.0F, 1.0F}};
    clip->bones = {AnimationAssetBoneTrack{"Hips", {{0.0, start}, {3.0, end}}}};
    return clip;
}

PoseSchema WalkSchema() {
    PoseSchema schema;
    schema.id = "async-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    schema.channels = {foot, velocity};
    return schema;
}

std::vector<AsyncClip> Clips(const int count) {
    std::vector<AsyncClip> clips;
    for (int i = 0; i < count; ++i) {
        clips.push_back(AsyncClip{MakeClip("clip" + std::to_string(i), 0.5F + 0.1F * static_cast<float>(i)), true, 1U, {}});
    }
    return clips;
}

BuildOptions Fixed() {
    BuildOptions options;
    options.index = IndexChoice::VpTree;
    return options;
}

TEST(PoseDriveAsyncBuildTest, ABackgroundBuildEqualsTheSynchronousOne) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(2U);
    const std::vector<AsyncClip> clips = Clips(6);
    const auto job = DatabaseBuildJob::StartBuild(pool, WalkSchema(), clips, Fixed());
    job->Wait();
    EXPECT_TRUE(job->IsFinished());
    const JobProgress progress = job->Progress();
    EXPECT_EQ(progress.state, JobState::Succeeded);
    EXPECT_EQ(progress.clipsTotal, 6U);
    EXPECT_EQ(progress.clipsDone, 6U);

    BuildResult result;
    PoseDatabase async;
    ASSERT_TRUE(job->Take(result, async));
    ASSERT_TRUE(result.IsOk()) << result.message;
    EXPECT_FALSE(job->Take(result, async)) << "a second Take has nothing to give";

    std::vector<BuildClip> view;
    for (const AsyncClip& clip : clips) {
        view.push_back(BuildClip{clip.clip.get(), clip.looping, clip.tags, clip.ranges});
    }
    PoseDatabase sync;
    ASSERT_TRUE(BuildPoseDatabase(WalkSchema(), view, Fixed(), sync).IsOk());
    ASSERT_EQ(async.Image().size(), sync.Image().size());
    EXPECT_EQ(std::memcmp(async.Image().data(), sync.Image().data(), sync.Image().size()), 0);
}

TEST(PoseDriveAsyncBuildTest, TheCallerMayDropItsClipsAtOnce) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(1U);
    std::shared_ptr<DatabaseBuildJob> job;
    {
        std::vector<AsyncClip> clips = Clips(3);
        job = DatabaseBuildJob::StartBuild(pool, WalkSchema(), std::move(clips), Fixed());
    }
    job->Wait();
    BuildResult result;
    PoseDatabase database;
    ASSERT_TRUE(job->Take(result, database));
    EXPECT_TRUE(result.IsOk()) << result.message;
    EXPECT_EQ(database.Clips().size(), 3U);
}

TEST(PoseDriveAsyncBuildTest, AJobCancelledWhileQueuedNeverStarts) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(1U);
    // Keep the only worker busy so the build job stays queued.
    std::promise<void> release;
    std::shared_future<void> gate = release.get_future().share();
    std::promise<void> started;
    pool.Submit(Threading::Job([gate, &started] {
        started.set_value();
        gate.wait();
    }));
    started.get_future().wait();

    const auto job = DatabaseBuildJob::StartBuild(pool, WalkSchema(), Clips(4), Fixed());
    EXPECT_EQ(job->Progress().state, JobState::Pending);
    EXPECT_FALSE(job->IsFinished());
    job->Cancel();
    release.set_value();
    job->Wait();

    EXPECT_EQ(job->Progress().state, JobState::Cancelled);
    EXPECT_EQ(job->Progress().clipsDone, 0U);
    BuildResult result;
    PoseDatabase database;
    ASSERT_TRUE(job->Take(result, database));
    EXPECT_EQ(result.code, BuildCode::Cancelled);
    EXPECT_FALSE(database.IsLoaded());
}

TEST(PoseDriveAsyncBuildTest, ARunningBuildStopsWhenCancelled) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(2U);
    const auto job = DatabaseBuildJob::StartBuild(pool, WalkSchema(), Clips(400), Fixed());
    while (job->Progress().clipsDone == 0U && !job->IsFinished()) {
        std::this_thread::yield();
    }
    job->Cancel();
    job->Wait();
    BuildResult result;
    PoseDatabase database;
    ASSERT_TRUE(job->Take(result, database));
    // A fast machine may finish all 400 clips before the stop is seen; either end is a clean one.
    if (job->Progress().state == JobState::Cancelled) {
        EXPECT_EQ(result.code, BuildCode::Cancelled);
        EXPECT_FALSE(database.IsLoaded());
        EXPECT_LT(job->Progress().clipsDone, 400U);
    } else {
        EXPECT_TRUE(result.IsOk());
        EXPECT_TRUE(database.IsLoaded());
    }
}

TEST(PoseDriveAsyncBuildTest, ABuildThatFailsReportsWhy) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(1U);
    std::vector<AsyncClip> clips = Clips(1);
    auto broken = std::make_shared<AnimationClipAsset>(*clips[0].clip);
    broken->conformed = false;
    clips[0].clip = broken;
    const auto job = DatabaseBuildJob::StartBuild(pool, WalkSchema(), std::move(clips), Fixed());
    job->Wait();
    EXPECT_EQ(job->Progress().state, JobState::Failed);
    BuildResult result;
    PoseDatabase database;
    ASSERT_TRUE(job->Take(result, database));
    EXPECT_EQ(result.code, BuildCode::ClipNotConformed);
    EXPECT_FALSE(database.IsLoaded());
}

TEST(PoseDriveAsyncBuildTest, ABackgroundUpdateEqualsTheSynchronousOne) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(2U);
    std::vector<AsyncClip> first = Clips(3);
    std::vector<BuildClip> firstView;
    for (const AsyncClip& clip : first) {
        firstView.push_back(BuildClip{clip.clip.get(), clip.looping, clip.tags, clip.ranges});
    }
    auto base = std::make_shared<PoseDatabase>();
    ASSERT_TRUE(BuildPoseDatabase(WalkSchema(), firstView, Fixed(), *base).IsOk());

    const AsyncClip extra{MakeClip("extra", 2.0F), false, 1U, {}};
    const std::vector<std::string> remove{"clip1"};
    const auto job = DatabaseBuildJob::StartUpdate(pool, base, {extra}, remove, Fixed());
    job->Wait();
    BuildResult result;
    PoseDatabase async;
    ASSERT_TRUE(job->Take(result, async));
    ASSERT_TRUE(result.IsOk()) << result.message;

    const std::vector<BuildClip> addView{BuildClip{extra.clip.get(), false, 1U, {}}};
    PoseDatabase sync;
    ASSERT_TRUE(UpdatePoseDatabase(*base, addView, remove, Fixed(), sync).IsOk());
    ASSERT_EQ(async.Image().size(), sync.Image().size());
    EXPECT_EQ(std::memcmp(async.Image().data(), sync.Image().data(), sync.Image().size()), 0);
}

TEST(PoseDriveAsyncBuildTest, AnUpdateWithoutADatabaseFails) {
    SKIP_WITHOUT_RUST();
    Threading::ThreadPool pool(1U);
    const auto job = DatabaseBuildJob::StartUpdate(pool, nullptr, {}, {}, Fixed());
    job->Wait();
    BuildResult result;
    PoseDatabase database;
    ASSERT_TRUE(job->Take(result, database));
    EXPECT_EQ(result.code, BuildCode::NotLoaded);
}

} // namespace
} // namespace AE::PoseDrive
