// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

#include "ae_file_envelope.h"
#include "project_checker.h"

namespace AE::ProjectCheck::Tests {
namespace {

class ProjectCheckerTest : public ::testing::Test {
protected:
    void SetUp() override { m_root = ::AE::Tests::MakeTestCaseDirectory(); }

    void TearDown() override { std::filesystem::remove_all(m_root); }

    [[nodiscard]] std::filesystem::path WriteEnvelope(const std::string& name, const Asset::AssetKind kind) const {
        const std::filesystem::path path = m_root / name;
        EXPECT_TRUE(Asset::WriteAeFile(path, kind, {}));
        return path;
    }

    std::filesystem::path m_root;
};

TEST_F(ProjectCheckerTest, Run_IsReadOnlyAndRendersStableTextAndJson) {
    const std::filesystem::path scene = WriteEnvelope("valid.aescene", Asset::AssetKind::Scene);
    const std::string before = [] (const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }(scene);

    const ProjectCheckReport first = ProjectChecker{}.Run(ProjectCheckOptions{m_root, {}});
    const ProjectCheckReport second = ProjectChecker{}.Run(ProjectCheckOptions{m_root, {}});
    EXPECT_FALSE(first.HasErrors());
    EXPECT_EQ(RenderProjectCheckText(first), RenderProjectCheckText(second));
    const std::string json = RenderProjectCheckJson(first);
    EXPECT_EQ(json, RenderProjectCheckJson(second));
    EXPECT_NE(json.find("\"hasErrors\":false,\"diagnostics\":["), std::string::npos);

    std::ifstream input(scene, std::ios::binary);
    const std::string after{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    EXPECT_EQ(before, after);
    EXPECT_FALSE(std::filesystem::exists(m_root / ".aeassetdb"));
}

TEST_F(ProjectCheckerTest, Run_ResolvesRelativeAssetDatabasePathFromProjectRoot) {
    const std::filesystem::path databaseDirectory = m_root / "registry";
    ASSERT_TRUE(std::filesystem::create_directories(databaseDirectory));
    const std::filesystem::path databasePath = databaseDirectory / "custom.aeassetdb";
    {
        std::ofstream databaseFile(databasePath);
        databaseFile << "malformed registry";
    }

    const ProjectCheckReport report =
        ProjectChecker{}.Run(ProjectCheckOptions{m_root, "registry/custom.aeassetdb"});
    const auto iterator = std::find_if(report.diagnostics.begin(), report.diagnostics.end(),
                                       [&databasePath](const ProjectCheckDiagnostic& diagnostic) {
                                           return diagnostic.code == "registry.load.failed" &&
                                                  diagnostic.path == databasePath.lexically_normal();
                                       });
    EXPECT_NE(iterator, report.diagnostics.end());
}

TEST_F(ProjectCheckerTest, Run_IsolatesCorruptFilesAndAggregatesIndependentDiagnostics) {
    static_cast<void>(WriteEnvelope("good.aescene", Asset::AssetKind::Scene));
    static_cast<void>(WriteEnvelope("wrong.aemodel", Asset::AssetKind::Blob));
    {
        std::ofstream corrupt(m_root / "broken.aemodel", std::ios::binary);
        corrupt << "not-a-ae-envelope";
    }

    const ProjectCheckReport report = ProjectChecker{}.Run(ProjectCheckOptions{m_root, {}});
    ASSERT_TRUE(report.HasErrors());
    bool foundDecodeFailure = false;
    bool foundKindMismatch = false;
    bool foundWrongUnregistered = false;
    bool foundGoodUnregistered = false;
    for (const ProjectCheckDiagnostic& diagnostic : report.diagnostics) {
        foundDecodeFailure |= diagnostic.code == "envelope.decode.failed" && diagnostic.path.filename() == "broken.aemodel";
        foundKindMismatch |= diagnostic.code == "envelope.kind.mismatch" && diagnostic.path.filename() == "wrong.aemodel";
        foundWrongUnregistered |= diagnostic.code == "registry.file.unregistered" && diagnostic.path.filename() == "wrong.aemodel";
        foundGoodUnregistered |= diagnostic.code == "registry.file.unregistered" && diagnostic.path.filename() == "good.aescene";
    }
    EXPECT_TRUE(foundDecodeFailure);
    EXPECT_TRUE(foundKindMismatch);
    EXPECT_TRUE(foundWrongUnregistered);
    EXPECT_TRUE(foundGoodUnregistered);
    EXPECT_TRUE(std::is_sorted(report.diagnostics.begin(), report.diagnostics.end(), [](const ProjectCheckDiagnostic& lhs,
                                                                                          const ProjectCheckDiagnostic& rhs) {
        if (lhs.path.generic_string() != rhs.path.generic_string()) return lhs.path.generic_string() < rhs.path.generic_string();
        return lhs.code < rhs.code;
    }));
}

// The Inspector's "New Standard / ORM / Shader Material" writes `.aematerial`, which is as much a
// material as an importer's `.aemat`. Not knowing the extension meant the check skipped every
// material an author created by hand - never decoding it, never reporting it unregistered - so a
// corrupt one went unnoticed until something tried to draw with it.
TEST_F(ProjectCheckerTest, Run_ChecksMaterialsWrittenByTheInspectorAsWellAsImportedOnes) {
    static_cast<void>(WriteEnvelope("authored.aematerial", Asset::AssetKind::Material));
    static_cast<void>(WriteEnvelope("imported.aemat", Asset::AssetKind::Material));
    static_cast<void>(WriteEnvelope("wrongkind.aematerial", Asset::AssetKind::Blob));
    {
        std::ofstream corrupt(m_root / "corrupt.aematerial", std::ios::binary);
        corrupt << "not-a-ae-envelope";
    }

    const ProjectCheckReport report = ProjectChecker{}.Run(ProjectCheckOptions{m_root, {}});
    ASSERT_TRUE(report.HasErrors());
    bool foundAuthoredUnregistered = false;
    bool foundImportedUnregistered = false;
    bool foundKindMismatch = false;
    bool foundDecodeFailure = false;
    for (const ProjectCheckDiagnostic& diagnostic : report.diagnostics) {
        const bool wellFormedMaterial = diagnostic.path.filename() == "authored.aematerial" ||
                                        diagnostic.path.filename() == "imported.aemat";
        if (wellFormedMaterial) {
            // A material envelope of the right kind is accepted under either spelling, which is
            // what "the check knows this extension" means.
            EXPECT_NE(diagnostic.code, "envelope.kind.mismatch") << diagnostic.path.filename();
            EXPECT_NE(diagnostic.code, "envelope.decode.failed") << diagnostic.path.filename();
        }
        foundAuthoredUnregistered |=
            diagnostic.code == "registry.file.unregistered" && diagnostic.path.filename() == "authored.aematerial";
        foundImportedUnregistered |=
            diagnostic.code == "registry.file.unregistered" && diagnostic.path.filename() == "imported.aemat";
        foundKindMismatch |=
            diagnostic.code == "envelope.kind.mismatch" && diagnostic.path.filename() == "wrongkind.aematerial";
        foundDecodeFailure |=
            diagnostic.code == "envelope.decode.failed" && diagnostic.path.filename() == "corrupt.aematerial";
    }
    EXPECT_TRUE(foundAuthoredUnregistered) << "the authored material is a supported asset, so it is reported";
    EXPECT_TRUE(foundImportedUnregistered);
    EXPECT_TRUE(foundKindMismatch);
    EXPECT_TRUE(foundDecodeFailure);
}

TEST_F(ProjectCheckerTest, Run_ValidatesAllRegisteredEnvelopeAssetKindsCaseInsensitively) {
    static_cast<void>(WriteEnvelope("player.aebp", Asset::AssetKind::Blueprint));
    static_cast<void>(WriteEnvelope("sparks.UVFX", Asset::AssetKind::ParticleSystem));
    static_cast<void>(WriteEnvelope("hero.aeskel", Asset::AssetKind::Skeleton));
    static_cast<void>(WriteEnvelope("locomotion.aeanimlib", Asset::AssetKind::AnimationLibrary));
    static_cast<void>(WriteEnvelope("attack.aemontage", Asset::AssetKind::MotionMontage));
    static_cast<void>(WriteEnvelope("combat.aemontagelib", Asset::AssetKind::MontageLibrary));
    static_cast<void>(WriteEnvelope("hud.aewbp", Asset::AssetKind::Prefab));
    static_cast<void>(WriteEnvelope("items.aetable", Asset::AssetKind::DataTable));
    static_cast<void>(WriteEnvelope("bgm.aeaudio", Asset::AssetKind::Audio));
    static_cast<void>(WriteEnvelope("ui.aefont", Asset::AssetKind::Font));
    static_cast<void>(WriteEnvelope("bad_bp.UVBP", Asset::AssetKind::Blob));

    const ProjectCheckReport report = ProjectChecker{}.Run(ProjectCheckOptions{m_root, {}});
    ASSERT_TRUE(report.HasErrors());
    bool foundBadBpMismatch = false;
    bool foundSparksUnregistered = false;
    for (const ProjectCheckDiagnostic& diagnostic : report.diagnostics) {
        if (diagnostic.path.filename() == "sparks.UVFX") {
            EXPECT_NE(diagnostic.code, "envelope.kind.mismatch");
            EXPECT_NE(diagnostic.code, "envelope.decode.failed");
            foundSparksUnregistered |= diagnostic.code == "registry.file.unregistered";
        }
        foundBadBpMismatch |=
            diagnostic.code == "envelope.kind.mismatch" && diagnostic.path.filename() == "bad_bp.UVBP";
    }
    EXPECT_TRUE(foundBadBpMismatch);
    EXPECT_TRUE(foundSparksUnregistered);
}

} // namespace
} // namespace AE::ProjectCheck::Tests
