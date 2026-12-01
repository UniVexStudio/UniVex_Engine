// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <filesystem>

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

} // namespace AE::Editor
