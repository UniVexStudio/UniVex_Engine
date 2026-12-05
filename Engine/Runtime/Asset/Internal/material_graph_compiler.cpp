// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// Compiles a material graph into GLSL: a function that returns the surface (colour, metallic,
// roughness, emissive, opacity, offset, normal, occlusion) for one pixel. Every pin has a type; the
// math nodes take the widest type wired to them, so a float stays a float until it meets a vector.

#include "material_graph_asset.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AE::Asset {
namespace {

using T = MaterialPinType;

struct Value final {
    std::string expr;
    T type = T::Float;
};

[[nodiscard]] int Width(const T type) noexcept {
    switch (type) {
        case T::Vec2: return 2;
        case T::Vec3: return 3;
        case T::Vec4: return 4;
        case T::Float:
        case T::Texture2D:
        case T::Auto: break;
    }
    return 1;
}

[[nodiscard]] T Widest(const T a, const T b) noexcept {
    return Width(a) >= Width(b) ? a : b;
}

[[nodiscard]] const char* GlslType(const T type) noexcept {
    switch (type) {
        case T::Vec2: return "vec2";
        case T::Vec3: return "vec3";
        case T::Vec4: return "vec4";
        case T::Float:
        case T::Texture2D:
        case T::Auto: break;
    }
    return "float";
}

[[nodiscard]] std::string Literal(const float v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.5f", static_cast<double>(std::isfinite(v) ? v : 0.0F));
    return std::string(buf);
}

/// `value` in every component of `type`.
[[nodiscard]] std::string Splat(const T type, const std::string& value) {
    return type == T::Float ? value : std::string(GlslType(type)) + "(" + value + ")";
}

[[nodiscard]] std::string Cast(const Value& v, const T toType) {
    const T to = toType == T::Auto ? v.type : toType;
    if (v.type == to) {
        return v.expr;
    }
    switch (to) {
        case T::Float:
            return "(" + v.expr + ").x";
        case T::Vec2:
            return v.type == T::Float ? "vec2(" + v.expr + ")" : "(" + v.expr + ").xy";
        case T::Vec3:
            if (v.type == T::Float) return "vec3(" + v.expr + ")";
            if (v.type == T::Vec2) return "vec3(" + v.expr + ", 0.0)";
            return "(" + v.expr + ").xyz";
        case T::Vec4:
            if (v.type == T::Float) return "vec4(" + v.expr + ")";
            if (v.type == T::Vec2) return "vec4(" + v.expr + ", 0.0, 1.0)";
            return "vec4(" + v.expr + ", 1.0)";
        case T::Texture2D:
        case T::Auto: break;
    }
    return v.expr;
}

/// What the lit shader's graph hook calls (built_in/lit_shadowed_3d.glsl, the preview shader).
inline constexpr std::string_view kLitSurfaceFunctionName = "EvaluateMaterialGraph";

[[nodiscard]] std::string Sanitize(const std::string& name) {
    std::string out;
    for (const char c : name) {
        out.push_back(std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' ? c : '_');
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front())) != 0) {
        out.insert(out.begin(), '_');
    }
    return out;
}

[[nodiscard]] bool IsIdentifier(const std::string& name) noexcept {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front())) != 0) {
        return false;
    }
    return std::ranges::all_of(name, [](const char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; });
}

} // namespace

MaterialGraphCompileResult CompileMaterialGraphToGlsl(const MaterialGraphAsset& graph) {
    MaterialGraphCompileResult result{};
    const auto issue = [&result](const std::uint32_t nodeId, const std::string& message, const bool error = true) {
        result.issues.push_back(MaterialGraphIssue{nodeId, message, error});
        if (error) {
            result.errors.push_back(nodeId == 0U ? message : "Node " + std::to_string(nodeId) + ": " + message);
        }
    };

    std::string why;
    if (!IsMaterialGraphValid(graph, &why)) {
        issue(0U, why);
        return result;
    }
    if (!IsIdentifier(graph.settings.entryPoint)) {
        issue(0U, "The function name \"" + graph.settings.entryPoint + "\" is not a valid GLSL name");
        return result;
    }

    std::unordered_map<std::uint32_t, const MaterialGraphNode*> byId;
    const MaterialGraphNode* outputNode = nullptr;
    for (const MaterialGraphNode& node : graph.nodes) {
        byId.emplace(node.id, &node);
        if (node.kind == MaterialGraphNodeKind::PbrOutput) {
            outputNode = &node;
        }
    }
    if (outputNode == nullptr) {
        issue(0U, "Graph is missing a PBR Output node");
        return result;
    }

    struct Source final {
        std::uint32_t node = 0U;
        std::uint32_t output = 0U;
    };
    const auto keyOf = [](const std::uint32_t node, const std::uint32_t input) {
        return (static_cast<std::uint64_t>(node) << 32U) | static_cast<std::uint64_t>(input);
    };
    std::unordered_map<std::uint64_t, Source> inputSource;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> deps;
    for (const MaterialGraphLink& link : graph.links) {
        if (byId.at(link.fromNodeId)->kind == MaterialGraphNodeKind::PbrOutput) {
            issue(link.fromNodeId, "The output has nothing to give to another node");
            return result;
        }
        inputSource[keyOf(link.toNodeId, link.toInputIndex)] = Source{link.fromNodeId, link.fromOutputIndex};
        deps[link.toNodeId].push_back(link.fromNodeId);
    }

    // Topological order from the output, with cycle detection.
    std::vector<std::uint32_t> order;
    std::unordered_map<std::uint32_t, int> state;   // 0 unvisited, 1 visiting, 2 done
    bool hasCycle = false;
    const auto visit = [&](auto& self, const std::uint32_t id) -> void {
        if (hasCycle) {
            return;
        }
        const int st = state[id];
        if (st == 1) {
            hasCycle = true;
            return;
        }
        if (st == 2) {
            return;
        }
        state[id] = 1;
        if (const auto found = deps.find(id); found != deps.end()) {
            for (const std::uint32_t dep : found->second) {
                self(self, dep);
            }
        }
        state[id] = 2;
        order.push_back(id);
    };
    visit(visit, outputNode->id);
    if (hasCycle) {
        issue(0U, "Cycle detected in material graph");
        return result;
    }
    for (const MaterialGraphNode& node : graph.nodes) {
        if (state[node.id] != 2) {
            issue(node.id, "Not connected to the output, so it does nothing", false);
        }
    }

    std::ostringstream body;
    std::unordered_map<std::uint32_t, std::vector<Value>> outs;
    bool usesNoise = false;
    const bool comments = graph.settings.comments;

    const auto input = [&](const MaterialGraphNode& node, const std::uint32_t index) -> Value {
        const MaterialGraphNodeInfo& info = MaterialGraphNodeInfoOf(node.kind);
        if (const auto found = inputSource.find(keyOf(node.id, index)); found != inputSource.end()) {
            const std::vector<Value>& from = outs[found->second.node];
            if (found->second.output < from.size()) {
                return from[found->second.output];
            }
            issue(node.id, "Reads an output of a node that is not made, so it uses its default", false);
        }
        const MaterialGraphPinInfo& pin = info.inputs[index];
        const T type = pin.type == T::Auto ? T::Float : pin.type;
        if (pin.defaultsToUv) {
            return Value{"vUv", T::Vec2};   // a texture coordinate input reads the mesh's own until one is wired
        }
        const float v = index < node.inputDefaults.size() ? node.inputDefaults[index] : pin.defaultValue;
        return Value{Splat(type, Literal(v)), type};
    };
    // The widest type among the inputs `first` .. `first + count - 1` (a float when none is wider).
    const auto autoType = [&](const MaterialGraphNode& node, const std::uint32_t first, const std::uint32_t count) {
        T widest = T::Float;
        for (std::uint32_t i = first; i < first + count; ++i) {
            widest = Widest(widest, input(node, i).type);
        }
        return widest;
    };
    const auto describe = [&](const MaterialGraphNode& node) {
        if (!comments) {
            return std::string();
        }
        // A line comment ends at the line's end: a label with a line break in it (a graph file may hold one) would
        // put the rest of the label into the code itself, and the program would never link.
        std::string label = node.label.empty() ? std::string(MaterialGraphNodeInfoOf(node.kind).title) : node.label;
        std::ranges::replace_if(label, [](const char c) { return c == '\n' || c == '\r' || c == '\\'; }, ' ');
        return "  // " + label + " (#" + std::to_string(node.id) + ")";
    };
    const auto declare = [&](const MaterialGraphNode& node, const T type, const std::string& expr) {
        const std::string name = "n_" + std::to_string(node.id);
        body << "    " << GlslType(type) << " " << name << " = " << expr << ";" << describe(node) << "\n";
        outs[node.id] = {Value{name, type}};
    };
    const auto parameter = [&](const MaterialGraphNode& node, const T type) {
        const std::string uniform = "uParam_" + Sanitize(node.parameterName);
        const auto same = std::ranges::find(result.parameters, node.parameterName, &MaterialGraphParameter::name);
        if (same != result.parameters.end()) {
            if (same->type != type) {
                issue(node.id, "The parameter \"" + node.parameterName + "\" is already used as another type");
            }
            return uniform;
        }
        result.parameters.push_back(MaterialGraphParameter{node.parameterName, type, node.value, uniform});
        return uniform;
    };

    for (const std::uint32_t id : order) {
        const MaterialGraphNode& n = *byId.at(id);
        using K = MaterialGraphNodeKind;
        switch (n.kind) {
            case K::PbrOutput:
                break;
            case K::ConstantFloat:
                declare(n, T::Float, n.parameterName.empty() ? Literal(n.value[0]) : parameter(n, T::Float));
                break;
            case K::ConstantVec3:
                declare(n, T::Vec3,
                        n.parameterName.empty() ? "vec3(" + Literal(n.value[0]) + ", " + Literal(n.value[1]) + ", " + Literal(n.value[2]) + ")"
                                                : parameter(n, T::Vec3));
                break;
            case K::Color:
                declare(n, T::Vec3,
                        n.parameterName.empty() ? "vec3(" + Literal(n.value[0]) + ", " + Literal(n.value[1]) + ", " + Literal(n.value[2]) + ")"
                                                : parameter(n, T::Vec3));
                outs[id].push_back(Value{Literal(n.value[3]), T::Float});
                break;
            case K::UvCoord:
                declare(n, T::Vec2, "vUv");
                break;
            case K::Time:
                declare(n, T::Float, "uTime");
                break;
            case K::WorldPosition:
                declare(n, T::Vec3, "vWorldPos");
                break;
            case K::WorldNormal:
                declare(n, T::Vec3, "normalize(vNormal)");
                break;
            case K::ViewDirection:
                declare(n, T::Vec3, "normalize(vViewDir)");
                break;
            case K::UvTransform:
                declare(n, T::Vec2, "(" + Cast(input(n, 0U), T::Vec2) + " * " + Cast(input(n, 1U), T::Vec2) + " + " + Cast(input(n, 2U), T::Vec2) + ")");
                break;
            case K::TextureSample: {
                const std::string slot = Sanitize(n.textureSlotName.empty() ? std::string("Albedo") : n.textureSlotName);
                if (n.textureSlotName.empty()) {
                    issue(id, "Has no texture slot, so it reads the Albedo slot", false);
                }
                if (std::ranges::none_of(result.textureSlots, [&slot](const MaterialGraphTextureSlot& s) { return s.name == slot; })) {
                    result.textureSlots.push_back(MaterialGraphTextureSlot{slot, "uTex_" + slot});
                }
                const std::string name = "n_" + std::to_string(id);
                body << "    vec4 " << name << " = texture(uTex_" << slot << ", " << Cast(input(n, 0U), T::Vec2) << ");" << describe(n) << "\n";
                outs[id] = {Value{name + ".rgb", T::Vec3}, Value{name + ".r", T::Float}, Value{name + ".g", T::Float},
                            Value{name + ".b", T::Float}, Value{name + ".a", T::Float}};
                break;
            }
            case K::Add:
            case K::Subtract:
            case K::Multiply:
            case K::Divide:
            case K::Min:
            case K::Max:
            case K::Pow: {
                const T t = autoType(n, 0U, 2U);
                const std::string a = Cast(input(n, 0U), t);
                const std::string b = Cast(input(n, 1U), t);
                std::string expr;
                switch (n.kind) {
                    case K::Add: expr = "(" + a + " + " + b + ")"; break;
                    case K::Subtract: expr = "(" + a + " - " + b + ")"; break;
                    case K::Multiply: expr = "(" + a + " * " + b + ")"; break;
                    case K::Divide: expr = "(" + a + " / " + b + ")"; break;
                    case K::Min: expr = "min(" + a + ", " + b + ")"; break;
                    case K::Max: expr = "max(" + a + ", " + b + ")"; break;
                    default: expr = "pow(max(" + a + ", " + Splat(t, "1e-4") + "), " + b + ")"; break;
                }
                declare(n, t, expr);
                break;
            }
            case K::Lerp: {
                const T t = autoType(n, 0U, 2U);
                declare(n, t, "mix(" + Cast(input(n, 0U), t) + ", " + Cast(input(n, 1U), t) + ", clamp(" + Cast(input(n, 2U), T::Float) + ", 0.0, 1.0))");
                break;
            }
            case K::Clamp: {
                const T t = autoType(n, 0U, 1U);
                declare(n, t, "clamp(" + Cast(input(n, 0U), t) + ", " + Cast(input(n, 1U), t) + ", " + Cast(input(n, 2U), t) + ")");
                break;
            }
            case K::Saturate: {
                const T t = autoType(n, 0U, 1U);
                declare(n, t, "clamp(" + Cast(input(n, 0U), t) + ", " + Splat(t, "0.0") + ", " + Splat(t, "1.0") + ")");
                break;
            }
            case K::Abs:
            case K::Floor:
            case K::Fract:
            case K::Sin:
            case K::Cos: {
                const T t = autoType(n, 0U, 1U);
                const char* fn = n.kind == K::Abs ? "abs" : n.kind == K::Floor ? "floor" : n.kind == K::Fract ? "fract" : n.kind == K::Sin ? "sin" : "cos";
                declare(n, t, std::string(fn) + "(" + Cast(input(n, 0U), t) + ")");
                break;
            }
            case K::OneMinus: {
                const T t = autoType(n, 0U, 1U);
                declare(n, t, "(" + Splat(t, "1.0") + " - " + Cast(input(n, 0U), t) + ")");
                break;
            }
            case K::Sqrt: {
                const T t = autoType(n, 0U, 1U);
                declare(n, t, "sqrt(max(" + Cast(input(n, 0U), t) + ", " + Splat(t, "0.0") + "))");
                break;
            }
            case K::Step: {
                const T t = autoType(n, 0U, 2U);
                declare(n, t, "step(" + Cast(input(n, 0U), t) + ", " + Cast(input(n, 1U), t) + ")");
                break;
            }
            case K::Smoothstep: {
                const T t = autoType(n, 0U, 3U);
                declare(n, t, "smoothstep(" + Cast(input(n, 0U), t) + ", " + Cast(input(n, 1U), t) + ", " + Cast(input(n, 2U), t) + ")");
                break;
            }
            case K::Dot: {
                const T t = autoType(n, 0U, 2U);
                const std::string a = Cast(input(n, 0U), t);
                const std::string b = Cast(input(n, 1U), t);
                declare(n, T::Float, t == T::Float ? "(" + a + " * " + b + ")" : "dot(" + a + ", " + b + ")");
                break;
            }
            case K::Normalize: {
                const std::string x = Cast(input(n, 0U), T::Vec3);
                declare(n, T::Vec3, "(" + x + " / max(length(" + x + "), 1e-6))");
                break;
            }
            case K::Fresnel:
                declare(n, T::Float,
                        "pow(1.0 - max(dot(normalize(vNormal), normalize(vViewDir)), 0.0), max(" + Cast(input(n, 0U), T::Float) + ", 0.0))");
                break;
            case K::SimplexNoise:
                usesNoise = true;
                declare(n, T::Float, "aeNoise2D(" + Cast(input(n, 0U), T::Vec2) + " * " + Cast(input(n, 1U), T::Float) + ")");
                break;
            case K::Length: {
                const T t = autoType(n, 0U, 1U);
                declare(n, T::Float, "length(" + Cast(input(n, 0U), t) + ")");
                break;
            }
            case K::Combine: {
                const std::string name = "n_" + std::to_string(id);
                body << "    vec4 " << name << " = vec4(" << Cast(input(n, 0U), T::Float) << ", " << Cast(input(n, 1U), T::Float) << ", "
                     << Cast(input(n, 2U), T::Float) << ", " << Cast(input(n, 3U), T::Float) << ");" << describe(n) << "\n";
                outs[id] = {Value{name + ".xy", T::Vec2}, Value{name + ".xyz", T::Vec3}, Value{name, T::Vec4}};
                break;
            }
            case K::ObjectPosition:
                declare(n, T::Vec3, "aeObjectPosition");
                break;
            case K::CameraPosition:
                declare(n, T::Vec3, "aeCameraPosition");
                break;
            case K::EyeDistance:
                declare(n, T::Float, "length(aeCameraPosition - aeObjectPosition)");
                break;
            case K::TangentViewDirection:
                declare(n, T::Vec3, "normalize(aeTangentView)");
                break;
            case K::ObjectSpaceVertex:
                declare(n, T::Vec3, "aeObjectVertex");
                break;
            case K::Split: {
                const std::string name = "n_" + std::to_string(id);
                body << "    vec4 " << name << " = " << Cast(input(n, 0U), T::Vec4) << ";" << describe(n) << "\n";
                outs[id] = {Value{name + ".x", T::Float}, Value{name + ".y", T::Float}, Value{name + ".z", T::Float}, Value{name + ".w", T::Float}};
                break;
            }
        }
    }

    const MaterialGraphNode& out = *outputNode;
    // Which surface outputs the graph actually writes. A lit shader reads the normal and the
    // displacement only when they are wired, so a graph that leaves those pins alone costs a
    // shader nothing and cannot perturb the surface it did not author.
    result.writesNormal = inputSource.contains(keyOf(out.id, 6U));
    result.writesWorldOffset = inputSource.contains(keyOf(out.id, 5U));
    body << "    AeMaterialSurface s;\n";
    body << "    s.baseColor = " << Cast(input(out, 0U), T::Vec3) << ";\n";
    body << "    s.metallic = clamp(" << Cast(input(out, 1U), T::Float) << ", 0.0, 1.0);\n";
    body << "    s.roughness = clamp(" << Cast(input(out, 2U), T::Float) << ", 0.04, 1.0);\n";
    body << "    s.emissive = " << Cast(input(out, 3U), T::Vec3) << ";\n";
    body << "    s.opacity = clamp(" << Cast(input(out, 4U), T::Float) << ", 0.0, 1.0);\n";
    body << "    s.worldOffset = " << Cast(input(out, 5U), T::Vec3) << ";\n";
    body << "    s.normal = "
         << (result.writesNormal ? Cast(input(out, 6U), T::Vec3) : std::string("vec3(0.0, 0.0, 1.0)")) << ";\n";
    body << "    s.ambientOcclusion = clamp(" << Cast(input(out, 7U), T::Float) << ", 0.0, 1.0);\n";
    body << "    return s;\n";

    if (!result.errors.empty()) {
        return result;
    }

    const MaterialGraphSettings& settings = graph.settings;
    std::ostringstream ss;
    ss << "// Generated by AfterlightEngine Material Graph: " << graph.name << "\n";
    ss << "#version " << settings.glslVersion << " core\n";
    ss << "#define AE_GRAPH_BLEND_MODE " << static_cast<int>(settings.blend) << "\n";
    ss << "#define AE_GRAPH_TWO_SIDED " << (settings.twoSided ? 1 : 0) << "\n";
    ss << "#define AE_GRAPH_UNLIT " << (settings.unlit ? 1 : 0) << "\n";
    ss << "#define AE_GRAPH_ALPHA_CUTOFF " << Literal(settings.alphaCutoff) << "\n";
    ss << "#ifdef FRAGMENT_SHADER\n";
    const std::size_t innerStart = ss.str().size();
    for (const MaterialGraphTextureSlot& slot : result.textureSlots) {
        ss << "uniform sampler2D " << slot.sampler << ";\n";
    }
    for (const MaterialGraphParameter& p : result.parameters) {
        ss << "uniform " << GlslType(p.type) << " " << p.uniform << ";\n";
    }
    if (usesNoise) {
        ss << "float aeHash21(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }\n";
        ss << "float aeNoise2D(vec2 p) {\n"
           << "    vec2 i = floor(p); vec2 f = fract(p); f = f * f * (3.0 - 2.0 * f);\n"
           << "    float a = aeHash21(i); float b = aeHash21(i + vec2(1.0, 0.0));\n"
           << "    float c = aeHash21(i + vec2(0.0, 1.0)); float d = aeHash21(i + vec2(1.0, 1.0));\n"
           << "    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
           << "}\n";
    }
    // Where the lit shader tells the graph about the camera, the object and the surface's own frame.
    ss << "vec3 aeCameraPosition = vec3(0.0);\nvec3 aeObjectPosition = vec3(0.0);\nvec3 aeObjectVertex = vec3(0.0);\nvec3 aeTangentView = vec3(0.0, 0.0, 1.0);\n";
    ss << "struct AeMaterialSurface {\n"
       << "    vec3 baseColor;\n"
       << "    float metallic;\n"
       << "    float roughness;\n"
       << "    vec3 emissive;\n"
       << "    float opacity;\n"
       << "    vec3 worldOffset;\n"
       << "    vec3 normal;\n"
       << "    float ambientOcclusion;\n"
       << "};\n";
    ss << "AeMaterialSurface " << settings.entryPoint << "(vec2 vUv, vec3 vNormal, vec3 vViewDir, vec3 vWorldPos, float uTime) {\n";
    ss << body.str();
    ss << "}\n";
    // The lit shader has five map units. Standard slot names keep their own; any other name takes a free one.
    {
        const auto standardUnit = [](const std::string& name) -> int {
            if (name == "Albedo") return 0;
            if (name == "Normal") return 1;
            if (name == "Roughness" || name == "Metallic") return 2;
            if (name == "Occlusion") return 3;
            if (name == "Emissive") return 4;
            return -1;
        };
        std::array<bool, 5> taken{};
        for (MaterialGraphTextureSlot& slot : result.textureSlots) {
            if (const int unit = standardUnit(slot.name); unit >= 0) {
                slot.unit = static_cast<std::uint8_t>(unit);
                slot.standard = true;
                taken[static_cast<std::size_t>(unit)] = true;
            }
        }
        // Free units, the least useful for a plain picture last.
        constexpr std::array<std::uint8_t, 5> kOrder{0U, 4U, 3U, 2U, 1U};
        for (MaterialGraphTextureSlot& slot : result.textureSlots) {
            if (slot.standard) {
                continue;
            }
            const auto free = std::ranges::find_if(kOrder, [&taken](const std::uint8_t unit) { return !taken[unit]; });
            if (free == kOrder.end()) {
                result.errors.push_back("The graph reads more than five different textures");
                result.issues.push_back(MaterialGraphIssue{0U, "The graph reads more than five different textures", true});
                result.ok = false;
                return result;
            }
            slot.unit = *free;
            taken[*free] = true;
        }
    }
    // The same code without the #version and the stage guard: what a lit shader splices in (it declares
    // the time uniform itself, since the graph's function takes the time as an argument).
    {
        // For the engine's lit shader: its own maps stand in for the texture slots (an unknown slot reads
        // the albedo map) and a parameter is a constant at its default until a material overrides it.
        const auto litMap = [](const std::uint8_t unit) {
            static constexpr const char* kNames[5] = {"uAlbedoTexture", "uNormalTexture", "uMetallicRoughnessTexture", "uAOTexture", "uEmissiveTexture"};
            return std::string(kNames[unit < 5U ? unit : 0U]);
        };
        std::string text;
        // Which surface outputs the graph writes, so the shader that splices this in reads the
        // normal and the displacement only when they were authored.
        if (result.writesNormal) {
            text += "#define AE_GRAPH_WRITES_NORMAL 1\n";
        }
        if (result.writesWorldOffset) {
            text += "#define AE_GRAPH_WRITES_WORLD_OFFSET 1\n";
        }
        // What the graph says about its surface besides the nodes: the lit shader's hook reads these (a Masked graph
        // cuts its holes, an Unlit one shows its colour as it is).
        text += "#define AE_GRAPH_BLEND_MODE " + std::to_string(static_cast<int>(settings.blend)) + "\n";
        text += "#define AE_GRAPH_UNLIT " + std::string(settings.unlit ? "1" : "0") + "\n";
        text += "#define AE_GRAPH_ALPHA_CUTOFF " + Literal(settings.alphaCutoff) + "\n";
        text += "uniform float uGraphTime;\n";
        for (const MaterialGraphTextureSlot& slot : result.textureSlots) {
            text += "#define " + slot.sampler + " " + litMap(slot.unit) + "\n";
        }
        for (const MaterialGraphParameter& p : result.parameters) {
            const std::string value = p.type == T::Float ? Literal(p.defaultValue[0])
                                                          : "vec3(" + Literal(p.defaultValue[0]) + ", " + Literal(p.defaultValue[1]) + ", " + Literal(p.defaultValue[2]) + ")";
            text += std::string("const ") + GlslType(p.type) + " " + p.uniform + " = " + value + ";\n";
        }
        // The lit shader calls the surface function by one fixed name (the "Function" setting names it in the
        // exported GLSL only): a spliced graph that kept its own name left the call undefined, the program never
        // linked, and a Basic Mesh with the material was not drawn at all.
        const std::string ownSignature = "AeMaterialSurface " + settings.entryPoint + "(";
        const std::string spliceSignature = std::string("AeMaterialSurface ") + std::string(kLitSurfaceFunctionName) + "(";
        std::istringstream lines(ss.str().substr(innerStart));
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind("uniform ", 0U) == 0U) {
                continue;
            }
            if (line.rfind(ownSignature, 0U) == 0U) {
                line.replace(0U, ownSignature.size(), spliceSignature);
            }
            text += line + "\n";
        }
        result.snippet = std::move(text);
    }
    ss << "#endif\n";
    result.glslSource = ss.str();
    result.ok = true;
    return result;
}

} // namespace AE::Asset
