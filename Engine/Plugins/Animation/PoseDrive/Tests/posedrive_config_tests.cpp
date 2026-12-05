// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_config.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

std::filesystem::path PluginRoot() {
    return std::filesystem::path(__FILE__).parent_path().parent_path();
}

// A config with one tier; `extra` is spliced in at the top level.
std::string Json(const std::string& tiers =
                     R"([{"id":"desktop","platforms":["linux"]}])",
                 const std::string& extra = "", const std::string& schema = "1") {
    return R"({"schemaVersion":)" + schema + R"(,"tiers":)" + tiers + extra + "}";
}

ConfigResult Parse(const std::string& text) {
    PoseDriveConfig config;
    return ParsePoseDriveConfig(text, config);
}

void ExpectRejected(const std::string& text, ConfigCode code, const std::string& field) {
    PoseDriveConfig config;
    config.search.cacheCapacity = 12345U;  // proves a refused parse leaves the output alone
    const ConfigResult result = ParsePoseDriveConfig(text, config);
    EXPECT_EQ(result.code, code) << text << "\n" << result.message;
    EXPECT_EQ(result.field, field) << text;
    EXPECT_EQ(config.search.cacheCapacity, 12345U) << text;
    EXPECT_TRUE(config.tiers.empty()) << text;
}

TEST(PoseDriveConfigTest, TheShippedDefaultConfigIsValid) {
    const std::filesystem::path path = PluginRoot() / "Config" / "posedrive.config.json";
    PoseDriveConfig config;
    const ConfigResult result = LoadPoseDriveConfig(path, config);
    ASSERT_TRUE(result.IsValid()) << path.string() << ": " << result.field << ": " << result.message;
    EXPECT_EQ(config.schemaVersion, kConfigSchemaVersion);
    ASSERT_EQ(config.tiers.size(), 2U);

    const PerformanceTier* desktop = FindTierForPlatform(config, "linux");
    ASSERT_NE(desktop, nullptr);
    EXPECT_EQ(desktop, FindTierForPlatform(config, "windows"));
    EXPECT_EQ(desktop->quantization, FeatureQuantization::Float32);

    const PerformanceTier* mobile = FindTierForPlatform(config, "android");
    ASSERT_NE(mobile, nullptr);
    EXPECT_EQ(mobile->quantization, FeatureQuantization::UInt8);
    EXPECT_LT(mobile->maxFeatureDimensions, desktop->maxFeatureDimensions);
    EXPECT_LT(mobile->maxSearchHz, desktop->maxSearchHz);

    EXPECT_EQ(FindTierForPlatform(config, "macos"), nullptr);
    EXPECT_EQ(FindTierForPlatform(config, ""), nullptr);
    EXPECT_TRUE(ValidatePoseDriveConfig(config).IsValid());
}

TEST(PoseDriveConfigTest, OmittedSectionsAndFieldsTakeTheirDefaults) {
    PoseDriveConfig config;
    ASSERT_TRUE(ParsePoseDriveConfig(Json(), config).IsValid());
    EXPECT_EQ(config.search, SearchSettings{});
    EXPECT_EQ(config.database, DatabaseSettings{});
    ASSERT_EQ(config.tiers.size(), 1U);
    EXPECT_EQ(config.tiers[0].quantization, FeatureQuantization::Float32);
    EXPECT_EQ(config.tiers[0].maxFeatureDimensions, PerformanceTier{}.maxFeatureDimensions);
    EXPECT_FLOAT_EQ(config.tiers[0].maxSearchHz, PerformanceTier{}.maxSearchHz);
}

TEST(PoseDriveConfigTest, EveryFieldIsReadFromTheJson) {
    PoseDriveConfig config;
    const ConfigResult result = ParsePoseDriveConfig(
        R"({"schemaVersion":1,
            "search":{"cacheCapacity":7,"cacheMaxAgeFrames":3},
            "database":{"maxSamples":1000},
            "tiers":[{"id":"low-end_1","platforms":["android","linux"],"quantization":"float16",
                      "maxFeatureDimensions":16,"maxSearchHz":12.5}]})",
        config);
    ASSERT_TRUE(result.IsValid()) << result.field << ": " << result.message;
    EXPECT_EQ(config.search.cacheCapacity, 7U);
    EXPECT_EQ(config.search.cacheMaxAgeFrames, 3U);
    EXPECT_EQ(config.database.maxSamples, 1000ULL);
    ASSERT_EQ(config.tiers.size(), 1U);
    EXPECT_EQ(config.tiers[0].id, "low-end_1");
    EXPECT_EQ(config.tiers[0].platforms, (std::vector<std::string>{"android", "linux"}));
    EXPECT_EQ(config.tiers[0].quantization, FeatureQuantization::Float16);
    EXPECT_EQ(config.tiers[0].maxFeatureDimensions, 16U);
    EXPECT_FLOAT_EQ(config.tiers[0].maxSearchHz, 12.5F);
}

TEST(PoseDriveConfigTest, MalformedDocumentsAreRefused) {
    ExpectRejected("", ConfigCode::ParseError, "");
    ExpectRejected("{not json", ConfigCode::ParseError, "");
    ExpectRejected("[]", ConfigCode::WrongType, "");
    ExpectRejected("42", ConfigCode::WrongType, "");
    ExpectRejected(R"({"tiers":[]})", ConfigCode::MissingField, "schemaVersion");
    ExpectRejected(R"({"schemaVersion":1})", ConfigCode::MissingField, "tiers");
    ExpectRejected(R"({"schemaVersion":"1","tiers":[]})", ConfigCode::WrongType, "schemaVersion");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]}])", "", "2"), ConfigCode::UnsupportedSchema, "schemaVersion");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]}])", "", "0"), ConfigCode::UnsupportedSchema, "schemaVersion");
    ExpectRejected(Json(R"({"id":"a"})"), ConfigCode::WrongType, "tiers");
}

TEST(PoseDriveConfigTest, UnknownFieldsAreErrorsNotIgnoredDefaults) {
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]}])", R"(,"serach":{})"), ConfigCode::UnknownField, "serach");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]}])", R"(,"search":{"cacheCapcity":1})"),
                   ConfigCode::UnknownField, "search.cacheCapcity");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]}])", R"(,"database":{"max":1})"),
                   ConfigCode::UnknownField, "database.max");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"hz":1}])"), ConfigCode::UnknownField, "tiers[0].hz");
}

TEST(PoseDriveConfigTest, WrongTypesAreNamedByField) {
    const std::string tier = R"([{"id":"a","platforms":["linux"]}])";
    ExpectRejected(Json(tier, R"(,"search":[])"), ConfigCode::WrongType, "search");
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":"8"})"), ConfigCode::WrongType, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":8.5})"), ConfigCode::WrongType, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":-1})"), ConfigCode::WrongType, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"database":{"maxSamples":true})"), ConfigCode::WrongType, "database.maxSamples");
    ExpectRejected(Json(R"([5])"), ConfigCode::WrongType, "tiers[0]");
    ExpectRejected(Json(R"([{"id":3,"platforms":["linux"]}])"), ConfigCode::WrongType, "tiers[0].id");
    ExpectRejected(Json(R"([{"id":"a","platforms":"linux"}])"), ConfigCode::WrongType, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":[1]}])"), ConfigCode::WrongType, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"quantization":8}])"), ConfigCode::WrongType, "tiers[0].quantization");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxSearchHz":"60"}])"), ConfigCode::WrongType, "tiers[0].maxSearchHz");
    ExpectRejected(Json(R"([{"id":"a"}])"), ConfigCode::MissingField, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"platforms":["linux"]}])"), ConfigCode::MissingField, "tiers[0].id");
}

TEST(PoseDriveConfigTest, RangesAreEnforcedAtBothEnds) {
    const std::string tier = R"([{"id":"a","platforms":["linux"]}])";
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":0})"), ConfigCode::OutOfRange, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":65537})"), ConfigCode::OutOfRange, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"search":{"cacheCapacity":4294967296})"), ConfigCode::OutOfRange, "search.cacheCapacity");
    ExpectRejected(Json(tier, R"(,"search":{"cacheMaxAgeFrames":0})"), ConfigCode::OutOfRange, "search.cacheMaxAgeFrames");
    ExpectRejected(Json(tier, R"(,"search":{"cacheMaxAgeFrames":3601})"), ConfigCode::OutOfRange, "search.cacheMaxAgeFrames");
    ExpectRejected(Json(tier, R"(,"database":{"maxSamples":0})"), ConfigCode::OutOfRange, "database.maxSamples");
    ExpectRejected(Json(tier, R"(,"database":{"maxSamples":67108865})"), ConfigCode::OutOfRange, "database.maxSamples");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxFeatureDimensions":0}])"), ConfigCode::OutOfRange,
                   "tiers[0].maxFeatureDimensions");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxFeatureDimensions":257}])"), ConfigCode::OutOfRange,
                   "tiers[0].maxFeatureDimensions");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxSearchHz":0}])"), ConfigCode::OutOfRange, "tiers[0].maxSearchHz");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxSearchHz":-5}])"), ConfigCode::OutOfRange, "tiers[0].maxSearchHz");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxSearchHz":240.5}])"), ConfigCode::OutOfRange, "tiers[0].maxSearchHz");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"maxSearchHz":1e300}])"), ConfigCode::OutOfRange, "tiers[0].maxSearchHz");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"],"quantization":"float64"}])"), ConfigCode::OutOfRange,
                   "tiers[0].quantization");

    PoseDriveConfig edges;
    EXPECT_TRUE(ParsePoseDriveConfig(
                    Json(R"([{"id":"a","platforms":["linux"],"maxFeatureDimensions":256,"maxSearchHz":240}])",
                         R"(,"search":{"cacheCapacity":65536,"cacheMaxAgeFrames":3600},"database":{"maxSamples":67108864})"),
                    edges)
                    .IsValid());
    EXPECT_TRUE(ParsePoseDriveConfig(
                    Json(R"([{"id":"a","platforms":["linux"],"maxFeatureDimensions":1,"maxSearchHz":0.001}])",
                         R"(,"search":{"cacheCapacity":1,"cacheMaxAgeFrames":1},"database":{"maxSamples":1})"),
                    edges)
                    .IsValid());
}

TEST(PoseDriveConfigTest, TiersAreBoundedUniqueAndUnambiguous) {
    ExpectRejected(Json("[]"), ConfigCode::NoTiers, "tiers");

    std::string many = "[";
    for (std::size_t i = 0; i <= kMaximumTiers; ++i) {
        many += std::string(i == 0 ? "" : ",") + R"({"id":"t)" + std::to_string(i) + R"(","platforms":[]})";
    }
    ExpectRejected(Json(many + "]"), ConfigCode::TooManyTiers, "tiers");

    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]},{"id":"a","platforms":["android"]}])"),
                   ConfigCode::DuplicateTier, "tiers[1].id");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux"]},{"id":"b","platforms":["linux"]}])"),
                   ConfigCode::DuplicatePlatform, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":["linux","linux"]}])"), ConfigCode::DuplicatePlatform, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":[]}])"), ConfigCode::InvalidPlatform, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":["macos"]}])"), ConfigCode::InvalidPlatform, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"a","platforms":["Linux"]}])"), ConfigCode::InvalidPlatform, "tiers[0].platforms");
    ExpectRejected(Json(R"([{"id":"","platforms":["linux"]}])"), ConfigCode::InvalidIdentifier, "tiers[0].id");
    ExpectRejected(Json(R"([{"id":"Desktop","platforms":["linux"]}])"), ConfigCode::InvalidIdentifier, "tiers[0].id");
    ExpectRejected(Json(R"([{"id":"a b","platforms":["linux"]}])"), ConfigCode::InvalidIdentifier, "tiers[0].id");
    ExpectRejected(Json(R"([{"id":")" + std::string(kMaximumIdentifierBytes + 1U, 'a') + R"(","platforms":["linux"]}])"),
                   ConfigCode::InvalidIdentifier, "tiers[0].id");

    PoseDriveConfig config;
    EXPECT_TRUE(ParsePoseDriveConfig(Json(R"([{"id":")" + std::string(kMaximumIdentifierBytes, 'a') + R"(","platforms":["linux"]}])"),
                                     config)
                    .IsValid());
}

TEST(PoseDriveConfigTest, ValidateChecksAConfigBuiltInCode) {
    PoseDriveConfig config;
    EXPECT_EQ(ValidatePoseDriveConfig(config).code, ConfigCode::NoTiers);

    PerformanceTier tier;
    tier.id = "a";
    tier.platforms = {"linux"};
    config.tiers.push_back(tier);
    EXPECT_TRUE(ValidatePoseDriveConfig(config).IsValid());

    config.tiers[0].maxSearchHz = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(ValidatePoseDriveConfig(config).code, ConfigCode::OutOfRange);
    config.tiers[0].maxSearchHz = std::numeric_limits<float>::infinity();
    EXPECT_EQ(ValidatePoseDriveConfig(config).code, ConfigCode::OutOfRange);
    config.tiers[0].maxSearchHz = 30.0F;

    config.tiers[0].quantization = static_cast<FeatureQuantization>(77);
    EXPECT_EQ(ValidatePoseDriveConfig(config).code, ConfigCode::OutOfRange);
    config.tiers[0].quantization = FeatureQuantization::UInt8;
    EXPECT_TRUE(ValidatePoseDriveConfig(config).IsValid());

    config.schemaVersion = 9U;
    EXPECT_EQ(ValidatePoseDriveConfig(config).code, ConfigCode::UnsupportedSchema);
}

TEST(PoseDriveConfigTest, QuantizationNamesRoundTrip) {
    for (const FeatureQuantization quantization :
         {FeatureQuantization::Float32, FeatureQuantization::Float16, FeatureQuantization::UInt8}) {
        PoseDriveConfig config;
        const std::string tier = R"([{"id":"a","platforms":["linux"],"quantization":")" +
                                 std::string(FeatureQuantizationName(quantization)) + R"("}])";
        ASSERT_TRUE(ParsePoseDriveConfig(Json(tier), config).IsValid());
        EXPECT_EQ(config.tiers[0].quantization, quantization);
    }
    EXPECT_EQ(FeatureQuantizationName(static_cast<FeatureQuantization>(77)), "unknown");
}

TEST(PoseDriveConfigTest, KnownPlatformsAreTheEnginesThree) {
    EXPECT_TRUE(IsKnownPlatform("windows"));
    EXPECT_TRUE(IsKnownPlatform("linux"));
    EXPECT_TRUE(IsKnownPlatform("android"));
    EXPECT_FALSE(IsKnownPlatform(""));
    EXPECT_FALSE(IsKnownPlatform("macos"));
    EXPECT_FALSE(IsKnownPlatform("Windows"));
}

class PoseDriveConfigFileTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_directory = std::filesystem::temp_directory_path() /
                      ("posedrive_config_tests_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(m_directory);
    }
    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(m_directory, error);
    }
    std::filesystem::path Write(const std::string& name, const std::string& text) const {
        const std::filesystem::path path = m_directory / name;
        std::ofstream(path, std::ios::binary) << text;
        return path;
    }
    std::filesystem::path m_directory;
};

TEST_F(PoseDriveConfigFileTest, LoadsAFileAndRefusesMissingOversizedAndBrokenOnes) {
    PoseDriveConfig config;
    EXPECT_TRUE(LoadPoseDriveConfig(Write("ok.json", Json()), config).IsValid());
    EXPECT_EQ(config.tiers.size(), 1U);

    PoseDriveConfig untouched;
    EXPECT_EQ(LoadPoseDriveConfig(m_directory / "missing.json", untouched).code, ConfigCode::FileNotFound);
    EXPECT_EQ(LoadPoseDriveConfig(m_directory, untouched).code, ConfigCode::FileNotFound);  // a directory
    EXPECT_EQ(LoadPoseDriveConfig(Write("big.json", std::string(kMaximumConfigFileBytes + 1U, ' ')), untouched).code,
              ConfigCode::FileTooLarge);
    EXPECT_EQ(LoadPoseDriveConfig(Write("bad.json", "{"), untouched).code, ConfigCode::ParseError);
    EXPECT_TRUE(untouched.tiers.empty());

    EXPECT_EQ(Parse(std::string(kMaximumConfigFileBytes + 1U, ' ')).code, ConfigCode::FileTooLarge);
}

} // namespace
} // namespace AE::PoseDrive
