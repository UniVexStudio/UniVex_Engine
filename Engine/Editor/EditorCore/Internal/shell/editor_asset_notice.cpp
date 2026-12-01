// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "editor_asset_notice.h"

#include "asset_reloaded_event.h"
#include "engine_services.h"
#include "i_asset_database.h"
#include "i_event_system.h"
#include "i_project_file_index.h"
#include "material_asset.h"

#include <filesystem>
#include <functional>
#include <system_error>

namespace AE::Editor {

void NotifyAssetChangedOnDisk(Core::EngineServices& services, const std::filesystem::path& absolutePath) {
    Asset::IAssetDatabase& database = services.GetAssetDatabase();
    // The author's material holds the GUID the file was picked under, and the registry may know it by
    // a path relative to the content root. Announce that record: registering the absolute form
    // instead would mint a second GUID for the same file and the event would reach nobody.
    std::error_code error;
    const std::filesystem::path canonicalPath = std::filesystem::weakly_canonical(absolutePath, error);
    const Asset::ProjectFileSnapshot snapshot = services.GetProjectFileIndex().GetSnapshot();
    Asset::AssetGuid guid = Asset::kInvalidAssetGuid;
    if (!error) {
        for (const Asset::AssetRecord& record : database.GetRegisteredAssets()) {
            if (record.guid == Asset::kInvalidAssetGuid || record.path.empty()) {
                continue;
            }
            std::error_code recordError;
            const std::filesystem::path storedPath =
                record.path.is_absolute() ? record.path : snapshot.contentRoot / record.path;
            const std::filesystem::path canonicalRecord = std::filesystem::weakly_canonical(storedPath, recordError);
            if (!recordError && canonicalRecord == canonicalPath) {
                guid = record.guid;
                break;
            }
        }
    }
    if (guid == Asset::kInvalidAssetGuid) {
        guid = database.Register(absolutePath);
    }
    if (guid == Asset::kInvalidAssetGuid) {
        return;
    }
    services.GetEventSystem().QueueEvent(Asset::AssetReloadedEvent{guid});
}

bool SaveMaterialAndNotify(Core::EngineServices& services, const std::filesystem::path& absolutePath,
                           const std::function<void(Asset::MaterialAsset&)>& change) {
    Asset::MaterialAsset material{};
    if (!Asset::LoadMaterialAsset(absolutePath, material)) {
        return false;
    }
    change(material);
    if (!Asset::SaveMaterialAsset(material, absolutePath)) {
        return false;
    }
    NotifyAssetChangedOnDisk(services, absolutePath);
    return true;
}

} // namespace AE::Editor
