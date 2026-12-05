// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "native_plugin_host.h"

#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::Plugins::Tests {
namespace {

const std::filesystem::path kValidPluginPath{AE_TEST_PLUGIN_VALID_PATH};
const std::filesystem::path kBadProtocolPluginPath{AE_TEST_PLUGIN_BAD_PROTOCOL_PATH};
const std::filesystem::path kNoEntryPluginPath{AE_TEST_PLUGIN_NO_ENTRY_PATH};

NativePluginDescriptor MakeDescriptor() {
    static const char* const capabilities[] = {"test.objects", "test.window"};
    NativePluginDescriptor descriptor;
    descriptor.abiVersion = kNativePluginProtocolVersion;
    descriptor.pluginId = "ae.unit-plugin";
    descriptor.displayName = "Unit Plugin";
    descriptor.versionMajor = 2U;
    descriptor.versionMinor = 3U;
    descriptor.versionPatch = 4U;
    descriptor.requiredEngineProtocol = kNativePluginProtocolVersion;
    descriptor.capabilityIds = capabilities;
    descriptor.capabilityCount = 2U;
    return descriptor;
}

} // namespace

TEST(NativePluginDescriptorValidationTest, ValidDescriptor_CopiesManifest) {
    const NativePluginDescriptor descriptor = MakeDescriptor();
    NativePluginManifest manifest;
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(&descriptor, manifest);
    EXPECT_TRUE(result.IsValid());
    EXPECT_EQ(manifest.pluginId, "ae.unit-plugin");
    EXPECT_EQ(manifest.displayName, "Unit Plugin");
    EXPECT_EQ(manifest.version, (NativePluginVersion{2U, 3U, 4U}));
    EXPECT_EQ(manifest.requiredEngineProtocol, kNativePluginProtocolVersion);
    EXPECT_EQ(manifest.capabilityIds, (std::vector<std::string>{"test.objects", "test.window"}));
}

TEST(NativePluginDescriptorValidationTest, NullDescriptor_ResetsManifest) {
    NativePluginManifest manifest{"junk", "Junk", {9U, 9U, 9U}, 9U, {"junk"}};
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(nullptr, manifest);
    EXPECT_EQ(result.code, NativePluginDescriptorCode::NullDescriptor);
    EXPECT_EQ(manifest, NativePluginManifest{});
}

TEST(NativePluginDescriptorValidationTest, BadAbiVersion_ReportsUnsupportedAbi) {
    NativePluginDescriptor descriptor = MakeDescriptor();
    descriptor.abiVersion = 99U;
    NativePluginManifest manifest;
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(&descriptor, manifest);
    EXPECT_EQ(result.code, NativePluginDescriptorCode::UnsupportedAbi);
    EXPECT_EQ(manifest, NativePluginManifest{});
}

TEST(NativePluginDescriptorValidationTest, NullIdentifier_ReportsInvalidIdentifier) {
    NativePluginDescriptor descriptor = MakeDescriptor();
    descriptor.pluginId = nullptr;
    NativePluginManifest manifest;
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(&descriptor, manifest);
    EXPECT_EQ(result.code, NativePluginDescriptorCode::InvalidIdentifier);
}

TEST(NativePluginDescriptorValidationTest, TooManyCapabilities_ReportsLimit) {
    NativePluginDescriptor descriptor = MakeDescriptor();
    descriptor.capabilityCount =
        static_cast<std::uint32_t>(NativePluginRegistry::kMaximumCapabilitiesPerPlugin + 1U);
    NativePluginManifest manifest;
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(&descriptor, manifest);
    EXPECT_EQ(result.code, NativePluginDescriptorCode::TooManyCapabilities);
}

TEST(NativePluginDescriptorValidationTest, NullArrayWithCount_ReportsInvalidCapabilityId) {
    NativePluginDescriptor descriptor = MakeDescriptor();
    descriptor.capabilityIds = nullptr;
    NativePluginManifest manifest;
    const NativePluginDescriptorResult result = ValidateNativePluginDescriptor(&descriptor, manifest);
    EXPECT_EQ(result.code, NativePluginDescriptorCode::InvalidCapabilityId);
}

TEST(NativePluginHostTest, LoadValidPlugin_RegistersManifestAndUnloads) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    const NativePluginLoadResult loaded = host.Load(kValidPluginPath);
    EXPECT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_EQ(loaded.pluginId, "ae.test-plugin");
    EXPECT_TRUE(host.IsLoaded("ae.test-plugin"));
    EXPECT_EQ(host.LoadedCount(), 1U);

    const NativePluginManifest* manifest = registry.FindManifest("ae.test-plugin");
    ASSERT_NE(manifest, nullptr);
    EXPECT_EQ(manifest->displayName, "Host Fixture Plugin");
    EXPECT_EQ(manifest->version, (NativePluginVersion{1U, 2U, 3U}));
    EXPECT_EQ(manifest->capabilityIds, (std::vector<std::string>{"test.objects", "test.window"}));

    EXPECT_TRUE(host.Unload("ae.test-plugin"));
    EXPECT_FALSE(host.IsLoaded("ae.test-plugin"));
    EXPECT_EQ(host.LoadedCount(), 0U);
    EXPECT_EQ(registry.FindManifest("ae.test-plugin"), nullptr);
}

TEST(NativePluginHostTest, LoadMissingFile_ReturnsFileNotFound) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    const std::filesystem::path missing =
        std::filesystem::temp_directory_path() / "ae-missing-test-plugin.aeplugin";
    const NativePluginLoadResult result = host.Load(missing);
    EXPECT_EQ(result.code, NativePluginLoadCode::FileNotFound);
    EXPECT_EQ(host.LoadedCount(), 0U);
    EXPECT_EQ(registry.GetManifestCount(), 0U);
}

TEST(NativePluginHostTest, LoadLibraryWithoutEntry_ReturnsEntryMissing) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    const NativePluginLoadResult result = host.Load(kNoEntryPluginPath);
    EXPECT_EQ(result.code, NativePluginLoadCode::EntryMissing) << result.message;
    EXPECT_EQ(host.LoadedCount(), 0U);
    EXPECT_EQ(registry.GetManifestCount(), 0U);
}

TEST(NativePluginHostTest, LoadBadProtocolPlugin_ReturnsUnsupportedProtocol) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    const NativePluginLoadResult result = host.Load(kBadProtocolPluginPath);
    EXPECT_EQ(result.code, NativePluginLoadCode::UnsupportedProtocol) << result.message;
    EXPECT_EQ(host.LoadedCount(), 0U);
    EXPECT_EQ(registry.GetManifestCount(), 0U);
}

TEST(NativePluginHostTest, LoadDuplicatePlugin_RejectsSecondLoad) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    EXPECT_TRUE(host.Load(kValidPluginPath).IsLoaded());
    const NativePluginLoadResult second = host.Load(kValidPluginPath);
    EXPECT_EQ(second.code, NativePluginLoadCode::ManifestRejected);
    EXPECT_EQ(host.LoadedCount(), 1U);
    EXPECT_TRUE(host.Unload("ae.test-plugin"));
    EXPECT_FALSE(host.Unload("ae.test-plugin"));
}

TEST(NativePluginHostTest, UnloadUnknownPlugin_ReturnsFalse) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    EXPECT_FALSE(host.Unload("ae.never-loaded"));
}

TEST(NativePluginHostTest, OpenScope_BlocksUnloadUntilClosed) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    ASSERT_TRUE(host.Load(kValidPluginPath).IsLoaded());
    const std::optional<NativePluginRegistrationScope> scope = registry.OpenScope("ae.test-plugin");
    ASSERT_TRUE(scope.has_value());
    EXPECT_FALSE(host.Unload("ae.test-plugin"));
    EXPECT_TRUE(host.IsLoaded("ae.test-plugin"));
    EXPECT_TRUE(registry.CloseScope(*scope).IsAccepted());
    EXPECT_TRUE(host.Unload("ae.test-plugin"));
}

TEST(NativePluginHostTest, ReloadAfterUnload_Succeeds) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    ASSERT_TRUE(host.Load(kValidPluginPath).IsLoaded());
    ASSERT_TRUE(host.Unload("ae.test-plugin"));
    const NativePluginLoadResult reloaded = host.Load(kValidPluginPath);
    EXPECT_TRUE(reloaded.IsLoaded()) << reloaded.message;
    EXPECT_TRUE(host.Unload("ae.test-plugin"));
}

TEST(NativePluginHostTest, LoadExpectedIdMismatch_RejectsWithoutRegistering) {
    NativePluginRegistry registry;
    NativePluginHost host(registry);
    const NativePluginLoadResult mismatch = host.Load(kValidPluginPath, {}, "ae.other-plugin");
    EXPECT_EQ(mismatch.code, NativePluginLoadCode::ManifestRejected);
    EXPECT_FALSE(host.IsLoaded("ae.test-plugin"));
    EXPECT_FALSE(host.IsLoaded("ae.other-plugin"));
    EXPECT_EQ(host.LoadedCount(), 0U);
    EXPECT_EQ(registry.GetManifestCount(), 0U);

    const NativePluginLoadResult matched = host.Load(kValidPluginPath, {}, "ae.test-plugin");
    EXPECT_TRUE(matched.IsLoaded()) << matched.message;
    EXPECT_TRUE(host.Unload("ae.test-plugin"));
}

TEST(NativePluginHostTest, HostApiV2ValidationAndDescriptorV2) {
    const AeEngineHostApi api = MakeDefaultEngineHostApi();
    EXPECT_TRUE(ValidateNativePluginHostApi(&api));
    EXPECT_FALSE(ValidateNativePluginHostApi(nullptr));

    AeEngineHostApi badVersion = api;
    badVersion.apiVersion = 1U;
    EXPECT_FALSE(ValidateNativePluginHostApi(&badVersion));

    AeEngineHostApi badSize = api;
    badSize.structSize = 8U;
    EXPECT_FALSE(ValidateNativePluginHostApi(&badSize));

    AeEngineHostApi missingFn = api;
    missingFn.allocate = nullptr;
    EXPECT_FALSE(ValidateNativePluginHostApi(&missingFn));

    void* mem = api.allocate(64U, 16U);
    ASSERT_NE(mem, nullptr);
    api.deallocate(mem, 16U);
    EXPECT_GT(api.monotonicTimeNs(), 0U);

    const char* caps[] = {"ae.render"};
    NativePluginDescriptorV2 desc{};
    desc.abiVersion = kNativePluginHostApiVersion;
    desc.pluginId = "ae.v2-sample";
    desc.displayName = "V2 Sample";
    desc.versionMajor = 2U;
    desc.versionMinor = 1U;
    desc.versionPatch = 0U;
    desc.requiredEngineProtocol = kNativePluginProtocolVersion;
    desc.capabilityIds = caps;
    desc.capabilityCount = 1U;
    desc.initializeV2 = [](const AeEngineHostApi* hostApi) -> int {
        return ValidateNativePluginHostApi(hostApi) ? 0 : -1;
    };

    NativePluginManifest manifest;
    const NativePluginDescriptorResult res = ValidateNativePluginDescriptorV2(&desc, manifest);
    EXPECT_TRUE(res.IsValid()) << res.message;
    EXPECT_EQ(manifest.pluginId, "ae.v2-sample");
    EXPECT_EQ(manifest.capabilityIds.size(), 1U);
    EXPECT_EQ(desc.initializeV2(&api), 0);
}

} // namespace AE::Plugins::Tests
