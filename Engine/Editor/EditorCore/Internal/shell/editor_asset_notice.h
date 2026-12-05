// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <filesystem>
#include <functional>

namespace AE::Asset {
struct MaterialAsset;
}

namespace AE::Core {
class EngineServices;
}

namespace AE::Editor {

/// Tells the engine that a file the editor itself just wrote has new bytes, so nothing has to wait
/// for the hot-reload poller to notice the timestamp - and so a save that keeps the file's size and
/// second is still seen, which polling cannot promise. Everything derived from that asset (a
/// material's linked program, a graph's spliced shader) is rebuilt from the new file on the next
/// frame. The event names the GUID the asset is already registered under, matching a record stored
/// relative to the content root; it never registers a second GUID for the same file.
void NotifyAssetChangedOnDisk(Core::EngineServices& services, const std::filesystem::path& absolutePath);

/// Reads `absolutePath` as a material, applies `change` to it, and writes it back. On a successful
/// write the new bytes are announced with NotifyAssetChangedOnDisk, so the object drawing this
/// material picks the edit up next frame - the thumbnail cache a save invalidates does not reach the
/// scene, which draws the material through the renderer's own cache. Returns whether the file was
/// written.
bool SaveMaterialAndNotify(Core::EngineServices& services, const std::filesystem::path& absolutePath,
                           const std::function<void(Asset::MaterialAsset&)>& change);

} // namespace AE::Editor
