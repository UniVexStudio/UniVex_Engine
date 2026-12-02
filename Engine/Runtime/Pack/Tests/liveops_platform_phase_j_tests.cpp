// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>

#include "i_platform_storefront.h"
#include "i_xr_runtime.h"
#include "patch_manager.h"
#include "store_packaging.h"
#include "telemetry_service.h"

namespace AE::Pack {
namespace {

TEST(LiveOpsPhaseJTest, TelemetryConsentGateAndJsonlExport) {
    const std::filesystem::path logFile =
        std::filesystem::temp_directory_path() / "ae_test_telemetry.jsonl";
    std::filesystem::remove(logFile);

    Core::TelemetryService telemetry("sess-42");
    telemetry.AddSink(std::make_shared<Core::JsonFileTelemetrySink>(logFile));

    // Ignored while consent is disabled.
    telemetry.RecordEvent("startup", {{"platform", "linux"}});
    EXPECT_EQ(telemetry.PendingEventCount(), 0U);

    telemetry.SetConsentEnabled(true);
    telemetry.RecordEvent("startup", {{"platform", "linux"}, {"tier", "Ultra"}});
    EXPECT_EQ(telemetry.PendingEventCount(), 1U);
    telemetry.Flush();
    EXPECT_EQ(telemetry.PendingEventCount(), 0U);
    ASSERT_TRUE(std::filesystem::exists(logFile));

    std::ifstream in(logFile);
    std::string line;
    std::getline(in, line);
    EXPECT_NE(line.find("\"event\":\"startup\""), std::string::npos);
    EXPECT_NE(line.find("\"tier\":\"Ultra\""), std::string::npos);
    std::filesystem::remove(logFile);
}

TEST(LiveOpsPhaseJTest, PatchManagerPriorityIntegrityCheckAndRollback) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "ae_test_patch_mgr";
    std::filesystem::remove_all(root);
    const std::filesystem::path baseDir = root / "base";
    const std::filesystem::path patch1Dir = root / "patch1";
    const std::filesystem::path patch2Dir = root / "patch2";
    std::filesystem::create_directories(baseDir / "Materials");
    std::filesystem::create_directories(patch1Dir / "Materials");
    std::filesystem::create_directories(patch2Dir / "Materials");
    {
        std::ofstream(baseDir / "Materials/Hero.aematerial") << "BASE";
        std::ofstream(patch1Dir / "Materials/Hero.aematerial") << "PATCH1";
        std::ofstream(patch1Dir / "patch.manifest") << "v1.0.1";
        std::ofstream(patch2Dir / "Materials/Hero.aematerial") << "PATCH2";
    }

    std::string p1Hash;
    ASSERT_TRUE(ComputeFileIntegrityHashHex(patch1Dir / "patch.manifest", p1Hash));
    EXPECT_EQ(p1Hash.size(), 64U);

    PatchManager mgr(baseDir);
    EXPECT_EQ(mgr.ResolvePatchedAssetPath("Materials/Hero.aematerial"),
              baseDir / "Materials/Hero.aematerial");

    // Traversal attempts must be rejected.
    std::ofstream(root / "secret.txt") << "SECRET";
    EXPECT_TRUE(mgr.ResolvePatchedAssetPath("../secret.txt").empty());
    EXPECT_TRUE(mgr.ResolvePatchedAssetPath("Materials/../../secret.txt").empty());

    // Wrong digest rejected.
    EXPECT_FALSE(mgr.MountPatch({"hotfix-1", "1.0.1", 10, patch1Dir, std::string(64U, '0')}));
    // Valid digest accepted.
    ASSERT_TRUE(mgr.MountPatch({"hotfix-1", "1.0.1", 10, patch1Dir, p1Hash}));
    EXPECT_EQ(mgr.ResolvePatchedAssetPath("Materials/Hero.aematerial"),
              patch1Dir / "Materials/Hero.aematerial");

    // Higher-priority patch wins.
    ASSERT_TRUE(mgr.MountPatch({"dlc-2", "1.1.0", 20, patch2Dir, ""}));
    EXPECT_EQ(mgr.ResolvePatchedAssetPath("Materials/Hero.aematerial"),
              patch2Dir / "Materials/Hero.aematerial");

    // Rollback restores priority 10 patch cleanly.
    ASSERT_TRUE(mgr.RollbackPatch("dlc-2"));
    EXPECT_EQ(mgr.ResolvePatchedAssetPath("Materials/Hero.aematerial"),
              patch1Dir / "Materials/Hero.aematerial");

    std::filesystem::remove_all(root);
}

TEST(LiveOpsPhaseJTest, StorefrontPackagingAndMockXrRuntimeWork) {
    Platform::LocalMockPlatformStorefront store;
    EXPECT_FALSE(store.IsAchievementUnlocked("FIRST_BUILD"));
    ASSERT_TRUE(store.SetAchievementProgress("FIRST_BUILD", 0.5F));
    EXPECT_FALSE(store.IsAchievementUnlocked("FIRST_BUILD"));
    ASSERT_TRUE(store.SetAchievementProgress("FIRST_BUILD", 1.0F));
    EXPECT_TRUE(store.IsAchievementUnlocked("FIRST_BUILD"));
    ASSERT_TRUE(store.SetStatInt("matches_played", 12));
    EXPECT_EQ(store.GetStatInt("matches_played"), 12);
    store.GrantEntitlement("DLC_EXPANSION_1");
    EXPECT_TRUE(store.HasEntitlement("DLC_EXPANSION_1"));

    const std::vector<std::uint8_t> savePayload{1, 2, 3, 4};
    ASSERT_TRUE(store.WriteCloudFile("slot0.sav", savePayload));
    std::vector<std::uint8_t> loadedPayload;
    ASSERT_TRUE(store.ReadCloudFile("slot0.sav", loadedPayload));
    EXPECT_EQ(loadedPayload, savePayload);

    StorePackageSpec winSpec{};
    winSpec.appName = "DemoGame";
    winSpec.appVersion = "1.2.0";
    winSpec.executableName = "DemoGame.exe";
    winSpec.codeSigningIdentity = "Westward Studio Cert";
    winSpec.stagedDirectory = "Build/Staged";
    winSpec.targetOs = StorePackageTargetOs::Windows;
    const std::string iss = GenerateWindowsInstallerScript(winSpec);
    EXPECT_NE(iss.find("AppName=DemoGame"), std::string::npos);
    EXPECT_NE(iss.find("SignTool=signtool"), std::string::npos);
    EXPECT_NE(iss.find("https://timestamp.digicert.com"), std::string::npos);
    EXPECT_NE(BuildCodeSigningCommand(winSpec, "DemoGame.exe").find("signtool sign"),
              std::string::npos);

    // Command/script injection attempts must be rejected.
    StorePackageSpec badSpec = winSpec;
    badSpec.codeSigningIdentity = "Cert\" & calc.exe & \"";
    EXPECT_TRUE(GenerateWindowsInstallerScript(badSpec).empty());
    EXPECT_TRUE(BuildCodeSigningCommand(badSpec, "DemoGame.exe").empty());
    StorePackageSpec badExe = winSpec;
    badExe.executableName = "../evil;id";
    EXPECT_TRUE(GenerateLinuxAppImageDesktop(badExe).empty());

    const std::filesystem::path appImageDir =
        std::filesystem::temp_directory_path() / "ae_test_store_appimage";
    std::filesystem::remove_all(appImageDir);
    StorePackageSpec linuxSpec{};
    linuxSpec.appName = "DemoGame";
    linuxSpec.appVersion = "1.2.0";
    linuxSpec.executableName = "ae_runtime";
    linuxSpec.targetOs = StorePackageTargetOs::Linux;
    ASSERT_TRUE(EmitStorePackagingManifests(linuxSpec, appImageDir));
#if !defined(_WIN32)
    const auto appRunPerms = std::filesystem::status(appImageDir / "AppRun").permissions();
    EXPECT_NE(appRunPerms & std::filesystem::perms::owner_exec, std::filesystem::perms::none);
#endif
    std::filesystem::remove_all(appImageDir);

    Platform::MockXrRuntime xr(0.064F);
    ASSERT_TRUE(xr.BeginFrame());
    const auto leftEye = xr.GetEyeView(Platform::XrEye::Left);
    const auto rightEye = xr.GetEyeView(Platform::XrEye::Right);
    EXPECT_NEAR(rightEye.pose.position[0] - leftEye.pose.position[0], 0.064F, 1.0e-5F);
    EXPECT_TRUE(xr.GetControllerState(Platform::XrHand::Right).pose.tracked);
    xr.EndFrame();
}

} // namespace
} // namespace AE::Pack
