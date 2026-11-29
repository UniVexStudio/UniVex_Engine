// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "i_asset_importer.h"

namespace AE::Asset {

/// Registers the `.ttf`/`.otf` → `.aefont` importer: bounded source read, sfnt-magic check, raw
/// bytes wrapped in a `FontAsset` with the source stem as the family name. Called once from
/// engine startup next to the other format importers.
void RegisterTtfImporter(IAssetImporter& importer);

} // namespace AE::Asset
