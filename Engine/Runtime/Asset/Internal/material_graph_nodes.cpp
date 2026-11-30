// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// The material graph's node catalogue (the pins and words of every kind), its structural validation,
// and the `.aematgraph` text file.

#include "material_graph_asset.h"

#include "logging_macros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <locale>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace AE::Asset {
namespace {

using T = MaterialPinType;

[[nodiscard]] MaterialGraphPinInfo In(const char* name, const T type, const float defaultValue = 0.0F, const bool uv = false) {
    return MaterialGraphPinInfo{name, type, defaultValue, uv};
}

[[nodiscard]] std::vector<MaterialGraphNodeInfo> BuildCatalogue() {
    std::vector<MaterialGraphNodeInfo> table(kMaterialGraphNodeKindCount);
    const auto put = [&table](const MaterialGraphNodeKind kind, const char* title, const char* category, const char* help,
                              std::vector<MaterialGraphPinInfo> inputs, std::vector<MaterialGraphPinInfo> outputs) {
        MaterialGraphNodeInfo info;
        info.kind = kind;
        info.title = title;
        info.category = category;
        info.help = help;
        info.inputs = std::move(inputs);
        info.outputs = std::move(outputs);
        table[static_cast<std::size_t>(kind)] = std::move(info);
    };
    using K = MaterialGraphNodeKind;
    // Input pin order of the output node is part of the file format: 0 Base Color .. 7 Ambient Occlusion.
    put(K::PbrOutput, "PBR Output", "Output", "What the surface looks like: colour, how metal and how rough, glow, see-through, normal.",
        {In("Base Color", T::Vec3, 0.8F), In("Metallic", T::Float, 0.0F), In("Roughness", T::Float, 0.5F), In("Emissive", T::Vec3, 0.0F),
         In("Opacity", T::Float, 1.0F), In("World Offset", T::Vec3, 0.0F), In("Normal", T::Vec3, 0.0F), In("Ambient Occlusion", T::Float, 1.0F)},
        {});
    put(K::ConstantFloat, "Float", "Constants", "A number. Give it a parameter name and the material can change it.", {}, {In("Value", T::Float)});
    put(K::ConstantVec3, "Vector3", "Constants", "Three numbers. Give it a parameter name and the material can change it.", {}, {In("Value", T::Vec3)});
    put(K::Color, "Color", "Constants", "A colour. Give it a parameter name and the material can change it.", {}, {In("Color", T::Vec3), In("Alpha", T::Float)});
    put(K::UvCoord, "UV", "Inputs", "The mesh's texture coordinates.", {}, {In("UV", T::Vec2)});
    put(K::Time, "Time", "Inputs", "Seconds since the game started.", {}, {In("Time", T::Float)});
    put(K::WorldPosition, "World Position", "Inputs", "Where this pixel is in the world.", {}, {In("Position", T::Vec3)});
    put(K::WorldNormal, "World Normal", "Inputs", "Which way this pixel's surface faces.", {}, {In("Normal", T::Vec3)});
    put(K::ViewDirection, "View Direction", "Inputs", "From this pixel towards the camera.", {}, {In("Direction", T::Vec3)});
    put(K::UvTransform, "UV Transform", "Texture", "Tiles, scrolls and offsets texture coordinates.",
        {In("UV", T::Vec2, 0.0F, true), In("Tiling", T::Vec2, 1.0F), In("Offset", T::Vec2, 0.0F)}, {In("UV", T::Vec2)});
    put(K::TextureSample, "Texture Sample", "Texture", "Reads a texture. The slot is the name the material binds its map to.",
        {In("UV", T::Vec2, 0.0F, true)},
        {In("RGB", T::Vec3), In("R", T::Float), In("G", T::Float), In("B", T::Float), In("A", T::Float)});
    put(K::Add, "Add", "Math", "A + B.", {In("A", T::Auto, 0.0F), In("B", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Subtract, "Subtract", "Math", "A - B.", {In("A", T::Auto, 0.0F), In("B", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Multiply, "Multiply", "Math", "A * B.", {In("A", T::Auto, 1.0F), In("B", T::Auto, 1.0F)}, {In("Result", T::Auto)});
    put(K::Divide, "Divide", "Math", "A / B.", {In("A", T::Auto, 1.0F), In("B", T::Auto, 1.0F)}, {In("Result", T::Auto)});
    put(K::Min, "Min", "Math", "The smaller of A and B.", {In("A", T::Auto, 0.0F), In("B", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Max, "Max", "Math", "The larger of A and B.", {In("A", T::Auto, 0.0F), In("B", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Pow, "Power", "Math", "Base raised to Exponent.", {In("Base", T::Auto, 1.0F), In("Exponent", T::Auto, 1.0F)}, {In("Result", T::Auto)});
    put(K::Lerp, "Lerp", "Math", "A to B by Alpha (0 is A, 1 is B).", {In("A", T::Auto, 0.0F), In("B", T::Auto, 1.0F), In("Alpha", T::Float, 0.5F)},
        {In("Result", T::Auto)});
    put(K::Clamp, "Clamp", "Math", "Keeps Value between Min and Max.", {In("Value", T::Auto, 0.0F), In("Min", T::Float, 0.0F), In("Max", T::Float, 1.0F)},
        {In("Result", T::Auto)});
    put(K::Saturate, "Saturate", "Math", "Keeps Value between 0 and 1.", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Abs, "Abs", "Math", "Without the sign.", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::OneMinus, "One Minus", "Math", "1 - Value.", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Sqrt, "Square Root", "Math", "The square root (0 for a negative Value).", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Floor, "Floor", "Math", "Rounded down.", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Fract, "Fract", "Math", "What is after the point.", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Sin, "Sine", "Math", "Sine of Value (radians).", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Cos, "Cosine", "Math", "Cosine of Value (radians).", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Step, "Step", "Math", "0 below Edge, 1 from it.", {In("Edge", T::Auto, 0.5F), In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Smoothstep, "Smoothstep", "Math", "A smooth 0 to 1 between Min and Max.",
        {In("Min", T::Auto, 0.0F), In("Max", T::Auto, 1.0F), In("Value", T::Auto, 0.0F)}, {In("Result", T::Auto)});
    put(K::Dot, "Dot", "Math", "How much A and B point the same way.", {In("A", T::Auto, 0.0F), In("B", T::Auto, 0.0F)}, {In("Result", T::Float)});
    put(K::Normalize, "Normalize", "Math", "Makes a direction one long.", {In("Value", T::Vec3, 1.0F)}, {In("Result", T::Vec3)});
    put(K::Fresnel, "Fresnel", "Utility", "Bright at grazing angles, dark facing the camera. A higher Exponent narrows the edge.",
        {In("Exponent", T::Float, 5.0F)}, {In("Result", T::Float)});
    put(K::SimplexNoise, "Noise", "Utility", "Smooth random values over the UV.", {In("UV", T::Vec2, 0.0F, true), In("Scale", T::Float, 4.0F)},
        {In("Value", T::Float)});
    put(K::Split, "Split", "Utility", "Takes a vector apart into its numbers.", {In("Value", T::Auto, 0.0F)},
        {In("R", T::Float), In("G", T::Float), In("B", T::Float), In("A", T::Float)});
    put(K::Length, "Length", "Math", "How long a vector is (the distance from the origin).", {In("Value", T::Auto, 0.0F)}, {In("Result", T::Float)});
    put(K::Combine, "Combine", "Utility", "Puts numbers together into a vector.", {In("X", T::Float, 0.0F), In("Y", T::Float, 0.0F), In("Z", T::Float, 0.0F), In("W", T::Float, 0.0F)},
        {In("XY", T::Vec2), In("XYZ", T::Vec3), In("XYZW", T::Vec4)});
    put(K::ObjectPosition, "Object Position", "Inputs", "Where the object's own origin is in the world.", {}, {In("Position", T::Vec3)});
    put(K::CameraPosition, "Camera Position", "Inputs", "Where the camera is in the world.", {}, {In("Position", T::Vec3)});
    put(K::EyeDistance, "Eye Distance", "Inputs", "How far the camera is from the object's origin.", {}, {In("Distance", T::Float)});
    put(K::TangentViewDirection, "Tangent View Direction", "Inputs",
        "From this pixel towards the camera, in the surface's own frame: x along the texture's right, y along its up, z out of the surface.", {}, {In("Direction", T::Vec3)});
    put(K::ObjectSpaceVertex, "Object Space Position", "Inputs", "Where this pixel is on the object, from its origin, at the object's own scale.", {}, {In("Position", T::Vec3)});
    return table;
}

[[nodiscard]] std::string Escape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
            case '%': out += "%25"; break;
            case '|': out += "%7C"; break;
            case ',': out += "%2C"; break;
            case '\n': out += "%0A"; break;
            case '\r': out += "%0D"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

[[nodiscard]] std::string Unescape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0U; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2U < text.size()) {
            const std::string code = text.substr(i + 1U, 2U);
            if (code == "25") { out.push_back('%'); i += 2U; continue; }
            if (code == "7C") { out.push_back('|'); i += 2U; continue; }
            if (code == "2C") { out.push_back(','); i += 2U; continue; }
            if (code == "0A") { out.push_back('\n'); i += 2U; continue; }
            if (code == "0D") { out.push_back('\r'); i += 2U; continue; }
        }
        out.push_back(text[i]);
    }
    return out;
}

[[nodiscard]] std::string FloatText(const float value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(value));
    return buffer;
}

[[nodiscard]] std::vector<std::string> SplitBars(const std::string& text) {
    std::vector<std::string> fields;
    std::size_t start = 0U;
    for (;;) {
        const std::size_t bar = text.find('|', start);
        if (bar == std::string::npos) {
            fields.push_back(text.substr(start));
            return fields;
        }
        fields.push_back(text.substr(start, bar - start));
        start = bar + 1U;
    }
}

[[nodiscard]] bool Finite(const float value) noexcept {
    return std::isfinite(value);
}

} // namespace

const MaterialGraphNodeInfo& MaterialGraphNodeInfoOf(const MaterialGraphNodeKind kind) {
    static const std::vector<MaterialGraphNodeInfo> kCatalogue = BuildCatalogue();
    const std::size_t index = static_cast<std::size_t>(kind);
    return kCatalogue[index < kCatalogue.size() ? index : static_cast<std::size_t>(MaterialGraphNodeKind::ConstantFloat)];
}

const std::vector<MaterialGraphNodeKind>& MaterialGraphNodeKinds() {
    static const std::vector<MaterialGraphNodeKind> kKinds = [] {
        std::vector<MaterialGraphNodeKind> kinds;
        for (std::size_t i = 0U; i < kMaterialGraphNodeKindCount; ++i) {
            kinds.push_back(static_cast<MaterialGraphNodeKind>(i));
        }
        return kinds;
    }();
    return kKinds;
}

bool IsMaterialGraphNodeKindValid(const std::uint32_t raw) noexcept {
    return raw < kMaterialGraphNodeKindCount;
}

const char* MaterialGraphNodeKindName(const MaterialGraphNodeKind kind) noexcept {
    return IsMaterialGraphNodeKindValid(static_cast<std::uint32_t>(kind)) ? MaterialGraphNodeInfoOf(kind).title : "Node";
}

MaterialGraphAsset CreateDefaultPbrMaterialGraph() {
    MaterialGraphAsset graph{};
    graph.name = "DefaultPbrMaterial";
    MaterialGraphNode colorNode{};
    colorNode.id = 1U;
    colorNode.kind = MaterialGraphNodeKind::Color;
    colorNode.label = "Base Color";
    colorNode.posX = 80.0F;
    colorNode.posY = 120.0F;
    colorNode.value = {0.75F, 0.78F, 0.82F, 1.0F};

    MaterialGraphNode roughNode{};
    roughNode.id = 2U;
    roughNode.kind = MaterialGraphNodeKind::ConstantFloat;
    roughNode.label = "Roughness";
    roughNode.posX = 80.0F;
    roughNode.posY = 260.0F;
    roughNode.value = {0.45F, 0.0F, 0.0F, 0.0F};

    MaterialGraphNode outNode{};
    outNode.id = 3U;
    outNode.kind = MaterialGraphNodeKind::PbrOutput;
    outNode.label = "PBR Surface Output";
    outNode.posX = 420.0F;
    outNode.posY = 160.0F;

    graph.nodes = {colorNode, roughNode, outNode};
    // Output inputs: 0 Base Color, 1 Metallic, 2 Roughness, 3 Emissive, 4 Opacity, 5 World Offset, 6 Normal, 7 Ambient Occlusion.
    graph.links = {
        MaterialGraphLink{1U, 0U, 3U, 0U},
        MaterialGraphLink{2U, 0U, 3U, 2U},
    };
    return graph;
}

bool IsMaterialGraphValid(const MaterialGraphAsset& graph, std::string* why) {
    const auto fail = [why](std::string message) {
        if (why != nullptr) {
            *why = std::move(message);
        }
        return false;
    };
    if (graph.name.size() > kMaximumMaterialGraphNameBytes) {
        return fail("The graph's name is too long");
    }
    if (graph.nodes.size() > kMaximumMaterialGraphNodes) {
        return fail("The graph has too many nodes");
    }
    if (graph.links.size() > kMaximumMaterialGraphLinks) {
        return fail("The graph has too many links");
    }
    const MaterialGraphSettings& s = graph.settings;
    if ((s.glslVersion != 330U && s.glslVersion != 430U && s.glslVersion != 450U) || s.entryPoint.empty() ||
        s.entryPoint.size() > kMaximumMaterialGraphNameBytes || !Finite(s.alphaCutoff) || s.alphaCutoff < 0.0F || s.alphaCutoff > 1.0F ||
        s.blend > MaterialGraphBlend::Additive) {
        return fail("The graph's settings are out of range");
    }
    std::unordered_set<std::uint32_t> ids;
    std::size_t outputs = 0U;
    for (const MaterialGraphNode& node : graph.nodes) {
        if (node.id == 0U || !ids.insert(node.id).second) {
            return fail("Node id " + std::to_string(node.id) + " is zero or used twice");
        }
        if (!IsMaterialGraphNodeKindValid(static_cast<std::uint32_t>(node.kind))) {
            return fail("Node " + std::to_string(node.id) + " has an unknown kind");
        }
        if (node.kind == MaterialGraphNodeKind::PbrOutput) {
            ++outputs;
        }
        if (node.label.size() > kMaximumMaterialGraphNameBytes || node.parameterName.size() > kMaximumMaterialGraphNameBytes ||
            node.textureSlotName.size() > kMaximumMaterialGraphNameBytes || !Finite(node.posX) || !Finite(node.posY) ||
            !std::ranges::all_of(node.value, [](const float v) { return Finite(v); }) ||
            !std::ranges::all_of(node.inputDefaults, [](const float v) { return Finite(v); })) {
            return fail("Node " + std::to_string(node.id) + " holds a value out of range");
        }
        if (node.inputDefaults.size() > MaterialGraphNodeInfoOf(node.kind).inputs.size()) {
            return fail("Node " + std::to_string(node.id) + " has more input values than inputs");
        }
    }
    if (outputs > 1U) {
        return fail("A graph has one PBR Output");
    }
    std::set<std::pair<std::uint32_t, std::uint32_t>> wired;
    for (const MaterialGraphLink& link : graph.links) {
        const auto from = std::ranges::find(graph.nodes, link.fromNodeId, &MaterialGraphNode::id);
        const auto to = std::ranges::find(graph.nodes, link.toNodeId, &MaterialGraphNode::id);
        if (from == graph.nodes.end() || to == graph.nodes.end()) {
            return fail("A link joins a node that is not there");
        }
        if (link.fromOutputIndex >= MaterialGraphNodeInfoOf(from->kind).outputs.size() ||
            link.toInputIndex >= MaterialGraphNodeInfoOf(to->kind).inputs.size()) {
            return fail("A link joins a pin that is not there");
        }
        if (!wired.insert({link.toNodeId, link.toInputIndex}).second) {
            return fail("An input has two links");
        }
    }
    return true;
}

bool SaveMaterialGraphAsset(const MaterialGraphAsset& graph, const std::filesystem::path& path) {
    std::string why;
    if (!IsMaterialGraphValid(graph, &why)) {
        AE_ERROR("MaterialGraphAsset: not saving {}: {}", path.string(), why);
        return false;
    }
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "AEMATGRAPH 2\n";
    out << "NAME " << Escape(graph.name) << "\n";
    const MaterialGraphSettings& s = graph.settings;
    out << "SET glslVersion " << s.glslVersion << "\n";
    out << "SET entry " << Escape(s.entryPoint) << "\n";
    out << "SET comments " << (s.comments ? 1 : 0) << "\n";
    out << "SET blend " << static_cast<int>(s.blend) << "\n";
    out << "SET twoSided " << (s.twoSided ? 1 : 0) << "\n";
    out << "SET unlit " << (s.unlit ? 1 : 0) << "\n";
    out << "SET alphaCutoff " << FloatText(s.alphaCutoff) << "\n";
    for (const MaterialGraphNode& n : graph.nodes) {
        std::string defaults;
        for (std::size_t i = 0U; i < n.inputDefaults.size(); ++i) {
            defaults += (i == 0U ? "" : ",") + FloatText(n.inputDefaults[i]);
        }
        out << "NODE " << n.id << " " << static_cast<int>(n.kind) << " " << FloatText(n.posX) << " " << FloatText(n.posY) << " "
            << FloatText(n.value[0]) << " " << FloatText(n.value[1]) << " " << FloatText(n.value[2]) << " " << FloatText(n.value[3])
            << " |" << Escape(n.label) << "|" << Escape(n.parameterName) << "|" << Escape(n.textureSlotName) << "|" << defaults << "\n";
    }
    for (const MaterialGraphLink& l : graph.links) {
        out << "LINK " << l.fromNodeId << " " << l.fromOutputIndex << " " << l.toNodeId << " " << l.toInputIndex << "\n";
    }
    const std::string text = out.str();

    // One file, whole or not at all: written beside, then renamed over (so a crash or a full disk
    // never leaves half a graph, and a save never leaves a second file behind).
    std::filesystem::path temporary = path;
    temporary += ".saving";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return false;
        }
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.flush();
        if (!file) {
            file.close();
            std::error_code ignore;
            std::filesystem::remove(temporary, ignore);
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::error_code ignore;
        std::filesystem::remove(temporary, ignore);
        return false;
    }
    return true;
}

bool LoadMaterialGraphAsset(const std::filesystem::path& path, MaterialGraphAsset& outGraph) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    const auto trimmed = [](std::string line) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        return line;
    };
    std::string line;
    if (!std::getline(in, line) || trimmed(line) != "AEMATGRAPH 2") {
        AE_ERROR("MaterialGraphAsset: \"{}\" is not a material graph this version reads", path.string());
        return false;
    }
    MaterialGraphAsset parsed{};
    int lineNumber = 1;
    while (std::getline(in, line)) {
        ++lineNumber;
        line = trimmed(std::move(line));
        if (line.empty()) {
            continue;
        }
        const auto bad = [&path, lineNumber](const char* what) {
            AE_ERROR("MaterialGraphAsset: \"{}\" line {}: {}", path.string(), lineNumber, what);
            return false;
        };
        if (line.rfind("NAME ", 0U) == 0U) {
            parsed.name = Unescape(line.substr(5U));
        } else if (line.rfind("SET ", 0U) == 0U) {
            std::istringstream ls(line.substr(4U));
            ls.imbue(std::locale::classic());
            std::string key;
            std::string rest;
            ls >> key;
            std::getline(ls >> std::ws, rest);
            std::istringstream value(rest);
            value.imbue(std::locale::classic());
            MaterialGraphSettings& s = parsed.settings;
            int number = 0;
            if (key == "glslVersion" && (value >> s.glslVersion)) {
            } else if (key == "entry") {
                s.entryPoint = Unescape(rest);
            } else if (key == "comments" && (value >> number)) {
                s.comments = number != 0;
            } else if (key == "blend" && (value >> number)) {
                if (number < 0 || number > static_cast<int>(MaterialGraphBlend::Additive)) {
                    return bad("unknown blend mode");
                }
                s.blend = static_cast<MaterialGraphBlend>(number);
            } else if (key == "twoSided" && (value >> number)) {
                s.twoSided = number != 0;
            } else if (key == "unlit" && (value >> number)) {
                s.unlit = number != 0;
            } else if (key == "alphaCutoff" && (value >> s.alphaCutoff)) {
            } else {
                return bad("unreadable setting");
            }
        } else if (line.rfind("NODE ", 0U) == 0U) {
            const std::size_t firstBar = line.find('|');
            if (firstBar == std::string::npos) {
                return bad("a node without its text fields");
            }
            std::istringstream header(line.substr(5U, firstBar - 5U));
            header.imbue(std::locale::classic());
            MaterialGraphNode n{};
            std::uint32_t kind = 0U;
            if (!(header >> n.id >> kind >> n.posX >> n.posY >> n.value[0] >> n.value[1] >> n.value[2] >> n.value[3])) {
                return bad("unreadable node numbers");
            }
            if (!IsMaterialGraphNodeKindValid(kind)) {
                return bad("an unknown node kind");
            }
            n.kind = static_cast<MaterialGraphNodeKind>(kind);
            const std::vector<std::string> fields = SplitBars(line.substr(firstBar + 1U));
            if (fields.size() != 4U) {
                return bad("a node with the wrong number of text fields");
            }
            n.label = Unescape(fields[0]);
            n.parameterName = Unescape(fields[1]);
            n.textureSlotName = Unescape(fields[2]);
            if (!fields[3].empty()) {
                std::size_t start = 0U;
                for (;;) {
                    const std::size_t comma = fields[3].find(',', start);
                    const std::string piece = fields[3].substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                    std::istringstream number(piece);
                    number.imbue(std::locale::classic());
                    float v = 0.0F;
                    if (!(number >> v)) {
                        return bad("an unreadable input value");
                    }
                    n.inputDefaults.push_back(v);
                    if (comma == std::string::npos) {
                        break;
                    }
                    start = comma + 1U;
                }
            }
            parsed.nodes.push_back(std::move(n));
        } else if (line.rfind("LINK ", 0U) == 0U) {
            std::istringstream ls(line.substr(5U));
            MaterialGraphLink l{};
            if (!(ls >> l.fromNodeId >> l.fromOutputIndex >> l.toNodeId >> l.toInputIndex)) {
                return bad("an unreadable link");
            }
            parsed.links.push_back(l);
        } else {
            return bad("a line this version does not know");
        }
    }
    std::string why;
    if (!IsMaterialGraphValid(parsed, &why)) {
        AE_ERROR("MaterialGraphAsset: \"{}\" is not a sound graph: {}", path.string(), why);
        return false;
    }
    outGraph = std::move(parsed);
    return true;
}

} // namespace AE::Asset
