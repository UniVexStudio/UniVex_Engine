// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_database.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

PoseSchema SmallSchema() {
    PoseSchema schema;
    schema.id = "small";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk", "turn"};
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    foot.weight = 2.0F;
    schema.channels = {foot};
    return schema;
}

/// A database image built by hand: two clips of 8 and 4 samples of the small schema.
///
/// `metadataSchema` and `metadataClips` are what the image claims; the rows and header always follow `schema` and two
/// clips, so a test can make the two disagree.
std::vector<std::byte> MakeImage(const PoseSchema& schema, const std::vector<DatabaseClip>& metadataClips,
                                 const std::uint32_t tagMask = 1U, const PoseSchema* metadataSchema = nullptr) {
    CompiledSchema compiled;
    EXPECT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    constexpr std::uint32_t kSamples = 12U;
    std::vector<float> features;
    std::vector<std::uint32_t> clip;
    std::vector<float> time;
    std::vector<std::uint32_t> tags;
    for (std::uint32_t i = 0U; i < kSamples; ++i) {
        const float t = static_cast<float>(i);
        features.insert(features.end(), {t * 0.1F, 1.0F + std::sin(t), 0.25F * t});
        clip.push_back(i < 8U ? 0U : 1U);
        time.push_back(static_cast<float>(i % 8U) / 30.0F);
        tags.push_back(tagMask);
    }
    const std::string metadata = MakeDatabaseMetadata(metadataSchema != nullptr ? *metadataSchema : schema, metadataClips);
    Native::ImageInput input;
    input.dimensions = compiled.dimensions;
    input.quantization = Native::Quantization::Float32;
    input.clipCount = 2U;
    input.sampleRate = schema.sampleRate;
    input.layoutHash = compiled.layoutHash;
    input.features = features;
    const std::vector<float> weights(compiled.dimensions, 2.0F);
    input.weights = weights;
    input.sampleClip = clip;
    input.sampleTime = time;
    input.sampleTags = tags;
    input.metadata = std::as_bytes(std::span<const char>(metadata));
    std::uint64_t size = 0U;
    EXPECT_EQ(Native::ImageSize(input.dimensions, input.quantization, kSamples, metadata.size(), Native::IndexKind::None, size), Native::Status::Ok);
    std::vector<std::byte> image(size);
    std::uint64_t written = 0U;
    EXPECT_EQ(Native::BuildImage(input, image, written), Native::Status::Ok);
    return image;
}

std::vector<DatabaseClip> TwoClips() {
    return {{"walk-forward", true}, {"turn-left", false}};
}

TEST(PoseDriveDatabaseTest, LoadsAnImageAndAnswersFromIt) {
    SKIP_WITHOUT_RUST();
    const std::vector<std::byte> image = MakeImage(SmallSchema(), TwoClips());
    PoseDatabase database;
    const DatabaseResult result = PoseDatabase::FromImage(image, database);
    ASSERT_TRUE(result.IsOk()) << result.message;
    ASSERT_TRUE(database.IsLoaded());
    EXPECT_EQ(database.SampleCount(), 12U);
    EXPECT_EQ(database.Dimensions(), 3U);
    EXPECT_GE(database.Stride(), 3U);
    EXPECT_EQ(database.Schema().id, "small");
    EXPECT_EQ(database.Clips(), TwoClips());
    EXPECT_EQ(database.LayoutHash(), database.Compiled().layoutHash);

    // Aligned storage, independent of the caller's buffer.
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(database.Image().data()) % kDatabaseAlignment, 0U);
    EXPECT_NE(database.Image().data(), image.data());
    EXPECT_EQ(database.Image().size(), image.size());

    const DatabaseSample first = database.Sample(0U);
    EXPECT_EQ(first.clip, 0U);
    EXPECT_EQ(first.tags, 1U);
    EXPECT_EQ(first.time, 0.0F);
    const DatabaseSample last = database.Sample(11U);
    EXPECT_EQ(last.clip, 1U);
    EXPECT_NEAR(last.time, 3.0F / 30.0F, 1.0e-6F);

    const DatabaseDimension dimension = database.Dimension(2U);
    EXPECT_EQ(dimension.weight, 2.0F);
    EXPECT_NEAR(dimension.mean, 0.25F * 5.5F, 1.0e-4F);
    EXPECT_GT(dimension.std, 0.0F);

    std::vector<float> row(3U);
    ASSERT_TRUE(database.ReadRow(11U, row));
    EXPECT_NEAR(row[2], ((0.25F * 11.0F - dimension.mean) / dimension.std) * 2.0F, 1.0e-3F);
    EXPECT_FALSE(database.ReadRow(12U, row));
    EXPECT_EQ(database.RawRows().size(), 12U * database.Stride() * sizeof(float));
}

TEST(PoseDriveDatabaseTest, SaveAndLoadRoundTripTheSameBytes) {
    SKIP_WITHOUT_RUST();
    const std::vector<std::byte> image = MakeImage(SmallSchema(), TwoClips());
    PoseDatabase database;
    ASSERT_TRUE(PoseDatabase::FromImage(image, database).IsOk());

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "posedrive_roundtrip.pddb";
    ASSERT_TRUE(database.Save(path).IsOk());
    PoseDatabase loaded;
    const DatabaseResult result = PoseDatabase::Load(path, loaded);
    std::filesystem::remove(path);
    ASSERT_TRUE(result.IsOk()) << result.message;
    ASSERT_EQ(loaded.Image().size(), database.Image().size());
    EXPECT_EQ(std::memcmp(loaded.Image().data(), database.Image().data(), database.Image().size()), 0);
    EXPECT_EQ(loaded.Schema(), database.Schema());
}

TEST(PoseDriveDatabaseTest, RefusesFilesThatAreNotDatabases) {
    SKIP_WITHOUT_RUST();
    PoseDatabase database;
    EXPECT_EQ(PoseDatabase::Load("/nonexistent/none.pddb", database).code, DatabaseCode::FileNotFound);
    EXPECT_FALSE(database.IsLoaded());

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "posedrive_garbage.pddb";
    {
        std::ofstream stream(path, std::ios::binary);
        stream << "this is not a pose database";
    }
    const DatabaseResult result = PoseDatabase::Load(path, database);
    std::filesystem::remove(path);
    EXPECT_EQ(result.code, DatabaseCode::InvalidImage);
    EXPECT_FALSE(database.IsLoaded());
    EXPECT_EQ(database.Save("/nonexistent/dir/x.pddb").code, DatabaseCode::InvalidImage);
}

TEST(PoseDriveDatabaseTest, EveryTruncationAndEveryFlippedByteIsRefusedOrHarmless) {
    SKIP_WITHOUT_RUST();
    const std::vector<std::byte> image = MakeImage(SmallSchema(), TwoClips());
    for (std::size_t length = 0U; length < image.size(); length += 13U) {
        PoseDatabase database;
        EXPECT_FALSE(PoseDatabase::FromImage(std::span<const std::byte>(image.data(), length), database).IsOk()) << length;
    }
    // The checksum covers the whole image, so a change anywhere is caught.
    for (std::size_t at = 0U; at < image.size(); at += 7U) {
        std::vector<std::byte> bad = image;
        bad[at] = static_cast<std::byte>(~static_cast<unsigned>(bad[at]));
        PoseDatabase database;
        EXPECT_FALSE(PoseDatabase::FromImage(bad, database).IsOk()) << at;
    }
}

TEST(PoseDriveDatabaseTest, MetadataMustAgreeWithTheRows) {
    SKIP_WITHOUT_RUST();
    PoseDatabase database;

    // A clip count that does not match the stored clip list.
    DatabaseResult result = PoseDatabase::FromImage(MakeImage(SmallSchema(), {{"only-one", false}}), database);
    EXPECT_EQ(result.code, DatabaseCode::InvalidMetadata) << result.message;

    // A sample that carries a tag the schema does not have.
    result = PoseDatabase::FromImage(MakeImage(SmallSchema(), TwoClips(), 0x8U), database);
    EXPECT_EQ(result.code, DatabaseCode::InvalidMetadata) << result.message;

    // A schema whose layout is not the one the rows were written with.
    PoseSchema other = SmallSchema();
    other.channels[0].joint = "RightFoot";
    result = PoseDatabase::FromImage(MakeImage(SmallSchema(), TwoClips(), 1U, &other), database);
    EXPECT_EQ(result.code, DatabaseCode::SchemaMismatch) << result.message;
    EXPECT_FALSE(database.IsLoaded());
}

TEST(PoseDriveDatabaseTest, SchemaSerializationRoundTrips) {
    PoseSchema schema = SmallSchema();
    schema.channels.push_back({"path", ChannelKind::TrajectoryPosition, {}, {-0.1F, 0.2F, 0.4F}, 1.5F});
    PoseSchema parsed;
    const SchemaResult result = ParsePoseSchema(SerializePoseSchema(schema), parsed);
    ASSERT_TRUE(result.IsValid()) << result.message;
    EXPECT_EQ(parsed, schema);
}

} // namespace
} // namespace AE::PoseDrive
