// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "pose_database_asset.h"

#include <algorithm>
#include <array>
#include <exception>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "ae_file_envelope.h"
#include "logging_macros.h"

namespace AE::Asset {
namespace {

using Json = nlohmann::json;
constexpr std::string_view kPoseDatabaseSchema = "ae-pose-database-v1";
constexpr std::array<std::string_view, 3> kQuantizations{"float32", "float16", "uint8"};
constexpr std::array<std::string_view, 4> kIndexes{"auto", "linear", "kd", "vp"};

[[nodiscard]] bool OneOf(const std::string_view value, const std::span<const std::string_view> allowed) noexcept {
    return std::ranges::find(allowed, value) != allowed.end();
}

[[nodiscard]] bool GoodName(const std::string& name) noexcept {
    return !name.empty() && name.size() <= kMaximumPoseDatabaseIdentifierBytes && !name.contains('\0');
}

} // namespace

bool IsPoseDatabaseAssetValid(const PoseDatabaseAsset& asset) noexcept {
    if (!GoodName(asset.databaseId) || asset.schemaJson.size() > kMaximumPoseDatabaseSchemaBytes ||
        asset.schemaJson.contains('\0') || asset.clipRules.size() > kMaximumPoseDatabaseClipRules ||
        !OneOf(asset.quantization, kQuantizations) || !OneOf(asset.index, kIndexes)) {
        return false;
    }
    std::unordered_set<std::uint64_t> seen;
    for (const PoseDatabaseClipRule& rule : asset.clipRules) {
        if (rule.clip == kInvalidAssetGuid || !seen.insert(rule.clip.value).second ||
            rule.tags.size() > kMaximumPoseDatabaseTags) {
            return false;
        }
        for (const std::string& tag : rule.tags) {
            if (!GoodName(tag)) {
                return false;
            }
        }
    }
    return true;
}

bool SavePoseDatabaseAsset(const PoseDatabaseAsset& asset, const std::filesystem::path& path) {
    if (!IsPoseDatabaseAssetValid(asset)) {
        AE_ERROR("PoseDatabaseAsset: refusing to save an invalid pose database to {}", path.string());
        return false;
    }
    Json document{{"schema", kPoseDatabaseSchema},
                  {"databaseId", asset.databaseId},
                  {"animationLibrary", asset.animationLibrary.value},
                  {"schemaJson", asset.schemaJson},
                  {"quantization", asset.quantization},
                  {"index", asset.index},
                  {"clipRules", Json::array()}};
    for (const PoseDatabaseClipRule& rule : asset.clipRules) {
        document["clipRules"].push_back(
            {{"clip", rule.clip.value}, {"enabled", rule.enabled}, {"looping", rule.looping}, {"tags", rule.tags}});
    }
    const std::string serialized = document.dump();
    if (serialized.size() > kMaximumPoseDatabasePayloadBytes) {
        AE_ERROR("PoseDatabaseAsset: serialized payload is oversized for {}", path.string());
        return false;
    }
    const auto* const bytes = reinterpret_cast<const std::byte*>(serialized.data());
    return WriteAeFile(path, AssetKind::PoseDatabase, std::vector<std::byte>(bytes, bytes + serialized.size()));
}

bool LoadPoseDatabaseAsset(const std::filesystem::path& path, PoseDatabaseAsset& outAsset) {
    const std::optional<std::pair<AeFileHeader, std::vector<std::byte>>> file = ReadAeFile(path);
    if (!file.has_value() || file->first.assetType != AssetKind::PoseDatabase || file->second.empty() ||
        file->second.size() > kMaximumPoseDatabasePayloadBytes) {
        AE_ERROR("PoseDatabaseAsset: invalid pose database envelope {}", path.string());
        return false;
    }
    try {
        const Json document = Json::parse(std::string(reinterpret_cast<const char*>(file->second.data()), file->second.size()));
        if (!document.is_object() || document.value("schema", std::string{}) != kPoseDatabaseSchema) {
            return false;
        }
        PoseDatabaseAsset candidate;
        candidate.databaseId = document.at("databaseId").get<std::string>();
        candidate.animationLibrary = AssetGuid{document.at("animationLibrary").get<std::uint64_t>()};
        candidate.schemaJson = document.at("schemaJson").get<std::string>();
        candidate.quantization = document.at("quantization").get<std::string>();
        candidate.index = document.at("index").get<std::string>();
        const Json& rules = document.at("clipRules");
        if (!rules.is_array() || rules.size() > kMaximumPoseDatabaseClipRules) {
            return false;
        }
        for (const Json& value : rules) {
            PoseDatabaseClipRule rule;
            rule.clip = AssetGuid{value.at("clip").get<std::uint64_t>()};
            rule.enabled = value.at("enabled").get<bool>();
            rule.looping = value.at("looping").get<bool>();
            rule.tags = value.at("tags").get<std::vector<std::string>>();
            candidate.clipRules.push_back(std::move(rule));
        }
        if (!IsPoseDatabaseAssetValid(candidate)) {
            return false;
        }
        outAsset = std::move(candidate);
        return true;
    } catch (const std::exception& exception) {
        AE_ERROR("PoseDatabaseAsset: failed to parse {}: {}", path.string(), exception.what());
        return false;
    } catch (...) {
        AE_ERROR("PoseDatabaseAsset: failed to parse {} with an unknown exception", path.string());
        return false;
    }
}

} // namespace AE::Asset
