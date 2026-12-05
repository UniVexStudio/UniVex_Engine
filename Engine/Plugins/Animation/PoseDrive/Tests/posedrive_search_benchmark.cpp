// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// A measurement, not a test: it runs only when POSEDRIVE_BENCHMARK is set, and prints a Markdown report (also written
// to the file named by POSEDRIVE_BENCHMARK_OUT when that is set). Numbers from a Debug build mean nothing; build the
// plugin optimized (see Documentation/Benchmarks.md for the exact commands and the recorded results).
//
//   POSEDRIVE_BENCHMARK=1            run the default sizes (10k, 100k and 1M samples)
//   POSEDRIVE_BENCHMARK_SIZES=a,b    comma separated sample counts instead
//   POSEDRIVE_BENCHMARK_QUERIES=n    queries timed per backend (default 200)

#include "posedrive_search.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

using Clock = std::chrono::steady_clock;

struct Random final {
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    std::uint64_t Bits() {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return state;
    }
    float Unit() {
        return static_cast<float>(Bits() >> 40U) / static_cast<float>(1U << 24U);
    }
    float Signed() {
        return Unit() * 2.0F - 1.0F;
    }
};

/// A schema with exactly `dimensions` dimensions: joint positions (3 each), then trajectory points (2 each).
PoseSchema SchemaWithDimensions(const std::uint32_t dimensions) {
    PoseSchema schema;
    schema.id = "benchmark";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"a", "b"};
    // Joint positions take 3 dimensions each and a trajectory offset 2, so pick how many offsets make the rest divisible.
    std::uint32_t offsets = 0U;
    while ((dimensions - 2U * offsets) % 3U != 0U) {
        ++offsets;
    }
    for (std::uint32_t joint = 0U; joint < (dimensions - 2U * offsets) / 3U; ++joint) {
        FeatureChannel channel;
        channel.id = "joint-" + std::to_string(joint);
        channel.kind = ChannelKind::JointPosition;
        channel.joint = "Joint" + std::to_string(joint);
        schema.channels.push_back(channel);
    }
    if (offsets > 0U) {
        FeatureChannel path;
        path.id = "path";
        path.kind = ChannelKind::TrajectoryPosition;
        path.offsetsSeconds.clear();
        for (std::uint32_t i = 0U; i < offsets; ++i) {
            path.offsetsSeconds.push_back(static_cast<float>(i + 1U) / 30.0F);
        }
        schema.channels.push_back(path);
    }
    return schema;
}

enum class Distribution { Uniform, Manifold };

/// "Manifold" data lies near a low-dimensional surface, as motion features do: a few latent variables (phase, speed,
/// turn rate, ...) drive every feature through smooth functions. It is synthetic, not captured motion.
std::vector<float> MakeFeatures(const std::uint32_t samples, const std::uint32_t dimensions, const Distribution distribution) {
    Random random;
    std::vector<float> features(static_cast<std::size_t>(samples) * dimensions);
    if (distribution == Distribution::Uniform) {
        for (float& value : features) {
            value = random.Signed() * 3.0F;
        }
        return features;
    }
    constexpr std::uint32_t kLatents = 6U;
    struct Term {
        float amplitude, frequency, phase;
    };
    std::vector<Term> terms(static_cast<std::size_t>(dimensions) * kLatents);
    for (Term& term : terms) {
        term = {random.Signed() * 2.0F, 0.5F + random.Unit() * 2.5F, random.Unit() * 6.28F};
    }
    for (std::uint32_t s = 0U; s < samples; ++s) {
        float latent[kLatents];
        for (float& value : latent) {
            value = random.Unit() * 2.0F;
        }
        for (std::uint32_t d = 0U; d < dimensions; ++d) {
            float value = random.Signed() * 0.02F;
            for (std::uint32_t j = 0U; j < kLatents; ++j) {
                const Term& term = terms[static_cast<std::size_t>(d) * kLatents + j];
                value += term.amplitude * std::sin(term.frequency * latent[j] + term.phase);
            }
            features[static_cast<std::size_t>(s) * dimensions + d] = value;
        }
    }
    return features;
}

struct BuiltImage final {
    std::vector<std::byte> bytes;
    double indexSeconds = 0.0;
};

BuiltImage MakeImage(const PoseSchema& schema, const std::vector<float>& features, const std::uint32_t samples,
                     const Native::Quantization quantization, const Native::IndexKind index) {
    CompiledSchema compiled;
    EXPECT_TRUE(CompilePoseSchema(schema, compiled).IsValid());
    EXPECT_EQ(compiled.dimensions * static_cast<std::size_t>(samples), features.size());
    std::vector<std::uint32_t> clip(samples, 0U);
    std::vector<float> time(samples, 0.0F);
    std::vector<std::uint32_t> tags(samples, 0U);
    const std::vector<float> weights(compiled.dimensions, 1.0F);
    const std::string metadata = MakeDatabaseMetadata(schema, {{"benchmark-clip", false}});
    Native::ImageInput input;
    input.dimensions = compiled.dimensions;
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

    BuiltImage built;
    std::vector<std::uint32_t> storage;
    if (index != Native::IndexKind::None) {
        std::uint64_t plainSize = 0U;
        EXPECT_EQ(Native::ImageSize(compiled.dimensions, quantization, samples, metadata.size(), Native::IndexKind::None, plainSize), Native::Status::Ok);
        std::vector<std::byte> plain(plainSize);
        std::uint64_t written = 0U;
        EXPECT_EQ(Native::BuildImage(input, plain, written), Native::Status::Ok);
        std::uint64_t indexBytes = 0U;
        EXPECT_EQ(Native::IndexSize(index, samples, indexBytes), Native::Status::Ok);
        storage.assign((indexBytes + 3U) / 4U, 0U);
        std::vector<float> scratch(samples);
        const auto start = Clock::now();
        EXPECT_EQ(Native::BuildIndex(plain, index, std::span<std::byte>(reinterpret_cast<std::byte*>(storage.data()), indexBytes), scratch), Native::Status::Ok);
        built.indexSeconds = std::chrono::duration<double>(Clock::now() - start).count();
        input.indexKind = index;
        input.index = std::span<const std::byte>(reinterpret_cast<const std::byte*>(storage.data()), indexBytes);
    }
    std::uint64_t size = 0U;
    EXPECT_EQ(Native::ImageSize(compiled.dimensions, quantization, samples, metadata.size(), index, size), Native::Status::Ok);
    built.bytes.resize(size);
    std::uint64_t written = 0U;
    EXPECT_EQ(Native::BuildImage(input, built.bytes, written), Native::Status::Ok);
    return built;
}

struct Percentiles final {
    double p50 = 0.0, p95 = 0.0, p99 = 0.0;
};

Percentiles Summarize(std::vector<double> micros) {
    std::sort(micros.begin(), micros.end());
    const auto at = [&](const double fraction) { return micros[std::min(micros.size() - 1U, static_cast<std::size_t>(fraction * static_cast<double>(micros.size())))]; };
    return {at(0.50), at(0.95), at(0.99)};
}

const char* QuantName(const Native::Quantization quantization) {
    return quantization == Native::Quantization::Float32 ? "f32" : quantization == Native::Quantization::Float16 ? "f16" : "u8";
}

TEST(PoseDriveSearchBenchmark, Report) {
    if (std::getenv("POSEDRIVE_BENCHMARK") == nullptr) {
        GTEST_SKIP() << "set POSEDRIVE_BENCHMARK=1 to run the search benchmark";
    }
    if (!Native::IsAvailable()) {
        GTEST_SKIP() << "the Rust core is not in this build";
    }
    std::vector<std::uint32_t> sizes{10000U, 100000U, 1000000U};
    if (const char* text = std::getenv("POSEDRIVE_BENCHMARK_SIZES")) {
        sizes.clear();
        std::stringstream stream(text);
        std::string part;
        while (std::getline(stream, part, ',')) {
            sizes.push_back(static_cast<std::uint32_t>(std::stoul(part)));
        }
    }
    std::uint32_t queryCount = 200U;
    if (const char* text = std::getenv("POSEDRIVE_BENCHMARK_QUERIES")) {
        queryCount = static_cast<std::uint32_t>(std::stoul(text));
    }

    std::ostringstream report;
    report << std::fixed << std::setprecision(1);
    report << "| samples | dims | data | quant | backend | kernel | p50 us | p95 us | p99 us | rows evaluated | image MB | index build s | load ms |\n";
    report << "|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";

    struct Case {
        std::uint32_t dims;
        Distribution distribution;
        Native::Quantization quantization;
    };
    const std::vector<Case> cases{{32U, Distribution::Manifold, Native::Quantization::Float32},
                                  {64U, Distribution::Manifold, Native::Quantization::Float32},
                                  {64U, Distribution::Uniform, Native::Quantization::Float32},
                                  {64U, Distribution::Manifold, Native::Quantization::Float16},
                                  {64U, Distribution::Manifold, Native::Quantization::UInt8}};
    const std::uint32_t kNeighbours = 8U;

    for (const std::uint32_t samples : sizes) {
        for (const Case& item : cases) {
            const PoseSchema schema = SchemaWithDimensions(item.dims);
            const std::vector<float> features = MakeFeatures(samples, item.dims, item.distribution);
            // Queries: stored rows nudged a little, as a character's own pose one step on would be.
            Random random;
            std::vector<std::vector<float>> raw(queryCount, std::vector<float>(item.dims));
            for (auto& query : raw) {
                const std::size_t row = random.Bits() % samples;
                for (std::uint32_t d = 0U; d < item.dims; ++d) {
                    query[d] = features[row * item.dims + d] + random.Signed() * 0.05F;
                }
            }

            struct Backend {
                Native::IndexKind index;
                Native::SearchBackend backend;
                const char* name;
            };
            for (const Backend& backend : {Backend{Native::IndexKind::None, Native::SearchBackend::Linear, "linear"},
                                           Backend{Native::IndexKind::KdTree, Native::SearchBackend::KdTree, "kd-tree"},
                                           Backend{Native::IndexKind::VpTree, Native::SearchBackend::VpTree, "vp-tree"}}) {
                BuiltImage built = MakeImage(schema, features, samples, item.quantization, backend.index);
                PoseDatabase database;
                const auto loadStart = Clock::now();
                const DatabaseResult loaded = PoseDatabase::FromImage(built.bytes, database);
                const double loadMs = std::chrono::duration<double, std::milli>(Clock::now() - loadStart).count();
                ASSERT_TRUE(loaded.IsOk()) << loaded.message;
                built.bytes = {};

                std::vector<std::vector<float>> normalized(queryCount, std::vector<float>(item.dims));
                for (std::uint32_t q = 0U; q < queryCount; ++q) {
                    ASSERT_TRUE(database.NormalizeQuery(raw[q], normalized[q]));
                }
                const std::uint32_t kernels = Native::AvailableKernels();
                for (const Native::Kernel kernel : {Native::Kernel::Scalar, Native::Kernel::Avx2, Native::Kernel::Neon}) {
                    if ((kernels & (1U << (static_cast<std::uint32_t>(kernel) - 1U))) == 0U) {
                        continue;
                    }
                    // Only the scan is timed on the scalar kernel as well: it shows what the SIMD kernel buys.
                    if (kernel == Native::Kernel::Scalar && backend.index != Native::IndexKind::None) {
                        continue;
                    }
                    std::vector<double> micros;
                    double rows = 0.0;
                    std::array<std::uint32_t, Native::kMaximumNeighbours> outRows{};
                    std::array<float, Native::kMaximumNeighbours> outDistance{};
                    for (int pass = 0; pass < 2; ++pass) {
                        micros.clear();
                        rows = 0.0;
                        for (std::uint32_t q = 0U; q < queryCount; ++q) {
                            Native::SearchRequest request;
                            request.query = normalized[q];
                            request.k = kNeighbours;
                            request.backend = backend.backend;
                            request.kernel = kernel;
                            Native::SearchStats stats;
                            const auto start = Clock::now();
                            const Native::Status status = Native::Search(database.Image(), request, outRows, outDistance, stats);
                            const auto stop = Clock::now();
                            ASSERT_EQ(status, Native::Status::Ok);
                            micros.push_back(std::chrono::duration<double, std::micro>(stop - start).count());
                            rows += stats.rowsEvaluated;
                        }
                    }
                    const Percentiles result = Summarize(micros);
                    report << "| " << samples << " | " << item.dims << " | " << (item.distribution == Distribution::Uniform ? "uniform" : "manifold")
                           << " | " << QuantName(item.quantization) << " | " << backend.name << " | "
                           << (kernel == Native::Kernel::Scalar ? "scalar" : kernel == Native::Kernel::Avx2 ? "avx2" : "neon") << " | "
                           << result.p50 << " | " << result.p95 << " | " << result.p99 << " | " << rows / queryCount << " | "
                           << static_cast<double>(database.Image().size()) / (1024.0 * 1024.0) << " | " << built.indexSeconds << " | " << loadMs << " |\n";
                }
            }
        }
    }

    // The cost of one call across the C boundary, on a database too small for the search itself to matter.
    {
        const PoseSchema schema = SchemaWithDimensions(32U);
        const std::vector<float> features = MakeFeatures(8U, 32U, Distribution::Uniform);
        BuiltImage built = MakeImage(schema, features, 8U, Native::Quantization::Float32, Native::IndexKind::None);
        PoseDatabase database;
        ASSERT_TRUE(PoseDatabase::FromImage(built.bytes, database).IsOk());
        std::vector<float> query(32U, 0.0F);
        std::array<std::uint32_t, 1> rows{};
        std::array<float, 1> distance{};
        std::vector<double> micros;
        for (int i = 0; i < 20000; ++i) {
            Native::SearchRequest request;
            request.query = query;
            request.k = 1U;
            Native::SearchStats stats;
            const auto start = Clock::now();
            static_cast<void>(Native::Search(database.Image(), request, rows, distance, stats));
            micros.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count() * 1000.0);
        }
        const Percentiles overhead = Summarize(micros);
        report << "\nOne search call over 8 samples (call overhead plus a trivial scan), nanoseconds: p50 " << overhead.p50
               << ", p95 " << overhead.p95 << ", p99 " << overhead.p99 << ".\n";
    }

    std::cout << report.str();
    if (const char* path = std::getenv("POSEDRIVE_BENCHMARK_OUT")) {
        std::ofstream(path) << report.str();
    }
}

} // namespace
} // namespace AE::PoseDrive
