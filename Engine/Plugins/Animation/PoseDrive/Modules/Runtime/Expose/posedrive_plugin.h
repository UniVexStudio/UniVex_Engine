// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "plugin_registry.h"

#include <string_view>

namespace AE::PoseDrive {

/// PoseDrive's identity. `plugin.json` at the plugin root must agree with these (a test checks it).
inline constexpr std::string_view kPluginId = "ae.posedrive";
inline constexpr std::string_view kPluginDisplayName = "PoseDrive";
inline constexpr Plugins::NativePluginVersion kPluginVersion{0U, 1U, 0U};

/// The manifest PoseDrive registers. Capabilities are added by the phase that ships the feature they name,
/// so the list never claims more than the plugin does.
[[nodiscard]] Plugins::NativePluginManifest MakePluginManifest();

/// Registers / removes PoseDrive in `registry`. Returns the registry's own answer: a duplicate id, a full
/// registry, an open scope (on unregister) or an invalid manifest is reported, never ignored.
[[nodiscard]] Plugins::NativePluginRegistryResult RegisterPlugin(Plugins::NativePluginRegistry& registry);
[[nodiscard]] Plugins::NativePluginRegistryResult UnregisterPlugin(Plugins::NativePluginRegistry& registry);

} // namespace AE::PoseDrive
