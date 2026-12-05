// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_plugin.h"

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "plugin_manifest_validation.h"

namespace AE::PoseDrive {
namespace {

// The plugin root, found from this file: <root>/Tests/posedrive_plugin_tests.cpp.
std::filesystem::path PluginRoot() {
    return std::filesystem::path(__FILE__).parent_path().parent_path();
}

TEST(PoseDrivePluginTest, ManifestPassesTheEnginesOwnValidation) {
    const Plugins::NativePluginManifest manifest = MakePluginManifest();
    EXPECT_EQ(manifest.pluginId, "ae.posedrive");
    EXPECT_EQ(manifest.displayName, "PoseDrive");
    EXPECT_EQ(manifest.requiredEngineProtocol, Plugins::kNativePluginProtocolVersion);
    EXPECT_TRUE(Plugins::ValidateNativePluginManifest(manifest, Plugins::NativePluginCapabilityPolicy{}).IsValid());
}

TEST(PoseDrivePluginTest, RegistersOnceAndUnregisters) {
    Plugins::NativePluginRegistry registry;
    ASSERT_TRUE(RegisterPlugin(registry).IsAccepted());
    ASSERT_NE(registry.FindManifest(kPluginId), nullptr);
    EXPECT_EQ(registry.FindManifest(kPluginId)->version, kPluginVersion);

    const Plugins::NativePluginRegistryResult duplicate = RegisterPlugin(registry);
    EXPECT_FALSE(duplicate.IsAccepted());
    EXPECT_EQ(registry.GetManifestCount(), 1U);

    EXPECT_TRUE(UnregisterPlugin(registry).IsAccepted());
    EXPECT_EQ(registry.FindManifest(kPluginId), nullptr);
    EXPECT_EQ(UnregisterPlugin(registry).code, Plugins::NativePluginRegistryCode::NotFound);
}

TEST(PoseDrivePluginTest, AnOpenScopeBlocksUnregistering) {
    Plugins::NativePluginRegistry registry;
    ASSERT_TRUE(RegisterPlugin(registry).IsAccepted());
    const auto scope = registry.OpenScope(kPluginId);
    ASSERT_TRUE(scope.has_value());

    EXPECT_EQ(UnregisterPlugin(registry).code, Plugins::NativePluginRegistryCode::Busy);
    EXPECT_NE(registry.FindManifest(kPluginId), nullptr);

    ASSERT_TRUE(registry.CloseScope(*scope).IsAccepted());
    EXPECT_TRUE(UnregisterPlugin(registry).IsAccepted());
}

TEST(PoseDrivePluginTest, PluginJsonAgreesWithTheCodeIdentity) {
    const std::filesystem::path manifestPath = PluginRoot() / "plugin.json";
    std::ifstream stream(manifestPath);
    ASSERT_TRUE(stream.good()) << "No plugin.json at " << manifestPath.string();
    const nlohmann::json json = nlohmann::json::parse(stream, nullptr, /*allow_exceptions=*/false);
    ASSERT_TRUE(json.is_object());

    EXPECT_EQ(json.value("id", ""), std::string(kPluginId));
    EXPECT_EQ(json.value("displayName", ""), std::string(kPluginDisplayName));
    EXPECT_EQ(json.value("category", ""), "Animation");
    const std::string version = std::to_string(kPluginVersion.major) + "." + std::to_string(kPluginVersion.minor) +
                                "." + std::to_string(kPluginVersion.patch);
    EXPECT_EQ(json.value("version", ""), version);
}

} // namespace
} // namespace AE::PoseDrive
