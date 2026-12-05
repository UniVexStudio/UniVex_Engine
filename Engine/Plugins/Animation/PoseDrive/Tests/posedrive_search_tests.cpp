// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_search.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

constexpr std::uint32_t kDimensions = 20U;
constexpr std::uint32_t kSamples = 600U;

struct Random final {
    std::uint64_t state = 0x2545F4914F6CDD1DULL;
    float Next() {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return static_cast<float>(state >> 40U) / static_cast<float>(1U << 24U);
    }
};

PoseSchema SearchSchema() {
    PoseSchema schema;
    schema.id = "search";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"a", "b", "c"};
    // 20 dimensions: 6 joint positions (18) + a trajectory point (2).
    for (int i = 0; i < 6; ++i) {
        FeatureChannel channel;
        channel.id = "joint-" + std::to_string(i);
        channel.kind = ChannelKind::JointPosition;
        channel.joint = "Joint" + std::to_string(i);
        schema.channels.push_back(channel);
    }
    FeatureChannel path;
    path.id = "path";
    path.kind = ChannelKind::TrajectoryPosition;
    path.offsetsSeconds = {0.2F};
    schema.channels.push_back(path);
    return schema;
}

std::vector<float> RawFeatures(const std::uint32_t samples = kSamples) {
    Random random;
    std::vector<float> features;
    for (std::uint32_t s = 0U; s < samples; ++s) {
        for (std::uint32_t d = 0U; d < kDimensions; ++d) {
            features.push_back(random.Next() * 6.0F - 3.0F + static_cast<float>(d) * 0.5F);
        }
    }
    return features;
}

std::vector<std::byte> MakeImage(const std::vector<float>& features, const Native::Quantization quantization,
                                 const Native::IndexKind index) {
    const PoseSchema schema = SearchSchema();
    CompiledSchema compiled;
    EXPECT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    EXPECT_EQ(compiled.dimensions, kDimensions);
    const std::uint32_t samples = static_cast<std::uint32_t>(features.size() / kDimensions);
    std::vector<std::uint32_t> clip(samples, 0U);
    std::vector<float> time(samples);
    std::vector<std::uint32_t> tags(samples);
    for (std::uint32_t i = 0U; i < samples; ++i) {
        time[i] = static_cast<float>(i) / 30.0F;
        tags[i] = i % 4U;  // 0..3 over the schema's tags a and b
    }
    const std::vector<float> weights(kDimensions, 1.0F);
    const std::string metadata = MakeDatabaseMetadata(schema, {{"clip", false}});
    Native::ImageInput input;
    input.dimensions = kDimensions;
    input.quantization = quantization;
    input.clipCount = 1U;
    input.sampleRate = 30.0F;
    input.layoutHash = compiled.layoutHash;
    input.features = features;
    input.weights = weights;
    input.sampleClip = clip;
    input.sampleTime = time;
    input.sampleTags = tags;
    input.metadata = std::as_bytes(std::span<const char>(metadata));

    std::vector<std::uint32_t> storage;
    if (index != Native::IndexKind::None) {
        std::uint64_t indexBytes = 0U;
        EXPECT_EQ(Native::IndexSize(index, samples, indexBytes), Native::Status::Ok);
        storage.assign((indexBytes + 3U) / 4U, 0U);
        const std::span<std::byte> bytes(reinterpret_cast<std::byte*>(storage.data()), indexBytes);
        // The rows come from a plain image of the same data.
        std::uint64_t plainSize = 0U;
        EXPECT_EQ(Native::ImageSize(kDimensions, quantization, samples, metadata.size(), Native::IndexKind::None, plainSize), Native::Status::Ok);
        std::vector<std::byte> plain(plainSize);
        std::uint64_t written = 0U;
        EXPECT_EQ(Native::BuildImage(input, plain, written), Native::Status::Ok);
        std::vector<float> scratch(samples);
        EXPECT_EQ(Native::BuildIndex(plain, index, bytes, scratch), Native::Status::Ok);
        input.indexKind = index;
        input.index = bytes;
    }
    std::uint64_t size = 0U;
    EXPECT_EQ(Native::ImageSize(kDimensions, quantization, samples, metadata.size(), index, size), Native::Status::Ok);
    std::vector<std::byte> image(size);
    std::uint64_t written = 0U;
    EXPECT_EQ(Native::BuildImage(input, image, written), Native::Status::Ok);
    return image;
}

PoseDatabase Load(const std::vector<float>& features, const Native::Quantization quantization,
                  const Native::IndexKind index) {
    PoseDatabase database;
    const DatabaseResult result = PoseDatabase::FromImage(MakeImage(features, quantization, index), database);
    EXPECT_TRUE(result.IsOk()) << result.message;
    return database;
}

/// The nearest `k` rows by brute force over the database's own decoded rows.
std::vector<SearchHit> BruteForce(const PoseDatabase& database, std::span<const float> raw, const std::uint32_t k,
                                  const Native::SearchFilter filter) {
    std::vector<float> query(database.Dimensions());
    EXPECT_TRUE(database.NormalizeQuery(raw, query));
    std::vector<SearchHit> all;
    std::vector<float> row(database.Dimensions());
    for (std::uint32_t i = 0U; i < database.SampleCount(); ++i) {
        const std::uint32_t tags = database.Sample(i).tags;
        const bool accepted = (tags & filter.requireAll) == filter.requireAll &&
                              (filter.requireAny == 0U || (tags & filter.requireAny) != 0U) && (tags & filter.forbid) == 0U;
        if (!accepted) {
            continue;
        }
        EXPECT_TRUE(database.ReadRow(i, row));
        double distance = 0.0;
        for (std::uint32_t d = 0U; d < database.Dimensions(); ++d) {
            distance += std::pow(static_cast<double>(row[d]) - static_cast<double>(query[d]), 2.0);
        }
        all.push_back({i, static_cast<float>(distance)});
    }
    std::stable_sort(all.begin(), all.end(), [](const SearchHit& a, const SearchHit& b) { return a.distance < b.distance; });
    all.resize(std::min<std::size_t>(all.size(), k));
    return all;
}

void ExpectSameAnswer(const std::vector<SearchHit>& expected, const std::vector<SearchHit>& got, const std::string& context) {
    ASSERT_EQ(expected.size(), got.size()) << context;
    for (std::size_t i = 0U; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i].distance, got[i].distance, 1.0e-3F * (1.0F + expected[i].distance)) << context << " #" << i;
    }
}

TEST(PoseDriveSearchTest, EveryIndexAndQuantizationGivesTheExactNearestRows) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    Random random;
    for (const Native::Quantization quantization : {Native::Quantization::Float32, Native::Quantization::Float16, Native::Quantization::UInt8}) {
        for (const Native::IndexKind index : {Native::IndexKind::None, Native::IndexKind::KdTree, Native::IndexKind::VpTree}) {
            const PoseDatabase database = Load(features, quantization, index);
            EXPECT_EQ(database.Index(), index);
            for (int q = 0; q < 8; ++q) {
                std::vector<float> query(kDimensions);
                for (std::uint32_t d = 0U; d < kDimensions; ++d) {
                    query[d] = random.Next() * 6.0F - 3.0F + static_cast<float>(d) * 0.5F;
                }
                for (const std::uint32_t k : {1U, 5U, 32U}) {
                    for (const Native::SearchFilter filter : {Native::SearchFilter{}, Native::SearchFilter{1U, 0U, 0U}, Native::SearchFilter{0U, 0U, 2U}}) {
                        std::vector<SearchHit> hits(k);
                        const SearchOutcome outcome = SearchPoseDatabase(database, SearchQuery{query, k, filter}, hits);
                        ASSERT_TRUE(outcome.IsOk()) << outcome.message;
                        hits.resize(outcome.found);
                        const std::string context = "quant " + std::to_string(static_cast<int>(quantization)) + " index " +
                                                    std::to_string(static_cast<int>(index)) + " k " + std::to_string(k);
                        ExpectSameAnswer(BruteForce(database, query, k, filter), hits, context);
                        EXPECT_EQ(outcome.stats.backendUsed, index == Native::IndexKind::None   ? Native::SearchBackend::Linear
                                                             : index == Native::IndexKind::KdTree ? Native::SearchBackend::KdTree
                                                                                                  : Native::SearchBackend::VpTree);
                        // The results are sorted, and every one passes the filter.
                        for (std::size_t i = 1U; i < hits.size(); ++i) {
                            EXPECT_LE(hits[i - 1U].distance, hits[i].distance);
                        }
                        for (const SearchHit& hit : hits) {
                            const std::uint32_t tags = database.Sample(hit.row).tags;
                            EXPECT_EQ(tags & filter.requireAll, filter.requireAll);
                            EXPECT_EQ(tags & filter.forbid, 0U);
                        }
                    }
                }
            }
        }
    }
}

TEST(PoseDriveSearchTest, AStoredFeatureVectorFindsItself) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    for (const Native::IndexKind index : {Native::IndexKind::None, Native::IndexKind::KdTree, Native::IndexKind::VpTree}) {
        const PoseDatabase database = Load(features, Native::Quantization::Float32, index);
        for (const std::uint32_t row : {0U, 77U, 599U}) {
            const std::span<const float> query(features.data() + static_cast<std::size_t>(row) * kDimensions, kDimensions);
            std::vector<SearchHit> hits(1U);
            const SearchOutcome outcome = SearchPoseDatabase(database, SearchQuery{query, 1U, {}}, hits);
            ASSERT_TRUE(outcome.IsOk()) << outcome.message;
            ASSERT_EQ(outcome.found, 1U);
            EXPECT_EQ(hits[0].row, row);
            EXPECT_NEAR(hits[0].distance, 0.0F, 1.0e-4F);
        }
    }
}

TEST(PoseDriveSearchTest, EveryKernelGivesTheSameDistances) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    const PoseDatabase database = Load(features, Native::Quantization::UInt8, Native::IndexKind::None);
    const std::uint32_t kernels = Native::AvailableKernels();
    ASSERT_NE(kernels & 1U, 0U) << "the scalar kernel always runs";
    const std::span<const float> query(features.data() + 5U * kDimensions, kDimensions);
    std::vector<SearchHit> reference(10U);
    SearchQuery request{query, 10U, {}};
    request.kernel = Native::Kernel::Scalar;
    ASSERT_TRUE(SearchPoseDatabase(database, request, reference).IsOk());
    for (const Native::Kernel kernel : {Native::Kernel::Avx2, Native::Kernel::Neon}) {
        std::vector<SearchHit> hits(10U);
        request.kernel = kernel;
        const SearchOutcome outcome = SearchPoseDatabase(database, request, hits);
        if ((kernels & (1U << (static_cast<std::uint32_t>(kernel) - 1U))) == 0U) {
            EXPECT_EQ(outcome.code, SearchCode::NativeFailure) << "a kernel this CPU lacks is refused";
            continue;
        }
        ASSERT_TRUE(outcome.IsOk()) << outcome.message;
        EXPECT_EQ(outcome.stats.kernelUsed, kernel);
        ExpectSameAnswer(reference, hits, "kernel");
    }
}

TEST(PoseDriveSearchTest, RefusesWhatItCannotAnswer) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    const PoseDatabase database = Load(features, Native::Quantization::Float32, Native::IndexKind::None);
    const std::span<const float> query(features.data(), kDimensions);
    std::vector<SearchHit> hits(70U);

    EXPECT_EQ(SearchPoseDatabase(PoseDatabase{}, SearchQuery{query, 1U, {}}, hits).code, SearchCode::NotLoaded);
    EXPECT_EQ(SearchPoseDatabase(database, SearchQuery{query, 0U, {}}, hits).code, SearchCode::InvalidQuery);
    EXPECT_EQ(SearchPoseDatabase(database, SearchQuery{query, 65U, {}}, hits).code, SearchCode::InvalidQuery);
    EXPECT_EQ(SearchPoseDatabase(database, SearchQuery{query.first(kDimensions - 1U), 1U, {}}, hits).code, SearchCode::InvalidQuery);
    EXPECT_EQ(SearchPoseDatabase(database, SearchQuery{query, 8U, {}}, std::span<SearchHit>(hits).first(4U)).code, SearchCode::InvalidQuery);

    std::vector<float> bad(query.begin(), query.end());
    bad[3] = std::nanf("");
    EXPECT_EQ(SearchPoseDatabase(database, SearchQuery{bad, 1U, {}}, hits).code, SearchCode::InvalidQuery);

    SearchQuery forced{query, 1U, {}};
    forced.backend = Native::SearchBackend::KdTree;
    EXPECT_EQ(SearchPoseDatabase(database, forced, hits).code, SearchCode::NativeFailure) << "this file has no KD-tree";

    // More neighbours than there are rows just returns every row.
    const PoseDatabase tiny = Load(RawFeatures(3U), Native::Quantization::Float32, Native::IndexKind::None);
    const SearchOutcome all = SearchPoseDatabase(tiny, SearchQuery{query, 10U, {}}, hits);
    ASSERT_TRUE(all.IsOk());
    EXPECT_EQ(all.found, 3U);
}

TEST(PoseDriveSearchTest, AnIndexThatIsNotAPermutationIsRefusedAtLoad) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    std::vector<std::byte> image = MakeImage(features, Native::Quantization::Float32, Native::IndexKind::VpTree);
    PoseDatabase good;
    ASSERT_TRUE(PoseDatabase::FromImage(image, good).IsOk());
    const Native::ImageInfo info = good.Info();
    // Make entry 1 a copy of entry 0, then recompute the checksum so only the permutation check can catch it.
    std::memcpy(image.data() + info.indexOffset + 4U, image.data() + info.indexOffset, 4U);
    std::memset(image.data() + 120U, 0, 8U);
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    for (const std::byte byte : image) {
        hash = (hash ^ static_cast<std::uint64_t>(byte)) * 0x00000100000001B3ULL;
    }
    std::memcpy(image.data() + 120U, &hash, 8U);
    PoseDatabase bad;
    const DatabaseResult result = PoseDatabase::FromImage(image, bad);
    EXPECT_EQ(result.code, DatabaseCode::InvalidImage) << result.message;
    EXPECT_FALSE(bad.IsLoaded());
}

TEST(PoseDriveSearchCacheTest, RepeatedQueriesAreAnsweredFromTheCacheUntilTheyAreTooOld) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    const PoseDatabase database = Load(features, Native::Quantization::Float32, Native::IndexKind::KdTree);
    SearchSettings settings;
    settings.cacheCapacity = 4U;
    settings.cacheMaxAgeFrames = 3U;
    SearchCache cache(settings);
    const std::span<const float> query(features.data() + 9U * kDimensions, kDimensions);
    const SearchQuery request{query, 4U, {}};

    std::vector<SearchHit> first(4U);
    SearchOutcome outcome = cache.Search(database, request, first, 100U);
    ASSERT_TRUE(outcome.IsOk());
    EXPECT_FALSE(outcome.fromCache);

    std::vector<SearchHit> second(4U);
    outcome = cache.Search(database, request, second, 102U);
    ASSERT_TRUE(outcome.IsOk());
    EXPECT_TRUE(outcome.fromCache);
    EXPECT_EQ(first, second);
    EXPECT_EQ(cache.Hits(), 1U);
    EXPECT_EQ(cache.Misses(), 1U);

    // Four frames after it was stored it is too old, so the search runs again (and gives the same answer).
    outcome = cache.Search(database, request, second, 104U);
    EXPECT_FALSE(outcome.fromCache);
    EXPECT_EQ(first, second);

    // A different k or filter is a different question.
    SearchQuery other = request;
    other.k = 3U;
    std::vector<SearchHit> three(3U);
    EXPECT_FALSE(cache.Search(database, other, three, 104U).fromCache);
    other.filter.requireAll = 1U;
    EXPECT_FALSE(cache.Search(database, other, three, 104U).fromCache);

    cache.Clear();
    EXPECT_EQ(cache.Size(), 0U);
    EXPECT_FALSE(cache.Search(database, request, second, 105U).fromCache);
}

TEST(PoseDriveSearchCacheTest, TheCacheNeverHoldsMoreThanItsCapacityAndDropsTheOldest) {
    SKIP_WITHOUT_RUST();
    const std::vector<float> features = RawFeatures();
    const PoseDatabase database = Load(features, Native::Quantization::Float32, Native::IndexKind::None);
    SearchSettings settings;
    settings.cacheCapacity = 3U;
    settings.cacheMaxAgeFrames = 1000U;
    SearchCache cache(settings);
    std::vector<SearchHit> hits(2U);
    for (std::uint32_t i = 0U; i < 6U; ++i) {
        const std::span<const float> query(features.data() + static_cast<std::size_t>(i) * kDimensions, kDimensions);
        ASSERT_TRUE(cache.Search(database, SearchQuery{query, 2U, {}}, hits, i).IsOk());
        EXPECT_LE(cache.Size(), 3U);
    }
    // The newest are still there; the first one was dropped.
    const std::span<const float> newest(features.data() + 5U * kDimensions, kDimensions);
    EXPECT_TRUE(cache.Search(database, SearchQuery{newest, 2U, {}}, hits, 6U).fromCache);
    const std::span<const float> oldest(features.data(), kDimensions);
    EXPECT_FALSE(cache.Search(database, SearchQuery{oldest, 2U, {}}, hits, 7U).fromCache);

    // A cache with no capacity never stores.
    SearchSettings none;
    none.cacheCapacity = 0U;
    SearchCache disabled(none);
    ASSERT_TRUE(disabled.Search(database, SearchQuery{newest, 2U, {}}, hits, 0U).IsOk());
    EXPECT_EQ(disabled.Size(), 0U);
}

} // namespace
} // namespace AE::PoseDrive
