// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::Asset {

class IAssetManager;

/// Registers the existing envelope-backed DataTable loader with the supplied asset manager.
/// Registration is synchronous; individual loads retain AssetManager's asynchronous and
/// reference-counted ownership semantics.
void RegisterDataTableAssetLoader(IAssetManager& assetManager);

} // namespace AE::Asset
