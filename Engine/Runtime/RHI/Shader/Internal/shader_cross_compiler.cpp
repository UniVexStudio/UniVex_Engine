// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "shader_cross_compiler.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace AE::Render::Shader {
namespace {

[[nodiscard]] std::string_view VersionHeaderForDialect(const ShaderTargetDialect dialect) noexcept {
    switch (dialect) {
        case ShaderTargetDialect::OpenGL430:
            return "#version 430 core\n";
        case ShaderTargetDialect::OpenGLES300:
            return "#version 300 es\nprecision highp float;\nprecision highp int;\n";
        case ShaderTargetDialect::VulkanGlsl450:
            return "#version 450\n#define AE_VULKAN 1\n";
    }
    return "#version 430 core\n";
}

[[nodiscard]] std::string_view StageMacroForStage(const ShaderStage stage) noexcept {
    switch (stage) {
        case ShaderStage::Vertex:
            return "#define VERTEX_SHADER 1\n";
        case ShaderStage::Fragment:
            return "#define FRAGMENT_SHADER 1\n";
        case ShaderStage::Compute:
            return "#define COMPUTE_SHADER 1\n";
        case ShaderStage::Geometry:
            return "#define GEOMETRY_SHADER 1\n";
    }
    return "";
}

[[nodiscard]] std::string_view StageDefineName(const ShaderStage stage) noexcept {
    switch (stage) {
        case ShaderStage::Vertex:
            return "VERTEX_SHADER";
        case ShaderStage::Fragment:
            return "FRAGMENT_SHADER";
        case ShaderStage::Compute:
            return "COMPUTE_SHADER";
        case ShaderStage::Geometry:
            return "GEOMETRY_SHADER";
    }
    return "VERTEX_SHADER";
}

[[nodiscard]] bool IsIdentStart(const char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

[[nodiscard]] bool IsIdentChar(const char ch) noexcept {
    return IsIdentStart(ch) || (ch >= '0' && ch <= '9');
}

[[nodiscard]] bool IsSpace(const char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

[[nodiscard]] std::string_view TrimLeft(std::string_view sv) noexcept {
    while (!sv.empty() && IsSpace(sv.front())) {
        sv.remove_prefix(1U);
    }
    return sv;
}

[[nodiscard]] std::string_view Trim(std::string_view sv) noexcept {
    sv = TrimLeft(sv);
    while (!sv.empty() && IsSpace(sv.back())) {
        sv.remove_suffix(1U);
    }
    return sv;
}

[[nodiscard]] bool IsKnownEngineMacro(const std::string_view name) noexcept {
    static constexpr std::string_view kKnownMacros[] = {
        "VERTEX_SHADER",          "FRAGMENT_SHADER",          "COMPUTE_SHADER",
        "GEOMETRY_SHADER",        "AE_VULKAN",                "AE_GL_ES",
        "AE_BACKEND_GL",          "AE_MOBILE",                "AE_DEBUG",
        "AE_MOBILE_PROFILE",      "AE_COMPATIBILITY",         "AE_EARLY_Z",
        "AE_INSTANCED",           "AE_INDIRECT_INSTANCED",    "AE_ALPHA_CUTOUT",
        "AE_TM_LEAN",             "AE_WBOIT",                 "AE_VFX_VERTEX_FALLBACK",
        "AE_VFX_TRANSLUCENT",     "AE_MATERIAL_GRAPH",        "AE_MATERIAL_GRAPH_VERTEX",
        "AE_GRAPH_WRITES_NORMAL",
    };
    for (const std::string_view candidate : kKnownMacros) {
        if (candidate == name) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsZeroByDefaultValueMacro(const std::string_view name) noexcept {
    return name == "AE_MOBILE" || name == "AE_DEBUG" || name == "VERTEX_SHADER" ||
           name == "FRAGMENT_SHADER" || name == "COMPUTE_SHADER" || name == "GEOMETRY_SHADER" ||
           name == "AE_VULKAN" || name == "AE_GL_ES" || name == "AE_BACKEND_GL";
}

struct PreprocExprParser {
    std::string_view src;
    std::size_t pos = 0U;
    const std::unordered_map<std::string, int>& macros;
    bool ok = true;

    void SkipWsAndComments() noexcept {
        while (pos < src.size()) {
            if (IsSpace(src[pos])) {
                ++pos;
            } else if (pos + 1U < src.size() && src[pos] == '/' && src[pos + 1U] == '/') {
                pos = src.size();
            } else if (pos + 1U < src.size() && src[pos] == '/' && src[pos + 1U] == '*') {
                pos += 2U;
                while (pos + 1U < src.size() && !(src[pos] == '*' && src[pos + 1U] == '/')) {
                    ++pos;
                }
                if (pos + 1U < src.size()) {
                    pos += 2U;
                }
            } else {
                break;
            }
        }
    }

    [[nodiscard]] std::string_view PeekIdent() noexcept {
        SkipWsAndComments();
        if (pos >= src.size() || !IsIdentStart(src[pos])) {
            return {};
        }
        std::size_t end = pos + 1U;
        while (end < src.size() && IsIdentChar(src[end])) {
            ++end;
        }
        return src.substr(pos, end - pos);
    }

    [[nodiscard]] std::int64_t ParseOr() {
        std::int64_t val = ParseAnd();
        while (ok) {
            SkipWsAndComments();
            if (pos + 1U < src.size() && src[pos] == '|' && src[pos + 1U] == '|') {
                pos += 2U;
                const std::int64_t rhs = ParseAnd();
                val = (val != 0 || rhs != 0) ? 1 : 0;
            } else {
                break;
            }
        }
        return val;
    }

    [[nodiscard]] std::int64_t ParseAnd() {
        std::int64_t val = ParseEquality();
        while (ok) {
            SkipWsAndComments();
            if (pos + 1U < src.size() && src[pos] == '&' && src[pos + 1U] == '&') {
                pos += 2U;
                const std::int64_t rhs = ParseEquality();
                val = (val != 0 && rhs != 0) ? 1 : 0;
            } else {
                break;
            }
        }
        return val;
    }

    [[nodiscard]] std::int64_t ParseEquality() {
        std::int64_t val = ParseRelational();
        while (ok) {
            SkipWsAndComments();
            if (pos + 1U < src.size() && src[pos] == '=' && src[pos + 1U] == '=') {
                pos += 2U;
                val = (val == ParseRelational()) ? 1 : 0;
            } else if (pos + 1U < src.size() && src[pos] == '!' && src[pos + 1U] == '=') {
                pos += 2U;
                val = (val != ParseRelational()) ? 1 : 0;
            } else {
                break;
            }
        }
        return val;
    }

    [[nodiscard]] std::int64_t ParseRelational() {
        std::int64_t val = ParseUnary();
        while (ok) {
            SkipWsAndComments();
            if (pos + 1U < src.size() && src[pos] == '<' && src[pos + 1U] == '=') {
                pos += 2U;
                val = (val <= ParseUnary()) ? 1 : 0;
            } else if (pos + 1U < src.size() && src[pos] == '>' && src[pos + 1U] == '=') {
                pos += 2U;
                val = (val >= ParseUnary()) ? 1 : 0;
            } else if (pos < src.size() && src[pos] == '<') {
                ++pos;
                val = (val < ParseUnary()) ? 1 : 0;
            } else if (pos < src.size() && src[pos] == '>') {
                ++pos;
                val = (val > ParseUnary()) ? 1 : 0;
            } else {
                break;
            }
        }
        return val;
    }

    [[nodiscard]] std::int64_t ParseUnary() {
        SkipWsAndComments();
        if (pos < src.size() && src[pos] == '!') {
            ++pos;
            return ParseUnary() == 0 ? 1 : 0;
        }
        if (pos < src.size() && src[pos] == '-') {
            ++pos;
            return -ParseUnary();
        }
        if (pos < src.size() && src[pos] == '+') {
            ++pos;
            return ParseUnary();
        }
        return ParsePrimary();
    }

    [[nodiscard]] std::int64_t ParsePrimary() {
        SkipWsAndComments();
        if (pos >= src.size()) {
            ok = false;
            return 0;
        }
        if (src[pos] == '(') {
            ++pos;
            const std::int64_t val = ParseOr();
            SkipWsAndComments();
            if (pos < src.size() && src[pos] == ')') {
                ++pos;
            } else {
                ok = false;
            }
            return val;
        }
        if (src[pos] >= '0' && src[pos] <= '9') {
            std::int64_t num = 0;
            const auto [ptr, ec] = std::from_chars(src.data() + pos, src.data() + src.size(), num);
            if (ec != std::errc{}) {
                ok = false;
                return 0;
            }
            pos = static_cast<std::size_t>(ptr - src.data());
            return num;
        }
        const std::string_view ident = PeekIdent();
        if (ident.empty()) {
            ok = false;
            return 0;
        }
        pos += ident.size();
        if (ident == "defined") {
            SkipWsAndComments();
            bool hasParen = false;
            if (pos < src.size() && src[pos] == '(') {
                hasParen = true;
                ++pos;
                SkipWsAndComments();
            }
            const std::string_view target = PeekIdent();
            if (target.empty()) {
                ok = false;
                return 0;
            }
            pos += target.size();
            if (hasParen) {
                SkipWsAndComments();
                if (pos < src.size() && src[pos] == ')') {
                    ++pos;
                } else {
                    ok = false;
                    return 0;
                }
            }
            const auto it = macros.find(std::string(target));
            if (it == macros.end() && !IsKnownEngineMacro(target)) {
                ok = false;
                return 0;
            }
            return (it != macros.end() && it->second != 0) ? 1 : 0;
        }
        const auto it = macros.find(std::string(ident));
        if (it == macros.end() && !IsKnownEngineMacro(ident)) {
            ok = false;
            return 0;
        }
        return it != macros.end() ? it->second : 0;
    }
};

[[nodiscard]] std::optional<bool> EvaluateKnownPreprocessorExpr(
    const std::string_view expr, const std::unordered_map<std::string, int>& macros) {
    PreprocExprParser parser{expr, 0U, macros, true};
    const std::int64_t result = parser.ParseOr();
    parser.SkipWsAndComments();
    if (!parser.ok || parser.pos < parser.src.size()) {
        return std::nullopt;
    }
    return result != 0;
}

[[nodiscard]] std::string PruneKnownStageConditionals(const std::string_view source, const ShaderStage stage,
                                                      const ShaderTargetDialect dialect) {
    std::unordered_map<std::string, int> macros;
    macros["AE_MOBILE"] = 0;
    macros["AE_DEBUG"] = 0;
    macros[std::string(StageDefineName(stage))] = 1;
    if (dialect == ShaderTargetDialect::VulkanGlsl450) {
        macros["AE_VULKAN"] = 1;
        macros["AE_BACKEND_GL"] = 0;
    } else if (dialect == ShaderTargetDialect::OpenGLES300) {
        macros["AE_GL_ES"] = 1;
        macros["AE_BACKEND_GL"] = 1;
    } else {
        macros["AE_BACKEND_GL"] = 1;
    }

    struct CondFrame {
        bool parentActive = true;
        bool known = false;
        bool anyTaken = false;
        bool branchActive = true;
    };
    std::vector<CondFrame> stack;
    const auto allActive = [&stack]() noexcept -> bool {
        for (const CondFrame& frame : stack) {
            if (!frame.branchActive) {
                return false;
            }
        }
        return true;
    };

    std::string out;
    out.reserve(source.size());
    std::size_t lineStart = 0U;
    while (lineStart < source.size()) {
        const std::size_t nl = source.find('\n', lineStart);
        const std::size_t lineEnd = (nl == std::string_view::npos) ? source.size() : (nl + 1U);
        const std::string_view line = source.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd;

        const std::string_view trimmed = Trim(line);
        if (!trimmed.empty() && trimmed.front() == '#') {
            std::string_view dir = TrimLeft(trimmed.substr(1U));
            std::size_t kwEnd = 0U;
            while (kwEnd < dir.size() && IsIdentChar(dir[kwEnd])) {
                ++kwEnd;
            }
            const std::string_view kw = dir.substr(0U, kwEnd);
            const std::string_view rest = TrimLeft(dir.substr(kwEnd));

            if (kw == "version") {
                continue;
            }
            if (kw == "ifdef" || kw == "ifndef") {
                std::size_t idEnd = 0U;
                while (idEnd < rest.size() && IsIdentChar(rest[idEnd])) {
                    ++idEnd;
                }
                const std::string_view macroName = rest.substr(0U, idEnd);
                const bool parent = allActive();
                const auto it = macros.find(std::string(macroName));
                if (!macroName.empty() && (it != macros.end() || IsKnownEngineMacro(macroName))) {
                    const bool definedVal =
                        it != macros.end() &&
                        (!IsZeroByDefaultValueMacro(macroName) || it->second != 0);
                    const bool cond = (kw == "ifdef") ? definedVal : !definedVal;
                    stack.push_back({parent, true, cond, parent && cond});
                    continue;
                }
                stack.push_back({parent, false, true, parent});
                if (parent) {
                    out.append(line);
                }
                continue;
            }
            if (kw == "if") {
                const bool parent = allActive();
                const std::optional<bool> eval = EvaluateKnownPreprocessorExpr(rest, macros);
                if (eval.has_value()) {
                    stack.push_back({parent, true, *eval, parent && *eval});
                    continue;
                }
                stack.push_back({parent, false, true, parent});
                if (parent) {
                    out.append(line);
                }
                continue;
            }
            if (kw == "elif") {
                if (stack.empty()) {
                    out.append(line);
                    continue;
                }
                CondFrame top = stack.back();
                stack.pop_back();
                if (top.known) {
                    if (top.anyTaken) {
                        stack.push_back({top.parentActive, true, true, false});
                    } else {
                        const std::optional<bool> eval = EvaluateKnownPreprocessorExpr(rest, macros);
                        if (eval.has_value()) {
                            stack.push_back({top.parentActive, true, *eval, top.parentActive && *eval});
                        } else {
                            stack.push_back({top.parentActive, false, true, top.parentActive});
                            if (top.parentActive) {
                                out.append("#if ");
                                out.append(rest);
                                out.push_back('\n');
                            }
                        }
                    }
                    continue;
                }
                stack.push_back({top.parentActive, false, true, top.parentActive});
                if (top.parentActive) {
                    out.append(line);
                }
                continue;
            }
            if (kw == "else") {
                if (stack.empty()) {
                    out.append(line);
                    continue;
                }
                CondFrame top = stack.back();
                stack.pop_back();
                if (top.known) {
                    const bool active = top.parentActive && !top.anyTaken;
                    stack.push_back({top.parentActive, true, true, active});
                    continue;
                }
                stack.push_back({top.parentActive, false, true, top.parentActive});
                if (top.parentActive) {
                    out.append(line);
                }
                continue;
            }
            if (kw == "endif") {
                if (stack.empty()) {
                    out.append(line);
                    continue;
                }
                const CondFrame top = stack.back();
                stack.pop_back();
                if (!top.known && top.parentActive) {
                    out.append(line);
                }
                continue;
            }
            if (allActive()) {
                if (kw == "define") {
                    std::size_t idEnd = 0U;
                    while (idEnd < rest.size() && IsIdentChar(rest[idEnd])) {
                        ++idEnd;
                    }
                    const std::string_view macroName = rest.substr(0U, idEnd);
                    if (!macroName.empty() && (idEnd >= rest.size() || IsSpace(rest[idEnd]))) {
                        const std::string_view valStr = TrimLeft(rest.substr(idEnd));
                        int val = 1;
                        if (!valStr.empty() && valStr.front() >= '0' && valStr.front() <= '9') {
                            int parsed = 1;
                            const auto [ptr, ec] =
                                std::from_chars(valStr.data(), valStr.data() + valStr.size(), parsed);
                            if (ec == std::errc{}) {
                                const std::string_view afterNum =
                                    TrimLeft(std::string_view(ptr, static_cast<std::size_t>(
                                                                       valStr.data() + valStr.size() - ptr)));
                                if (afterNum.empty() || afterNum.rfind("//", 0U) == 0U) {
                                    val = parsed;
                                }
                            }
                        }
                        macros[std::string(macroName)] = val;
                    }
                } else if (kw == "undef") {
                    std::size_t idEnd = 0U;
                    while (idEnd < rest.size() && IsIdentChar(rest[idEnd])) {
                        ++idEnd;
                    }
                    if (idEnd > 0U) {
                        macros.erase(std::string(rest.substr(0U, idEnd)));
                    }
                }
                out.append(line);
            }
            continue;
        }
        if (allActive()) {
            out.append(line);
        }
    }
    return out;
}

[[nodiscard]] std::string StripComments(const std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0U;
    const std::size_t n = text.size();
    bool inString = false;
    while (i < n) {
        const char ch = text[i];
        if (inString) {
            out.push_back(ch);
            if (ch == '\\' && i + 1U < n) {
                out.push_back(text[i + 1U]);
                i += 2U;
                continue;
            }
            if (ch == '"') {
                inString = false;
            }
            ++i;
            continue;
        }
        if (ch == '"') {
            inString = true;
            out.push_back(ch);
            ++i;
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '/') {
            while (i < n && text[i] != '\n') {
                out.push_back(' ');
                ++i;
            }
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '*') {
            out.append("  ");
            i += 2U;
            while (i < n && !(text[i] == '*' && i + 1U < n && text[i + 1U] == '/')) {
                out.push_back(text[i] == '\n' ? '\n' : ' ');
                ++i;
            }
            if (i + 1U < n) {
                out.append("  ");
                i += 2U;
            }
            continue;
        }
        out.push_back(ch);
        ++i;
    }
    return out;
}

[[nodiscard]] std::string ReplaceVulkanBuiltins(const std::string_view text) {
    std::string out;
    out.reserve(text.size() + 16U);
    std::size_t i = 0U;
    const std::size_t n = text.size();
    bool inString = false;
    while (i < n) {
        const char ch = text[i];
        if (inString) {
            out.push_back(ch);
            if (ch == '\\' && i + 1U < n) {
                out.push_back(text[i + 1U]);
                i += 2U;
                continue;
            }
            if (ch == '"') {
                inString = false;
            }
            ++i;
            continue;
        }
        if (ch == '"') {
            inString = true;
            out.push_back(ch);
            ++i;
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '/') {
            const std::size_t start = i;
            while (i < n && text[i] != '\n') {
                ++i;
            }
            out.append(text.substr(start, i - start));
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '*') {
            const std::size_t start = i;
            i += 2U;
            while (i < n && !(text[i] == '*' && i + 1U < n && text[i + 1U] == '/')) {
                ++i;
            }
            if (i + 1U < n) {
                i += 2U;
            }
            out.append(text.substr(start, i - start));
            continue;
        }
        if (IsIdentStart(ch)) {
            const std::size_t start = i;
            while (i < n && IsIdentChar(text[i])) {
                ++i;
            }
            const std::string_view word = text.substr(start, i - start);
            if (word == "gl_VertexID") {
                out.append("gl_VertexIndex");
            } else if (word == "gl_InstanceID") {
                out.append("gl_InstanceIndex");
            } else {
                out.append(word);
            }
            continue;
        }
        out.push_back(ch);
        ++i;
    }
    return out;
}

struct Segment {
    std::string_view text;
    bool isStatement = false;
};

[[nodiscard]] std::vector<Segment> SplitTopLevelSegments(const std::string_view text) {
    std::vector<Segment> segments;
    const std::size_t n = text.size();
    std::size_t i = 0U;
    std::size_t segStart = 0U;
    std::uint32_t braceDepth = 0U;
    std::uint32_t parenDepth = 0U;
    bool inString = false;

    const auto atLineStart = [text](const std::size_t pos) noexcept -> bool {
        return pos == 0U || text[pos - 1U] == '\n';
    };

    while (i < n) {
        const char ch = text[i];
        if (inString) {
            if (ch == '\\' && i + 1U < n) {
                i += 2U;
                continue;
            }
            if (ch == '"') {
                inString = false;
            }
            ++i;
            continue;
        }
        if (ch == '"') {
            inString = true;
            ++i;
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '/') {
            while (i < n && text[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (ch == '/' && i + 1U < n && text[i + 1U] == '*') {
            i += 2U;
            while (i < n && !(text[i] == '*' && i + 1U < n && text[i + 1U] == '/')) {
                ++i;
            }
            if (i + 1U < n) {
                i += 2U;
            }
            continue;
        }
        if (braceDepth == 0U && parenDepth == 0U && ch == '#' && atLineStart(i)) {
            const std::size_t nl = text.find('\n', i);
            const std::size_t lineEnd = (nl == std::string_view::npos) ? n : (nl + 1U);
            if (i > segStart) {
                segments.push_back({text.substr(segStart, i - segStart), false});
            }
            segments.push_back({text.substr(i, lineEnd - i), false});
            segStart = lineEnd;
            i = lineEnd;
            continue;
        }
        if (ch == '(') {
            ++parenDepth;
        } else if (ch == ')' && parenDepth > 0U) {
            --parenDepth;
        } else if (ch == '{') {
            ++braceDepth;
        } else if (ch == '}' && braceDepth > 0U) {
            --braceDepth;
            if (braceDepth == 0U) {
                std::size_t j = i + 1U;
                while (j < n && IsSpace(text[j])) {
                    ++j;
                }
                if (j >= n || text[j] != ';') {
                    segments.push_back({text.substr(segStart, i + 1U - segStart), false});
                    segStart = i + 1U;
                }
            }
        } else if (ch == ';' && braceDepth == 0U && parenDepth == 0U) {
            segments.push_back({text.substr(segStart, i + 1U - segStart), true});
            segStart = i + 1U;
        }
        ++i;
    }
    if (segStart < n) {
        segments.push_back({text.substr(segStart, n - segStart), false});
    }
    return segments;
}

[[nodiscard]] std::pair<std::string_view, std::string_view> SplitLeadingTrivia(const std::string_view stmt) {
    std::size_t i = 0U;
    const std::size_t n = stmt.size();
    while (i < n) {
        if (IsSpace(stmt[i])) {
            ++i;
        } else if (i + 1U < n && stmt[i] == '/' && stmt[i + 1U] == '/') {
            while (i < n && stmt[i] != '\n') {
                ++i;
            }
        } else if (i + 1U < n && stmt[i] == '/' && stmt[i + 1U] == '*') {
            i += 2U;
            while (i + 1U < n && !(stmt[i] == '*' && stmt[i + 1U] == '/')) {
                ++i;
            }
            if (i + 1U < n) {
                i += 2U;
            }
        } else {
            break;
        }
    }
    return {stmt.substr(0U, i), stmt.substr(i)};
}

[[nodiscard]] std::pair<std::optional<std::string_view>, std::string_view> StripLayoutPrefix(
    const std::string_view decl) {
    if (decl.rfind("layout", 0U) != 0U) {
        return {std::nullopt, decl};
    }
    const std::string_view afterKw = TrimLeft(decl.substr(6U));
    if (afterKw.empty() || afterKw.front() != '(') {
        return {std::nullopt, decl};
    }
    const std::size_t openPos = decl.find('(');
    std::uint32_t depth = 0U;
    for (std::size_t i = openPos; i < decl.size(); ++i) {
        if (decl[i] == '(') {
            ++depth;
        } else if (decl[i] == ')') {
            --depth;
            if (depth == 0U) {
                return {decl.substr(openPos + 1U, i - openPos - 1U), TrimLeft(decl.substr(i + 1U))};
            }
        }
    }
    return {std::nullopt, decl};
}

[[nodiscard]] std::optional<int> ExtractLayoutInt(const std::optional<std::string_view> layoutInner,
                                                  const std::string_view key) {
    if (!layoutInner.has_value()) {
        return std::nullopt;
    }
    const std::string_view inner = *layoutInner;
    std::size_t pos = 0U;
    while (pos < inner.size()) {
        if (IsIdentStart(inner[pos])) {
            const std::size_t start = pos;
            while (pos < inner.size() && IsIdentChar(inner[pos])) {
                ++pos;
            }
            const std::string_view word = inner.substr(start, pos - start);
            if (word == key) {
                std::size_t eq = pos;
                while (eq < inner.size() && IsSpace(inner[eq])) {
                    ++eq;
                }
                if (eq < inner.size() && inner[eq] == '=') {
                    std::size_t valStart = eq + 1U;
                    while (valStart < inner.size() && IsSpace(inner[valStart])) {
                        ++valStart;
                    }
                    int val = 0;
                    const auto [ptr, ec] = std::from_chars(inner.data() + valStart,
                                                           inner.data() + inner.size(), val);
                    if (ec == std::errc{}) {
                        return val;
                    }
                }
            }
        } else {
            ++pos;
        }
    }
    return std::nullopt;
}

[[nodiscard]] bool IsNonTypeQualifier(const std::string_view word) noexcept {
    static constexpr std::string_view kQuals[] = {
        "uniform", "in", "out", "inout", "flat", "smooth", "noperspective", "centroid",
        "sample",  "patch", "invariant", "precise", "highp", "mediump", "lowp",
        "readonly", "writeonly", "coherent", "volatile", "restrict",
    };
    for (const std::string_view q : kQuals) {
        if (q == word) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsOpaqueType(const std::string_view typeName) noexcept {
    return typeName.rfind("sampler", 0U) == 0U || typeName.rfind("isampler", 0U) == 0U ||
           typeName.rfind("usampler", 0U) == 0U || typeName.rfind("image", 0U) == 0U ||
           typeName.rfind("iimage", 0U) == 0U || typeName.rfind("uimage", 0U) == 0U ||
           typeName.rfind("subpassInput", 0U) == 0U || typeName == "atomic_uint";
}

[[nodiscard]] std::uint32_t ComputeArrayElementCount(const std::string_view arrayPart) {
    std::uint32_t count = 1U;
    std::size_t pos = 0U;
    while (pos < arrayPart.size()) {
        if (arrayPart[pos] == '[') {
            const std::size_t close = arrayPart.find(']', pos + 1U);
            if (close == std::string_view::npos) {
                break;
            }
            const std::string_view inner = Trim(arrayPart.substr(pos + 1U, close - pos - 1U));
            int dim = 1;
            const auto [ptr, ec] = std::from_chars(inner.data(), inner.data() + inner.size(), dim);
            (void)ptr;
            if (ec == std::errc{} && dim > 0) {
                count *= static_cast<std::uint32_t>(dim);
            }
            pos = close + 1U;
        } else {
            ++pos;
        }
    }
    return count;
}

[[nodiscard]] std::uint32_t SlotsForType(const std::string_view typeName, const std::string_view arrayPart) {
    std::uint32_t base = 1U;
    if (typeName == "mat4" || typeName == "dmat4" || typeName == "mat4x4" ||
        typeName == "mat4x3" || typeName == "mat4x2") {
        base = 4U;
    } else if (typeName == "mat3" || typeName == "dmat3" || typeName == "mat3x3" ||
               typeName == "mat3x4" || typeName == "mat3x2") {
        base = 3U;
    } else if (typeName == "mat2" || typeName == "dmat2" || typeName == "mat2x2" ||
               typeName == "mat2x4" || typeName == "mat2x3" || typeName == "dvec3" ||
               typeName == "dvec4") {
        base = 2U;
    }
    return base * ComputeArrayElementCount(arrayPart);
}

[[nodiscard]] std::string CollapseArrayWhitespace(const std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        if (!IsSpace(ch)) {
            out.push_back(ch);
        }
    }
    return out;
}

[[nodiscard]] std::vector<std::pair<std::string, std::string>> StripUniformInitializers(
    const std::string_view declBody) {
    std::vector<std::string> items;
    std::string cur;
    std::uint32_t parenDepth = 0U;
    std::uint32_t bracketDepth = 0U;
    bool inInit = false;
    for (const char ch : declBody) {
        if (ch == '(') {
            ++parenDepth;
        } else if (ch == ')' && parenDepth > 0U) {
            --parenDepth;
        } else if (ch == '[') {
            ++bracketDepth;
        } else if (ch == ']' && bracketDepth > 0U) {
            --bracketDepth;
        } else if (ch == '=' && parenDepth == 0U && bracketDepth == 0U) {
            inInit = true;
            continue;
        } else if (ch == ',' && parenDepth == 0U && bracketDepth == 0U) {
            items.emplace_back(Trim(cur));
            cur.clear();
            inInit = false;
            continue;
        }
        if (!inInit) {
            cur.push_back(ch);
        }
    }
    if (!Trim(cur).empty()) {
        items.emplace_back(Trim(cur));
    }

    std::vector<std::pair<std::string, std::string>> parsed;
    for (const std::string& item : items) {
        const std::string_view sv = Trim(item);
        if (sv.empty() || !IsIdentStart(sv.front())) {
            continue;
        }
        std::size_t idEnd = 1U;
        while (idEnd < sv.size() && IsIdentChar(sv[idEnd])) {
            ++idEnd;
        }
        parsed.emplace_back(std::string(sv.substr(0U, idEnd)),
                            std::string(Trim(sv.substr(idEnd))));
    }
    return parsed;
}

[[nodiscard]] std::vector<std::string_view> CollectWords(const std::string_view text) {
    std::vector<std::string_view> words;
    std::size_t i = 0U;
    while (i < text.size()) {
        if (IsIdentStart(text[i])) {
            const std::size_t start = i;
            while (i < text.size() && IsIdentChar(text[i])) {
                ++i;
            }
            words.push_back(text.substr(start, i - start));
        } else {
            ++i;
        }
    }
    return words;
}

[[nodiscard]] std::string RewriteVulkanDeclarations(const std::string_view body, const ShaderStage stage) {
    const std::string builtinsFixed = ReplaceVulkanBuiltins(body);
    const std::vector<Segment> segments = SplitTopLevelSegments(builtinsFixed);

    std::unordered_map<std::uint32_t, std::set<std::uint32_t>> usedBindings;
    std::set<std::uint32_t> usedInLocs;
    std::set<std::uint32_t> usedOutLocs;

    // Pass 1: gather explicit layout(set=S, binding=B) and layout(location=L).
    for (const Segment& seg : segments) {
        if (!seg.isStatement) {
            continue;
        }
        const auto [trivia, decl] = SplitLeadingTrivia(seg.text);
        (void)trivia;
        const std::string cleanDecl = StripComments(decl);
        const std::string_view trimmedClean = Trim(cleanDecl);
        const auto [layoutInner, afterLayout] = StripLayoutPrefix(trimmedClean);
        const std::optional<int> sIdx = ExtractLayoutInt(layoutInner, "set");
        const std::optional<int> bIdx = ExtractLayoutInt(layoutInner, "binding");
        const std::optional<int> lIdx = ExtractLayoutInt(layoutInner, "location");
        if (bIdx.has_value() && *bIdx >= 0) {
            const std::uint32_t targetSet = (sIdx.has_value() && *sIdx >= 0)
                ? static_cast<std::uint32_t>(*sIdx) : 0U;
            usedBindings[targetSet].insert(static_cast<std::uint32_t>(*bIdx));
        }
        if (lIdx.has_value() && *lIdx >= 0 && trimmedClean.find('{') == std::string_view::npos) {
            const std::vector<std::string_view> words = CollectWords(afterLayout);
            std::string_view direction;
            std::vector<std::string_view> nonQuals;
            for (const std::string_view w : words) {
                if (w == "in" || w == "out") {
                    if (direction.empty()) {
                        direction = w;
                    }
                } else if (!IsNonTypeQualifier(w)) {
                    nonQuals.push_back(w);
                }
            }
            if (!direction.empty() && nonQuals.size() >= 2U) {
                const std::size_t bracketPos = afterLayout.find('[');
                const std::string_view arrPart =
                    bracketPos != std::string_view::npos ? afterLayout.substr(bracketPos) : std::string_view{};
                const std::uint32_t slots = SlotsForType(nonQuals.front(), arrPart);
                std::set<std::uint32_t>& target = (direction == "in") ? usedInLocs : usedOutLocs;
                for (std::uint32_t off = 0U; off < slots; ++off) {
                    target.insert(static_cast<std::uint32_t>(*lIdx) + off);
                }
            }
        }
    }

    std::uint32_t nextInLoc = 0U;
    std::uint32_t nextOutLoc = 0U;
    const auto allocLoc = [&](const bool isInput, const std::uint32_t slots) -> std::uint32_t {
        std::set<std::uint32_t>& used = isInput ? usedInLocs : usedOutLocs;
        std::uint32_t cand = isInput ? nextInLoc : nextOutLoc;
        for (;;) {
            bool free = true;
            for (std::uint32_t off = 0U; off < slots; ++off) {
                if (used.count(cand + off) != 0U) {
                    free = false;
                    break;
                }
            }
            if (free) {
                break;
            }
            ++cand;
        }
        for (std::uint32_t off = 0U; off < slots; ++off) {
            used.insert(cand + off);
        }
        if (isInput) {
            nextInLoc = cand + slots;
        } else {
            nextOutLoc = cand + slots;
        }
        return cand;
    };

    const auto allocBinding = [&](const std::uint32_t targetSet, const std::uint32_t start) -> std::uint32_t {
        std::set<std::uint32_t>& used = usedBindings[targetSet];
        std::uint32_t cand = start;
        while (used.count(cand) != 0U) {
            ++cand;
        }
        used.insert(cand);
        return cand;
    };

    std::uint32_t opaqueSet = 1U;
    std::uint32_t uboStartBinding = 9U;
    std::string_view stageTag = "Frag";
    switch (stage) {
        case ShaderStage::Vertex:
            opaqueSet = 2U;
            uboStartBinding = 8U;
            stageTag = "Vert";
            break;
        case ShaderStage::Fragment:
            opaqueSet = 1U;
            uboStartBinding = 9U;
            stageTag = "Frag";
            break;
        case ShaderStage::Compute:
            opaqueSet = 1U;
            uboStartBinding = 8U;
            stageTag = "Comp";
            break;
        case ShaderStage::Geometry:
            opaqueSet = 3U;
            uboStartBinding = 10U;
            stageTag = "Geom";
            break;
    }

    std::vector<std::string> outChunks;
    outChunks.reserve(segments.size() + 2U);
    std::vector<std::string> uboMembers;
    std::optional<std::size_t> uboEmitChunkIndex;

    for (const Segment& seg : segments) {
        if (!seg.isStatement) {
            outChunks.emplace_back(seg.text);
            continue;
        }
        const auto [trivia, decl] = SplitLeadingTrivia(seg.text);
        const std::string cleanStr = StripComments(decl);
        const std::string_view trimmedClean = Trim(cleanStr);
        if (trimmedClean.find('{') != std::string_view::npos || trimmedClean.empty() ||
            trimmedClean.back() != ';') {
            outChunks.emplace_back(seg.text);
            continue;
        }

        const auto [layoutInner, afterLayout] = StripLayoutPrefix(trimmedClean);
        const std::optional<int> sIdx = ExtractLayoutInt(layoutInner, "set");
        const std::optional<int> bIdx = ExtractLayoutInt(layoutInner, "binding");
        const std::optional<int> lIdx = ExtractLayoutInt(layoutInner, "location");

        const std::size_t headEnd = afterLayout.find_first_of(";,=");
        const std::string_view headClean =
            (headEnd == std::string_view::npos) ? afterLayout : afterLayout.substr(0U, headEnd);
        const std::vector<std::string_view> headWords = CollectWords(headClean);

        bool hasUniform = false;
        std::string_view ioDirection;
        for (const std::string_view w : headWords) {
            if (w == "uniform") {
                hasUniform = true;
                break;
            }
            if ((w == "in" || w == "out") && ioDirection.empty()) {
                ioDirection = w;
            }
        }

        if (hasUniform) {
            std::size_t pos = 0U;
            std::string qualPrefix;
            while (pos < afterLayout.size()) {
                while (pos < afterLayout.size() && IsSpace(afterLayout[pos])) {
                    ++pos;
                }
                if (pos >= afterLayout.size() || !IsIdentStart(afterLayout[pos])) {
                    break;
                }
                std::size_t end = pos + 1U;
                while (end < afterLayout.size() && IsIdentChar(afterLayout[end])) {
                    ++end;
                }
                const std::string_view w = afterLayout.substr(pos, end - pos);
                if (IsNonTypeQualifier(w)) {
                    if (w != "uniform") {
                        qualPrefix.append(w);
                        qualPrefix.push_back(' ');
                    }
                    pos = end;
                } else {
                    break;
                }
            }
            while (pos < afterLayout.size() && IsSpace(afterLayout[pos])) {
                ++pos;
            }
            if (pos < afterLayout.size() && IsIdentStart(afterLayout[pos])) {
                std::size_t typeEnd = pos + 1U;
                while (typeEnd < afterLayout.size() && IsIdentChar(afterLayout[typeEnd])) {
                    ++typeEnd;
                }
                const std::string_view typeName = afterLayout.substr(pos, typeEnd - pos);
                std::size_t arrPos = typeEnd;
                std::string typeArr;
                while (arrPos < afterLayout.size()) {
                    while (arrPos < afterLayout.size() && IsSpace(afterLayout[arrPos])) {
                        ++arrPos;
                    }
                    if (arrPos < afterLayout.size() && afterLayout[arrPos] == '[') {
                        const std::size_t close = afterLayout.find(']', arrPos + 1U);
                        if (close == std::string_view::npos) {
                            break;
                        }
                        typeArr.append(CollapseArrayWhitespace(afterLayout.substr(arrPos, close - arrPos + 1U)));
                        arrPos = close + 1U;
                    } else {
                        break;
                    }
                }
                const std::string_view declBody =
                    Trim(afterLayout.substr(arrPos, afterLayout.size() - arrPos - 1U));

                if (IsOpaqueType(typeName)) {
                    if (bIdx.has_value()) {
                        outChunks.emplace_back(seg.text);
                        continue;
                    }
                    const std::uint32_t targetSet = (sIdx.has_value() && *sIdx >= 0)
                        ? static_cast<std::uint32_t>(*sIdx) : opaqueSet;
                    const std::uint32_t assignedB = allocBinding(targetSet, 0U);
                    std::string rebuilt(trivia);
                    rebuilt.append("layout(");
                    if (layoutInner.has_value() && !Trim(*layoutInner).empty()) {
                        rebuilt.append(*layoutInner);
                        rebuilt.append(", ");
                    }
                    rebuilt.append("set = ");
                    rebuilt.append(std::to_string(targetSet));
                    rebuilt.append(", binding = ");
                    rebuilt.append(std::to_string(assignedB));
                    rebuilt.append(") ");
                    rebuilt.append(afterLayout);
                    outChunks.push_back(std::move(rebuilt));
                    continue;
                } else {
                    const std::vector<std::pair<std::string, std::string>> decls =
                        StripUniformInitializers(declBody);
                    if (!decls.empty()) {
                        for (const auto& [varName, varArr] : decls) {
                            std::string line = "    ";
                            line.append(qualPrefix);
                            line.append(typeName);
                            line.push_back(' ');
                            line.append(varName);
                            line.append(typeArr);
                            line.append(varArr);
                            line.push_back(';');
                            uboMembers.push_back(std::move(line));
                        }
                        if (!trivia.empty()) {
                            outChunks.emplace_back(trivia);
                        }
                        uboEmitChunkIndex = outChunks.size();
                        outChunks.emplace_back("");
                        continue;
                    }
                }
            }
        }

        if (!ioDirection.empty() && !lIdx.has_value()) {
            std::vector<std::string_view> nonQuals;
            for (const std::string_view w : headWords) {
                if (!IsNonTypeQualifier(w)) {
                    nonQuals.push_back(w);
                }
            }
            if (nonQuals.size() >= 2U) {
                const std::string_view typeName = nonQuals.front();
                const std::size_t bracketPos = afterLayout.find('[');
                const std::string_view arrPart =
                    bracketPos != std::string_view::npos ? afterLayout.substr(bracketPos) : std::string_view{};
                const std::uint32_t slots = SlotsForType(typeName, arrPart);
                const std::uint32_t assignedLoc = allocLoc(ioDirection == "in", slots);
                std::string rebuilt(trivia);
                rebuilt.append("layout(");
                if (layoutInner.has_value() && !Trim(*layoutInner).empty()) {
                    rebuilt.append(*layoutInner);
                    rebuilt.append(", ");
                }
                rebuilt.append("location = ");
                rebuilt.append(std::to_string(assignedLoc));
                rebuilt.append(") ");
                rebuilt.append(afterLayout);
                outChunks.push_back(std::move(rebuilt));
                continue;
            }
        }

        outChunks.emplace_back(seg.text);
    }

    if (!uboMembers.empty() && uboEmitChunkIndex.has_value()) {
        const std::uint32_t uboBinding = allocBinding(0U, uboStartBinding);
        std::string block;
        block.append("layout(std140, set = 0, binding = ");
        block.append(std::to_string(uboBinding));
        block.append(") uniform AEStageUniforms");
        block.append(stageTag);
        block.append(" {\n");
        for (const std::string& memberLine : uboMembers) {
            block.append(memberLine);
            block.push_back('\n');
        }
        block.append("};\n");
        outChunks[*uboEmitChunkIndex] = std::move(block);
    }

    std::size_t totalSize = 0U;
    for (const std::string& chunk : outChunks) {
        totalSize += chunk.size();
    }
    std::string out;
    out.reserve(totalSize);
    for (const std::string& chunk : outChunks) {
        out.append(chunk);
    }
    return out;
}

} // namespace

ShaderCrossCompileResult TranspileShaderSourceForDialect(const std::string_view singleSource,
                                                               const ShaderStage stage,
                                                               const ShaderTargetDialect dialect) {
    ShaderCrossCompileResult out{};
    if (singleSource.empty()) {
        out.errorMessage = "Shader source is empty";
        return out;
    }

    std::string body = PruneKnownStageConditionals(singleSource, stage, dialect);
    if (dialect == ShaderTargetDialect::VulkanGlsl450) {
        body = RewriteVulkanDeclarations(body, stage);
    }

    out.source.reserve(body.size() + 128U);
    out.source.append(VersionHeaderForDialect(dialect));
    out.source.append(StageMacroForStage(stage));
    out.source.append(body);
    out.ok = true;
    return out;
}

} // namespace AE::Render::Shader
