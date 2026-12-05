// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_native.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive::Native {
namespace {

#define SKIP_WITHOUT_RUST()                                  \
    if (!IsAvailable()) {                                    \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

// A character walking along +z at one metre per second, facing +z, with one joint 0.5 m to its left and 1 m up.
struct Walk final {
    static constexpr std::uint32_t kSamples = 12U;
    std::vector<float> rootPosition;
    std::vector<float> rootForward;
    std::vector<float> jointPosition;

    Walk() {
        for (std::uint32_t i = 0; i < kSamples; ++i) {
            const float z = static_cast<float>(i) / 10.0F;  // 10 Hz
            rootPosition.insert(rootPosition.end(), {0.0F, 0.0F, z});
            rootForward.insert(rootForward.end(), {0.0F, 1.0F});
            jointPosition.insert(jointPosition.end(), {0.5F, 1.0F, z});
        }
    }

    [[nodiscard]] ClipSamples View(const bool looping) const {
        return {kSamples, 1U, looping, rootPosition, rootForward, jointPosition};
    }
};

std::vector<FeatureBlock> Blocks() {
    return {{ChannelKind::JointPosition, 0U, 0, 1.0F},
            {ChannelKind::RootVelocity, 0U, 0, 1.0F},
            {ChannelKind::TrajectoryPosition, 0U, 3, 1.0F}};
}

TEST(PoseDriveNativeTest, ReportsDimensions) {
    SKIP_WITHOUT_RUST();
    const std::vector<FeatureBlock> blocks = Blocks();
    std::uint32_t dimensions = 0U;
    ASSERT_EQ(FeatureDimensions(blocks, dimensions), Status::Ok);
    EXPECT_EQ(dimensions, 3U + 3U + 2U);
    EXPECT_EQ(FeatureDimensions({}, dimensions), Status::BadArgument);
}

TEST(PoseDriveNativeTest, ExtractsRowsInTheRootFrame) {
    SKIP_WITHOUT_RUST();
    const Walk walk;
    ExtractedRows rows;
    const std::vector<FeatureBlock> blocks = Blocks();
    ASSERT_EQ(ExtractClip(blocks, walk.View(false), 10.0F, rows), Status::Ok);
    ASSERT_EQ(rows.valid.size(), Walk::kSamples);
    ASSERT_EQ(rows.features.size(), Walk::kSamples * 8U);

    const float* row = rows.features.data() + 4U * 8U;
    EXPECT_EQ(rows.valid[4], 1U);
    // The joint is 0.5 m to the side, 1 m up and level with the root; "x" is across, "z" ahead.
    EXPECT_NEAR(std::fabs(row[0]), 0.5F, 1.0e-5F);
    EXPECT_NEAR(row[1], 1.0F, 1.0e-5F);
    EXPECT_NEAR(row[2], 0.0F, 1.0e-5F);
    // One metre per second straight ahead.
    EXPECT_NEAR(row[3], 0.0F, 1.0e-4F);
    EXPECT_NEAR(row[4], 0.0F, 1.0e-4F);
    EXPECT_NEAR(row[5], 1.0F, 1.0e-4F);
    // Three samples (0.3 s) on, the root is 0.3 m ahead.
    EXPECT_NEAR(row[6], 0.0F, 1.0e-4F);
    EXPECT_NEAR(row[7], 0.3F, 1.0e-4F);
}

TEST(PoseDriveNativeTest, RowsPastTheEndOfAnOpenClipAreInvalidAndALoopWraps) {
    SKIP_WITHOUT_RUST();
    const Walk walk;
    const std::vector<FeatureBlock> blocks = Blocks();
    ExtractedRows open;
    ASSERT_EQ(ExtractClip(blocks, walk.View(false), 10.0F, open), Status::Ok);
    EXPECT_EQ(open.valid[Walk::kSamples - 1U], 0U);
    EXPECT_EQ(open.valid[Walk::kSamples - 3U], 0U);
    EXPECT_EQ(open.valid[Walk::kSamples - 4U], 1U);

    ExtractedRows loop;
    ASSERT_EQ(ExtractClip(blocks, walk.View(true), 10.0F, loop), Status::Ok);
    for (const std::uint8_t flag : loop.valid) {
        EXPECT_EQ(flag, 1U);
    }
}

TEST(PoseDriveNativeTest, ExtractionRefusesBadInput) {
    SKIP_WITHOUT_RUST();
    Walk walk;
    ExtractedRows rows;
    const std::vector<FeatureBlock> blocks = Blocks();
    EXPECT_EQ(ExtractClip(blocks, walk.View(false), 0.0F, rows), Status::BadArgument);

    std::vector<FeatureBlock> badJoint = blocks;
    badJoint[0].jointIndex = 4U;
    EXPECT_EQ(ExtractClip(badJoint, walk.View(false), 10.0F, rows), Status::BadArgument);
    EXPECT_TRUE(rows.features.empty());

    walk.rootPosition[4] = std::nanf("");
    EXPECT_NE(ExtractClip(blocks, walk.View(false), 10.0F, rows), Status::Ok);
}

struct Image final {
    std::vector<float> features;
    std::vector<float> weights;
    std::vector<std::uint32_t> clips;
    std::vector<float> times;
    std::vector<std::uint32_t> tags;
    std::vector<std::byte> metadata;
    std::uint32_t dimensions = 3U;

    Image() : weights{1.0F, 2.0F, 0.5F}, metadata{std::byte{'{'}, std::byte{'}'}} {
        for (std::uint32_t i = 0; i < 40U; ++i) {
            const float t = static_cast<float>(i);
            features.insert(features.end(), {t, std::sin(t) * 3.0F, 7.0F});  // the third dimension is constant
            clips.push_back(i < 20U ? 0U : 1U);
            times.push_back(static_cast<float>(i % 20U) / 30.0F);
            tags.push_back(i % 3U);
        }
    }

    [[nodiscard]] ImageInput Input(const Quantization quantization) const {
        return {dimensions, quantization, 2U, 30.0F, 0xABCDEF0123456789ULL, features, weights, clips, times, tags,
                metadata, IndexKind::None, {}};
    }

    [[nodiscard]] std::vector<std::byte> Build(const Quantization quantization) const {
        std::uint64_t size = 0U;
        EXPECT_EQ(ImageSize(dimensions, quantization, 40U, metadata.size(), IndexKind::None, size), Status::Ok);
        std::vector<std::byte> bytes(size);
        std::uint64_t written = 0U;
        EXPECT_EQ(BuildImage(Input(quantization), bytes, written), Status::Ok);
        EXPECT_EQ(written, size);
        return bytes;
    }
};

TEST(PoseDriveNativeTest, BuildsAValidatingImageForEveryQuantization) {
    SKIP_WITHOUT_RUST();
    const Image source;
    for (const Quantization quantization : {Quantization::Float32, Quantization::Float16, Quantization::UInt8}) {
        const std::vector<std::byte> bytes = source.Build(quantization);
        ImageInfo info;
        ASSERT_EQ(ValidateImage(bytes, info), Status::Ok) << static_cast<int>(quantization);
        EXPECT_EQ(info.sampleCount, 40U);
        EXPECT_EQ(info.dimensions, 3U);
        EXPECT_EQ(info.clipCount, 2U);
        EXPECT_EQ(info.quantization, quantization);
        EXPECT_EQ(info.layoutHash, 0xABCDEF0123456789ULL);
        EXPECT_EQ(info.totalBytes, bytes.size());
        EXPECT_GE(info.stride, 3U);
        EXPECT_EQ(info.featureOffset % 64U, 0U);
        EXPECT_EQ(info.metadataBytes, 2U);
    }
}

TEST(PoseDriveNativeTest, RowsAreNormalizedAndWeighted) {
    SKIP_WITHOUT_RUST();
    const Image source;
    const std::vector<std::byte> bytes = source.Build(Quantization::Float32);
    std::vector<float> first(3U);
    std::vector<float> last(3U);
    ASSERT_EQ(ReadRow(bytes, 0U, first), Status::Ok);
    ASSERT_EQ(ReadRow(bytes, 39U, last), Status::Ok);
    // The first dimension climbs from 0 to 39, so it normalizes to a symmetric range, scaled by its weight 1.
    EXPECT_LT(first[0], 0.0F);
    EXPECT_GT(last[0], 0.0F);
    EXPECT_NEAR(first[0], -last[0], 1.0e-3F);
    // A constant dimension carries no information and stores zero.
    EXPECT_EQ(first[2], 0.0F);
    EXPECT_EQ(last[2], 0.0F);
    EXPECT_EQ(ReadRow(bytes, 40U, first), Status::BadArgument);
}

TEST(PoseDriveNativeTest, QuantizationStaysCloseToTheFloatRows) {
    SKIP_WITHOUT_RUST();
    const Image source;
    const std::vector<std::byte> exact = source.Build(Quantization::Float32);
    const std::vector<std::byte> half = source.Build(Quantization::Float16);
    const std::vector<std::byte> bytes = source.Build(Quantization::UInt8);
    EXPECT_LT(bytes.size(), exact.size());
    for (std::uint32_t row = 0U; row < 40U; ++row) {
        std::vector<float> a(3U);
        std::vector<float> b(3U);
        std::vector<float> c(3U);
        ASSERT_EQ(ReadRow(exact, row, a), Status::Ok);
        ASSERT_EQ(ReadRow(half, row, b), Status::Ok);
        ASSERT_EQ(ReadRow(bytes, row, c), Status::Ok);
        for (std::size_t d = 0U; d < 3U; ++d) {
            EXPECT_NEAR(a[d], b[d], 2.0e-3F * (1.0F + std::fabs(a[d])));
            EXPECT_NEAR(a[d], c[d], 0.02F * (1.0F + std::fabs(a[d])));
        }
    }
}

TEST(PoseDriveNativeTest, TheSameInputGivesTheSameBytes) {
    SKIP_WITHOUT_RUST();
    const Image source;
    EXPECT_EQ(source.Build(Quantization::Float32), source.Build(Quantization::Float32));
}

TEST(PoseDriveNativeTest, ValidationCatchesCorruption) {
    SKIP_WITHOUT_RUST();
    const Image source;
    const std::vector<std::byte> good = source.Build(Quantization::Float32);
    ImageInfo info;
    ASSERT_EQ(ValidateImage(good, info), Status::Ok);

    // A flipped byte anywhere in the image breaks the checksum or the structure.
    for (const std::size_t at : {std::size_t{0}, std::size_t{9}, static_cast<std::size_t>(info.featureOffset) + 5U,
                                 static_cast<std::size_t>(info.metadataOffset), good.size() - 1U}) {
        std::vector<std::byte> bad = good;
        bad[at] = static_cast<std::byte>(~static_cast<unsigned>(bad[at]));
        EXPECT_NE(ValidateImage(bad, info), Status::Ok) << "byte " << at;
    }
    // Truncation is refused at every length.
    for (std::size_t length = 0U; length < good.size(); length += 97U) {
        EXPECT_NE(ValidateImage(std::span<const std::byte>(good.data(), length), info), Status::Ok) << length;
    }
}

TEST(PoseDriveNativeTest, BuildingRefusesBadInput) {
    SKIP_WITHOUT_RUST();
    Image source;
    std::vector<std::byte> small(16U);
    std::uint64_t written = 0U;
    EXPECT_EQ(BuildImage(source.Input(Quantization::Float32), small, written), Status::CapacityTooSmall);

    source.features[5] = std::nanf("");
    std::uint64_t size = 0U;
    ASSERT_EQ(ImageSize(3U, Quantization::Float32, 40U, source.metadata.size(), IndexKind::None, size), Status::Ok);
    std::vector<std::byte> bytes(size);
    EXPECT_EQ(BuildImage(source.Input(Quantization::Float32), bytes, written), Status::NonFinite);

    source.features[5] = 0.0F;
    source.weights.pop_back();
    EXPECT_EQ(BuildImage(source.Input(Quantization::Float32), bytes, written), Status::BadArgument);
}

} // namespace
} // namespace AE::PoseDrive::Native
