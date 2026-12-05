// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_database_builder.h"

#include "animation_clip_asset.h"
#include "posedrive_search.h"

#include <cmath>
#include <cstring>
#include <filesystem>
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

Math::Quaternion YawQuarterTurn() {
    const float half = std::numbers::pi_v<float> / 4.0F;
    return Math::Quaternion{0.0F, std::sin(half), 0.0F, std::cos(half)};
}

/// Three seconds of a two-bone character: the Hips walk along +z at one metre per second, the LeftFoot hangs 0.2 m to
/// the side of the Hips. `yaw` turns the whole character a quarter turn about +Y.
AnimationClipAsset MakeWalkClip(const std::string& id = "walk", const bool yaw = false) {
    AnimationClipAsset clip;
    clip.clipId = id;
    clip.durationSeconds = 3.0;
    clip.conformed = true;
    const Math::Quaternion rotation = yaw ? YawQuarterTurn() : Math::Quaternion{};
    clip.rest = {AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, rotation, {1.0F, 1.0F, 1.0F}},
                 AnimationAssetRestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const AnimationAssetPose start{{0.0F, 1.0F, 0.0F}, rotation, {1.0F, 1.0F, 1.0F}};
    const AnimationAssetPose end{{0.0F, 1.0F, 3.0F}, rotation, {1.0F, 1.0F, 1.0F}};
    clip.bones = {AnimationAssetBoneTrack{"Hips", {{0.0, start}, {3.0, end}}}};
    return clip;
}

PoseSchema WalkSchema() {
    PoseSchema schema;
    schema.id = "walk-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk", "stop"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds = {0.2F};
    schema.channels = {foot, velocity, path};
    return schema;
}

BuildResult Build(const PoseSchema& schema, const std::vector<BuildClip>& clips, PoseDatabase& database,
                  const BuildOptions& options = {}) {
    return BuildPoseDatabase(schema, clips, options, database);
}

TEST(PoseDriveBuilderTest, BuildsRowsFromAWalk) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    PoseDatabase database;
    const BuildResult result = Build(WalkSchema(), {BuildClip{&clip, false, 0U, {}}}, database);
    ASSERT_TRUE(result.IsOk()) << result.message;

    // 3 s at 30 Hz is 91 samples; the last 6 look 0.2 s past the end of a clip that does not loop and are dropped.
    EXPECT_EQ(result.samples, 85U);
    EXPECT_EQ(result.droppedSamples, 6U);
    EXPECT_EQ(database.SampleCount(), 85U);
    EXPECT_EQ(database.Dimensions(), 3U + 3U + 2U);
    ASSERT_EQ(database.Clips().size(), 1U);
    EXPECT_EQ(database.Clips()[0].id, "walk");

    // Everything is constant along a steady walk, so the stored means are the values themselves: the foot is 0.2 m
    // to the side and 0.9 m below the root, the root moves 1 m/s straight ahead, and in 0.2 s it is 0.2 m ahead.
    EXPECT_NEAR(std::fabs(database.Dimension(0U).mean), 0.2F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(1U).mean, -0.9F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(2U).mean, 0.0F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(3U).mean, 0.0F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(4U).mean, 0.0F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(5U).mean, 1.0F, 1.0e-3F);
    EXPECT_NEAR(database.Dimension(6U).mean, 0.0F, 1.0e-4F);
    EXPECT_NEAR(database.Dimension(7U).mean, 0.2F, 1.0e-3F);

    // Times run from the start of the clip at the schema's rate.
    EXPECT_EQ(database.Sample(0U).time, 0.0F);
    EXPECT_NEAR(database.Sample(84U).time, 84.0F / 30.0F, 1.0e-5F);
}

TEST(PoseDriveBuilderTest, ALoopingClipKeepsEverySample) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    PoseDatabase database;
    const BuildResult result = Build(WalkSchema(), {BuildClip{&clip, true, 0U, {}}}, database);
    ASSERT_TRUE(result.IsOk()) << result.message;
    EXPECT_EQ(result.samples, 90U);
    EXPECT_EQ(result.droppedSamples, 0U);
    EXPECT_TRUE(database.Clips()[0].looping);
}

TEST(PoseDriveBuilderTest, FeaturesAreInTheRootFrameWhateverTheHeading) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset ahead = MakeWalkClip("ahead", false);
    const AnimationClipAsset turned = MakeWalkClip("turned", true);
    PoseDatabase a;
    PoseDatabase b;
    ASSERT_TRUE(Build(WalkSchema(), {BuildClip{&ahead, true, 0U, {}}}, a).IsOk());
    ASSERT_TRUE(Build(WalkSchema(), {BuildClip{&turned, true, 0U, {}}}, b).IsOk());
    // The turned character walks along +x instead, but it sees the same pose and the same motion.
    ASSERT_EQ(a.Dimensions(), b.Dimensions());
    for (std::uint32_t d = 0U; d < a.Dimensions(); ++d) {
        EXPECT_NEAR(a.Dimension(d).mean, b.Dimension(d).mean, 2.0e-3F) << "dimension " << d;
    }
}

TEST(PoseDriveBuilderTest, TagsFollowTheClipAndItsRanges) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    BuildClip entry{&clip, true, 0b01U, {TagRange{2.0F, 3.0F, 0b10U}}};
    PoseDatabase database;
    ASSERT_TRUE(Build(WalkSchema(), {entry}, database).IsOk());
    EXPECT_EQ(database.Sample(0U).tags, 0b01U);
    EXPECT_EQ(database.Sample(59U).tags, 0b01U);
    EXPECT_EQ(database.Sample(60U).tags, 0b11U);
    EXPECT_EQ(database.Sample(89U).tags, 0b11U);
}

TEST(PoseDriveBuilderTest, TheSameInputBuildsTheSameBytes) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset one = MakeWalkClip("one");
    const AnimationClipAsset two = MakeWalkClip("two", true);
    const std::vector<BuildClip> clips{BuildClip{&one, true, 1U, {}}, BuildClip{&two, false, 2U, {}}};
    PoseDatabase first;
    PoseDatabase second;
    ASSERT_TRUE(Build(WalkSchema(), clips, first).IsOk());
    ASSERT_TRUE(Build(WalkSchema(), clips, second).IsOk());
    ASSERT_EQ(first.Image().size(), second.Image().size());
    EXPECT_EQ(std::memcmp(first.Image().data(), second.Image().data(), first.Image().size()), 0);
    EXPECT_EQ(first.Clips().size(), 2U);
    EXPECT_EQ(first.Sample(first.SampleCount() - 1U).clip, 1U);
}

TEST(PoseDriveBuilderTest, EveryQuantizationBuildsAndStaysClose) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    PoseDatabase exact;
    ASSERT_TRUE(Build(WalkSchema(), {BuildClip{&clip, true, 0U, {}}}, exact).IsOk());
    for (const Native::Quantization quantization : {Native::Quantization::Float16, Native::Quantization::UInt8}) {
        BuildOptions options;
        options.quantization = quantization;
        PoseDatabase small;
        ASSERT_TRUE(Build(WalkSchema(), {BuildClip{&clip, true, 0U, {}}}, small, options).IsOk());
        EXPECT_LT(small.Image().size(), exact.Image().size() + 1U);
        std::vector<float> a(exact.Dimensions());
        std::vector<float> b(small.Dimensions());
        for (std::uint32_t i = 0U; i < exact.SampleCount(); i += 7U) {
            ASSERT_TRUE(exact.ReadRow(i, a));
            ASSERT_TRUE(small.ReadRow(i, b));
            for (std::size_t d = 0U; d < a.size(); ++d) {
                EXPECT_NEAR(a[d], b[d], 0.05F);
            }
        }
    }
}

TEST(PoseDriveBuilderTest, TierOptionsComeFromTheConfig) {
    PoseDriveConfig config;
    config.database.maxSamples = 1234U;
    PerformanceTier tier;
    tier.quantization = FeatureQuantization::UInt8;
    tier.maxFeatureDimensions = 32U;
    const BuildOptions options = MakeBuildOptions(config, tier);
    EXPECT_EQ(options.quantization, Native::Quantization::UInt8);
    EXPECT_EQ(options.maxDimensions, 32U);
    EXPECT_EQ(options.maxSamples, 1234U);
}

TEST(PoseDriveBuilderTest, RefusesWhatItCannotBuild) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    PoseDatabase database;

    EXPECT_EQ(Build(WalkSchema(), {}, database).code, BuildCode::NoClips);
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{nullptr, false, 0U, {}}}, database).code, BuildCode::InvalidClip);

    PoseSchema invalid = WalkSchema();
    invalid.id = "Bad Id";
    EXPECT_EQ(Build(invalid, {BuildClip{&clip, false, 0U, {}}}, database).code, BuildCode::InvalidSchema);

    AnimationClipAsset notConformed = clip;
    notConformed.conformed = false;
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&notConformed, false, 0U, {}}}, database).code, BuildCode::ClipNotConformed);
    BuildOptions lenient;
    lenient.requireConformed = false;
    EXPECT_TRUE(Build(WalkSchema(), {BuildClip{&notConformed, true, 0U, {}}}, database, lenient).IsOk());

    PoseSchema missing = WalkSchema();
    missing.channels[0].joint = "RightFoot";
    BuildResult result = Build(missing, {BuildClip{&clip, false, 0U, {}}}, database);
    EXPECT_EQ(result.code, BuildCode::MissingJoint);
    EXPECT_EQ(result.clipIndex, 0);

    AnimationClipAsset noRest = clip;
    noRest.rest.clear();
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&noRest, false, 0U, {}}}, database).code, BuildCode::InvalidClip);

    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&clip, false, 0b100U, {}}}, database).code, BuildCode::InvalidTags);
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&clip, false, 0U, {TagRange{0.0F, 1.0F, 0b100U}}}}, database).code,
              BuildCode::InvalidTags);
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&clip, false, 0U, {TagRange{2.0F, 1.0F, 1U}}}}, database).code,
              BuildCode::InvalidTags);

    BuildOptions small;
    small.maxDimensions = 4U;
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&clip, false, 0U, {}}}, database, small).code, BuildCode::TooManyDimensions);
    small = {};
    small.maxSamples = 50U;
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&clip, false, 0U, {}}}, database, small).code, BuildCode::TooManySamples);

    // A clip shorter than the trajectory it must look into has no sample whose whole row can be read.
    AnimationClipAsset blink = clip;
    blink.durationSeconds = 0.1;
    blink.bones[0].samples = {{0.0, blink.bones[0].samples[0].pose}};
    EXPECT_EQ(Build(WalkSchema(), {BuildClip{&blink, false, 0U, {}}}, database).code, BuildCode::NoUsableSamples);

    // A refused build leaves the output alone.
    EXPECT_FALSE(database.IsLoaded() && database.SampleCount() == 0U);
}

TEST(PoseDriveBuilderTest, ABuiltDatabaseSurvivesSaveAndLoad) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    PoseDatabase built;
    ASSERT_TRUE(Build(WalkSchema(), {BuildClip{&clip, false, 1U, {}}}, built).IsOk());
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "posedrive_built.pddb";
    ASSERT_TRUE(built.Save(path).IsOk());
    PoseDatabase loaded;
    const DatabaseResult result = PoseDatabase::Load(path, loaded);
    std::filesystem::remove(path);
    ASSERT_TRUE(result.IsOk()) << result.message;
    EXPECT_EQ(loaded.SampleCount(), built.SampleCount());
    EXPECT_EQ(loaded.Schema(), built.Schema());
    EXPECT_EQ(loaded.Clips(), built.Clips());
    std::vector<float> a(built.Dimensions());
    std::vector<float> b(built.Dimensions());
    ASSERT_TRUE(built.ReadRow(10U, a));
    ASSERT_TRUE(loaded.ReadRow(10U, b));
    EXPECT_EQ(a, b);
}

TEST(PoseDriveBuilderTest, AFixedIndexChoiceIsBuiltAndIsDeterministic) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    const std::vector<BuildClip> clips{BuildClip{&clip, true, 1U, {}}};
    const std::pair<IndexChoice, Native::IndexKind> cases[] = {{IndexChoice::Linear, Native::IndexKind::None},
                                                               {IndexChoice::KdTree, Native::IndexKind::KdTree},
                                                               {IndexChoice::VpTree, Native::IndexKind::VpTree}};
    for (const auto& [choice, kind] : cases) {
        BuildOptions options;
        options.index = choice;
        PoseDatabase first;
        PoseDatabase second;
        const BuildResult one = Build(WalkSchema(), clips, first, options);
        ASSERT_TRUE(one.IsOk()) << one.message;
        ASSERT_TRUE(Build(WalkSchema(), clips, second, options).IsOk());
        EXPECT_EQ(one.index, kind);
        EXPECT_EQ(first.Index(), kind);
        EXPECT_TRUE(one.timings.empty());
        ASSERT_EQ(first.Image().size(), second.Image().size());
        EXPECT_EQ(std::memcmp(first.Image().data(), second.Image().data(), first.Image().size()), 0);
    }
}

TEST(PoseDriveBuilderTest, AutoRecordsExactTimingsAndTheChosenIndexAgreesWithTheScan) {
    SKIP_WITHOUT_RUST();
    const AnimationClipAsset clip = MakeWalkClip();
    const std::vector<BuildClip> clips{BuildClip{&clip, true, 1U, {}}};
    BuildOptions options;
    options.index = IndexChoice::Auto;
    PoseDatabase database;
    const BuildResult result = Build(WalkSchema(), clips, database, options);
    ASSERT_TRUE(result.IsOk()) << result.message;
    EXPECT_GE(result.timings.size(), 2U);
    for (const BackendTiming& timing : result.timings) {
        EXPECT_TRUE(timing.exact);
        EXPECT_GE(timing.medianMicroseconds, 0.0);
    }
    EXPECT_EQ(database.Index(), result.index);

    std::vector<float> features(database.Dimensions());
    for (std::uint32_t row = 0U; row < database.SampleCount(); row += 7U) {
        ASSERT_TRUE(database.ReadRow(row, features));
        std::vector<SearchHit> scan(4U);
        std::vector<SearchHit> chosen(4U);
        const SearchQuery linear{features, 4U, {}, Native::SearchBackend::Linear, Native::Kernel::Auto};
        const SearchQuery fromFile{features, 4U, {}, Native::SearchBackend::FromFile, Native::Kernel::Auto};
        const SearchOutcome a = SearchPoseDatabase(database, linear, scan);
        const SearchOutcome b = SearchPoseDatabase(database, fromFile, chosen);
        ASSERT_TRUE(a.IsOk()) << a.message;
        ASSERT_TRUE(b.IsOk()) << b.message;
        ASSERT_EQ(a.found, b.found);
        for (std::uint32_t i = 0U; i < a.found; ++i) {
            EXPECT_EQ(scan[i].row, chosen[i].row);
        }
    }
}

} // namespace
} // namespace AE::PoseDrive
