// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "montage_sequencer_component.h"
#include "glfw_window_handle.h"
#include "shell/editor_shell.h"
#include "shell/widget/editor_widget_icons.h"
#include "logging_macros.h"
#include "animation_clip_asset.h"
#include "animation_library_asset.h"
#include "asset_import_queue.h"
#include "montage_library_asset.h"
#include "fbx_mesh_converter.h"
#include "gltf_metadata.h"
#include "editor.h"
#include "editor_entity_thumbnail.h"
#include "model_animations.h"

#include "animation_graph_editing.h"
#include "editor_settings.h"
#include "editor_settings_binding.h"
#include "editor_render_stats.h"
#include "trs.h"

#include "editor_entity_label.h"
#include "editor_text_search.h"
#include <algorithm>
#if defined(__ANDROID__) || defined(__GLIBC__)
#include <malloc.h>
#endif
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <GLFW/glfw3.h>

#include "bmp_metadata.h"
#include "jpeg_metadata.h"
#include "mesh_asset.h"
#include "matrix4x4.h"
#include "retarget_humanoid.h"
#include "skeleton_asset.h"
#include "mesh_skinning.h"
#include "material_asset.h"
#include "material_graph_asset.h"
#include "shader_asset.h"
#include "png_metadata.h"
#include "tga_metadata.h"
#include "texture_asset.h"
#include "ae_file_envelope.h"
#include "i_config_manager.h"
#include "raycast_query.h"
#include "render_resource_descs.h"
#include "editor_project_package.h"
#include "area_component.h"
#include "camera_component.h"
#include "character_controller_component.h"
#include "collider_component.h"
#include "unresolved_components_component.h"
#include "all_objects_3d.h"
#include "preview_lighting.h"
#include "all_objects_canvas.h"
#include "scene_object_type.h"
#include "spawn_point_query.h"
#include "editor_content_catalogue.h"
#include "engine_project_settings.h"
#include "key_code.h"
#include "scene_folder.h"
#include "scene_root.h"
#include "hierarchy_component.h"
#include "light_component.h"
#include "editor_internal_entity_component.h"
#include "name_component.h"
#include "primitive_mesh_component.h"
#include "prefab_instance_component.h"
#include "script_component.h"
#include "ui_button_component.h"
#include "canvas_component.h"
#include "ui_text_component.h"
#include "widget_blueprint_asset.h"
#include "blueprint_asset.h"
#include "visibility_component.h"
#include "world_transform_component.h"

#include "editor_internal.h"

namespace AE::Editor {

using namespace Internal;

Editor::AssetTableItemType Editor::ClassifyAssetTableEntry(
    const Asset::ProjectFileEntry& entry) {
    if (entry.kind == Asset::ProjectFileEntryKind::Directory) {
        return AssetTableItemType::Folder;
    }

    std::string extension = entry.relativePath.extension().generic_string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    if (extension == ".aescene") {
        return AssetTableItemType::Scene;
    }
    if (extension == ".aeprefab") {
        return AssetTableItemType::Prefab;
    }
    if (extension == ".aeentity") {
        return AssetTableItemType::Entity;
    }
    if (extension == ".aebundle") {
        return AssetTableItemType::Bundle;
    }
    // Model sources are shown as what they are - a mesh - and imported automatically behind the
    // scenes (see QueueModelAutoImports); a rigged one is relabelled Model by the caller, which
    // knows the file's contents.
    if (extension == ".aemodel" || IsModelSourcePath(entry.relativePath)) {
        return AssetTableItemType::Mesh;
    }
    if (extension == ".aetex") {
        return AssetTableItemType::Texture;
    }
    // Raw, not-yet-imported source images. Godot-style engines preview these directly rather than
    // requiring an import step first; this repo already has standalone decoders for all four
    // (ae/asset/{png,jpeg,bmp,tga}_metadata_ae.h) that GetTextureThumbnail() falls back to
    // when the file isn't a `.aetex` envelope. Reusing Texture rather than adding a new enum value
    // since both content-browser call sites already dispatch thumbnails on this exact type.
    if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".bmp" ||
        extension == ".tga") {
        return AssetTableItemType::Texture;
    }
    if (extension == ".aeshader") {
        return AssetTableItemType::Shader;
    }
    // Both spellings: everything now writes `.aemat`, but a project made before the editor's "New Material"
    // flow moved to it still holds `.aematerial` files, which must keep classifying as materials.
    if (extension == ".aemat" || extension == ".aematerial") {
        return AssetTableItemType::Material;
    }
    if (extension == ".aesave") {
        return AssetTableItemType::Save;
    }
    if (extension == ".aebp") {
        return AssetTableItemType::Blueprint;
    }
    if (extension == ".aewbp") {
        return AssetTableItemType::WidgetBlueprint;
    }
    // A clip (a take imported from an FBX, or authored): the same Animation an animation-only
    // model source shows as.
    if (extension == ".aeanim") {
        return AssetTableItemType::Animation;
    }
    // A library of clips: its own browser type so it opens in the Animation Library window.
    if (extension == ".aeanimlib") {
        return AssetTableItemType::AnimationLibrary;
    }
    if (extension == ".aefx") {
        return AssetTableItemType::ParticleSystem;
    }
    if (extension == ".aematgraph") {
        return AssetTableItemType::MaterialGraph;
    }
    if (extension == ".aemontage") {
        return AssetTableItemType::MotionMontage;
    }
    if (extension == ".aemontagelib") {
        return AssetTableItemType::MontageLibrary;
    }
    // The envelope the audio importer writes, and every source format an importer can turn into
    // one: WAV, plus the compressed Ogg/Vorbis, MP3 and FLAC streams RegisterCompressedAudioImporters
    // reads (compressed_audio_importer_ae.h). A container with no registered importer - .m4a, .aac,
    // .wma - deliberately stays a plain File: showing it as audio would promise playback the engine
    // cannot give it.
    if (extension == ".aeaudio" || extension == ".wav" || extension == ".ogg" || extension == ".mp3" ||
        extension == ".flac") {
        return AssetTableItemType::Audio;
    }
    if (extension == ".ttf" || extension == ".otf") {
        return AssetTableItemType::Font;
    }
    return AssetTableItemType::File;
}

Editor::AssetTableItemType Editor::GetAssetTableEntryType(
    const Asset::ProjectFileEntry& entry) const {
    const AssetTableItemType extensionType = ClassifyAssetTableEntry(entry);
    if (entry.kind != Asset::ProjectFileEntryKind::File || !IsModelSourcePath(entry.relativePath)) {
        return extensionType;
    }
    const EditorModelSourceInfo* const source = FindModelSourceInfo(entry.relativePath);
    if (source == nullptr) {
        return extensionType;
    }
    if (source->animationOnly) {
        return AssetTableItemType::Animation;
    }
    if (source->rigged) {
        return AssetTableItemType::Model;
    }
    return extensionType;
}

const char* Editor::GetAssetTableItemTypeLabel(const AssetTableItemType type) noexcept {
    switch (type) {
        case AssetTableItemType::Folder:
            return "Folder";
        case AssetTableItemType::Scene:
            return "Viewport3D"; // a level: it opens as the Viewport3D in the Outliner
        case AssetTableItemType::Prefab:
            return "Prefab";
        case AssetTableItemType::Entity:
            return "Entity";
        case AssetTableItemType::Bundle:
            return "Bundle";
        case AssetTableItemType::Mesh:
            return "Mesh";
        case AssetTableItemType::Model:
            return "Model";
        case AssetTableItemType::Texture:
            return "Texture";
        case AssetTableItemType::Shader:
            return "Shader";
        case AssetTableItemType::Material:
            return "Material";
        case AssetTableItemType::Save:
            return "Save";
        case AssetTableItemType::Animation:
            return "Animation";
        case AssetTableItemType::AnimationLibrary:
            return "Animation Library";
        case AssetTableItemType::ParticleSystem:
            return "Particle System";
        case AssetTableItemType::MotionMontage:
            return "Motion Montage";
        case AssetTableItemType::MaterialGraph:
            return "Material Graph";
        case AssetTableItemType::MontageLibrary:
            return "Motion Montage Library";
        case AssetTableItemType::Blueprint:
            return "Blueprint";
        case AssetTableItemType::WidgetBlueprint:
            return "Widget Blueprint";
        case AssetTableItemType::Audio:
            return "Audio";
        case AssetTableItemType::Font:
            return "Font";
        case AssetTableItemType::File:
            return "File";
    }
    return "File";
}

const char* Editor::GetAssetTableFocusLabel(const AssetTableTypeFocus focus) noexcept {
    switch (focus) {
        case AssetTableTypeFocus::All:
            return "All";
        case AssetTableTypeFocus::Folders:
            return "Folders";
        case AssetTableTypeFocus::Scene:
            return "Scene";
        case AssetTableTypeFocus::Prefab:
            return "Prefab";
        case AssetTableTypeFocus::Bundle:
            return "Bundle";
        case AssetTableTypeFocus::Mesh:
            return "Mesh";
        case AssetTableTypeFocus::Texture:
            return "Texture";
        case AssetTableTypeFocus::Shader:
            return "Shader";
        case AssetTableTypeFocus::Material:
            return "Material";
        case AssetTableTypeFocus::Save:
            return "Save";
        case AssetTableTypeFocus::Registered:
            return "Registered";
        case AssetTableTypeFocus::OtherFiles:
            return "Other Files";
    }
    return "All";
}

bool Editor::DoesAssetTableEntryMatchFocus(const Asset::ProjectFileEntry& entry) const {
    const AssetTableItemType type = GetAssetTableEntryType(entry);
    switch (m_assetTableTypeFocus) {
        case AssetTableTypeFocus::All:
            return true;
        case AssetTableTypeFocus::Folders:
            return type == AssetTableItemType::Folder;
        case AssetTableTypeFocus::Scene:
            return type == AssetTableItemType::Scene;
        case AssetTableTypeFocus::Prefab:
            return type == AssetTableItemType::Prefab || type == AssetTableItemType::Entity;
        case AssetTableTypeFocus::Bundle:
            return type == AssetTableItemType::Bundle;
        case AssetTableTypeFocus::Mesh:
            return type == AssetTableItemType::Mesh || type == AssetTableItemType::Model;
        case AssetTableTypeFocus::Texture:
            return type == AssetTableItemType::Texture;
        case AssetTableTypeFocus::Shader:
            return type == AssetTableItemType::Shader;
        case AssetTableTypeFocus::Material:
            return type == AssetTableItemType::Material;
        case AssetTableTypeFocus::Save:
            return type == AssetTableItemType::Save;
        case AssetTableTypeFocus::Registered:
            return entry.kind == Asset::ProjectFileEntryKind::File && entry.registeredAssetGuid.has_value();
        case AssetTableTypeFocus::OtherFiles:
            return type == AssetTableItemType::File;
    }
    return false;
}

bool Editor::IsAssetTableDirectoryInSnapshot(const Asset::ProjectFileSnapshot& snapshot,
                                                        const std::filesystem::path& directory) const {
    if (directory.empty()) {
        return true;
    }
    return std::any_of(snapshot.entries.begin(), snapshot.entries.end(), [&directory](const Asset::ProjectFileEntry& entry) {
        return entry.kind == Asset::ProjectFileEntryKind::Directory && entry.relativePath == directory;
    });
}

void Editor::ReconcileAssetTableDirectory(const Asset::ProjectFileSnapshot& snapshot) noexcept {
    if (!IsAssetTableDirectoryInSnapshot(snapshot, m_assetTableDirectory)) {
        m_assetTableDirectory.clear();
    }
}

bool Editor::IsProjectPathFavorited(const std::filesystem::path& relativePath) const {
    return std::find(m_favoriteProjectPaths.begin(), m_favoriteProjectPaths.end(), relativePath) !=
           m_favoriteProjectPaths.end();
}

std::filesystem::path Editor::GetSharedShelvesPath() const {
    return m_services->GetProjectSettings().GetPath().parent_path() / "project.aeshelves";
}

void Editor::LoadSharedShelves() {
    const std::filesystem::path path = GetSharedShelvesPath();
    std::error_code error;
    const auto writeTime = std::filesystem::last_write_time(path, error);
    if (error) {
        m_contentShelves.RemoveAll(true); // no file: the team has no shelves
        m_sharedShelvesWriteTime.reset();
        return;
    }
    m_sharedShelvesWriteTime = writeTime;
    std::ifstream file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    std::string problem;
    if (!ReadSharedShelvesText(text, m_contentShelves, problem)) {
        m_contentStatusMessage = "Could not read the team's shelves (" + path.filename().string() + "): " + problem + ".";
    }
}

bool Editor::SaveSharedShelves() {
    const std::filesystem::path path = GetSharedShelvesPath();
    std::error_code error;
    const bool anyShared = std::ranges::any_of(m_contentShelves.GetAll(), &ContentShelf::shared);
    // A project that never had a team shelf does not get an empty file.
    if (!anyShared && !std::filesystem::exists(path, error)) {
        return true;
    }
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << WriteSharedShelvesText(m_contentShelves);
        if (!file) {
            m_contentStatusMessage = "Could not save the team's shelves to " + path.filename().string() + ".";
            return false;
        }
    }
    const auto writeTime = std::filesystem::last_write_time(path, error);
    m_sharedShelvesWriteTime = error ? std::nullopt : std::optional{writeTime};
    return true;
}

void Editor::ReloadSharedShelvesIfChanged() {
    std::error_code error;
    const auto writeTime = std::filesystem::last_write_time(GetSharedShelvesPath(), error);
    const std::optional<std::filesystem::file_time_type> now = error ? std::nullopt : std::optional{writeTime};
    if (now != m_sharedShelvesWriteTime) {
        LoadSharedShelves();
    }
}

ContentFileFacts Editor::GetContentFileFacts(const std::filesystem::path& contentRoot,
                                                                 const Asset::ProjectFileEntry& entry,
                                                                 const std::uint64_t refreshGeneration) {
    if (refreshGeneration != m_contentFileFactsGeneration || contentRoot != m_contentFileFactsRoot) {
        m_contentFileFacts.clear();
        m_contentFileFactsGeneration = refreshGeneration;
        m_contentFileFactsRoot = contentRoot;
    }
    const std::string key = entry.relativePath.generic_string();
    if (const auto it = m_contentFileFacts.find(key); it != m_contentFileFacts.end()) {
        return it->second;
    }
    ContentFileFacts facts;
    std::error_code error;
    const std::filesystem::path absolute = contentRoot / entry.relativePath;
    if (entry.kind == Asset::ProjectFileEntryKind::File) {
        const std::uintmax_t size = std::filesystem::file_size(absolute, error);
        facts.size = error ? 0U : size;
    }
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(absolute, error);
    if (!error) {
        facts.modified = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::file_clock::to_sys(written).time_since_epoch())
                             .count();
    }
    m_contentFileFacts.emplace(key, facts);
    return facts;
}

void Editor::ToggleProjectPathFavorite(const std::filesystem::path& relativePath) {
    const auto it = std::find(m_favoriteProjectPaths.begin(), m_favoriteProjectPaths.end(), relativePath);
    if (it != m_favoriteProjectPaths.end()) {
        m_favoriteProjectPaths.erase(it);
    } else {
        m_favoriteProjectPaths.push_back(relativePath);
    }
}


namespace Internal {

// Reads `absolutePath` and decodes it as a raw, not-yet-imported source image using this engine's
// own standalone codec primitives (the same decoders the real import pipeline uses, called directly
// rather than through the full AssetImporter registry/metadata-sidecar machinery, since a
// thumbnail only ever needs pixels). Returns false for an unrecognized extension or malformed file -
// each decoder already bounds/validates its own input, so no extra size/sanity checks are needed here.
bool DecodeRawImageThumbnailPixels(const std::filesystem::path& absolutePath, std::uint32_t& outWidth,
                                       std::uint32_t& outHeight, std::vector<std::byte>& outPixels) {
    std::ifstream file(absolutePath, std::ios::binary);
    if (!file) {
        return false;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize <= 0) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> bytes(static_cast<std::size_t>(fileSize));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), fileSize)) {
        return false;
    }

    std::string extension = absolutePath.extension().generic_string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });

    if (extension == ".png") {
        Asset::PngRgba8Image image;
        if (!Asset::DecodePngRgba8Image(bytes, image)) return false;
        outWidth = image.width; outHeight = image.height; outPixels = std::move(image.pixels);
        return true;
    }
    if (extension == ".jpg" || extension == ".jpeg") {
        Asset::JpegRgba8Image image;
        if (!Asset::DecodeJpegRgba8Image(bytes, image)) return false;
        outWidth = image.width; outHeight = image.height; outPixels = std::move(image.pixels);
        return true;
    }
    if (extension == ".bmp") {
        Asset::BmpRgba8Image image;
        if (!Asset::DecodeBmpRgba8Image(bytes, image)) return false;
        outWidth = image.width; outHeight = image.height; outPixels = std::move(image.pixels);
        return true;
    }
    if (extension == ".tga") {
        Asset::TgaRgba8Image image;
        if (!Asset::DecodeTgaRgba8Image(bytes, image)) return false;
        outWidth = image.width; outHeight = image.height; outPixels = std::move(image.pixels);
        return true;
    }
    return false;
}

} // namespace Internal

namespace {

/// Decodes one texture a material references into the RGBA8 bytes a material preview samples,
/// reusing the exact lookup GetTextureThumbnail uses: a `.aetex` asset when the file is one,
/// otherwise a raw PNG/JPEG/BMP/TGA source (the formats the material inspector's texture picker
/// accepts, which stay un-imported until something needs them). `rawImageSrgb` is the colour space
/// assumed only for those raw sources; a `.aetex` carries its own. A missing, unreadable or
/// unsupported file simply leaves `outImage` invalid, and the preview falls back to the material's
/// flat value for that slot - a preview must never hide the rest of a material because one map is
/// broken.
[[nodiscard]] bool LoadMaterialPreviewImage(const std::filesystem::path& absolutePath, const bool rawImageSrgb,
                                               MaterialThumbnailImage& outImage) {
    std::error_code error;
    if (absolutePath.empty() || !std::filesystem::is_regular_file(absolutePath, error)) {
        return false;
    }
    constexpr std::uint32_t kMaximumSourceDimension = 4096U;
    constexpr std::uint32_t kMaximumThumbnailDimension = 512U;
    const auto store = [&outImage](const std::uint8_t* source, const std::uint32_t width,
                                   const std::uint32_t height, const bool srgb) {
        const std::uint32_t largest = std::max(width, height);
        const std::uint32_t targetWidth = largest > kMaximumThumbnailDimension
            ? std::max(1U, static_cast<std::uint32_t>(
                  (static_cast<std::uint64_t>(width) * kMaximumThumbnailDimension) / largest))
            : width;
        const std::uint32_t targetHeight = largest > kMaximumThumbnailDimension
            ? std::max(1U, static_cast<std::uint32_t>(
                  (static_cast<std::uint64_t>(height) * kMaximumThumbnailDimension) / largest))
            : height;
        outImage.width = static_cast<int>(targetWidth);
        outImage.height = static_cast<int>(targetHeight);
        outImage.srgb = srgb;
        outImage.rgba8.resize(static_cast<std::size_t>(targetWidth) * targetHeight * 4U);
        for (std::uint32_t y = 0U; y < targetHeight; ++y) {
            const std::uint32_t sy = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(y) * height) / targetHeight);
            for (std::uint32_t x = 0U; x < targetWidth; ++x) {
                const std::uint32_t sx = static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(x) * width) / targetWidth);
                const std::size_t sourceOffset =
                    (static_cast<std::size_t>(sy) * width + sx) * 4U;
                const std::size_t targetOffset =
                    (static_cast<std::size_t>(y) * targetWidth + x) * 4U;
                std::copy_n(source + sourceOffset, 4U, outImage.rgba8.data() + targetOffset);
            }
        }
        return outImage.IsValid();
    };
    Asset::TextureAsset texture;
    if (!IsRawSourceImagePath(absolutePath) && Asset::LoadTextureAsset(absolutePath, texture)) {
        if (texture.format != Asset::TextureAssetFormat::RGBA8Unorm || texture.width == 0U ||
            texture.height == 0U || texture.width > kMaximumSourceDimension ||
            texture.height > kMaximumSourceDimension) {
            return false;
        }
        const std::uint64_t expectedBytes =
            static_cast<std::uint64_t>(texture.width) * static_cast<std::uint64_t>(texture.height) * 4U;
        if (expectedBytes != texture.pixels.size()) {
            return false;
        }
        return store(reinterpret_cast<const std::uint8_t*>(texture.pixels.data()), texture.width,
                     texture.height, texture.colorSpace == Asset::TextureAssetColorSpace::Srgb);
    }
    std::uint32_t rawWidth = 0U;
    std::uint32_t rawHeight = 0U;
    std::vector<std::byte> rawPixels;
    if (!DecodeRawImageThumbnailPixels(absolutePath, rawWidth, rawHeight, rawPixels) ||
        rawWidth == 0U || rawHeight == 0U || rawWidth > kMaximumSourceDimension ||
        rawHeight > kMaximumSourceDimension) {
        return false;
    }
    const std::uint64_t expectedBytes =
        static_cast<std::uint64_t>(rawWidth) * static_cast<std::uint64_t>(rawHeight) * 4U;
    if (expectedBytes != rawPixels.size()) {
        return false;
    }
    return store(reinterpret_cast<const std::uint8_t*>(rawPixels.data()), rawWidth, rawHeight, rawImageSrgb);
}

[[nodiscard]] std::filesystem::path ResolveThumbnailAssetPath(const std::filesystem::path& contentRoot,
                                                                 const std::filesystem::path& path) {
    if (path.empty() || path.is_absolute()) {
        return path;
    }
    std::error_code error;
    const std::filesystem::path underRoot = contentRoot / path;
    if (std::filesystem::is_regular_file(underRoot, error)) {
        return underRoot;
    }
    error.clear();
    if (std::filesystem::is_regular_file(path, error)) {
        return path;
    }
    return underRoot;
}

} // namespace


namespace {

struct TextureThumbnailPixels final {
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::vector<std::uint8_t> rgba8;
    bool decoded = false;
};

void StoreTextureThumbnailPixels(const std::uint8_t* source, const std::uint32_t width,
                                 const std::uint32_t height, TextureThumbnailPixels& output) {
    constexpr std::uint32_t kMaximumThumbnailDimension = 512U;
    const std::uint32_t largestDimension = std::max(width, height);
    const std::uint32_t targetWidth = largestDimension > kMaximumThumbnailDimension
                                          ? std::max(1U, static_cast<std::uint32_t>(
                                                (static_cast<std::uint64_t>(width) * kMaximumThumbnailDimension) /
                                                largestDimension))
                                          : width;
    const std::uint32_t targetHeight = largestDimension > kMaximumThumbnailDimension
                                           ? std::max(1U, static_cast<std::uint32_t>(
                                                 (static_cast<std::uint64_t>(height) * kMaximumThumbnailDimension) /
                                                 largestDimension))
                                           : height;
    output.width = targetWidth;
    output.height = targetHeight;
    output.rgba8.resize(static_cast<std::size_t>(targetWidth) * targetHeight * 4U);
    for (std::uint32_t y = 0U; y < targetHeight; ++y) {
        const std::uint32_t sourceY = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(y) * height) / targetHeight);
        for (std::uint32_t x = 0U; x < targetWidth; ++x) {
            const std::uint32_t sourceX = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(x) * width) / targetWidth);
            const std::size_t sourceOffset =
                (static_cast<std::size_t>(sourceY) * width + sourceX) * 4U;
            const std::size_t targetOffset =
                (static_cast<std::size_t>(y) * targetWidth + x) * 4U;
            std::copy_n(source + sourceOffset, 4U, output.rgba8.data() + targetOffset);
        }
    }
    output.decoded = true;
}

[[nodiscard]] bool DecodeTextureThumbnail(const std::filesystem::path& absolutePath,
                                           TextureThumbnailPixels& output) {
    constexpr std::uint32_t kMaximumDimension = 4096U;
    Asset::TextureAsset texture;
    if (!IsRawSourceImagePath(absolutePath) && Asset::LoadTextureAsset(absolutePath, texture)) {
        if (texture.format != Asset::TextureAssetFormat::RGBA8Unorm || texture.width == 0U ||
            texture.height == 0U || texture.width > kMaximumDimension || texture.height > kMaximumDimension) {
            return false;
        }
        const std::uint64_t expectedBytes =
            static_cast<std::uint64_t>(texture.width) * static_cast<std::uint64_t>(texture.height) * 4U;
        if (expectedBytes != texture.pixels.size()) {
            return false;
        }
        StoreTextureThumbnailPixels(
            reinterpret_cast<const std::uint8_t*>(texture.pixels.data()), texture.width, texture.height, output);
        return true;
    }

    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::vector<std::byte> pixels;
    if (!DecodeRawImageThumbnailPixels(absolutePath, width, height, pixels) || width == 0U || height == 0U ||
        width > kMaximumDimension || height > kMaximumDimension) {
        return false;
    }
    const std::uint64_t expectedBytes = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4U;
    if (expectedBytes != pixels.size()) {
        return false;
    }
    StoreTextureThumbnailPixels(reinterpret_cast<const std::uint8_t*>(pixels.data()), width, height, output);
    return true;
}

} // namespace

std::uintptr_t Editor::GetTextureThumbnail(const std::filesystem::path& relativePath) {
    const std::string cacheKey = relativePath.generic_string();
    const auto cachedIt = m_textureThumbnailCache.find(cacheKey);
    if (cachedIt != m_textureThumbnailCache.end()) {
        return cachedIt->second;
    }
    if (m_textureThumbnailRequests.contains(cacheKey) || m_textureThumbnailRequests.size() >= 4U) {
        return 0U;
    }

    const Asset::ProjectFileSnapshot snapshot = m_services->GetProjectFileIndex().GetSnapshot();
    const std::filesystem::path contentRoot = snapshot.contentRoot;
    const std::uint64_t refreshGeneration = snapshot.refreshGeneration;
    const std::uint64_t generation = m_textureThumbnailGeneration;
    auto pixels = std::make_shared<TextureThumbnailPixels>();
    auto requestToken = std::make_shared<EditorLoadRequestId>(0U);
    const EditorLoadRequestId request = m_loadingManager->Submit(
        m_thumbnailLoadingSession,
        5,
        [contentRoot, relativePath, pixels](const EditorLoadCancellation& cancellation,
                                             const EditorLoadProgressReporter& progress) {
            if (cancellation.IsCancellationRequested()) {
                return;
            }
            progress.Report(EditorLoadStage::Reading, 0.1F, "Reading texture thumbnail");
            const std::filesystem::path absolutePath = ResolveThumbnailAssetPath(contentRoot, relativePath);
            static_cast<void>(DecodeTextureThumbnail(absolutePath, *pixels));
            if (!cancellation.IsCancellationRequested()) {
                progress.Report(EditorLoadStage::Finalizing, 1.0F, "Texture pixels ready");
            }
        },
        [this, cacheKey, pixels, generation, refreshGeneration, contentRoot, requestToken](const EditorLoadResult& result) {
            if (generation != m_textureThumbnailGeneration) return;
            const auto pending = m_textureThumbnailRequests.find(cacheKey);
            if (pending == m_textureThumbnailRequests.end() || pending->second != *requestToken) return;
            const Asset::ProjectFileSnapshot current = m_services->GetProjectFileIndex().GetSnapshot();
            if (current.refreshGeneration != refreshGeneration || current.contentRoot != contentRoot ||
                !result.succeeded || !pixels->decoded || pixels->width == 0U || pixels->height == 0U) {
                m_textureThumbnailRequests.erase(pending);
                m_textureThumbnailCache.insert_or_assign(cacheKey, 0U);
                return;
            }
            m_thumbnailGpuWorkQueue.emplace_back([this, cacheKey, pixels, generation, refreshGeneration, contentRoot, requestToken] {
                if (generation != m_textureThumbnailGeneration) return;
                const auto queued = m_textureThumbnailRequests.find(cacheKey);
                if (queued == m_textureThumbnailRequests.end() || queued->second != *requestToken) return;
                m_textureThumbnailRequests.erase(queued);
                const Asset::ProjectFileSnapshot latest = m_services->GetProjectFileIndex().GetSnapshot();
                if (latest.refreshGeneration != refreshGeneration || latest.contentRoot != contentRoot) return;
                const std::uintptr_t textureId = EditorUiAssets::UploadDynamicTexture(
                    pixels->rgba8.data(), static_cast<int>(pixels->width), static_cast<int>(pixels->height));
                m_textureThumbnailCache.insert_or_assign(cacheKey, textureId);
            });
        });
    if (request == 0U) {
        m_textureThumbnailCache.emplace(cacheKey, 0U);
    } else {
        *requestToken = request;
        m_textureThumbnailRequests.emplace(cacheKey, request);
    }
    return 0U;
}

void Editor::ClearTextureThumbnailCache() noexcept {
    ++m_textureThumbnailGeneration;
    for (const auto& [path, request] : m_textureThumbnailRequests) {
        m_loadingManager->Cancel(request);
    }
    m_textureThumbnailRequests.clear();
    for (auto& [path, textureId] : m_textureThumbnailCache) {
        EditorUiAssets::DeleteDynamicTexture(textureId);
    }
    m_textureThumbnailCache.clear();
}

namespace {

/// A helper bone rather than a part of the body (the root on the ground, IK targets, sockets):
/// left out of a thumbnail's skeleton, where a line to it would cut across the figure.
[[nodiscard]] bool IsThumbnailHelperBone(const std::string& name) {
    const Retarget::HumanoidReference& reference = Retarget::GetHumanoidReference();
    for (std::size_t bone = 0U; bone < reference.info.size() && bone < reference.skeleton.bones.size(); ++bone) {
        if (reference.skeleton.bones[bone].name == name) {
            const Retarget::HumanoidBoneKind kind = reference.info[bone].kind;
            return kind == Retarget::HumanoidBoneKind::Root || kind == Retarget::HumanoidBoneKind::IK ||
                   kind == Retarget::HumanoidBoneKind::Socket;
        }
    }
    return name.size() > 2U && (name[0] == 'i' || name[0] == 'I') && (name[1] == 'k' || name[1] == 'K') &&
           (name[2] == '_' || std::isupper(static_cast<unsigned char>(name[2])) != 0);
}

/// Stands `mesh` in its skeleton's rest pose when it has one (`skeletonFile`, joints matched by
/// name - a retargeted character rests in the A-pose there, its mesh still bound in its own pose),
/// and lists its bones in that pose. A pose that would fling the skin off the model (another unit
/// scale, say) is not used: the mesh then shows as bound, and its bones with it.
void PoseMeshForThumbnail(Asset::MeshAsset& mesh, const std::filesystem::path& skeletonFile,
                             std::vector<MeshThumbnailBone>& outBones,
                             const std::unordered_map<std::string, Scene::SkeletonBonePose>* animated = nullptr) {
    outBones.clear();
    const std::size_t count = mesh.joints.size();
    if (count == 0U) {
        return;
    }
    // Each joint's own rest, from the binds (bind(parent)^-1 * bind(joint)).
    std::vector<Math::Matrix4x4> bind(count, Math::Matrix4x4::Identity());
    for (std::size_t joint = 0U; joint < count; ++joint) {
        static_cast<void>(Math::TryInverse(mesh.joints[joint].inverseBindMatrix, bind[joint]));
    }
    std::vector<Math::Matrix4x4> locals(count);
    for (std::size_t joint = 0U; joint < count; ++joint) {
        const std::uint32_t parent = mesh.joints[joint].parentIndex;
        locals[joint] = parent < joint ? mesh.joints[parent].inverseBindMatrix * bind[joint] : bind[joint];
    }
    std::vector<Math::Matrix4x4> world = bind;
    bool posed = false;
    Asset::SkeletonAsset skeleton;
    std::error_code error;
    if (!skeletonFile.empty() && std::filesystem::is_regular_file(skeletonFile, error) && Asset::LoadSkeletonAsset(skeletonFile, skeleton)) {
        std::unordered_map<std::string, std::size_t> byName;
        for (std::size_t joint = 0U; joint < skeleton.joints.size(); ++joint) {
            byName.emplace(skeleton.joints[joint].name, joint);
        }
        std::vector<Math::Matrix4x4> poseLocals = locals;
        std::size_t matched = 0U;
        for (std::size_t joint = 0U; joint < count; ++joint) {
            if (const auto found = byName.find(mesh.joints[joint].name); found != byName.end()) {
                const Asset::SkeletonJoint& rest = skeleton.joints[found->second];
                poseLocals[joint] = Math::Matrix4x4::ComposeTrs(rest.position, rest.rotation, rest.scale);
                if (animated != nullptr) {
                    if (const auto shown = animated->find(mesh.joints[joint].name); shown != animated->end()) {
                        poseLocals[joint] = Math::Matrix4x4::ComposeTrs(shown->second.position, shown->second.rotation,
                                                                           shown->second.scale);
                    }
                }
                ++matched;
            }
        }
        std::vector<Math::Matrix4x4> skinning;
        std::vector<Asset::MeshVertex> vertices;
        if (matched * 2U >= count && Asset::TryResolvePose(mesh.joints, poseLocals, skinning) &&
            Asset::TrySkinMesh(mesh, skinning, vertices) && !vertices.empty()) {
            Math::Aabb bounds{vertices.front().position, vertices.front().position};
            for (const Asset::MeshVertex& vertex : vertices) {
                bounds.min = Math::Vector3{std::min(bounds.min.x, vertex.position.x), std::min(bounds.min.y, vertex.position.y),
                                              std::min(bounds.min.z, vertex.position.z)};
                bounds.max = Math::Vector3{std::max(bounds.max.x, vertex.position.x), std::max(bounds.max.y, vertex.position.y),
                                              std::max(bounds.max.z, vertex.position.z)};
            }
            const Math::Vector3 before = mesh.localBounds.GetExtents();
            const Math::Vector3 after = bounds.GetExtents();
            const float ratio = after.y / std::max(before.y, 1.0e-6F);
            if (ratio > 0.6F && ratio < 1.6F) {
                mesh.vertices = std::move(vertices);
                mesh.localBounds = bounds;
                for (std::size_t joint = 0U; joint < count; ++joint) {
                    const std::uint32_t parent = mesh.joints[joint].parentIndex;
                    world[joint] = parent < joint ? world[parent] * poseLocals[joint] : poseLocals[joint];
                }
                posed = true;
            }
        }
    }
    static_cast<void>(posed);
    for (std::size_t joint = 0U; joint < count; ++joint) {
        const std::uint32_t parent = mesh.joints[joint].parentIndex;
        if (parent >= joint || IsThumbnailHelperBone(mesh.joints[joint].name) || IsThumbnailHelperBone(mesh.joints[parent].name)) {
            continue;
        }
        const Math::Vector3 head = Math::TransformPoint(world[parent], Math::Vector3{});
        const Math::Vector3 tail = Math::TransformPoint(world[joint], Math::Vector3{});
        outBones.push_back(MeshThumbnailBone{{head.x, head.y, head.z}, {tail.x, tail.y, tail.z}});
    }
}

} // namespace

std::uintptr_t Editor::GetMeshThumbnail(const std::filesystem::path& relativePath) {
    struct MeshThumbnailLoadPayload final {
        Asset::MeshAsset mesh;
        std::vector<MeshThumbnailLook> looks;
        std::vector<MeshThumbnailBone> bones;
        std::vector<std::unique_ptr<MaterialThumbnailImage>> images;
        std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> sources;
        std::optional<Math::Vector3> viewDirection;
        bool entity = false;
        bool ready = false;
    };
    const std::string cacheKey = relativePath.generic_string();
    const auto now = std::chrono::steady_clock::now();
    auto cachedIt = m_meshThumbnailCache.find(cacheKey);
    if (cachedIt != m_meshThumbnailCache.end()) {
        MeshThumbnailEntry& entry = cachedIt->second;
        if (now - entry.checkedAt < std::chrono::milliseconds{500}) {
            return entry.texture;
        }
        bool stale = entry.texture == 0U;
        for (const auto& [file, written] : entry.sources) {
            std::error_code error;
            const std::filesystem::file_time_type current = std::filesystem::last_write_time(file, error);
            stale = stale || error || current != written;
        }
        if (!stale) {
            entry.checkedAt = now;
            return entry.texture;
        }
        // Keep the previous picture visible until the replacement has been rendered.
        entry.checkedAt = now;
    }
    if (m_meshThumbnailRequests.contains(cacheKey) || m_meshThumbnailRequests.size() >= 2U) {
        return cachedIt != m_meshThumbnailCache.end() ? cachedIt->second.texture : 0U;
    }
    const Asset::ProjectFileSnapshot snapshot = m_services->GetProjectFileIndex().GetSnapshot();
    const std::filesystem::path contentRoot = snapshot.contentRoot;
    const std::uint64_t refreshGeneration = snapshot.refreshGeneration;
    const std::filesystem::path absolutePath =
        IsModelSourcePath(relativePath) ? GetImportedModelPath(relativePath)
                                        : ResolveThumbnailAssetPath(contentRoot, relativePath);
    const auto poseSnapshot = m_thumbnailPoses;
    // AssetDatabase is engine-owned (not editor-session-owned); its interface explicitly allows
    // concurrent access from worker threads.
    Asset::IAssetDatabase* const database = &m_services->GetAssetDatabase();
    auto payload = std::make_shared<MeshThumbnailLoadPayload>();
    auto sourceKeys = std::make_shared<std::unordered_set<std::string>>();
    auto requestToken = std::make_shared<EditorLoadRequestId>(0U);
    const EditorLoadRequestId request = m_loadingManager->Submit(
        m_thumbnailLoadingSession, 2,
        [absolutePath, relativePath, contentRoot, database, poseSnapshot, payload, sourceKeys](
            const EditorLoadCancellation& cancellation, const EditorLoadProgressReporter& progress) {
            const auto remember = [payload, sourceKeys, &cancellation](const std::filesystem::path& file) {
                if (file.empty() || cancellation.IsCancellationRequested()) return;
                const std::string key = file.lexically_normal().generic_string();
                if (!sourceKeys->insert(key).second) return;
                std::error_code error;
                const auto written = std::filesystem::last_write_time(file, error);
                if (!error) payload->sources.emplace_back(file, written);
            };
            if (cancellation.IsCancellationRequested()) return;
            progress.Report(EditorLoadStage::Reading, 0.1F, "Reading mesh thumbnail source");
            const auto buildLook = [database, contentRoot, payload, remember, &cancellation](
                const Asset::AssetGuid materialGuid, const bool markSeeThroughSkip) {
                MeshThumbnailLook look;
                if (materialGuid == Asset::kInvalidAssetGuid || cancellation.IsCancellationRequested()) return look;
                const std::filesystem::path materialPath =
                    ResolveThumbnailAssetPath(contentRoot, database->Resolve(materialGuid));
                Asset::MaterialAsset material;
                if (materialPath.empty() || !Asset::LoadMaterialAsset(materialPath, material)) return look;
                remember(materialPath);
                look.colour = {material.albedoColor.r, material.albedoColor.g, material.albedoColor.b};
                look.metallic = material.metallic;
                look.roughness = material.roughness;
                look.dielectricSpecular = material.dielectricSpecular;
                look.normalScale = material.normalScale;
                look.flipGreen = material.normalFlipGreen;
                look.occlusionStrength = material.occlusionStrength;
                look.emissiveColor = {material.emissiveColor.r, material.emissiveColor.g, material.emissiveColor.b};
                look.emissiveEnergy = material.emissiveEnergy;
                look.uvScale = {material.uvScale.x, material.uvScale.y};
                look.uvOffset = {material.uvOffset.x, material.uvOffset.y};
                look.unshaded = material.unshaded;
                if (markSeeThroughSkip) look.skip = material.isTransparent || material.alphaCutoff > 0.0F;
                const auto loadMap = [&](const Asset::AssetGuid textureGuid, const bool srgb,
                                         const MaterialThumbnailImage*& destination) {
                    if (textureGuid == Asset::kInvalidAssetGuid || cancellation.IsCancellationRequested()) return;
                    const std::filesystem::path texturePath =
                        ResolveThumbnailAssetPath(contentRoot, database->Resolve(textureGuid));
                    auto image = std::make_unique<MaterialThumbnailImage>();
                    if (!texturePath.empty() && LoadMaterialPreviewImage(texturePath, srgb, *image)) {
                        remember(texturePath);
                        destination = image.get();
                        payload->images.push_back(std::move(image));
                    }
                };
                loadMap(material.albedoTexture, true, look.albedo);
                loadMap(material.normalTexture, false, look.normal);
                loadMap(material.metallicRoughnessTexture, false, look.metallicRoughness);
                loadMap(material.aoTexture, false, look.ao);
                loadMap(material.emissiveTexture, true, look.emissive);
                return look;
            };
            std::string extension = relativePath.extension().string();
            std::ranges::transform(extension, extension.begin(), [](const unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (extension == ".aeentity" || extension == ".aeprefab") {
                if (cancellation.IsCancellationRequested()) return;
                payload->entity = true;
                const auto lookOf = [buildLook](const Asset::AssetGuid guid) { return buildLook(guid, true); };
                const auto pose = [poseSnapshot, remember](
                    Asset::MeshAsset& model, const std::filesystem::path& file) {
                    std::filesystem::path skeletonFile = file;
                    skeletonFile.replace_extension(".aeskel");
                    std::vector<MeshThumbnailBone> unused;
                    const auto shown = poseSnapshot.find(file.filename().generic_string());
                    PoseMeshForThumbnail(model, skeletonFile, unused,
                                         shown != poseSnapshot.end() ? &shown->second : nullptr);
                    remember(skeletonFile);
                };
                EntityThumbnailScene scene;
                if (!BuildEntityThumbnailScene(absolutePath, *database, lookOf, pose, scene) ||
                    cancellation.IsCancellationRequested()) return;
                for (const auto& source : scene.sources) remember(source);
                payload->mesh = std::move(scene.mesh);
                payload->looks = std::move(scene.looks);
                payload->viewDirection = scene.viewDirection;
                payload->ready = !payload->mesh.vertices.empty() && !payload->mesh.indices.empty();
            } else {
                Asset::MeshAsset mesh;
                if (!Asset::LoadMeshAsset(absolutePath, mesh) || cancellation.IsCancellationRequested()) return;
                std::filesystem::path skeletonFile = absolutePath;
                skeletonFile.replace_extension(".aeskel");
                PoseMeshForThumbnail(mesh, skeletonFile, payload->bones);
                remember(absolutePath);
                remember(skeletonFile);
                payload->looks.resize(mesh.materialGuids.size());
                for (std::size_t slot = 0U; slot < mesh.materialGuids.size(); ++slot) {
                    if (cancellation.IsCancellationRequested()) return;
                    payload->looks[slot] = buildLook(mesh.materialGuids[slot], true);
                }
                if (!payload->looks.empty() &&
                    std::ranges::all_of(payload->looks, [](const MeshThumbnailLook& look) { return look.skip; })) {
                    for (MeshThumbnailLook& look : payload->looks) look.skip = false;
                }
                payload->mesh = std::move(mesh);
                payload->ready = !payload->mesh.vertices.empty() && !payload->mesh.indices.empty();
            }
            if (!cancellation.IsCancellationRequested()) {
                progress.Report(EditorLoadStage::Finalizing, 1.0F, "Mesh thumbnail data ready");
            }
        },
        [this, cacheKey, contentRoot, refreshGeneration, payload, requestToken](const EditorLoadResult& result) {
            const auto pending = m_meshThumbnailRequests.find(cacheKey);
            if (pending == m_meshThumbnailRequests.end() || pending->second != *requestToken) return;
            const Asset::ProjectFileSnapshot current = m_services->GetProjectFileIndex().GetSnapshot();
            if (current.contentRoot != contentRoot || current.refreshGeneration != refreshGeneration ||
                !result.succeeded || !payload->ready) {
                m_meshThumbnailRequests.erase(pending);
                const auto found = m_meshThumbnailCache.find(cacheKey);
                if (found != m_meshThumbnailCache.end()) {
                    found->second.checkedAt = std::chrono::steady_clock::now();
                } else {
                    MeshThumbnailEntry failed;
                    failed.checkedAt = std::chrono::steady_clock::now();
                    m_meshThumbnailCache.emplace(cacheKey, std::move(failed));
                }
                return;
            }
            m_thumbnailGpuWorkQueue.emplace_back([this, cacheKey, contentRoot, refreshGeneration, payload, requestToken] {
                const auto queued = m_meshThumbnailRequests.find(cacheKey);
                if (queued == m_meshThumbnailRequests.end() || queued->second != *requestToken) return;
                m_meshThumbnailRequests.erase(queued);
                const Asset::ProjectFileSnapshot latest = m_services->GetProjectFileIndex().GetSnapshot();
                if (latest.contentRoot != contentRoot || latest.refreshGeneration != refreshGeneration) return;
                std::uintptr_t texture = 0U;
                if (payload->entity) {
                    const float direction[3] = {
                        payload->viewDirection ? payload->viewDirection->x : 0.0F,
                        payload->viewDirection ? payload->viewDirection->y : 0.0F,
                        payload->viewDirection ? payload->viewDirection->z : 0.0F};
                    texture = m_meshThumbnailRenderer.RenderThumbnail(
                        payload->mesh, kMeshThumbnailSize, kMeshThumbnailSize, payload->looks, {},
                        payload->viewDirection ? direction : nullptr);
                } else {
                    texture = m_meshThumbnailRenderer.RenderThumbnail(
                        payload->mesh, kMeshThumbnailSize, kMeshThumbnailSize, payload->looks, payload->bones);
                }
                if (texture == 0U) {
                    // A refresh can fail after the source file changes or the renderer rejects
                    // the new payload. Keep the last good picture visible instead of replacing
                    // its cache entry with an empty one (which also loses the old GPU handle).
                    const auto existing = m_meshThumbnailCache.find(cacheKey);
                    if (existing != m_meshThumbnailCache.end()) {
                        existing->second.checkedAt = std::chrono::steady_clock::now();
                    } else {
                        MeshThumbnailEntry failed;
                        failed.checkedAt = std::chrono::steady_clock::now();
                        m_meshThumbnailCache.emplace(cacheKey, std::move(failed));
                    }
                    return;
                }
                std::uintptr_t oldTexture = 0U;
                if (const auto old = m_meshThumbnailCache.find(cacheKey); old != m_meshThumbnailCache.end()) {
                    oldTexture = old->second.texture;
                }
                MeshThumbnailEntry ready;
                ready.texture = texture;
                ready.sources = std::move(payload->sources);
                ready.checkedAt = std::chrono::steady_clock::now();
                m_meshThumbnailCache.insert_or_assign(cacheKey, std::move(ready));
                ++m_meshThumbnailGeneration;
                EditorUiAssets::DeleteDynamicTexture(oldTexture);
            });
        });
    if (request == 0U) {
        const auto existing = m_meshThumbnailCache.find(cacheKey);
        if (existing != m_meshThumbnailCache.end()) {
            existing->second.checkedAt = std::chrono::steady_clock::now();
            return existing->second.texture;
        }
        MeshThumbnailEntry failed;
        failed.checkedAt = std::chrono::steady_clock::now();
        m_meshThumbnailCache.emplace(cacheKey, std::move(failed));
        return 0U;
    }
    *requestToken = request;
    m_meshThumbnailRequests.insert_or_assign(cacheKey, request);
    const auto current = m_meshThumbnailCache.find(cacheKey);
    return current != m_meshThumbnailCache.end() ? current->second.texture : 0U;
}

void Editor::ClearMeshThumbnailCache() noexcept {
    for (const auto& [path, request] : m_meshThumbnailRequests) m_loadingManager->Cancel(request);
    m_meshThumbnailRequests.clear();
    for (auto& [path, entry] : m_meshThumbnailCache) EditorUiAssets::DeleteDynamicTexture(entry.texture);
    m_meshThumbnailCache.clear();
    ++m_meshThumbnailGeneration;
}

std::uintptr_t Editor::GetMaterialThumbnail(const std::filesystem::path& relativePath) {
    struct MaterialThumbnailLoadPayload final {
        Asset::MaterialAsset material;
        MaterialThumbnailTextures textures;
        std::string graphSnippet;
        float graphMaskCutoff = 0.0F;
        bool graphUnlit = false;
        bool ready = false;
    };
    const std::string cacheKey = relativePath.generic_string();
    if (const auto cached = m_materialThumbnailCache.find(cacheKey); cached != m_materialThumbnailCache.end()) {
        return cached->second;
    }
    if (m_materialThumbnailRequests.contains(cacheKey) || m_materialThumbnailRequests.size() >= 2U) return 0U;
    const auto now = std::chrono::steady_clock::now();
    if (const auto failed = m_materialThumbnailLastRequest.find(cacheKey);
        failed != m_materialThumbnailLastRequest.end() &&
        now - failed->second < std::chrono::milliseconds{500}) return 0U;

    const Asset::ProjectFileSnapshot snapshot = m_services->GetProjectFileIndex().GetSnapshot();
    const std::filesystem::path contentRoot = snapshot.contentRoot;
    const std::uint64_t refreshGeneration = snapshot.refreshGeneration;
    const std::filesystem::path materialFile = ResolveThumbnailAssetPath(contentRoot, relativePath);
    // AssetDatabase is engine-owned (not editor-session-owned); its interface explicitly allows
    // concurrent access from worker threads.
    Asset::IAssetDatabase* const database = &m_services->GetAssetDatabase();
    auto payload = std::make_shared<MaterialThumbnailLoadPayload>();
    auto requestToken = std::make_shared<EditorLoadRequestId>(0U);
    const EditorLoadRequestId request = m_loadingManager->Submit(
        m_thumbnailLoadingSession, 3,
        [materialFile, contentRoot, database, payload](
            const EditorLoadCancellation& cancellation, const EditorLoadProgressReporter& progress) {
            if (cancellation.IsCancellationRequested()) return;
            progress.Report(EditorLoadStage::Reading, 0.1F, "Reading material thumbnail");
            if (!Asset::LoadMaterialAsset(materialFile, payload->material) || cancellation.IsCancellationRequested()) return;
            const auto loadSlot = [database, contentRoot, &cancellation](
                const Asset::AssetGuid guid, const bool srgb, MaterialThumbnailImage& image) {
                if (guid == Asset::kInvalidAssetGuid || cancellation.IsCancellationRequested()) return;
                const std::filesystem::path resolved =
                    ResolveThumbnailAssetPath(contentRoot, database->Resolve(guid));
                static_cast<void>(LoadMaterialPreviewImage(resolved, srgb, image));
            };
            progress.Report(EditorLoadStage::Decoding, 0.45F, "Decoding material texture maps");
            loadSlot(payload->material.albedoTexture, true, payload->textures.albedo);
            loadSlot(payload->material.normalTexture, false, payload->textures.normal);
            loadSlot(payload->material.metallicRoughnessTexture, false, payload->textures.metallicRoughness);
            loadSlot(payload->material.aoTexture, false, payload->textures.ao);
            loadSlot(payload->material.emissiveTexture, true, payload->textures.emissive);
            if (cancellation.IsCancellationRequested()) return;
            if (payload->material.shaderGraph != Asset::kInvalidAssetGuid) {
                const std::filesystem::path graphPath =
                    ResolveThumbnailAssetPath(contentRoot, database->Resolve(payload->material.shaderGraph));
                Asset::MaterialGraphAsset graph;
                if (!graphPath.empty() && Asset::LoadMaterialGraphAsset(graphPath, graph) &&
                    !cancellation.IsCancellationRequested()) {
                    const Asset::MaterialGraphCompileResult compiled = Asset::CompileMaterialGraphToGlsl(graph);
                    if (compiled.ok) {
                        payload->graphSnippet = compiled.snippet;
                        payload->graphMaskCutoff =
                            graph.settings.blend == Asset::MaterialGraphBlend::Masked
                                ? std::max(0.001F, graph.settings.alphaCutoff) : 0.0F;
                        payload->graphUnlit = graph.settings.unlit;
                    }
                }
            }
            payload->ready = !cancellation.IsCancellationRequested();
            if (payload->ready) progress.Report(EditorLoadStage::Finalizing, 1.0F, "Material preview data ready");
        },
        [this, cacheKey, contentRoot, refreshGeneration, payload, requestToken](const EditorLoadResult& result) {
            const auto pending = m_materialThumbnailRequests.find(cacheKey);
            if (pending == m_materialThumbnailRequests.end() || pending->second != *requestToken) return;
            const Asset::ProjectFileSnapshot current = m_services->GetProjectFileIndex().GetSnapshot();
            if (current.contentRoot != contentRoot || current.refreshGeneration != refreshGeneration ||
                !result.succeeded || !payload->ready) {
                m_materialThumbnailRequests.erase(pending);
                m_materialThumbnailLastRequest[cacheKey] = std::chrono::steady_clock::now();
                return;
            }
            m_thumbnailGpuWorkQueue.emplace_back([this, cacheKey, contentRoot, refreshGeneration, payload, requestToken] {
                const auto queued = m_materialThumbnailRequests.find(cacheKey);
                if (queued == m_materialThumbnailRequests.end() || queued->second != *requestToken) return;
                m_materialThumbnailRequests.erase(queued);
                const Asset::ProjectFileSnapshot latest = m_services->GetProjectFileIndex().GetSnapshot();
                if (latest.contentRoot != contentRoot || latest.refreshGeneration != refreshGeneration) return;
                static_cast<void>(m_materialThumbnailRenderer.SetGraphSnippet(
                    payload->graphSnippet, payload->graphMaskCutoff, payload->graphUnlit));
                const std::uintptr_t texture = m_materialThumbnailRenderer.RenderThumbnail(
                    payload->material, payload->textures, kMaterialThumbnailSize, kMaterialThumbnailSize);
                static_cast<void>(m_materialThumbnailRenderer.SetGraphSnippet(std::string()));
                if (texture != 0U) {
                    m_materialThumbnailCache.insert_or_assign(cacheKey, texture);
                    m_materialThumbnailLastRequest.erase(cacheKey);
                    ++m_materialThumbnailGeneration;
                } else {
                    m_materialThumbnailLastRequest[cacheKey] = std::chrono::steady_clock::now();
                }
            });
        });
    if (request == 0U) {
        m_materialThumbnailLastRequest[cacheKey] = std::chrono::steady_clock::now();
        return 0U;
    }
    *requestToken = request;
    m_materialThumbnailRequests.insert_or_assign(cacheKey, request);
    return 0U;
}

void Editor::ClearMaterialThumbnailCache() noexcept {
    for (const auto& [path, request] : m_materialThumbnailRequests) m_loadingManager->Cancel(request);
    m_materialThumbnailRequests.clear();
    m_materialThumbnailLastRequest.clear();
    for (auto& [path, textureId] : m_materialThumbnailCache) EditorUiAssets::DeleteDynamicTexture(textureId);
    m_materialThumbnailCache.clear();
    for (std::uintptr_t& textureId : m_retiredMaterialThumbnailTextures) EditorUiAssets::DeleteDynamicTexture(textureId);
    m_retiredMaterialThumbnailTextures.clear();
    ++m_materialThumbnailGeneration;
}

void Editor::RetireAllMaterialThumbnails() noexcept {
    // Retired, not deleted: a save can happen on a window whose GL context does not own these
    // textures, and this is the same deferred-free path InvalidateMaterialThumbnailCache uses.
    for (const auto& [path, request] : m_materialThumbnailRequests) m_loadingManager->Cancel(request);
    m_materialThumbnailRequests.clear();
    m_materialThumbnailLastRequest.clear();
    for (auto& [path, textureId] : m_materialThumbnailCache) m_retiredMaterialThumbnailTextures.push_back(textureId);
    m_materialThumbnailCache.clear();
    ++m_materialThumbnailGeneration;
}

void Editor::InvalidateMaterialThumbnailCache(const std::filesystem::path& absolutePath) {
    const Asset::ProjectFileSnapshot snapshot = m_services->GetProjectFileIndex().GetSnapshot();
    std::error_code error;
    std::filesystem::path cachePath = std::filesystem::relative(absolutePath, snapshot.contentRoot, error);
    if (error || cachePath.empty() || cachePath == "." || *cachePath.begin() == "..") {
        error.clear();
        const std::filesystem::path canonicalPath = std::filesystem::weakly_canonical(absolutePath, error);
        const std::filesystem::path canonicalRoot =
            error ? std::filesystem::path{} : std::filesystem::weakly_canonical(snapshot.contentRoot, error);
        cachePath = error ? std::filesystem::path{} : std::filesystem::relative(canonicalPath, canonicalRoot, error);
    }
    if (cachePath.empty() || cachePath == "." || *cachePath.begin() == "..") {
        cachePath = absolutePath.lexically_normal();
    }
    const auto cancelPending = [this](const std::string& key) {
        const auto pending = m_materialThumbnailRequests.find(key);
        if (pending != m_materialThumbnailRequests.end()) {
            m_loadingManager->Cancel(pending->second);
            m_materialThumbnailRequests.erase(pending);
        }
        m_materialThumbnailLastRequest.erase(key);
    };
    cancelPending(cachePath.generic_string());
    cancelPending(absolutePath.lexically_normal().generic_string());
    auto cachedIt = m_materialThumbnailCache.find(cachePath.generic_string());
    if (cachedIt == m_materialThumbnailCache.end()) {
        cachedIt = m_materialThumbnailCache.find(absolutePath.lexically_normal().generic_string());
    }
    if (cachedIt == m_materialThumbnailCache.end()) {
        ++m_materialThumbnailGeneration;
        return;
    }
    // Retired, not deleted: see m_retiredMaterialThumbnailTextures.
    m_retiredMaterialThumbnailTextures.push_back(cachedIt->second);
    m_materialThumbnailCache.erase(cachedIt);
    ++m_materialThumbnailGeneration;
}


} // namespace AE::Editor
