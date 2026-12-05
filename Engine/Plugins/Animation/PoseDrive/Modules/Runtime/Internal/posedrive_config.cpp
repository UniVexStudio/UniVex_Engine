// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_config.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <system_error>
#include <utility>

namespace AE::PoseDrive {
namespace {

using Json = nlohmann::json;

[[nodiscard]] ConfigResult Fail(ConfigCode code, std::string field, std::string message) {
    return ConfigResult{code, std::move(field), std::move(message)};
}

[[nodiscard]] ConfigResult Ok() {
    return ConfigResult{ConfigCode::Valid, {}, {}};
}

[[nodiscard]] std::string Join(std::string_view path, std::string_view key) {
    return path.empty() ? std::string(key) : std::string(path) + "." + std::string(key);
}

[[nodiscard]] bool IsIdentifier(std::string_view value) noexcept {
    if (value.empty() || value.size() > kMaximumIdentifierBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

[[nodiscard]] ConfigResult RejectUnknownFields(const Json& object, std::string_view path,
                                                 std::initializer_list<std::string_view> allowed) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        const std::string_view key = it.key();
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            return Fail(ConfigCode::UnknownField, Join(path, key), "Unknown field \"" + std::string(key) + "\".");
        }
    }
    return Ok();
}

/// An optional unsigned integer: absent keeps the default already in `out`.
[[nodiscard]] ConfigResult ReadUnsigned(const Json& object, std::string_view path, const char* key, bool required,
                                          std::uint64_t& out) {
    const auto found = object.find(key);
    if (found == object.end()) {
        return required ? Fail(ConfigCode::MissingField, Join(path, key), "Required field is missing.") : Ok();
    }
    if (!found->is_number_unsigned()) {
        return Fail(ConfigCode::WrongType, Join(path, key), "Expected a non-negative whole number.");
    }
    out = found->get<std::uint64_t>();
    return Ok();
}

[[nodiscard]] ConfigResult ReadUnsigned32(const Json& object, std::string_view path, const char* key, bool required,
                                            std::uint32_t& out) {
    std::uint64_t wide = out;
    const ConfigResult read = ReadUnsigned(object, path, key, required, wide);
    if (!read.IsValid()) {
        return read;
    }
    if (wide > std::numeric_limits<std::uint32_t>::max()) {
        return Fail(ConfigCode::OutOfRange, Join(path, key), "The value is too large.");
    }
    out = static_cast<std::uint32_t>(wide);
    return Ok();
}

[[nodiscard]] ConfigResult ReadSection(const Json& root, const char* key, const Json*& outSection) {
    outSection = nullptr;
    const auto found = root.find(key);
    if (found == root.end()) {
        return Ok();
    }
    if (!found->is_object()) {
        return Fail(ConfigCode::WrongType, key, "Expected an object.");
    }
    outSection = &*found;
    return Ok();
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

[[nodiscard]] ConfigResult ParseTier(const Json& json, std::size_t index, PerformanceTier& outTier) {
    const std::string path = "tiers[" + std::to_string(index) + "]";
    if (!json.is_object()) {
        return Fail(ConfigCode::WrongType, path, "Expected an object.");
    }
    ConfigResult result = RejectUnknownFields(
        json, path, {"id", "platforms", "quantization", "maxFeatureDimensions", "maxSearchHz"});
    if (!result.IsValid()) {
        return result;
    }

    const auto id = json.find("id");
    if (id == json.end()) {
        return Fail(ConfigCode::MissingField, Join(path, "id"), "Required field is missing.");
    }
    if (!id->is_string()) {
        return Fail(ConfigCode::WrongType, Join(path, "id"), "Expected a string.");
    }
    outTier.id = id->get<std::string>();

    const auto platforms = json.find("platforms");
    if (platforms == json.end()) {
        return Fail(ConfigCode::MissingField, Join(path, "platforms"), "Required field is missing.");
    }
    if (!platforms->is_array()) {
        return Fail(ConfigCode::WrongType, Join(path, "platforms"), "Expected an array of strings.");
    }
    for (const Json& platform : *platforms) {
        if (!platform.is_string()) {
            return Fail(ConfigCode::WrongType, Join(path, "platforms"), "Expected an array of strings.");
        }
        outTier.platforms.push_back(platform.get<std::string>());
    }

    const auto quantization = json.find("quantization");
    if (quantization != json.end()) {
        if (!quantization->is_string()) {
            return Fail(ConfigCode::WrongType, Join(path, "quantization"), "Expected a string.");
        }
        result = ParseQuantization(quantization->get<std::string>(), Join(path, "quantization"), outTier.quantization);
        if (!result.IsValid()) {
            return result;
        }
    }

    result = ReadUnsigned32(json, path, "maxFeatureDimensions", false, outTier.maxFeatureDimensions);
    if (!result.IsValid()) {
        return result;
    }

    const auto hz = json.find("maxSearchHz");
    if (hz != json.end()) {
        if (!hz->is_number()) {
            return Fail(ConfigCode::WrongType, Join(path, "maxSearchHz"), "Expected a number.");
        }
        const double value = hz->get<double>();
        if (!std::isfinite(value) || value <= 0.0 || value > static_cast<double>(PerformanceTier::kMaximumSearchHz)) {
            return Fail(ConfigCode::OutOfRange, Join(path, "maxSearchHz"),
                        "Expected a rate above 0 and at most " + std::to_string(static_cast<int>(PerformanceTier::kMaximumSearchHz)) + ".");
        }
        outTier.maxSearchHz = static_cast<float>(value);
    }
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
    const Json root = Json::parse(jsonText.begin(), jsonText.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        return Fail(ConfigCode::ParseError, {}, "The config is not valid JSON.");
    }
    if (!root.is_object()) {
        return Fail(ConfigCode::WrongType, {}, "Expected a JSON object at the top level.");
    }
    ConfigResult result = RejectUnknownFields(root, {}, {"schemaVersion", "search", "database", "tiers"});
    if (!result.IsValid()) {
        return result;
    }

    PoseDriveConfig config;
    result = ReadUnsigned32(root, {}, "schemaVersion", /*required=*/true, config.schemaVersion);
    if (!result.IsValid()) {
        return result;
    }

    const Json* section = nullptr;
    result = ReadSection(root, "search", section);
    if (!result.IsValid()) {
        return result;
    }
    if (section != nullptr) {
        result = RejectUnknownFields(*section, "search", {"cacheCapacity", "cacheMaxAgeFrames"});
        if (result.IsValid()) {
            result = ReadUnsigned32(*section, "search", "cacheCapacity", false, config.search.cacheCapacity);
        }
        if (result.IsValid()) {
            result = ReadUnsigned32(*section, "search", "cacheMaxAgeFrames", false, config.search.cacheMaxAgeFrames);
        }
        if (!result.IsValid()) {
            return result;
        }
    }

    result = ReadSection(root, "database", section);
    if (!result.IsValid()) {
        return result;
    }
    if (section != nullptr) {
        result = RejectUnknownFields(*section, "database", {"maxSamples"});
        if (result.IsValid()) {
            result = ReadUnsigned(*section, "database", "maxSamples", false, config.database.maxSamples);
        }
        if (!result.IsValid()) {
            return result;
        }
    }

    const auto tiers = root.find("tiers");
    if (tiers == root.end()) {
        return Fail(ConfigCode::MissingField, "tiers", "Required field is missing.");
    }
    if (!tiers->is_array()) {
        return Fail(ConfigCode::WrongType, "tiers", "Expected an array.");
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
