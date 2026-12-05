// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace AE::PoseDrive {

// PoseDrive's settings, read from `Config/posedrive.config.json` (or a project's own file of the same shape).
//
// Everything here is data: how big the search cache is, how many poses a database may hold, and, per platform
// tier, how precisely features are stored and how often a character may search. Nothing about animations,
// movement kinds or bone names lives in code or in this file; those belong to the pose-database schema.

/// How a feature value is stored in a cooked database: the memory / precision trade of a platform tier.
enum class FeatureQuantization : std::uint8_t {
    Float32 = 0,
    Float16,
    UInt8,
};

inline constexpr std::uint32_t kConfigSchemaVersion = 1U;
inline constexpr std::size_t kMaximumConfigFileBytes = 256U * 1024U;
inline constexpr std::size_t kMaximumTiers = 8U;
inline constexpr std::size_t kMaximumIdentifierBytes = 64U;

struct SearchSettings final {
    static constexpr std::uint32_t kMaximumCacheCapacity = 65536U;
    static constexpr std::uint32_t kMaximumCacheAgeFrames = 3600U;

    /// Search results kept for reuse, and how many frames a result stays valid.
    std::uint32_t cacheCapacity = 256U;
    std::uint32_t cacheMaxAgeFrames = 8U;

    [[nodiscard]] bool operator==(const SearchSettings&) const noexcept = default;
};

struct DatabaseSettings final {
    static constexpr std::uint64_t kMaximumSamplesLimit = 67108864ULL;

    /// The most poses one database may hold (a builder refuses more).
    std::uint64_t maxSamples = 4194304ULL;

    [[nodiscard]] bool operator==(const DatabaseSettings&) const noexcept = default;
};

/// A platform class with its own precision and search-rate limits, for example desktop and mobile.
struct PerformanceTier final {
    static constexpr std::uint32_t kMaximumFeatureDimensions = 256U;
    static constexpr float kMaximumSearchHz = 240.0F;

    std::string id;
    /// Lower-case platform names as `PluginManager::CurrentPlatform()` gives them: "windows", "linux", "android".
    std::vector<std::string> platforms;
    FeatureQuantization quantization = FeatureQuantization::Float32;
    /// A schema with more feature dimensions than this is refused for the tier.
    std::uint32_t maxFeatureDimensions = 64U;
    /// How often one character may run a full search.
    float maxSearchHz = 60.0F;

    [[nodiscard]] bool operator==(const PerformanceTier&) const noexcept = default;
};

struct PoseDriveConfig final {
    std::uint32_t schemaVersion = kConfigSchemaVersion;
    SearchSettings search;
    DatabaseSettings database;
    std::vector<PerformanceTier> tiers;

    [[nodiscard]] bool operator==(const PoseDriveConfig&) const noexcept = default;
};

enum class ConfigCode : std::uint8_t {
    Valid = 0,
    FileNotFound,
    FileTooLarge,
    ParseError,
    UnsupportedSchema,
    MissingField,
    WrongType,
    OutOfRange,
    UnknownField,
    InvalidIdentifier,
    InvalidPlatform,
    DuplicateTier,
    DuplicatePlatform,
    NoTiers,
    TooManyTiers,
};

struct ConfigResult final {
    ConfigCode code = ConfigCode::ParseError;
    /// Where the problem is, for example "tiers[1].maxSearchHz". Empty when valid.
    std::string field;
    std::string message;

    [[nodiscard]] bool IsValid() const noexcept {
        return code == ConfigCode::Valid;
    }
};

/// Whether `platform` is one the engine builds for ("windows", "linux", "android").
[[nodiscard]] bool IsKnownPlatform(std::string_view platform) noexcept;

/// Checks a config built in code (the editor's, a test's) with the same rules the parser applies.
[[nodiscard]] ConfigResult ValidatePoseDriveConfig(const PoseDriveConfig& config);

/// Parses and validates JSON text. `outConfig` is written only on success. Unknown fields are refused, so a
/// misspelt setting is an error and not a silently ignored default.
[[nodiscard]] ConfigResult ParsePoseDriveConfig(std::string_view jsonText, PoseDriveConfig& outConfig);

/// Reads a file of at most `kMaximumConfigFileBytes` and parses it.
[[nodiscard]] ConfigResult LoadPoseDriveConfig(const std::filesystem::path& path, PoseDriveConfig& outConfig);

/// The tier that lists `platform`, or null. Validation guarantees a platform is in at most one tier.
[[nodiscard]] const PerformanceTier* FindTierForPlatform(const PoseDriveConfig& config,
                                                         std::string_view platform) noexcept;

[[nodiscard]] std::string_view FeatureQuantizationName(FeatureQuantization quantization) noexcept;

} // namespace AE::PoseDrive
