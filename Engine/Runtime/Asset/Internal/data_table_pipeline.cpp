// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "data_table_pipeline.h"

#include "data_table_asset_manager.h"
#include "data_table_importer.h"

namespace AE::Asset {

void RegisterDataTablePipeline(IAssetImporter& importer, IAssetManager& assetManager) {
    RegisterDataTableImporters(importer);
    RegisterDataTableAssetLoader(assetManager);
}

} // namespace AE::Asset
