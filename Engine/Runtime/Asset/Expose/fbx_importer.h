// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "i_asset_importer.h"

namespace AE::Asset {

/// Registers the FBX source importer. It reads the caller-owned path, converts it through
/// ConvertFbxMesh and publishes one validated MeshAsset as a .aemodel destination, leaving
/// AssetImporter responsible for database registration. It owns no materials, textures,
/// separate skeleton or animation assets, VFS mounts, GPU resources or background work (a skinned
/// mesh keeps its skin inside the .aemodel).
void RegisterFbxImporter(IAssetImporter& importer);

} // namespace AE::Asset
