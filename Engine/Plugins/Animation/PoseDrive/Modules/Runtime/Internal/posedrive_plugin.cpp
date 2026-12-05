// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_plugin.h"

#include <string>
#include <utility>

namespace AE::PoseDrive {

Plugins::NativePluginManifest MakePluginManifest() {
    Plugins::NativePluginManifest manifest;
    manifest.pluginId = std::string(kPluginId);
    manifest.displayName = std::string(kPluginDisplayName);
    manifest.version = kPluginVersion;
    manifest.requiredEngineProtocol = Plugins::kNativePluginProtocolVersion;
    return manifest;
}

Plugins::NativePluginRegistryResult RegisterPlugin(Plugins::NativePluginRegistry& registry) {
    return registry.RegisterManifest(MakePluginManifest());
}

Plugins::NativePluginRegistryResult UnregisterPlugin(Plugins::NativePluginRegistry& registry) {
    return registry.UnregisterManifest(kPluginId);
}

} // namespace AE::PoseDrive
