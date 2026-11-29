// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::Asset {

class IAssetImporter;
class IAssetManager;

/// Registers the Data Table source importers and typed asset-manager loader on existing services.
/// This helper owns no service, queue, cache, registry, path, worker, or loaded table state.
void RegisterDataTablePipeline(IAssetImporter& importer, IAssetManager& assetManager);

} // namespace AE::Asset
