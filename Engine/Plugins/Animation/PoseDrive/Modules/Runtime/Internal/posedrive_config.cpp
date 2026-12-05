// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_config.h"

#include "posedrive_json.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <system_error>
#include <utility>

namespace AE::PoseDrive {
namespace {

[[nodiscard]] ConfigResult Fail(ConfigCode code, std::string field, std::string message) {
    return ConfigResult{code, std::move(field), std::move(message)};
}

[[nodiscard]] ConfigResult Ok() {
    return ConfigResult{ConfigCode::Valid, {}, {}};
}

[[nodiscard]] std::string Join(std::string_view path, std::string_view key) {
    return Json::Join(path, key);
}

/// A reader's error as this file's result type; success when the reader found nothing wrong.
[[nodiscard]] ConfigResult FromJson(const Json::Status& status) {
    if (!status) {
        return Ok();
    }
    switch (status->kind) {
    case Json::ErrorKind::Missing:
        return Fail(ConfigCode::MissingField, status->field, status->message);
    case Json::ErrorKind::OutOfRange:
        return Fail(ConfigCode::OutOfRange, status->field, status->message);
    case Json::ErrorKind::Unknown:
        return Fail(ConfigCode::UnknownField, status->field, status->message);
    case Json::ErrorKind::WrongType:
        break;
    }
    return Fail(ConfigCode::WrongType, status->field, status->message);
}

[[nodiscard]] bool IsIdentifier(std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumIdentifierBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

[[nodiscard]] ConfigResult ParseQuantization(const std::string& text, std::string_view field,
                                               FeatureQuantization& out) {
    for (const FeatureQuantization candidate :
         {FeatureQuantization::Float32, FeatureQuantization::Float16, FeatureQuantization::UInt8}) {
        if (text == FeatureQuantizationName(candidate)) {
            out = candidate;
            return Ok();
        }
    }
    return Fail(ConfigCode::OutOfRange, std::string(field), "Unknown quantization \"" + text + "\".");
}

[[nodiscard]] ConfigResult ParseTier(const Json::Value& json, std::size_t index, PerformanceTier& outTier) {
    const std::string path = "tiers[" + std::to_string(index) + "]";
    if (!json.is_object()) {
        return Fail(ConfigCode::WrongType, path, "Expected an object.");
    }
    ConfigResult result = FromJson(Json::RejectUnknownFields(
        json, path, {"id", "platforms", "quantization", "maxFeatureDimensions", "maxSearchHz"}));
    if (!result.IsValid()) {
        return result;
    }
    result = FromJson(Json::ReadString(json, path, "id", true, outTier.id));
    if (!result.IsValid()) {
        return result;
    }

    const Json::Value* platforms = nullptr;
    result = FromJson(Json::ReadArray(json, path, "platforms", true, platforms));
    if (!result.IsValid()) {
        return result;
    }
    for (const Json::Value& platform : *platforms) {
        if (!platform.is_string()) {
            return Fail(ConfigCode::WrongType, Join(path, "platforms"), "Expected an array of strings.");
        }
        outTier.platforms.push_back(platform.get<std::string>());
    }

    std::string quantization;
    result = FromJson(Json::ReadString(json, path, "quantization", false, quantization));
    if (!result.IsValid()) {
        return result;
    }
    if (json.contains("quantization")) {
        result = ParseQuantization(quantization, Join(path, "quantization"), outTier.quantization);
        if (!result.IsValid()) {
            return result;
        }
    }

    result = FromJson(Json::ReadUnsigned32(json, path, "maxFeatureDimensions", false, outTier.maxFeatureDimensions));
    if (!result.IsValid()) {
        return result;
    }
    double hz = outTier.maxSearchHz;
    result = FromJson(Json::ReadNumber(json, path, "maxSearchHz", false, 0.0, false,
                                       static_cast<double>(PerformanceTier::kMaximumSearchHz), hz));
    if (!result.IsValid()) {
        return result;
    }
    outTier.maxSearchHz = static_cast<float>(hz);
    return Ok();
}

} // namespace

bool IsKnownPlatform(const std::string_view platform) noexcept {
    return platform == "windows" || platform == "linux" || platform == "android";
}

std::string_view FeatureQuantizationName(const FeatureQuantization quantization) noexcept {
    switch (quantization) {
    case FeatureQuantization::Float32:
        return "float32";
    case FeatureQuantization::Float16:
        return "float16";
    case FeatureQuantization::UInt8:
        return "uint8";
    }
    return "unknown";
}

ConfigResult ValidatePoseDriveConfig(const PoseDriveConfig& config) {
    if (config.schemaVersion != kConfigSchemaVersion) {
        return Fail(ConfigCode::UnsupportedSchema, "schemaVersion",
                    "Unsupported schema version " + std::to_string(config.schemaVersion) + "; expected " +
                        std::to_string(kConfigSchemaVersion) + ".");
    }
    if (config.search.cacheCapacity < 1U || config.search.cacheCapacity > SearchSettings::kMaximumCacheCapacity) {
        return Fail(ConfigCode::OutOfRange, "search.cacheCapacity",
                    "Expected 1 to " + std::to_string(SearchSettings::kMaximumCacheCapacity) + ".");
    }
    if (config.search.cacheMaxAgeFrames < 1U || config.search.cacheMaxAgeFrames > SearchSettings::kMaximumCacheAgeFrames) {
        return Fail(ConfigCode::OutOfRange, "search.cacheMaxAgeFrames",
                    "Expected 1 to " + std::to_string(SearchSettings::kMaximumCacheAgeFrames) + ".");
    }
    if (config.database.maxSamples < 1ULL || config.database.maxSamples > DatabaseSettings::kMaximumSamplesLimit) {
        return Fail(ConfigCode::OutOfRange, "database.maxSamples",
                    "Expected 1 to " + std::to_string(DatabaseSettings::kMaximumSamplesLimit) + ".");
    }
    if (config.tiers.empty()) {
        return Fail(ConfigCode::NoTiers, "tiers", "At least one performance tier is required.");
    }
    if (config.tiers.size() > kMaximumTiers) {
        return Fail(ConfigCode::TooManyTiers, "tiers", "At most " + std::to_string(kMaximumTiers) + " tiers.");
    }

    for (std::size_t index = 0U; index < config.tiers.size(); ++index) {
        const PerformanceTier& tier = config.tiers[index];
        const std::string path = "tiers[" + std::to_string(index) + "]";
        if (!IsIdentifier(tier.id)) {
            return Fail(ConfigCode::InvalidIdentifier, Join(path, "id"),
                        "Expected 1 to " + std::to_string(kMaximumIdentifierBytes) +
                            " characters from a-z, 0-9, '_' and '-'.");
        }
        for (std::size_t other = 0U; other < index; ++other) {
            if (config.tiers[other].id == tier.id) {
                return Fail(ConfigCode::DuplicateTier, Join(path, "id"), "Tier id \"" + tier.id + "\" is used twice.");
            }
        }
        if (tier.platforms.empty()) {
            return Fail(ConfigCode::InvalidPlatform, Join(path, "platforms"), "A tier needs at least one platform.");
        }
        for (const std::string& platform : tier.platforms) {
            if (!IsKnownPlatform(platform)) {
                return Fail(ConfigCode::InvalidPlatform, Join(path, "platforms"),
                            "Unknown platform \"" + platform + "\" (expected windows, linux or android).");
            }
            std::size_t uses = 0U;
            for (const PerformanceTier& candidate : config.tiers) {
                uses += static_cast<std::size_t>(std::count(candidate.platforms.begin(), candidate.platforms.end(), platform));
            }
            if (uses > 1U) {
                return Fail(ConfigCode::DuplicatePlatform, Join(path, "platforms"),
                            "Platform \"" + platform + "\" is listed more than once.");
            }
        }
        if (static_cast<std::uint8_t>(tier.quantization) > static_cast<std::uint8_t>(FeatureQuantization::UInt8)) {
            return Fail(ConfigCode::OutOfRange, Join(path, "quantization"), "Unknown quantization.");
        }
        if (tier.maxFeatureDimensions < 1U || tier.maxFeatureDimensions > PerformanceTier::kMaximumFeatureDimensions) {
            return Fail(ConfigCode::OutOfRange, Join(path, "maxFeatureDimensions"),
                        "Expected 1 to " + std::to_string(PerformanceTier::kMaximumFeatureDimensions) + ".");
        }
        if (!std::isfinite(tier.maxSearchHz) || tier.maxSearchHz <= 0.0F || tier.maxSearchHz > PerformanceTier::kMaximumSearchHz) {
            return Fail(ConfigCode::OutOfRange, Join(path, "maxSearchHz"),
                        "Expected a rate above 0 and at most " + std::to_string(static_cast<int>(PerformanceTier::kMaximumSearchHz)) + ".");
        }
    }
    return Ok();
}

ConfigResult ParsePoseDriveConfig(const std::string_view jsonText, PoseDriveConfig& outConfig) {
    if (jsonText.size() > kMaximumConfigFileBytes) {
        return Fail(ConfigCode::FileTooLarge, {}, "The config is larger than " + std::to_string(kMaximumConfigFileBytes) + " bytes.");
    }
    const Json::Value root = Json::Value::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        return Fail(ConfigCode::ParseError, {}, "The config is not valid JSON.");
    }
    if (!root.is_object()) {
        return Fail(ConfigCode::WrongType, {}, "Expected a JSON object at the top level.");
    }
    ConfigResult result = FromJson(Json::RejectUnknownFields(root, {}, {"schemaVersion", "search", "database", "tiers"}));
    if (!result.IsValid()) {
        return result;
    }

    PoseDriveConfig config;
    result = FromJson(Json::ReadUnsigned32(root, {}, "schemaVersion", /*required=*/true, config.schemaVersion));
    if (!result.IsValid()) {
        return result;
    }

    const Json::Value* section = nullptr;
    result = FromJson(Json::ReadObject(root, {}, "search", section));
    if (result.IsValid() && section != nullptr) {
        result = FromJson(Json::RejectUnknownFields(*section, "search", {"cacheCapacity", "cacheMaxAgeFrames"}));
        if (result.IsValid()) {
            result = FromJson(Json::ReadUnsigned32(*section, "search", "cacheCapacity", false, config.search.cacheCapacity));
        }
        if (result.IsValid()) {
            result = FromJson(Json::ReadUnsigned32(*section, "search", "cacheMaxAgeFrames", false, config.search.cacheMaxAgeFrames));
        }
    }
    if (!result.IsValid()) {
        return result;
    }

    result = FromJson(Json::ReadObject(root, {}, "database", section));
    if (result.IsValid() && section != nullptr) {
        result = FromJson(Json::RejectUnknownFields(*section, "database", {"maxSamples"}));
        if (result.IsValid()) {
            result = FromJson(Json::ReadUnsigned(*section, "database", "maxSamples", false, config.database.maxSamples));
        }
    }
    if (!result.IsValid()) {
        return result;
    }

    const Json::Value* tiers = nullptr;
    result = FromJson(Json::ReadArray(root, {}, "tiers", true, tiers));
    if (!result.IsValid()) {
        return result;
    }
    if (tiers->size() > kMaximumTiers) {
        return Fail(ConfigCode::TooManyTiers, "tiers", "At most " + std::to_string(kMaximumTiers) + " tiers.");
    }
    for (std::size_t index = 0U; index < tiers->size(); ++index) {
        PerformanceTier tier;
        result = ParseTier((*tiers)[index], index, tier);
        if (!result.IsValid()) {
            return result;
        }
        config.tiers.push_back(std::move(tier));
    }

    result = ValidatePoseDriveConfig(config);
    if (!result.IsValid()) {
        return result;
    }
    outConfig = std::move(config);
    return Ok();
}

ConfigResult LoadPoseDriveConfig(const std::filesystem::path& path, PoseDriveConfig& outConfig) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) {
        return Fail(ConfigCode::FileNotFound, {}, "No config file at " + path.string() + ".");
    }
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        return Fail(ConfigCode::FileNotFound, {}, "Cannot read the size of " + path.string() + ".");
    }
    if (size > kMaximumConfigFileBytes) {
        return Fail(ConfigCode::FileTooLarge, {}, "The config is larger than " + std::to_string(kMaximumConfigFileBytes) + " bytes.");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return Fail(ConfigCode::FileNotFound, {}, "Cannot open " + path.string() + ".");
    }
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return ParsePoseDriveConfig(text, outConfig);
}

const PerformanceTier* FindTierForPlatform(const PoseDriveConfig& config, const std::string_view platform) noexcept {
    for (const PerformanceTier& tier : config.tiers) {
        if (std::find(tier.platforms.begin(), tier.platforms.end(), platform) != tier.platforms.end()) {
            return &tier;
        }
    }
    return nullptr;
}

} // namespace AE::PoseDrive
