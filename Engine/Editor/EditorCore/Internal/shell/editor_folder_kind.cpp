// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_folder_kind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

namespace AE::Editor {
namespace {

/// Lower case, with spaces, dashes and underscores dropped ("Sound FX" -> "soundfx"), keeping "+" so "C++" stays itself.
std::string Normalise(const std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == ' ' || c == '-' || c == '_' || c == '.') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

struct NameRule {
    FolderKind kind;
    std::array<const char*, 12> words;
};

constexpr std::array<NameRule, 13> kNameRules{{
    {FolderKind::Blueprints, {"blueprint", "blueprints", "bp", "bps", "graphs", "gameplay", nullptr}},
    {FolderKind::Widgets, {"ui", "widget", "widgets", "hud", "interface", "menus", "umg", nullptr}},
    {FolderKind::Code, {"c++", "cpp", "source", "sources", "src", "code", "scripts", "script", "native", nullptr}},
    {FolderKind::Textures, {"texture", "textures", "images", "image", "sprites", "icons", "decals", nullptr}},
    {FolderKind::Materials, {"material", "materials", "mat", nullptr}},
    {FolderKind::Models, {"model", "models", "mesh", "meshes", "props", "characters", "geometry", "3d", nullptr}},
    {FolderKind::Animation, {"animation", "animations", "anim", "anims", "montage", "montages", "motion", nullptr}},
    {FolderKind::Audio, {"audio", "sound", "sounds", "sfx", "music", "voice", "soundfx", nullptr}},
    {FolderKind::Levels, {"level", "levels", "maps", "map", "scenes", "scene", "worlds", nullptr}},
    {FolderKind::Effects, {"effect", "effects", "vfx", "fx", "particles", "particle", nullptr}},
    {FolderKind::Shaders, {"shader", "shaders", nullptr}},
    {FolderKind::Fonts, {"font", "fonts", "typography", nullptr}},
    {FolderKind::Plugins, {"plugin", "plugins", "extensions", nullptr}},
}};

} // namespace

FolderKind FolderKindForName(const std::string_view name) noexcept {
    const std::string normalised = Normalise(name);
    if (normalised.empty()) {
        return FolderKind::Plain;
    }
    for (const NameRule& rule : kNameRules) {
        for (const char* word : rule.words) {
            if (word != nullptr && normalised == word) {
                return rule.kind;
            }
        }
    }
    return FolderKind::Plain;
}

FolderKind FolderKindForExtension(const std::string_view extension) noexcept {
    std::string ext(extension);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    struct Entry {
        const char* extension;
        FolderKind kind;
    };
    static constexpr std::array<Entry, 44> kExtensions{{
        {".aebp", FolderKind::Blueprints},    {".aewbp", FolderKind::Widgets},
        {".cpp", FolderKind::Code},           {".cc", FolderKind::Code},
        {".cxx", FolderKind::Code},           {".h", FolderKind::Code},
        {".hpp", FolderKind::Code},           {".inl", FolderKind::Code},
        {".cs", FolderKind::Code},            {".py", FolderKind::Code},
        {".lua", FolderKind::Code},           {".aetex", FolderKind::Textures},
        {".png", FolderKind::Textures},       {".jpg", FolderKind::Textures},
        {".jpeg", FolderKind::Textures},      {".bmp", FolderKind::Textures},
        {".tga", FolderKind::Textures},       {".aemat", FolderKind::Materials},
        {".aematerial", FolderKind::Materials}, {".aemodel", FolderKind::Models},
        {".fbx", FolderKind::Models},         {".obj", FolderKind::Models},
        {".gltf", FolderKind::Models},        {".glb", FolderKind::Models},
        {".dae", FolderKind::Models},         {".aeanim", FolderKind::Animation},
        {".aeanimlib", FolderKind::Animation}, {".aemontage", FolderKind::Animation},
        {".aemontagelib", FolderKind::Animation}, {".wav", FolderKind::Audio},
        {".ogg", FolderKind::Audio},          {".mp3", FolderKind::Audio},
        {".flac", FolderKind::Audio},         {".aescene", FolderKind::Levels},
        {".aefx", FolderKind::Effects},       {".aeshader", FolderKind::Shaders},
        {".glsl", FolderKind::Shaders},       {".vert", FolderKind::Shaders},
        {".frag", FolderKind::Shaders},       {".ttf", FolderKind::Fonts},
        {".otf", FolderKind::Fonts},          {".aeplugin", FolderKind::Plugins},
        {".aeprefab", FolderKind::Plain},     {".aeentity", FolderKind::Plain},
    }};
    for (const Entry& entry : kExtensions) {
        if (ext == entry.extension) {
            return entry.kind;
        }
    }
    return FolderKind::Plain;
}

FolderKind FolderKindForContents(const std::span<const std::string> extensions, const float minShare) noexcept {
    std::array<std::size_t, 14> counts{};
    std::size_t withKind = 0U;
    for (const std::string& extension : extensions) {
        const FolderKind kind = FolderKindForExtension(extension);
        if (kind != FolderKind::Plain) {
            ++counts[static_cast<std::size_t>(kind)];
            ++withKind;
        }
    }
    if (withKind == 0U) {
        return FolderKind::Plain;
    }
    std::size_t best = 0U;
    for (std::size_t i = 1U; i < counts.size(); ++i) {
        if (counts[i] > counts[best]) {
            best = i;
        }
    }
    if (best == 0U || counts[best] == 0U) {
        return FolderKind::Plain;
    }
    return static_cast<float>(counts[best]) >= minShare * static_cast<float>(withKind) ? static_cast<FolderKind>(best) : FolderKind::Plain;
}

FolderKind ResolveFolderKind(const std::string_view name, const std::span<const std::string> extensions) noexcept {
    const FolderKind byName = FolderKindForName(name);
    return byName != FolderKind::Plain ? byName : FolderKindForContents(extensions);
}

std::string_view FolderKindLabel(const FolderKind kind) noexcept {
    switch (kind) {
        case FolderKind::Plain: return "Folder";
        case FolderKind::Blueprints: return "Blueprint";
        case FolderKind::Widgets: return "UI";
        case FolderKind::Code: return "Code";
        case FolderKind::Textures: return "Texture";
        case FolderKind::Materials: return "Material";
        case FolderKind::Models: return "Model";
        case FolderKind::Animation: return "Animation";
        case FolderKind::Audio: return "Audio";
        case FolderKind::Levels: return "Level";
        case FolderKind::Effects: return "Effects";
        case FolderKind::Shaders: return "Shader";
        case FolderKind::Fonts: return "Font";
        case FolderKind::Plugins: return "Plugin";
    }
    return "Folder";
}

} // namespace AE::Editor
