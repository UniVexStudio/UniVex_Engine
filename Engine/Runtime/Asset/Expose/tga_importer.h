// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "i_asset_importer.h"

namespace AE::Asset {

/// Registers the bounded raw TGA source importer for `.tga`. The importer owns only capped source
/// reading, TGA-to-RGBA8 decoding, and atomic `.aetex` publication; AssetImporter owns database
/// registration.
void RegisterTgaImporter(IAssetImporter& importer);

} // namespace AE::Asset
