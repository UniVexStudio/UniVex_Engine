// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "asset_guid.h"

namespace AE::Asset {

inline constexpr std::size_t kMaximumPoseDatabaseClipRules = 8192U;
inline constexpr std::size_t kMaximumPoseDatabaseIdentifierBytes = 128U;
inline constexpr std::size_t kMaximumPoseDatabaseSchemaBytes = 256U * 1024U;
inline constexpr std::size_t kMaximumPoseDatabaseTags = 32U;
inline constexpr std::size_t kMaximumPoseDatabasePayloadBytes = 16U * 1024U * 1024U;

/// What a Pose Database does with one clip of its animation library. A clip with no rule is used as is (enabled, not
/// looping, no tags).
struct PoseDatabaseClipRule final {
    AssetGuid clip{};
    bool enabled = true;
    bool looping = false;
    /// Tag names (from the schema's tags) every sample of the clip carries.
    std::vector<std::string> tags;
    [[nodiscard]] bool operator==(const PoseDatabaseClipRule&) const noexcept = default;
};

/// A Pose Database as it is authored: where its clips come from, what it measures and how it is built. The built
/// (cooked) search database is made from this by the PoseDrive plugin, which also owns what the schema text means;
/// the engine stores and validates only the shape so the asset has a GUID, is cooked and has its dependencies listed.
struct PoseDatabaseAsset final {
    std::string databaseId;
    /// The Animation Library the database takes its clips from (invalid until one is chosen).
    AssetGuid animationLibrary{};
    /// The pose schema as JSON text (empty until one is written).
    std::string schemaJson;
    std::vector<PoseDatabaseClipRule> clipRules;
    /// "float32", "float16" or "uint8".
    std::string quantization = "float32";
    /// "auto", "linear", "kd" or "vp".
    std::string index = "auto";
    [[nodiscard]] bool operator==(const PoseDatabaseAsset&) const noexcept = default;
};

/// Whether the descriptor is storable: a non-empty bounded id, a schema within the size cap, unique non-zero rule
/// GUIDs, bounded NUL-free tag names (at most `kMaximumPoseDatabaseTags` per rule) and a known quantization and index.
[[nodiscard]] bool IsPoseDatabaseAssetValid(const PoseDatabaseAsset& asset) noexcept;

/// Writes `asset` to `path` as a `.ae*` envelope with `AssetKind::PoseDatabase`. False (logged) for an invalid
/// descriptor or a failed write.
[[nodiscard]] bool SavePoseDatabaseAsset(const PoseDatabaseAsset& asset, const std::filesystem::path& path);

/// Loads `path`, filling `outAsset` only when the envelope is a PoseDatabase and the contents validate.
[[nodiscard]] bool LoadPoseDatabaseAsset(const std::filesystem::path& path, PoseDatabaseAsset& outAsset);

} // namespace AE::Asset
