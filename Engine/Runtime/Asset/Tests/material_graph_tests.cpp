// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "material_graph_asset.h"
#include "material_graph_editing.h"

namespace AE::Asset {
namespace {

using K = MaterialGraphNodeKind;

[[nodiscard]] std::string ReadAll(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

[[nodiscard]] std::filesystem::path TempPath(const char* name) {
    return std::filesystem::temp_directory_path() / name;
}

TEST(MaterialGraphNodesTest, EveryKindHasWordsAndPinsAndTheTableMatchesTheEnum) {
    ASSERT_EQ(MaterialGraphNodeKinds().size(), kMaterialGraphNodeKindCount);
    for (const MaterialGraphNodeKind kind : MaterialGraphNodeKinds()) {
        const MaterialGraphNodeInfo& info = MaterialGraphNodeInfoOf(kind);
        EXPECT_EQ(info.kind, kind) << "the table row sits at its kind's number";
        EXPECT_NE(std::string(info.title), "") << static_cast<int>(kind);
        EXPECT_NE(std::string(info.category), "");
        EXPECT_NE(std::string(info.help), "");
        if (kind == K::PbrOutput) {
            EXPECT_EQ(info.inputs.size(), 8U);
            EXPECT_TRUE(info.outputs.empty());
        } else {
            EXPECT_FALSE(info.outputs.empty()) << info.title;
        }
    }
    EXPECT_TRUE(IsMaterialGraphNodeKindValid(41U));
    EXPECT_FALSE(IsMaterialGraphNodeKindValid(42U));
}

TEST(MaterialGraphNodesTest, TheFileRoundTripsEverythingIncludingAwkwardText) {
    const std::filesystem::path path = TempPath("ae_matgraph_roundtrip.aematgraph");
    std::filesystem::remove(path);
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    graph.name = "Rock | wet, 100% \n new";
    graph.settings.glslVersion = 430U;
    graph.settings.entryPoint = "EvalRock";
    graph.settings.comments = false;
    graph.settings.blend = MaterialGraphBlend::Masked;
    graph.settings.twoSided = true;
    graph.settings.unlit = true;
    graph.settings.alphaCutoff = 0.375F;
    const std::uint32_t tex = AddMaterialGraphNode(graph, K::TextureSample, 120.5F, -40.25F);
    ASSERT_NE(tex, 0U);
    FindMaterialGraphNode(graph, tex)->textureSlotName = "Normal | map";
    FindMaterialGraphNode(graph, tex)->label = "Look, a label|with bars\r\n";
    const std::uint32_t mul = AddMaterialGraphNode(graph, K::Multiply, 200.0F, 0.0F);
    ASSERT_TRUE(SetMaterialGraphInputDefault(graph, mul, 1U, 0.123456789F));
    FindMaterialGraphNode(graph, 2U)->parameterName = "Rough";
    ASSERT_TRUE(SaveMaterialGraphAsset(graph, path));

    MaterialGraphAsset loaded;
    ASSERT_TRUE(LoadMaterialGraphAsset(path, loaded));
    EXPECT_EQ(loaded.name, graph.name);
    EXPECT_EQ(loaded.settings, graph.settings);
    ASSERT_EQ(loaded.nodes.size(), graph.nodes.size());
    for (std::size_t i = 0U; i < graph.nodes.size(); ++i) {
        EXPECT_EQ(loaded.nodes[i].id, graph.nodes[i].id);
        EXPECT_EQ(loaded.nodes[i].kind, graph.nodes[i].kind);
        EXPECT_EQ(loaded.nodes[i].label, graph.nodes[i].label) << "text with bars, commas and line breaks survives";
        EXPECT_EQ(loaded.nodes[i].textureSlotName, graph.nodes[i].textureSlotName);
        EXPECT_EQ(loaded.nodes[i].parameterName, graph.nodes[i].parameterName);
        EXPECT_EQ(loaded.nodes[i].posX, graph.nodes[i].posX);
        EXPECT_EQ(loaded.nodes[i].inputDefaults, graph.nodes[i].inputDefaults) << "a float comes back bit for bit";
        EXPECT_EQ(loaded.nodes[i].value, graph.nodes[i].value);
    }
    EXPECT_EQ(loaded.links, graph.links);
    std::filesystem::remove(path);
}

TEST(MaterialGraphNodesTest, SavingWritesOneFileEvenTwiceAndLeavesNoTemporaryBehind) {
    const std::filesystem::path dir = TempPath("ae_matgraph_one_file");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "Rock.aematgraph";
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    ASSERT_TRUE(SaveMaterialGraphAsset(graph, path));
    graph.name = "Edited";
    ASSERT_TRUE(SaveMaterialGraphAsset(graph, path));
    std::size_t files = 0U;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        ++files;
        EXPECT_EQ(entry.path().filename(), "Rock.aematgraph");
    }
    EXPECT_EQ(files, 1U) << "one graph, one file";
    MaterialGraphAsset loaded;
    ASSERT_TRUE(LoadMaterialGraphAsset(path, loaded));
    EXPECT_EQ(loaded.name, "Edited");
    std::filesystem::remove_all(dir);
}

TEST(MaterialGraphNodesTest, AnInvalidGraphIsNotSavedAndNeverReplacesAGoodFile) {
    const std::filesystem::path path = TempPath("ae_matgraph_guard.aematgraph");
    std::filesystem::remove(path);
    MaterialGraphAsset good = CreateDefaultPbrMaterialGraph();
    ASSERT_TRUE(SaveMaterialGraphAsset(good, path));
    const std::string before = ReadAll(path);

    MaterialGraphAsset bad = good;
    bad.nodes.push_back(bad.nodes.front());   // a node id used twice
    EXPECT_FALSE(SaveMaterialGraphAsset(bad, path));
    EXPECT_EQ(ReadAll(path), before) << "the file on disk is untouched";
    bad = good;
    bad.links.push_back(MaterialGraphLink{1U, 0U, 3U, 0U});   // two links into one input
    EXPECT_FALSE(IsMaterialGraphValid(bad));
    bad = good;
    bad.links.push_back(MaterialGraphLink{1U, 7U, 3U, 3U});   // an output the node does not have
    EXPECT_FALSE(IsMaterialGraphValid(bad));
    bad = good;
    bad.nodes[0].posX = std::nanf("");
    EXPECT_FALSE(IsMaterialGraphValid(bad));
    bad = good;
    bad.settings.glslVersion = 120U;
    EXPECT_FALSE(IsMaterialGraphValid(bad));
    std::filesystem::remove(path);
}

TEST(MaterialGraphNodesTest, ALoadThatFailsLeavesTheOutputAloneAndNothingIsSkippedQuietly) {
    const std::filesystem::path path = TempPath("ae_matgraph_broken.aematgraph");
    MaterialGraphAsset out;
    out.name = "Kept";
    const auto write = [&path](const std::string& text) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
    };
    write("UVMATGRAPH 1\nNAME Old\n");
    EXPECT_FALSE(LoadMaterialGraphAsset(path, out)) << "only this format is read";
    write("AEMATGRAPH 2\nNAME x\nNODE 1 99 0 0 1 1 1 1 ||||\n");
    EXPECT_FALSE(LoadMaterialGraphAsset(path, out)) << "an unknown node kind";
    write("AEMATGRAPH 2\nNAME x\nNODE 1 1 notanumber 0 1 1 1 1 ||||\n");
    EXPECT_FALSE(LoadMaterialGraphAsset(path, out)) << "a node that does not parse is an error, not skipped";
    write("AEMATGRAPH 2\nNAME x\nNODE 1 1 0 0 1 1 1 1 ||||\nLINK 1 0 9 0\n");
    EXPECT_FALSE(LoadMaterialGraphAsset(path, out)) << "a link to a node that is not there";
    write("AEMATGRAPH 2\nNAME x\nWOBBLE 3\n");
    EXPECT_FALSE(LoadMaterialGraphAsset(path, out)) << "a line this version does not know";
    EXPECT_EQ(out.name, "Kept");
    EXPECT_FALSE(LoadMaterialGraphAsset(TempPath("ae_matgraph_missing.aematgraph"), out));
    std::filesystem::remove(path);
}

TEST(MaterialGraphEditingTest, NodesAreAddedWithFreshIdsAndOnlyOneOutputExists) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    EXPECT_EQ(NextMaterialGraphNodeId(graph), 4U);
    const std::uint32_t add = AddMaterialGraphNode(graph, K::Add, 10.0F, 20.0F);
    EXPECT_EQ(add, 4U);
    EXPECT_FLOAT_EQ(FindMaterialGraphNode(graph, add)->posX, 10.0F);
    EXPECT_EQ(AddMaterialGraphNode(graph, K::PbrOutput, 0.0F, 0.0F), 0U) << "a graph has one output";
    EXPECT_EQ(graph.nodes.size(), 4U);
    EXPECT_EQ(AddMaterialGraphNode(graph, static_cast<K>(200), 0.0F, 0.0F), 0U);
    const std::uint32_t color = AddMaterialGraphNode(graph, K::Color, std::nanf(""), 5.0F);
    EXPECT_FLOAT_EQ(FindMaterialGraphNode(graph, color)->posX, 0.0F) << "a position that is not a number becomes 0";
    EXPECT_FLOAT_EQ(FindMaterialGraphNode(graph, color)->value[0], 0.8F);
}

TEST(MaterialGraphEditingTest, ConnectingReplacesTheLinkAndRefusesLoopsAndNonsense) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t a = AddMaterialGraphNode(graph, K::Add, 0.0F, 0.0F);
    const std::uint32_t b = AddMaterialGraphNode(graph, K::Multiply, 0.0F, 0.0F);
    std::string why;
    EXPECT_TRUE(ConnectMaterialGraph(graph, a, 0U, b, 0U, &why)) << why;
    EXPECT_FALSE(ConnectMaterialGraph(graph, b, 0U, a, 1U, &why));
    EXPECT_EQ(why, "That wire would make a loop");
    EXPECT_FALSE(ConnectMaterialGraph(graph, a, 0U, a, 0U, &why)) << "not into itself";
    EXPECT_FALSE(ConnectMaterialGraph(graph, 3U, 0U, a, 0U, &why)) << "nothing leaves the output";
    EXPECT_FALSE(ConnectMaterialGraph(graph, a, 5U, b, 1U, &why)) << "an output the node does not have";
    EXPECT_FALSE(ConnectMaterialGraph(graph, a, 0U, b, 9U, &why)) << "an input the node does not have";
    EXPECT_FALSE(ConnectMaterialGraph(graph, 99U, 0U, b, 1U, &why)) << "a node that is not there";

    // Into an input that is fed: the new link replaces the old one.
    EXPECT_TRUE(ConnectMaterialGraph(graph, 1U, 0U, 3U, 3U));
    EXPECT_TRUE(ConnectMaterialGraph(graph, b, 0U, 3U, 0U));
    std::size_t intoBaseColor = 0U;
    for (const MaterialGraphLink& link : graph.links) {
        intoBaseColor += link.toNodeId == 3U && link.toInputIndex == 0U ? 1U : 0U;
    }
    EXPECT_EQ(intoBaseColor, 1U) << "an input has one link";
    EXPECT_TRUE(IsMaterialGraphValid(graph));
    EXPECT_TRUE(DisconnectMaterialGraphInput(graph, 3U, 0U));
    EXPECT_FALSE(DisconnectMaterialGraphInput(graph, 3U, 0U));
}

TEST(MaterialGraphEditingTest, RemovingNodesTakesTheirLinksAndKeepsTheOutput) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    EXPECT_EQ(RemoveMaterialGraphNodes(graph, {1U, 3U, 77U}), 1U) << "the colour goes; the output stays; 77 is nobody";
    EXPECT_EQ(graph.nodes.size(), 2U);
    for (const MaterialGraphLink& link : graph.links) {
        EXPECT_NE(link.fromNodeId, 1U);
    }
    EXPECT_EQ(graph.links.size(), 1U);
    EXPECT_TRUE(IsMaterialGraphValid(graph));
}

TEST(MaterialGraphEditingTest, AnInputDefaultKeepsTheOthersAtTheirOwn) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t lerp = AddMaterialGraphNode(graph, K::Lerp, 0.0F, 0.0F);
    EXPECT_TRUE(SetMaterialGraphInputDefault(graph, lerp, 2U, 0.9F));
    const MaterialGraphNode* const node = FindMaterialGraphNode(graph, lerp);
    ASSERT_EQ(node->inputDefaults.size(), 3U);
    EXPECT_FLOAT_EQ(node->inputDefaults[0], 0.0F);
    EXPECT_FLOAT_EQ(node->inputDefaults[1], 1.0F) << "Lerp's B keeps its own default of 1";
    EXPECT_FLOAT_EQ(node->inputDefaults[2], 0.9F);
    EXPECT_FALSE(SetMaterialGraphInputDefault(graph, lerp, 3U, 1.0F));
    EXPECT_FALSE(SetMaterialGraphInputDefault(graph, lerp, 0U, std::nanf("")));
    EXPECT_FALSE(SetMaterialGraphInputDefault(graph, 999U, 0U, 1.0F));
}

TEST(MaterialGraphCompilerTest, MathFollowsTheWidestTypeAndAFloatStaysAFloat) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t mul = AddMaterialGraphNode(graph, K::Multiply, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(graph, 2U, 0U, mul, 0U));   // a float
    ASSERT_TRUE(SetMaterialGraphInputDefault(graph, mul, 1U, 2.0F));
    ASSERT_TRUE(ConnectMaterialGraph(graph, mul, 0U, 3U, 1U));   // into Metallic (a float)
    const MaterialGraphCompileResult floats = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(floats.ok) << (floats.errors.empty() ? "" : floats.errors.front());
    EXPECT_NE(floats.glslSource.find("float n_4 = (n_2 * 2.00000);"), std::string::npos) << floats.glslSource;

    // The same node fed a colour is a vector.
    ASSERT_TRUE(ConnectMaterialGraph(graph, 1U, 0U, mul, 1U));
    const MaterialGraphCompileResult vectors = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(vectors.ok);
    EXPECT_NE(vectors.glslSource.find("vec3 n_4 = (vec3(n_2) * n_1);"), std::string::npos) << vectors.glslSource;
    EXPECT_NE(vectors.glslSource.find("s.metallic = clamp((n_4).x, 0.0, 1.0);"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, TexturesAndParametersAreListedForTheMaterialToBind) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t tex = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
    FindMaterialGraphNode(graph, tex)->textureSlotName = "Base Map";
    ASSERT_TRUE(ConnectMaterialGraph(graph, tex, 0U, 3U, 0U));
    ASSERT_TRUE(ConnectMaterialGraph(graph, tex, 4U, 3U, 4U));   // alpha into Opacity
    FindMaterialGraphNode(graph, 2U)->parameterName = "Roughness Scale";
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    ASSERT_EQ(result.textureSlots.size(), 1U);
    EXPECT_EQ(result.textureSlots[0].name, "Base_Map");
    EXPECT_EQ(result.textureSlots[0].sampler, "uTex_Base_Map");
    ASSERT_EQ(result.parameters.size(), 1U);
    EXPECT_EQ(result.parameters[0].name, "Roughness Scale");
    EXPECT_EQ(result.parameters[0].uniform, "uParam_Roughness_Scale");
    EXPECT_FLOAT_EQ(result.parameters[0].defaultValue[0], 0.45F);
    EXPECT_NE(result.glslSource.find("uniform sampler2D uTex_Base_Map;"), std::string::npos);
    EXPECT_NE(result.glslSource.find("uniform float uParam_Roughness_Scale;"), std::string::npos);
    EXPECT_NE(result.glslSource.find("vec4 n_4 = texture(uTex_Base_Map, vUv);"), std::string::npos);
    EXPECT_NE(result.glslSource.find("s.baseColor = n_4.rgb;"), std::string::npos);
    EXPECT_NE(result.glslSource.find("s.opacity = clamp(n_4.a, 0.0, 1.0);"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, TheSnippetIsTheCodeWithoutVersionOrStageGuard) {
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(CreateDefaultPbrMaterialGraph());
    ASSERT_TRUE(result.ok);
    EXPECT_EQ(result.snippet.find("#version"), std::string::npos);
    EXPECT_EQ(result.snippet.find("FRAGMENT_SHADER"), std::string::npos);
    EXPECT_NE(result.snippet.find("uniform float uGraphTime;"), std::string::npos);
    EXPECT_NE(result.snippet.find("AeMaterialSurface EvaluateMaterialGraph("), std::string::npos);
}

TEST(MaterialGraphCompilerTest, TheNormalAndWorldOffsetPinsTellTheShaderToReadThem) {
    // Neither pin is wired by default, and a graph that leaves them empty must not make the shader
    // touch the surface it did not author.
    const MaterialGraphCompileResult plain = CompileMaterialGraphToGlsl(CreateDefaultPbrMaterialGraph());
    ASSERT_TRUE(plain.ok);
    EXPECT_FALSE(plain.writesNormal);
    EXPECT_FALSE(plain.writesWorldOffset);
    EXPECT_EQ(plain.snippet.find("AE_GRAPH_WRITES_NORMAL"), std::string::npos);
    EXPECT_EQ(plain.snippet.find("AE_GRAPH_WRITES_WORLD_OFFSET"), std::string::npos);

    // Wired, and each pin says so in the snippet the lit shader splices in.
    MaterialGraphAsset normalGraph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t normalNode = AddMaterialGraphNode(normalGraph, K::ConstantVec3, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(normalGraph, normalNode, 0U, 3U, 6U));   // into Normal
    const MaterialGraphCompileResult withNormal = CompileMaterialGraphToGlsl(normalGraph);
    ASSERT_TRUE(withNormal.ok);
    EXPECT_TRUE(withNormal.writesNormal);
    EXPECT_FALSE(withNormal.writesWorldOffset);
    EXPECT_NE(withNormal.snippet.find("#define AE_GRAPH_WRITES_NORMAL 1"), std::string::npos);

    MaterialGraphAsset offsetGraph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t offsetNode = AddMaterialGraphNode(offsetGraph, K::ConstantVec3, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(offsetGraph, offsetNode, 0U, 3U, 5U));   // into World Offset
    const MaterialGraphCompileResult withOffset = CompileMaterialGraphToGlsl(offsetGraph);
    ASSERT_TRUE(withOffset.ok);
    EXPECT_FALSE(withOffset.writesNormal);
    EXPECT_TRUE(withOffset.writesWorldOffset);
    EXPECT_NE(withOffset.snippet.find("#define AE_GRAPH_WRITES_WORLD_OFFSET 1"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, TheSettingsShapeTheGeneratedCode) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    graph.settings.glslVersion = 330U;
    graph.settings.entryPoint = "EvalSurface";
    graph.settings.comments = false;
    graph.settings.blend = MaterialGraphBlend::Masked;
    graph.settings.alphaCutoff = 0.25F;
    graph.settings.twoSided = true;
    graph.settings.unlit = true;
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    EXPECT_NE(result.glslSource.find("#version 330 core"), std::string::npos);
    EXPECT_NE(result.glslSource.find("AeMaterialSurface EvalSurface("), std::string::npos);
    EXPECT_NE(result.glslSource.find("#define AE_GRAPH_BLEND_MODE 1"), std::string::npos);
    EXPECT_NE(result.glslSource.find("#define AE_GRAPH_TWO_SIDED 1"), std::string::npos);
    EXPECT_NE(result.glslSource.find("#define AE_GRAPH_UNLIT 1"), std::string::npos);
    EXPECT_NE(result.glslSource.find("#define AE_GRAPH_ALPHA_CUTOFF 0.25000"), std::string::npos);
    EXPECT_EQ(result.glslSource.find("//   "), std::string::npos);
    EXPECT_EQ(result.glslSource.find("(#1)"), std::string::npos) << "no node comments when they are off";

    graph.settings.comments = true;
    EXPECT_NE(CompileMaterialGraphToGlsl(graph).glslSource.find("// Base Color (#1)"), std::string::npos);
    graph.settings.entryPoint = "1bad name";
    const MaterialGraphCompileResult bad = CompileMaterialGraphToGlsl(graph);
    EXPECT_FALSE(bad.ok);
    EXPECT_FALSE(bad.errors.empty());
}

TEST(MaterialGraphCompilerTest, ProblemsComeBackWithTheNodeTheyBelongTo) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t floating = AddMaterialGraphNode(graph, K::Sin, 0.0F, 0.0F);
    const std::uint32_t tex = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(graph, tex, 1U, 3U, 3U));
    MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok) << "warnings do not stop the code";
    bool unreachable = false;
    bool noSlot = false;
    for (const MaterialGraphIssue& issue : result.issues) {
        EXPECT_FALSE(issue.error);
        unreachable = unreachable || (issue.nodeId == floating && issue.message.find("Not connected") != std::string::npos);
        noSlot = noSlot || (issue.nodeId == tex && issue.message.find("Albedo") != std::string::npos);
    }
    EXPECT_TRUE(unreachable);
    EXPECT_TRUE(noSlot);

    // Two nodes using one parameter name as two types is an error on the second.
    graph = CreateDefaultPbrMaterialGraph();
    FindMaterialGraphNode(graph, 1U)->parameterName = "Amount";
    FindMaterialGraphNode(graph, 2U)->parameterName = "Amount";
    result = CompileMaterialGraphToGlsl(graph);
    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(result.errors.empty());
    EXPECT_NE(result.errors.front().find("Node "), std::string::npos);

    // No output, a loop, and a link out of the output are errors with no node to blame (or the node named).
    MaterialGraphAsset empty;
    EXPECT_FALSE(CompileMaterialGraphToGlsl(empty).ok);
}

TEST(MaterialGraphCompilerTest, EveryKindCompilesAloneWithItsDefaults) {
    for (const MaterialGraphNodeKind kind : MaterialGraphNodeKinds()) {
        if (kind == K::PbrOutput) {
            continue;
        }
        MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
        const std::uint32_t id = AddMaterialGraphNode(graph, kind, 0.0F, 0.0F);
        ASSERT_NE(id, 0U);
        // Wire its first output into every output input it can, so it is reached and generated.
        ASSERT_TRUE(ConnectMaterialGraph(graph, id, 0U, 3U, 3U)) << MaterialGraphNodeInfoOf(kind).title;
        const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
        EXPECT_TRUE(result.ok) << MaterialGraphNodeInfoOf(kind).title << ": " << (result.errors.empty() ? "" : result.errors.front());
        EXPECT_NE(result.glslSource.find("n_" + std::to_string(id)), std::string::npos) << MaterialGraphNodeInfoOf(kind).title;
    }
}

TEST(MaterialGraphCompilerTest, CameraObjectAndSurfaceFrameInputsReadTheGlobalsTheLitShaderFills) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t tangentView = AddMaterialGraphNode(graph, K::TangentViewDirection, 0.0F, 0.0F);
    const std::uint32_t eye = AddMaterialGraphNode(graph, K::EyeDistance, 0.0F, 0.0F);
    const std::uint32_t camera = AddMaterialGraphNode(graph, K::CameraPosition, 0.0F, 0.0F);
    const std::uint32_t vertex = AddMaterialGraphNode(graph, K::ObjectSpaceVertex, 0.0F, 0.0F);
    const std::uint32_t length = AddMaterialGraphNode(graph, K::Length, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(graph, vertex, 0U, length, 0U));
    ASSERT_TRUE(ConnectMaterialGraph(graph, length, 0U, 3U, 1U));        // Metallic
    ASSERT_TRUE(ConnectMaterialGraph(graph, eye, 0U, 3U, 2U));           // Roughness
    ASSERT_TRUE(ConnectMaterialGraph(graph, tangentView, 0U, 3U, 3U));   // Emissive
    ASSERT_TRUE(ConnectMaterialGraph(graph, camera, 0U, 3U, 6U));        // Normal
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok) << (result.errors.empty() ? "" : result.errors.front());
    EXPECT_NE(result.glslSource.find("normalize(aeTangentView)"), std::string::npos);
    EXPECT_NE(result.glslSource.find("length(aeCameraPosition - aeObjectPosition)"), std::string::npos);
    EXPECT_NE(result.glslSource.find("= aeObjectVertex;"), std::string::npos);
    EXPECT_NE(result.glslSource.find(" = length(n_"), std::string::npos);
    // The globals the lit shader fills are declared once, in the snippet too (it has no other way to see them).
    EXPECT_NE(result.snippet.find("vec3 aeTangentView"), std::string::npos);
    EXPECT_NE(result.snippet.find("vec3 aeCameraPosition"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, CombineMakesAVectorFromNumbersAndLengthTakesItsSize) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t combine = AddMaterialGraphNode(graph, K::Combine, 0.0F, 0.0F);
    FindMaterialGraphNode(graph, combine)->inputDefaults = {3.0F, 4.0F, 0.0F, 0.0F};
    const std::uint32_t length = AddMaterialGraphNode(graph, K::Length, 0.0F, 0.0F);
    ASSERT_TRUE(ConnectMaterialGraph(graph, combine, 0U, length, 0U));   // the XY output
    ASSERT_TRUE(ConnectMaterialGraph(graph, length, 0U, 3U, 1U));
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    EXPECT_NE(result.glslSource.find("vec4 n_" + std::to_string(combine) + " = vec4(3.00000, 4.00000, 0.00000, 0.00000);"), std::string::npos);
    EXPECT_NE(result.glslSource.find("length(n_" + std::to_string(combine) + ".xy)"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, StandardTextureSlotsKeepTheirUnitAndOtherNamesTakeAFreeOne) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    const std::uint32_t albedo = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
    FindMaterialGraphNode(graph, albedo)->textureSlotName = "Albedo";
    const std::uint32_t scope = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
    FindMaterialGraphNode(graph, scope)->textureSlotName = "Scope";
    const std::uint32_t reticle = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
    FindMaterialGraphNode(graph, reticle)->textureSlotName = "Reticle";
    ASSERT_TRUE(ConnectMaterialGraph(graph, albedo, 0U, 3U, 0U));
    ASSERT_TRUE(ConnectMaterialGraph(graph, scope, 0U, 3U, 3U));
    ASSERT_TRUE(ConnectMaterialGraph(graph, reticle, 0U, 3U, 6U));
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    ASSERT_EQ(result.textureSlots.size(), 3U);
    EXPECT_EQ(result.textureSlots[0].unit, 0U);
    EXPECT_TRUE(result.textureSlots[0].standard);
    EXPECT_FALSE(result.textureSlots[1].standard);
    EXPECT_FALSE(result.textureSlots[2].standard);
    EXPECT_NE(result.textureSlots[1].unit, 0U) << "the albedo unit is already the Albedo slot's";
    EXPECT_NE(result.textureSlots[1].unit, result.textureSlots[2].unit);
    EXPECT_NE(result.snippet.find("#define uTex_Scope "), std::string::npos);
    EXPECT_EQ(result.snippet.find("#define uTex_Scope uAlbedoTexture"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, MoreThanFiveDifferentTexturesIsAnError) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    constexpr std::uint32_t kPins[6] = {0U, 1U, 2U, 3U, 5U, 6U};   // six different inputs, so every texture is reached
    for (int i = 0; i < 6; ++i) {
        const std::uint32_t tex = AddMaterialGraphNode(graph, K::TextureSample, 0.0F, 0.0F);
        FindMaterialGraphNode(graph, tex)->textureSlotName = "Extra" + std::to_string(i);
        ASSERT_TRUE(ConnectMaterialGraph(graph, tex, 0U, 3U, kPins[i]));
    }
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(result.errors.empty());
}

TEST(MaterialGraphCompilerTest, ARenamedFunctionStaysCalledWhatTheLitShaderCallsInTheSplice) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    graph.settings.entryPoint = "MySurface";
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    // The exported GLSL keeps the author's name ...
    EXPECT_NE(result.glslSource.find("AeMaterialSurface MySurface("), std::string::npos);
    // ... the code spliced into the lit shader (which calls EvaluateMaterialGraph) never loses that name.
    EXPECT_NE(result.snippet.find("AeMaterialSurface EvaluateMaterialGraph("), std::string::npos);
    EXPECT_EQ(result.snippet.find("MySurface"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, ALabelWithALineBreakCannotEscapeItsComment) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    FindMaterialGraphNode(graph, 1U)->label = "Base\nthis is not glsl;\r}";
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    EXPECT_EQ(result.glslSource.find("\nthis is not glsl"), std::string::npos);
    EXPECT_EQ(result.snippet.find("\nthis is not glsl"), std::string::npos);
    EXPECT_NE(result.snippet.find("Base this is not glsl; }"), std::string::npos);
}

TEST(MaterialGraphCompilerTest, TheSpliceCarriesWhatTheGraphSaysAboutItsSurface) {
    MaterialGraphAsset graph = CreateDefaultPbrMaterialGraph();
    graph.settings.blend = MaterialGraphBlend::Masked;
    graph.settings.unlit = true;
    graph.settings.alphaCutoff = 0.25F;
    const MaterialGraphCompileResult result = CompileMaterialGraphToGlsl(graph);
    ASSERT_TRUE(result.ok);
    // The lit shader's hook cuts the holes of a Masked graph and skips the lighting of an Unlit one from these.
    EXPECT_NE(result.snippet.find("#define AE_GRAPH_BLEND_MODE 1"), std::string::npos);
    EXPECT_NE(result.snippet.find("#define AE_GRAPH_UNLIT 1"), std::string::npos);
    EXPECT_NE(result.snippet.find("#define AE_GRAPH_ALPHA_CUTOFF 0.25"), std::string::npos);
    const MaterialGraphCompileResult plain = CompileMaterialGraphToGlsl(CreateDefaultPbrMaterialGraph());
    EXPECT_NE(plain.snippet.find("#define AE_GRAPH_BLEND_MODE 0"), std::string::npos);
    EXPECT_NE(plain.snippet.find("#define AE_GRAPH_UNLIT 0"), std::string::npos);
}

} // namespace

} // namespace AE::Asset
