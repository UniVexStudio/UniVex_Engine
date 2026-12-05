// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace AE::Asset {

/// What a pin carries. `Auto` is a math node's pin: it takes the widest type wired to its inputs.
enum class MaterialPinType : std::uint8_t {
    Float = 0,
    Vec2 = 1,
    Vec3 = 2,
    Vec4 = 3,
    Texture2D = 4,
    Auto = 5,
};

enum class MaterialGraphNodeKind : std::uint8_t {
    PbrOutput = 0,
    ConstantFloat = 1,
    ConstantVec3 = 2,
    Color = 3,
    UvCoord = 4,
    Time = 5,
    TextureSample = 6,
    Add = 7,
    Subtract = 8,
    Multiply = 9,
    Lerp = 10,
    Clamp = 11,
    Pow = 12,
    Sin = 13,
    Fresnel = 14,
    SimplexNoise = 15,
    Divide = 16,
    Abs = 17,
    Saturate = 18,
    OneMinus = 19,
    Sqrt = 20,
    Min = 21,
    Max = 22,
    Dot = 23,
    Normalize = 24,
    Floor = 25,
    Fract = 26,
    Cos = 27,
    Step = 28,
    Smoothstep = 29,
    WorldPosition = 30,
    WorldNormal = 31,
    ViewDirection = 32,
    UvTransform = 33,
    Split = 34,
    Length = 35,
    Combine = 36,
    ObjectPosition = 37,
    CameraPosition = 38,
    EyeDistance = 39,
    TangentViewDirection = 40,
    ObjectSpaceVertex = 41,
};
inline constexpr std::size_t kMaterialGraphNodeKindCount = 42U;

inline constexpr std::size_t kMaximumMaterialGraphNodes = 512U;
inline constexpr std::size_t kMaximumMaterialGraphLinks = 2048U;
inline constexpr std::size_t kMaximumMaterialGraphNameBytes = 128U;

struct MaterialGraphNode final {
    std::uint32_t id = 0U;
    MaterialGraphNodeKind kind = MaterialGraphNodeKind::ConstantFloat;
    std::string label;
    float posX = 0.0F;
    float posY = 0.0F;
    /// A constant's value (a Color's is red, green, blue, alpha).
    std::array<float, 4> value{1.0F, 1.0F, 1.0F, 1.0F};
    /// Texture Sample: the slot the material binds a map to ("Albedo", "Normal" ...). Empty is "Albedo".
    std::string textureSlotName;
    /// A constant or colour: when named, the value is a parameter a material can change by that name.
    std::string parameterName;
    /// What each input reads while nothing is wired to it, one per input pin. Missing entries use the pin's own default.
    std::vector<float> inputDefaults;
    [[nodiscard]] bool operator==(const MaterialGraphNode&) const = default;
};

struct MaterialGraphLink final {
    std::uint32_t fromNodeId = 0U;
    std::uint32_t fromOutputIndex = 0U;
    std::uint32_t toNodeId = 0U;
    std::uint32_t toInputIndex = 0U;
    [[nodiscard]] bool operator==(const MaterialGraphLink&) const = default;
};

enum class MaterialGraphBlend : std::uint8_t {
    Opaque = 0,
    Masked = 1,
    Translucent = 2,
    Additive = 3,
};

/// What the graph says about the shader it becomes, besides its nodes.
struct MaterialGraphSettings final {
    /// The GLSL `#version` the generated code declares: 330, 430 or 450.
    std::uint32_t glslVersion = 450U;
    /// The name of the generated surface function.
    std::string entryPoint = "EvaluateMaterialGraph";
    /// Node names as comments in the generated code.
    bool comments = true;
    MaterialGraphBlend blend = MaterialGraphBlend::Opaque;
    bool twoSided = false;
    /// Albedo and emission only, no lighting.
    bool unlit = false;
    /// Masked: pixels whose opacity is below this are dropped.
    float alphaCutoff = 0.5F;
    [[nodiscard]] bool operator==(const MaterialGraphSettings&) const = default;
};

/// Visual Material / Shader Graph asset (`.aematgraph`) storing nodes and typed links
/// compiled into a PBR surface shader.
struct MaterialGraphAsset final {
    std::string name = "NewMaterialGraph";
    MaterialGraphSettings settings;
    std::vector<MaterialGraphNode> nodes;
    std::vector<MaterialGraphLink> links;
    [[nodiscard]] bool operator==(const MaterialGraphAsset&) const = default;
};

/// One input or output pin of a node kind.
struct MaterialGraphPinInfo final {
    const char* name = "";
    MaterialPinType type = MaterialPinType::Float;
    /// What an unwired input reads (each component of a vector).
    float defaultValue = 0.0F;
    /// An unwired input reads the mesh UV instead (a texture's, a noise's).
    bool defaultsToUv = false;
};

struct MaterialGraphNodeInfo final {
    MaterialGraphNodeKind kind = MaterialGraphNodeKind::ConstantFloat;
    const char* title = "";
    /// The palette group: Output, Constants, Inputs, Texture, Math, Utility.
    const char* category = "";
    const char* help = "";
    std::vector<MaterialGraphPinInfo> inputs;
    std::vector<MaterialGraphPinInfo> outputs;
};

/// The pins and the words of a node kind. Both the compiler and the editor read it.
[[nodiscard]] const MaterialGraphNodeInfo& MaterialGraphNodeInfoOf(MaterialGraphNodeKind kind);

/// Every kind a graph can hold, in the order a palette lists them.
[[nodiscard]] const std::vector<MaterialGraphNodeKind>& MaterialGraphNodeKinds();

[[nodiscard]] bool IsMaterialGraphNodeKindValid(std::uint32_t raw) noexcept;

/// What the compiler found wrong (or doubtful) with one node, or with the graph as a whole (`nodeId` 0).
struct MaterialGraphIssue final {
    std::uint32_t nodeId = 0U;
    std::string message;
    bool error = true;
};

/// A value the material can change by name: a node with a parameter name.
struct MaterialGraphParameter final {
    std::string name;
    MaterialPinType type = MaterialPinType::Float;
    std::array<float, 4> defaultValue{};
    /// The uniform it is in the generated code.
    std::string uniform;
};

/// A texture the graph samples; the material binds a map to it by name.
struct MaterialGraphTextureSlot final {
    std::string name;
    std::string sampler;
    /// Which of the lit shader's five map units reads it when the graph is spliced into the lit shader:
    /// 0 Albedo, 1 Normal, 2 Metallic-Roughness, 3 Occlusion, 4 Emissive. A standard slot name ("Albedo",
    /// "Normal", "Roughness", "Metallic", "Occlusion", "Emissive") keeps its own unit; any other name takes a
    /// free one, and a material (or a scene capture) with that slot name puts its picture there.
    std::uint8_t unit = 0U;
    /// A name the material's own maps answer (above) rather than a picture a material or a capture supplies.
    bool standard = false;
};

struct MaterialGraphCompileResult final {
    bool ok = false;
    std::string glslSource;
    /// The generated code to splice into another fragment shader: uniforms, the surface struct and the function, with no #version or stage guard, plus `uniform float uGraphTime`.
    std::string snippet;
    /// The errors as text (what stops the code being made).
    std::vector<std::string> errors;
    /// Everything found, errors and warnings, with the node each belongs to.
    std::vector<MaterialGraphIssue> issues;
    std::vector<MaterialGraphParameter> parameters;
    std::vector<MaterialGraphTextureSlot> textureSlots;
    /// Whether the graph's Normal / World Offset pins are wired. The shader reads those outputs
    /// only when they are, so a graph that leaves a pin empty cannot move or tilt the surface.
    bool writesNormal = false;
    bool writesWorldOffset = false;
};

/// Creates a default PBR Material Graph with a Color constant wired into PbrOutput BaseColor.
[[nodiscard]] MaterialGraphAsset CreateDefaultPbrMaterialGraph();

/// Returns a display name for `kind`.
[[nodiscard]] const char* MaterialGraphNodeKindName(MaterialGraphNodeKind kind) noexcept;

/// Whether `graph` is structurally sound: unique node ids, known kinds, links between nodes that
/// exist and between pins that exist, at most one PBR Output, settings in range. `why` gets the first problem.
[[nodiscard]] bool IsMaterialGraphValid(const MaterialGraphAsset& graph, std::string* why = nullptr);

/// Compiles `graph` via cycle-checked topological sort into a complete GLSL PBR surface shader.
[[nodiscard]] MaterialGraphCompileResult CompileMaterialGraphToGlsl(
    const MaterialGraphAsset& graph);

/// Serializes / deserializes `.aematgraph` in a human-readable, VCS-diffable text format. Saving writes
/// the one file, completely or not at all (a temporary beside it, then renamed over it). Loading changes
/// `outGraph` only for a file that parsed and validated.
[[nodiscard]] bool SaveMaterialGraphAsset(const MaterialGraphAsset& graph,
                                             const std::filesystem::path& path);
[[nodiscard]] bool LoadMaterialGraphAsset(const std::filesystem::path& path,
                                             MaterialGraphAsset& outGraph);

} // namespace AE::Asset
