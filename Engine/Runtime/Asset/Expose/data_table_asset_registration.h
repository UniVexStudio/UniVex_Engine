// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <filesystem>
#include <optional>

#include "asset_guid.h"

namespace AE::Asset {

class IAssetDatabase;

/// Validates one envelope-backed `.aetable` file and registers its lexical path in the supplied
/// asset database. Returns the existing or newly generated GUID; returns nullopt without changing
/// the database when the extension, envelope, asset kind, or table payload is invalid.
[[nodiscard]] std::optional<AssetGuid> RegisterDataTableAsset(IAssetDatabase& database,
                                                                     const std::filesystem::path& path);

} // namespace AE::Asset
