// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_schema.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

std::filesystem::path PluginRoot() {
    return std::filesystem::path(__FILE__).parent_path().parent_path();
}

PoseSchema MinimalSchema() {
    PoseSchema schema;
    schema.id = "test";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"a", "b"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    schema.channels = {foot};
    return schema;
}

void ExpectRejected(const PoseSchema& schema, SchemaCode code, const std::string& field) {
    const SchemaResult result = ValidatePoseSchema(schema);
    EXPECT_EQ(result.code, code) << result.field << ": " << result.message;
    EXPECT_EQ(result.field, field);
}

TEST(PoseDriveSchemaTest, TheShippedSchemaLoadsAndCompiles) {
    PoseSchema schema;
    const SchemaResult loaded = LoadPoseSchema(PluginRoot() / "Config" / "posedrive.schema.json", schema);
    ASSERT_TRUE(loaded.IsValid()) << loaded.field << ": " << loaded.message;
    EXPECT_EQ(schema.id, "humanoid-locomotion");

    CompiledSchema compiled;
    const SchemaResult result = CompilePoseSchema(schema, compiled);
    ASSERT_TRUE(result.IsValid()) << result.field << ": " << result.message;
    // 3 positions (3) + 2 velocities (3) + root velocity (3) + 3 trajectory positions (2) + 3 facings (2).
    EXPECT_EQ(compiled.dimensions, 3U * 3U + 2U * 3U + 3U + 3U * 2U + 3U * 2U);
    EXPECT_EQ(compiled.joints.size(), 3U);
    EXPECT_NE(compiled.layoutHash, 0U);
    EXPECT_LE(compiled.dimensions, kMaximumFeatureDimensions);
}

TEST(PoseDriveSchemaTest, CompilingExpandsOffsetsIntoSamples) {
    PoseSchema schema = MinimalSchema();
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds = {-0.1F, 0.2F};
    schema.channels.push_back(path);

    CompiledSchema compiled;
    ASSERT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    ASSERT_EQ(compiled.blocks.size(), 3U);
    EXPECT_EQ(compiled.blocks[1].offsetSamples, -3);
    EXPECT_EQ(compiled.blocks[2].offsetSamples, 6);
    EXPECT_EQ(compiled.dimensions, 3U + 2U + 2U);
}

TEST(PoseDriveSchemaTest, TheLayoutHashFollowsWhatARowMeans) {
    CompiledSchema base;
    ASSERT_TRUE(CompilePoseSchema(MinimalSchema(), base).IsValid());

    CompiledSchema again;
    ASSERT_TRUE(CompilePoseSchema(MinimalSchema(), again).IsValid());
    EXPECT_EQ(base.layoutHash, again.layoutHash);

    PoseSchema other = MinimalSchema();
    other.channels[0].joint = "RightFoot";
    CompiledSchema changedJoint;
    ASSERT_TRUE(CompilePoseSchema(other, changedJoint).IsValid());
    EXPECT_NE(base.layoutHash, changedJoint.layoutHash);

    other = MinimalSchema();
    other.sampleRate = 60.0F;
    CompiledSchema changedRate;
    ASSERT_TRUE(CompilePoseSchema(other, changedRate).IsValid());
    EXPECT_NE(base.layoutHash, changedRate.layoutHash);

    // Weights and tag names do not change what a row means in layout terms; the weight is stored per dimension.
    other = MinimalSchema();
    other.tags = {"x"};
    CompiledSchema changedTags;
    ASSERT_TRUE(CompilePoseSchema(other, changedTags).IsValid());
    EXPECT_EQ(base.layoutHash, changedTags.layoutHash);
}

TEST(PoseDriveSchemaTest, RejectsInvalidSchemas) {
    PoseSchema schema = MinimalSchema();
    schema.id = "Bad Id";
    ExpectRejected(schema, SchemaCode::InvalidIdentifier, "id");

    schema = MinimalSchema();
    schema.rootJoint.clear();
    ExpectRejected(schema, SchemaCode::InvalidIdentifier, "rootJoint");

    schema = MinimalSchema();
    schema.sampleRate = 0.0F;
    ExpectRejected(schema, SchemaCode::OutOfRange, "sampleRate");

    schema = MinimalSchema();
    schema.channels[0].joint.clear();
    ExpectRejected(schema, SchemaCode::InvalidIdentifier, "channels[0].joint");

    schema = MinimalSchema();
    schema.channels.push_back(schema.channels[0]);
    ExpectRejected(schema, SchemaCode::DuplicateName, "channels[1].id");

    schema = MinimalSchema();
    schema.tags = {"a", "a"};
    EXPECT_EQ(ValidatePoseSchema(schema).code, SchemaCode::DuplicateName);

    schema = MinimalSchema();
    schema.channels.clear();
    EXPECT_FALSE(ValidatePoseSchema(schema).IsValid());
}

TEST(PoseDriveSchemaTest, OffsetsMustLandOnASample) {
    PoseSchema schema = MinimalSchema();
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds = {0.05F};  // 1.5 samples at 30 Hz
    schema.channels.push_back(path);
    CompiledSchema compiled;
    const SchemaResult result = CompilePoseSchema(schema, compiled);
    EXPECT_EQ(result.code, SchemaCode::OffsetNotOnSamplePeriod);
    EXPECT_EQ(compiled.dimensions, 0U);
}

TEST(PoseDriveSchemaTest, TooManyDimensionsIsRefused) {
    PoseSchema schema = MinimalSchema();
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds.clear();
    for (int i = 0; i < 16; ++i) {
        path.offsetsSeconds.push_back(static_cast<float>(i) / 30.0F);
    }
    for (int i = 0; i < 10; ++i) {
        path.id = "path" + std::to_string(i);
        schema.channels.push_back(path);
    }
    CompiledSchema compiled;
    EXPECT_EQ(CompilePoseSchema(schema, compiled).code, SchemaCode::TooManyDimensions);
}

TEST(PoseDriveSchemaTest, ParsingIsStrict) {
    PoseSchema schema;
    EXPECT_EQ(ParsePoseSchema("not json", schema).code, SchemaCode::ParseError);
    EXPECT_EQ(ParsePoseSchema("[]", schema).code, SchemaCode::WrongType);
    EXPECT_EQ(ParsePoseSchema(R"({"schemaVersion":2,"id":"a","sampleRate":30,"rootJoint":"Hips","channels":[]})", schema).code,
              SchemaCode::UnsupportedSchema);
    EXPECT_EQ(ParsePoseSchema(R"({"schemaVersion":1,"id":"a","sampleRate":30,"rootJoint":"Hips","extra":1,"channels":[]})", schema).code,
              SchemaCode::UnknownField);

    const std::string channelBase = R"({"schemaVersion":1,"id":"a","sampleRate":30,"rootJoint":"Hips","channels":[)";
    EXPECT_EQ(ParsePoseSchema(channelBase + R"({"id":"c","kind":"nope"}]})", schema).code, SchemaCode::OutOfRange);
    EXPECT_EQ(ParsePoseSchema(channelBase + R"({"id":"c","kind":"rootVelocity","bogus":1}]})", schema).code,
              SchemaCode::UnknownField);
    EXPECT_EQ(ParsePoseSchema(channelBase + R"({"id":"c","kind":"rootVelocity","offsets":["x"]}]})", schema).code,
              SchemaCode::WrongType);
    EXPECT_EQ(ParsePoseSchema(channelBase + R"({"id":"c","kind":"rootVelocity","offsets":[99]}]})", schema).code,
              SchemaCode::OutOfRange);
    EXPECT_EQ(ParsePoseSchema(channelBase + R"({"id":"c","kind":"rootVelocity","offsets":[]}]})", schema).code,
              SchemaCode::OutOfRange);
    EXPECT_TRUE(schema.channels.empty()) << "a refused parse leaves the output alone";

    ASSERT_TRUE(ParsePoseSchema(channelBase + R"({"id":"c","kind":"rootVelocity"}]})", schema).IsValid());
    EXPECT_EQ(schema.channels.size(), 1U);
    EXPECT_EQ(schema.channels[0].offsetsSeconds, std::vector<float>{0.0F});
}

TEST(PoseDriveSchemaTest, MissingFileIsReported) {
    PoseSchema schema;
    EXPECT_EQ(LoadPoseSchema(PluginRoot() / "Config" / "missing.schema.json", schema).code, SchemaCode::FileNotFound);
}

} // namespace
} // namespace AE::PoseDrive
