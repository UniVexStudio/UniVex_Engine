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

bool Editor::IsModelSourcePath(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return extension == ".glb" || extension == ".gltf" || extension == ".obj" || extension == ".fbx";
}

std::filesystem::path Editor::GetImportedModelPath(const std::filesystem::path& relativeSource) const {
    // Beside the import cache rather than inside it: the cache root holds only cache metadata.
    // The source's own extension stays in the name, so "rock.obj" and "rock.glb" never collide.
    const std::filesystem::path cacheRoot = m_services->GetDerivedArtifactCache().GetCacheRoot();
    std::filesystem::path importedRoot = cacheRoot.has_filename() ? cacheRoot.parent_path() : cacheRoot.parent_path().parent_path();
    importedRoot /= "Imported";
    return (importedRoot / relativeSource).concat(".aemodel").lexically_normal();
}

namespace {

/// Reads only as much of a model source as it takes to tell what it is: the whole file for a
/// .gltf (it is the JSON), the header and JSON chunk for a .glb - never the binary payload - and
/// the scene without its geometry or curves for an .fbx.
[[nodiscard]] EditorModelSourceInfo ReadModelSourceInfo(const std::filesystem::path& path) {
    struct CachedModelInfo {
        std::filesystem::file_time_type writeTime{};
        EditorModelSourceInfo info{};
    };
    static std::mutex s_modelInfoCacheMutex;
    static std::unordered_map<std::string, CachedModelInfo> s_modelInfoCache;
    std::error_code timeError;
    const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(path, timeError);
    const std::string cacheKey = path.generic_string();
    if (!timeError) {
        std::lock_guard<std::mutex> lock(s_modelInfoCacheMutex);
        if (const auto it = s_modelInfoCache.find(cacheKey); it != s_modelInfoCache.end() && it->second.writeTime == writeTime) {
            return it->second.info;
        }
    }

    EditorModelSourceInfo info;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return info;
    }
    std::string json;
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    constexpr std::uint32_t kMaximumJsonBytes = 64U * 1024U * 1024U;
    if (extension == ".glb") {
        std::array<std::uint32_t, 5> header{};
        if (!file.read(reinterpret_cast<char*>(header.data()), sizeof(header)) || header[0] != 0x46546C67U ||
            header[4] != 0x4E4F534AU || header[3] > kMaximumJsonBytes) {
            return info;
        }
        json.resize(header[3]);
        if (!file.read(json.data(), static_cast<std::streamsize>(json.size()))) {
            return info;
        }
    } else if (extension == ".gltf") {
        json.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    } else if (extension == ".fbx") {
        // FBX keeps its skins and takes among the scene's objects rather than in a header, so the
        // file is parsed - without its geometry or curves, which is most of what would take time.
        std::error_code error;
        const std::uintmax_t size = std::filesystem::file_size(path, error);
        if (error || size > Asset::kMaximumFbxMeshSourceBytes) {
            return info;
        }
        std::vector<char> bytes(static_cast<std::size_t>(size));
        if (size > 0U && !file.read(bytes.data(), static_cast<std::streamsize>(size))) {
            return info;
        }
        const std::optional<Asset::FbxSourceSummary> summary =
            Asset::DescribeFbxSource(std::as_bytes(std::span<const char>(bytes)));
        if (!summary.has_value()) {
            return info;
        }
        // A skin without any mesh geometry is not a Skeletal Mesh asset. Keep this tied to the
        // source summary instead of using the skin flag alone; animation-only FBXs still have bones.
        info.rigged = summary->meshCount > 0U && summary->hasSkin;
        info.hasSkeleton = summary->boneCount > 0U;
        info.animationOnly = summary->IsAnimationOnly();
        info.animationCount = summary->animationCount;
        if (info.animationOnly) {
            char length[32] = {};
            std::snprintf(length, sizeof(length), "%.2f s", summary->longestAnimationSeconds);
            info.summary = std::to_string(summary->boneCount) + (summary->boneCount == 1U ? " bone, " : " bones, ") +
                           std::to_string(summary->animationCount) +
                           (summary->animationCount == 1U ? " animation, " : " animations, ") + length;
        }
        if (!timeError) {
            std::lock_guard<std::mutex> lock(s_modelInfoCacheMutex);
            s_modelInfoCache[cacheKey] = CachedModelInfo{writeTime, info};
        }
        return info;
    } else {
        return info; // OBJ has no skeleton.
    }
    const std::optional<Asset::GltfMetadata> metadata = Asset::ParseGltfMetadata(json);
    info.rigged = metadata.has_value() && metadata->meshCount > 0U && metadata->skinCount > 0U;
    info.hasSkeleton = metadata.has_value() && metadata->skinCount > 0U; // A glTF skeleton is read from its skin.
    if (!timeError) {
        std::lock_guard<std::mutex> lock(s_modelInfoCacheMutex);
        s_modelInfoCache[cacheKey] = CachedModelInfo{writeTime, info};
    }
    return info;
}

} // namespace

const EditorModelSourceInfo* Editor::FindModelSourceInfo(
    const std::filesystem::path& relativeSource) const {
    const auto found = m_modelSources.find(relativeSource.generic_string());
    return found != m_modelSources.end() ? &found->second : nullptr;
}

std::filesystem::path Editor::FindAnimationClipSource(const std::filesystem::path& relativeClip) const {
    const std::string folder = relativeClip.parent_path().generic_string();
    const std::string clipStem = relativeClip.stem().string();
    std::filesystem::path found;
    std::size_t foundStemSize = 0U;
    for (const auto& [key, info] : m_modelSources) {
        if (!info.animationOnly) {
            continue;
        }
        const std::filesystem::path source(key);
        const std::string stem = source.stem().string();
        // The longest stem wins: "Hero_Run.aeanim" is Hero_Run.fbx's own clip before a take of Hero.fbx.
        if (stem.size() > foundStemSize && source.parent_path().generic_string() == folder &&
            (clipStem == stem || clipStem.starts_with(stem + "_"))) {
            found = source;
            foundStemSize = stem.size();
        }
    }
    return found;
}

const std::string* Editor::FindModelImportFailure(const std::filesystem::path& relativeSource) const {
    const auto found = m_modelImportFailures.find(relativeSource.generic_string());
    return found != m_modelImportFailures.end() ? &found->second : nullptr;
}

bool Editor::IsRiggedModelSource(const std::filesystem::path& relativeSource) const {
    const EditorModelSourceInfo* const info = FindModelSourceInfo(relativeSource);
    return info != nullptr && info->rigged;
}

namespace {

[[nodiscard]] bool IsGenericTakeName(const std::string_view name) noexcept {
    std::string clean;
    clean.reserve(name.size());
    for (const char c : name) {
        if (c != ' ' && c != '_' && c != '-' && c != '|' && c != ':') {
            clean.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return clean == "take001" || clean == "take1" || clean == "take" ||
           clean == "defaulttake" || clean == "baseanimation" || clean == "scene" ||
           clean == "mixamocom" || clean == "armature" || clean == "unnamed";
}

} // namespace

namespace {
/// A loose take an earlier import reduced (its original is in the project's animation backup):
/// it is written again from its source, every frame as the source has it.
[[nodiscard]] bool WasReducedEarlier(const std::filesystem::path& contentRoot, const std::filesystem::path& clip) {
    static std::mutex s_reducedMutex;
    static std::unordered_map<std::string, std::unordered_set<std::string>> s_reduced;
    const std::filesystem::path backupRoot = contentRoot.parent_path() / ".aecache" / "animation-backup";
    const std::string backupKey = backupRoot.generic_string();
    std::error_code error;
    const std::filesystem::path relative = std::filesystem::relative(clip, contentRoot, error);
    if (error) {
        return false;
    }
    const std::string relKey = relative.generic_string();
    {
        std::lock_guard<std::mutex> lock(s_reducedMutex);
        if (const auto found = s_reduced.find(backupKey); found != s_reduced.end()) {
            return found->second.contains(relKey);
        }
    }
    std::unordered_set<std::string> entries;
    std::error_code walkError;
    for (std::filesystem::recursive_directory_iterator walk(backupRoot, walkError), end; !walkError && walk != end;
         walk.increment(walkError)) {
        if (walk->is_regular_file(walkError) && walk->path().extension() == ".aeanim") {
            const std::filesystem::path rel = std::filesystem::relative(walk->path(), backupRoot, walkError);
            if (!walkError && rel.begin() != rel.end()) {
                // <stamp>/<path in Content>: the part after the stamp folder.
                std::filesystem::path inContent;
                for (auto part = std::next(rel.begin()); part != rel.end(); ++part) {
                    inContent /= *part;
                }
                entries.insert(inContent.generic_string());
            }
            walkError.clear();
        }
    }
    std::lock_guard<std::mutex> lock(s_reducedMutex);
    const auto it = s_reduced.try_emplace(backupKey, std::move(entries)).first;
    return it->second.contains(relKey);
}

struct ExtractedModelAnimations final {
    std::filesystem::path absoluteSource;
    std::filesystem::path contentRoot;
    std::filesystem::path importedModel;
    bool keepInModel = false;
    std::vector<std::string> embeddedTakes;
    std::vector<std::filesystem::path> writtenLooseFiles;
};

/// Pure filesystem & FBX extraction step: safe to run on a background worker
/// (never touches Editor state or IAssetDatabase). Serialize it across the legacy import worker and
/// shared editor-loading requests so two paths cannot write the same take files concurrently.
[[nodiscard]] ExtractedModelAnimations ExtractModelAnimationsOffThread(
    const std::filesystem::path& absoluteSource, const std::filesystem::path& contentRoot,
    const std::filesystem::path& importedModel, const bool keepInModel, const bool retargetedCurrent) {
    static std::mutex s_animationExtractionMutex;
    const std::lock_guard extractionLock(s_animationExtractionMutex);
    ExtractedModelAnimations result;
    result.absoluteSource = absoluteSource;
    result.contentRoot = contentRoot;
    result.importedModel = importedModel;
    result.keepInModel = keepInModel;

    std::error_code error;
    const std::filesystem::file_time_type sourceTime = std::filesystem::last_write_time(absoluteSource, error);
    if (error) {
        return result;
    }
    struct CachedAnimationImport {
        std::filesystem::file_time_type sourceTime{};
        std::vector<std::filesystem::path> files;
    };
    static std::mutex s_importedAnimCacheMutex;
    static std::unordered_map<std::string, CachedAnimationImport> s_importedAnimCache;
    const std::string cacheKey = absoluteSource.generic_string();

    // The version of the import is part of the stamp: takes kept by an earlier import (when they
    // were reduced as they came in) are taken again from the source, every frame as it has them.
    constexpr std::uint64_t kTakesImportVersion = 0x7A00000000000000ULL;
    const auto stamp = static_cast<std::uint64_t>(sourceTime.time_since_epoch().count()) ^ kTakesImportVersion;
    if (keepInModel) {
        std::error_code modelError;
        if (!std::filesystem::is_regular_file(importedModel, modelError)) {
            return result; // after its mesh is imported (the next refresh)
        }
        if (Asset::ReadModelAnimationStamp(importedModel) == stamp) {
            return result; // its takes came from this version of the source already
        }
        // Never overwrite embedded takes on a retargeted model whose source has not changed.
        if (retargetedCurrent && !Asset::ListModelAnimations(importedModel).empty()) {
            return result;
        }
    }
    {
        std::optional<std::vector<std::filesystem::path>> cachedFiles;
        {
            std::lock_guard<std::mutex> lock(s_importedAnimCacheMutex);
            if (const auto cacheIt = s_importedAnimCache.find(cacheKey);
                cacheIt != s_importedAnimCache.end() && cacheIt->second.sourceTime == sourceTime) {
                cachedFiles = cacheIt->second.files;
            }
        }
        if (cachedFiles.has_value()) {
            bool allPresent = true;
            for (const std::filesystem::path& expectedFile : *cachedFiles) {
                std::error_code existsErr;
                if (!std::filesystem::is_regular_file(expectedFile, existsErr)) {
                    allPresent = false;
                    break;
                }
            }
            if (allPresent) {
                return result;
            }
        }
    }
    const std::string stem = absoluteSource.stem().string();
    const std::string prefix = stem + "_";
    const std::filesystem::path primaryDestination =
        absoluteSource.parent_path() / (stem + ".aeanim");
    const std::filesystem::file_time_type existingPrimary = std::filesystem::last_write_time(primaryDestination, error);
    if (!keepInModel && !error && existingPrimary >= sourceTime) {
        return result; // fast-path: primary clip already imported since FBX last changed
    }
    error.clear();
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(absoluteSource.parent_path(), error)) {
        if (keepInModel) {
            break;
        }
        if (!entry.is_regular_file() || entry.path().extension() != ".aeanim") {
            continue;
        }
        const std::string entryStem = entry.path().stem().string();
        if (entryStem == stem || entryStem.starts_with(prefix)) {
            std::error_code entryErr;
            const auto entryTime = std::filesystem::last_write_time(entry.path(), entryErr);
            if (!entryErr && entryTime >= sourceTime) {
                return result; // fast-path: multi-take clip already imported since FBX last changed
            }
        }
    }
    error.clear();
    std::ifstream file(absoluteSource, std::ios::binary);
    const std::uintmax_t size = std::filesystem::file_size(absoluteSource, error);
    if (!file || error || size > Asset::kMaximumFbxMeshSourceBytes) {
        return result;
    }
    std::vector<char> bytes(static_cast<std::size_t>(size));
    if (size > 0U && !file.read(bytes.data(), static_cast<std::streamsize>(size))) {
        return result;
    }
    const std::vector<Asset::AnimationClipAsset> rawTakes =
        Asset::ReadFbxAnimations(std::as_bytes(std::span<const char>(bytes)), Asset::kMaximumAnimationAssetBones);

    // Suppress generic exporter takes (e.g. "Take 001") if named takes exist in the FBX.
    // If only generic takes exist ("Take 001" + "mixamo.com"), keep only one, the first that moves,
    // to avoid duplicate files.
    std::vector<Asset::AnimationClipAsset> takes;
    bool hasNonGeneric = false;
    for (const auto& take : rawTakes) {
        const std::size_t bar = take.clipId.find_last_of('|');
        const std::string id = bar == std::string::npos ? take.clipId : take.clipId.substr(bar + 1U);
        if (!IsGenericTakeName(id)) {
            hasNonGeneric = true;
            break;
        }
    }
    for (const auto& take : rawTakes) {
        const std::size_t bar = take.clipId.find_last_of('|');
        const std::string id = bar == std::string::npos ? take.clipId : take.clipId.substr(bar + 1U);
        if (hasNonGeneric && !IsGenericTakeName(id)) {
            takes.push_back(take); // generic "Take 001" beside named takes is redundant
        }
    }
    if (takes.empty() && !rawTakes.empty()) {
        const auto moving = std::ranges::find_if(rawTakes, [](const Asset::AnimationClipAsset& take) {
            return take.durationSeconds > 0.0 &&
                   (!take.samples.empty() ||
                    std::ranges::any_of(take.bones, [](const Asset::AnimationAssetBoneTrack& bone) {
                        return !bone.samples.empty();
                    }));
        });
        takes.push_back(moving != rawTakes.end() ? *moving : rawTakes.front());
    }

    if (keepInModel) {
        std::vector<Asset::AnimationClipAsset> kept;
        std::vector<std::string> names;
        for (Asset::AnimationClipAsset clip : takes) {
            const std::size_t bar = clip.clipId.find_last_of('|');
            std::string take = bar == std::string::npos ? clip.clipId : clip.clipId.substr(bar + 1U);
            if (takes.size() == 1U || IsGenericTakeName(take)) {
                take = stem;
            }
            for (char& character : take) {
                const bool keep = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                                  (character >= '0' && character <= '9') || character == '-' || character == '_' || character == ' ';
                character = keep ? character : '_';
            }
            if (std::ranges::find(names, take) != names.end()) {
                continue;
            }
            clip.clipId = take;
            names.push_back(take);
            kept.push_back(std::move(clip));
        }
        if (!Asset::SaveModelAnimations(importedModel, kept, stamp)) {
            AE_WARNING("Editor: could not keep the animations of {} in its model", absoluteSource.string());
            return result;
        }
        result.embeddedTakes = std::move(names);
        return result;
    }

    // Clean up any stale duplicate take001 files that might have been created previously
    {
        const std::filesystem::path p1 = absoluteSource.parent_path() / "take001.aeanim";
        const std::filesystem::path p2 = absoluteSource.parent_path() / "Take 001.aeanim";
        const std::filesystem::path p3 = absoluteSource.parent_path() / (absoluteSource.stem().string() + "_Take 001.aeanim");
        const std::filesystem::path p4 = absoluteSource.parent_path() / (absoluteSource.stem().string() + "_take001.aeanim");
        for (const auto& stale : {p1, p2, p3, p4}) {
            std::error_code rmErr;
            if (std::filesystem::exists(stale, rmErr)) {
                std::filesystem::remove(stale, rmErr);
            }
        }
    }

    // The animation is named after its file, everywhere: one take is "<FBX>.aeanim"; several are
    // "<FBX>_<take>.aeanim", the take without its "Armature|"-style prefix. The DCC tool's own take
    // label ("Take 001", an exporter's name) is suppressed or mapped to <FBX>.aeanim.
    const auto clipPath = [&absoluteSource, &takes](const std::string& clipId) {
        if (takes.size() == 1U) {
            return absoluteSource.parent_path() / (absoluteSource.stem().string() + ".aeanim");
        }
        const std::size_t bar = clipId.find_last_of('|');
        const std::string take = bar == std::string::npos ? clipId : clipId.substr(bar + 1U);
        if (IsGenericTakeName(take)) {
            return absoluteSource.parent_path() / (absoluteSource.stem().string() + ".aeanim");
        }
        std::string safe;
        for (const char character : take) {
            const bool keep = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                              (character >= '0' && character <= '9') || character == '-' || character == '_' ||
                              character == ' ';
            safe.push_back(keep ? character : '_');
        }
        return absoluteSource.parent_path() / (absoluteSource.stem().string() + "_" + safe + ".aeanim");
    };
    std::vector<std::filesystem::path> allDestinations;
    for (Asset::AnimationClipAsset clip : takes) {
        const std::filesystem::path destination = clipPath(clip.clipId);
        clip.clipId = destination.stem().string();
        const std::filesystem::file_time_type existing = std::filesystem::last_write_time(destination, error);
        if (!error && existing >= sourceTime && !WasReducedEarlier(contentRoot, destination)) {
            allDestinations.push_back(destination);
            continue; // imported since the FBX last changed
        }
        error.clear();
        if (Asset::SaveAnimationClipAsset(clip, destination)) {
            result.writtenLooseFiles.push_back(destination);
            allDestinations.push_back(destination);
        } else {
            AE_WARNING("Editor: could not write animation {}", destination.string());
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_importedAnimCacheMutex);
        s_importedAnimCache[cacheKey] = CachedAnimationImport{sourceTime, std::move(allDestinations)};
    }
    return result;
}

[[nodiscard]] std::vector<std::filesystem::path> RegisterExtractedModelAnimations(
    Asset::IAssetDatabase& database, const std::filesystem::path& absoluteSource,
    const std::filesystem::path& contentRoot, const std::filesystem::path& importedModel, const bool keepInModel,
    const std::vector<std::string>& embeddedTakes, const std::vector<std::filesystem::path>& writtenLooseFiles,
    const bool saveDatabase) {
    std::vector<std::filesystem::path> written;
    if (keepInModel) {
        if (embeddedTakes.empty()) {
            return written;
        }
        const std::string stem = absoluteSource.stem().string();
        const std::filesystem::path backup = contentRoot.parent_path() / ".aecache" / "animation-backup" / "moved-into-models";
        for (const std::string& take : embeddedTakes) {
            const std::filesystem::path embedded = Asset::MakeEmbeddedClipPath(importedModel, take);
            const std::filesystem::path loose =
                absoluteSource.parent_path() / ((take == stem ? stem : stem + "_" + take) + ".aeanim");
            std::error_code looseError;
            if (std::filesystem::is_regular_file(loose, looseError)) {
                const Asset::AssetGuid guid = database.Register(loose);
                static_cast<void>(database.Relocate(guid, embedded));
                std::filesystem::create_directories(backup, looseError);
                std::filesystem::rename(loose, backup / loose.filename(), looseError);
                if (looseError) {
                    looseError.clear();
                    std::filesystem::copy_file(loose, backup / loose.filename(),
                                               std::filesystem::copy_options::overwrite_existing, looseError);
                    std::filesystem::remove(loose, looseError);
                }
            } else {
                static_cast<void>(database.Register(embedded));
            }
            written.push_back(embedded);
        }
        if (saveDatabase) {
            static_cast<void>(database.Save());
        }
        return written;
    }
    for (const std::filesystem::path& loosePath : writtenLooseFiles) {
        static_cast<void>(database.Register(loosePath));
        written.push_back(loosePath);
    }
    if (saveDatabase && !written.empty()) {
        static_cast<void>(database.Save());
    }
    return written;
}

} // namespace

std::vector<std::filesystem::path> Editor::ImportModelAnimations(const std::filesystem::path& absoluteSource) {
    const Asset::ProjectFileSnapshot projectSnapshot = m_services->GetProjectFileIndex().GetSnapshot();
    std::error_code error;
    std::filesystem::path relativeSource = std::filesystem::relative(absoluteSource, projectSnapshot.contentRoot, error);
    if (error) {
        relativeSource.clear();
    }
    const bool keepInModel = !relativeSource.empty() && !ReadModelSourceInfoForSource(relativeSource).animationOnly;
    const std::filesystem::path importedModel = keepInModel ? GetImportedModelPath(relativeSource) : std::filesystem::path{};
    const bool retargetedCurrent = keepInModel && IsRetargetedModelCurrent(relativeSource);
    const ExtractedModelAnimations extracted = ExtractModelAnimationsOffThread(
        absoluteSource, projectSnapshot.contentRoot, importedModel, keepInModel, retargetedCurrent);
    return RegisterExtractedModelAnimations(m_services->GetAssetDatabase(), extracted.absoluteSource,
                                               extracted.contentRoot, extracted.importedModel, extracted.keepInModel,
                                               extracted.embeddedTakes, extracted.writtenLooseFiles, true);
}

EditorLoadRequestId Editor::RequestImportModelAnimations(
    const std::filesystem::path& absoluteSource, const EditorLoadSessionId session,
    std::function<void(const EditorLoadResult&, std::vector<std::filesystem::path>)> completion) {
    if (session == 0U || absoluteSource.empty()) {
        return 0U;
    }

    const Asset::ProjectFileSnapshot projectSnapshot = m_services->GetProjectFileIndex().GetSnapshot();
    std::error_code relativeError;
    std::filesystem::path relativeSource =
        std::filesystem::relative(absoluteSource, projectSnapshot.contentRoot, relativeError);
    if (relativeError) {
        relativeSource.clear();
    }
    const std::filesystem::path importedModel =
        relativeSource.empty() ? std::filesystem::path{} : GetImportedModelPath(relativeSource);
    const bool retargetedCurrent = !relativeSource.empty() && IsRetargetedModelCurrent(relativeSource);

    struct ImportPayload final {
        ExtractedModelAnimations extracted;
        EditorModelSourceInfo sourceInfo;
    };
    const auto payload = std::make_shared<ImportPayload>();
    return m_loadingManager->Submit(
        session, 35,
        [payload, absoluteSource, relativeSource, contentRoot = projectSnapshot.contentRoot, importedModel,
         retargetedCurrent](const EditorLoadCancellation& cancellation,
                            const EditorLoadProgressReporter& reporter) {
            if (cancellation.IsCancellationRequested()) {
                return;
            }
            reporter.Report(EditorLoadStage::Reading, 0.1F, "Reading animation source metadata");
            payload->sourceInfo = ReadModelSourceInfo(absoluteSource);
            if (cancellation.IsCancellationRequested()) {
                return;
            }
            const bool keepInModel = !relativeSource.empty() && !payload->sourceInfo.animationOnly;
            payload->extracted = ExtractModelAnimationsOffThread(
                absoluteSource, contentRoot, keepInModel ? importedModel : std::filesystem::path{},
                keepInModel, retargetedCurrent);
            if (cancellation.IsCancellationRequested()) {
                return;
            }
            reporter.Report(EditorLoadStage::Finalizing, 0.95F, "Preparing imported animation assets");
        },
        [this, payload, relativeSource, completion = std::move(completion)](const EditorLoadResult& result) mutable {
            std::vector<std::filesystem::path> imported;
            if (result.succeeded) {
                if (!relativeSource.empty()) {
                    m_modelSources.insert_or_assign(relativeSource.generic_string(), payload->sourceInfo);
                }
                const ExtractedModelAnimations& extracted = payload->extracted;
                imported = RegisterExtractedModelAnimations(
                    m_services->GetAssetDatabase(), extracted.absoluteSource, extracted.contentRoot,
                    extracted.importedModel, extracted.keepInModel, extracted.embeddedTakes,
                    extracted.writtenLooseFiles, true);
            }
            if (completion) {
                completion(result, std::move(imported));
            }
        });
}

EditorModelSourceInfo Editor::ReadModelSourceInfoForSource(const std::filesystem::path& relativeSource) {
    const std::string key = relativeSource.generic_string();
    if (const auto found = m_modelSources.find(key); found != m_modelSources.end()) {
        return found->second;
    }
    const Asset::ProjectFileSnapshot project = m_services->GetProjectFileIndex().GetSnapshot();
    EditorModelSourceInfo info = ReadModelSourceInfo(project.contentRoot / relativeSource);
    m_modelSources.emplace(key, info);
    return info;
}

namespace {

[[nodiscard]] std::filesystem::path RetargetMarkerOf(const std::filesystem::path& importedModel) {
    std::filesystem::path marker = importedModel;
    marker += ".retargeted";
    return marker;
}

[[nodiscard]] std::string SourceStamp(const std::filesystem::path& source) {
    std::error_code error;
    const std::filesystem::file_time_type time = std::filesystem::last_write_time(source, error);
    return error ? std::string{} : std::to_string(static_cast<long long>(time.time_since_epoch().count()));
}

} // namespace

bool Editor::IsRetargetedModelCurrent(const std::filesystem::path& relativeSource) const {
    if (!IsModelSourcePath(relativeSource)) {
        return false;
    }
    const std::filesystem::path imported = GetImportedModelPath(relativeSource);
    std::error_code error;
    if (imported.empty() || !std::filesystem::is_regular_file(imported, error)) {
        return false;
    }
    std::ifstream in(RetargetMarkerOf(imported));
    std::string stamp;
    if (!in || !std::getline(in, stamp)) {
        return false;
    }
    const std::string current = SourceStamp(m_services->GetProjectFileIndex().GetSnapshot().contentRoot / relativeSource);
    return !current.empty() && stamp == current;
}

void Editor::MarkRetargetedModel(const std::filesystem::path& relativeSource, const bool retargeted) {
    if (!IsModelSourcePath(relativeSource)) {
        return;
    }
    const std::filesystem::path marker = RetargetMarkerOf(GetImportedModelPath(relativeSource));
    std::error_code error;
    if (!retargeted) {
        std::filesystem::remove(marker, error);
        return;
    }
    std::ofstream out(marker, std::ios::trunc);
    out << SourceStamp(m_services->GetProjectFileIndex().GetSnapshot().contentRoot / relativeSource) << "\n";
}

namespace {

constexpr std::chrono::milliseconds kBatchItemBreathingYield{15};
constexpr std::chrono::milliseconds kExternalWriteStabilityDelay{300};
constexpr double kExternalWatchIdleIntervalSeconds = 2.0;
constexpr double kExternalWatchStabilizingIntervalSeconds = 0.35;
constexpr std::size_t kExternalCopyRefreshStride = 10U;

void HashCombine64(std::uint64_t& seed, const std::uint64_t value) noexcept {
    seed ^= value + 0x9E3779B97F4A7C15ULL + (seed << 6U) + (seed >> 2U);
}

void HashString64(std::uint64_t& seed, const std::string_view text) noexcept {
    std::uint64_t h = 1469598103934665603ULL;
    for (const unsigned char ch : text) {
        h = (h ^ ch) * 1099511628211ULL;
    }
    HashCombine64(seed, h);
}

[[nodiscard]] bool CopyFileAtomically(const std::filesystem::path& source,
                                         const std::filesystem::path& destination) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec)) {
        return false;
    }
    if (destination.has_parent_path()) {
        std::filesystem::create_directories(destination.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
    std::filesystem::path tempDestination = destination;
    tempDestination += ".aecopy-tmp";
    std::filesystem::remove(tempDestination, ec);
    ec.clear();
    std::filesystem::copy_file(source, tempDestination, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        std::error_code rmErr;
        std::filesystem::remove(tempDestination, rmErr);
        return false;
    }
    std::filesystem::rename(tempDestination, destination, ec);
    if (ec) {
        // Fallback when target cannot be replaced atomically (e.g. Windows replace semantics).
        ec.clear();
        std::filesystem::remove(destination, ec);
        ec.clear();
        std::filesystem::rename(tempDestination, destination, ec);
        if (ec) {
            ec.clear();
            std::filesystem::copy_file(tempDestination, destination, std::filesystem::copy_options::overwrite_existing, ec);
            std::error_code rmErr;
            std::filesystem::remove(tempDestination, rmErr);
            return !ec;
        }
    }
    return true;
}

} // namespace

Asset::IAssetImportQueue& Editor::ActiveModelImportQueue() const noexcept {
    if (m_bgModelImportQueue != nullptr) {
        return *m_bgModelImportQueue;
    }
    return m_services->GetAssetImportQueue();
}

void Editor::EnsureBackgroundModelImportWorker() {
    if (m_bgImportWorker.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        m_bgImportStop = false;
        m_bgImportCancel = false;
        m_bgImportHasPending = false;
    }
    m_bgImportWorker = std::thread([this]() {
        for (;;) {
            BgCopyTask copyTask;
            bool hasCopy = false;
            BgModelProbeTask probeTask;
            bool hasProbe = false;
            BgModelConvertTask modelTask;
            bool hasModel = false;
            BgAnimExtractTask animTask;
            bool hasAnim = false;
            bool cleanupCopyDirs = false;
            std::vector<std::filesystem::path> dirsToClean;

            {
                std::unique_lock<std::mutex> lock(m_bgImportMutex);
                m_bgImportCv.wait(lock, [this]() {
                    return m_bgImportStop || m_bgImportCancel || !m_bgCopyQueue.empty() || !m_bgProbeQueue.empty() ||
                           !m_bgModelConvertQueue.empty() || !m_bgAnimQueue.empty();
                });
                if (m_bgImportStop) {
                    return;
                }
                if (m_bgImportCancel) {
                    m_bgCopyQueue.clear();
                    m_bgProbeQueue.clear();
                    m_bgProbeQueuedKeys.clear();
                    m_bgModelConvertQueue.clear();
                    m_bgModelConvertInFlightKeys.clear();
                    m_bgAnimQueue.clear();
                    m_bgAnimQueuedKeys.clear();
                    dirsToClean.swap(m_bgCopyCleanupDirs);
                    cleanupCopyDirs = !dirsToClean.empty();
                    m_bgImportCancel = false;
                    m_bgImportPhase = BackgroundImportPhase::Idle;
                    m_bgImportCurrentItem.clear();
                } else if (!m_bgCopyQueue.empty()) {
                    copyTask = std::move(m_bgCopyQueue.front());
                    m_bgCopyQueue.pop_front();
                    hasCopy = true;
                    m_bgImportPhase = BackgroundImportPhase::Copying;
                    m_bgImportCurrentItem = copyTask.destination.filename().string();
                    if (m_bgCopyQueue.empty() && !m_bgCopyCleanupDirs.empty()) {
                        dirsToClean.swap(m_bgCopyCleanupDirs);
                        cleanupCopyDirs = true;
                    }
                } else if (!m_bgProbeQueue.empty()) {
                    probeTask = std::move(m_bgProbeQueue.front());
                    m_bgProbeQueue.pop_front();
                    hasProbe = true;
                    m_bgImportPhase = BackgroundImportPhase::Probing;
                    m_bgImportCurrentItem = probeTask.source.filename().string();
                } else if (!m_bgModelConvertQueue.empty()) {
                    modelTask = std::move(m_bgModelConvertQueue.front());
                    m_bgModelConvertQueue.pop_front();
                    hasModel = true;
                    m_bgImportPhase = BackgroundImportPhase::ImportingModel;
                    m_bgImportCurrentItem = modelTask.request.sourcePath.filename().string();
                } else if (!m_bgAnimQueue.empty()) {
                    animTask = std::move(m_bgAnimQueue.front());
                    m_bgAnimQueue.pop_front();
                    hasAnim = true;
                    m_bgImportPhase = BackgroundImportPhase::ExtractingAnimations;
                    m_bgImportCurrentItem = animTask.absoluteSource.filename().string();
                }
            }

            const auto trimHeapAfterHeavyImport = []() noexcept {
#if defined(__ANDROID__) && defined(M_PURGE)
                static_cast<void>(mallopt(M_PURGE, 0));
#elif defined(__GLIBC__)
                static_cast<void>(malloc_trim(0));
#endif
            };
            if (hasCopy) {
                bool copied = false;
                try {
                    copied = CopyFileAtomically(copyTask.source, copyTask.destination);
                } catch (const std::exception& e) {
                    AE_WARNING("Editor: background asset copy failed: {}", e.what());
                } catch (...) {
                    AE_WARNING("Editor: background asset copy failed with an unknown exception");
                }
                std::lock_guard<std::mutex> lock(m_bgImportMutex);
                if (copied) {
                    m_bgCompletedCopies.push_back(copyTask.destination);
                }
                ++m_bgCopyBatchDone;
            } else if (hasProbe) {
                EditorModelSourceInfo info;
                try {
                    info = ReadModelSourceInfo(probeTask.source);
                } catch (const std::exception& e) {
                    AE_WARNING("Editor: background model probe failed for {}: {}", probeTask.key, e.what());
                } catch (...) {
                    AE_WARNING("Editor: background model probe failed for {} with an unknown exception", probeTask.key);
                }
                std::lock_guard<std::mutex> lock(m_bgImportMutex);
                m_bgProbeQueuedKeys.erase(probeTask.key);
                m_bgCompletedProbes.push_back(BgModelProbeResult{
                    std::move(probeTask.key), std::move(probeTask.source), std::move(probeTask.stamp), probeTask.size,
                    std::move(info)});
                ++m_bgProbeBatchDone;
            } else if (hasModel) {
                BgModelConvertResult outcome;
                outcome.key = modelTask.key;
                try {
                    // Use stable level services (never swapped by EntityDocumentScope) with an O(1) single-job queue.
                    Core::EngineServices* const svc = m_levelServices != nullptr ? m_levelServices : m_services;
                    Asset::AssetImportQueue singleJobQueue(svc->GetAssetImporter(),
                                                           svc->GetAssetDatabase(),
                                                           svc->GetDerivedArtifactCache());
                    if (const std::optional<Asset::AssetImportJobId> id =
                            singleJobQueue.Enqueue(std::move(modelTask.request));
                        id.has_value()) {
                        static_cast<void>(singleJobQueue.Tick());
                        const std::vector<Asset::AssetImportJob> jobs = singleJobQueue.GetJobs();
                        const auto found = std::find_if(jobs.begin(), jobs.end(), [id](const Asset::AssetImportJob& job) {
                            return job.id == *id;
                        });
                        if (found != jobs.end() && found->state == Asset::AssetImportJobState::Succeeded) {
                            outcome.succeeded = true;
                            outcome.cacheHit = found->cacheHit;
                        } else {
                            outcome.errorReason = "the importer reported no reason";
                            if (found != jobs.end()) {
                                for (const Asset::AssetImportDiagnostic& diagnostic : found->diagnostics) {
                                    if (diagnostic.severity == Asset::AssetImportDiagnosticSeverity::Error &&
                                        !diagnostic.message.empty()) {
                                        outcome.errorReason = diagnostic.message;
                                    }
                                }
                            }
                        }
                    } else {
                        outcome.errorReason = "unable to enqueue model import";
                    }
                } catch (const std::exception& e) {
                    outcome.succeeded = false;
                    outcome.errorReason = e.what();
                    AE_WARNING("Editor: background model import threw for {}: {}", outcome.key, e.what());
                } catch (...) {
                    outcome.succeeded = false;
                    outcome.errorReason = "unexpected exception during model import";
                    AE_WARNING("Editor: background model import threw an unknown exception for {}", outcome.key);
                }
                trimHeapAfterHeavyImport();
                std::lock_guard<std::mutex> lock(m_bgImportMutex);
                m_bgCompletedModels.push_back(std::move(outcome));
            } else if (hasAnim) {
                BgAnimExtractResult res;
                res.absoluteSource = animTask.absoluteSource;
                res.contentRoot = animTask.contentRoot;
                res.importedModel = animTask.importedModel;
                res.keepInModel = animTask.keepInModel;
                try {
                    ExtractedModelAnimations extracted = ExtractModelAnimationsOffThread(
                        animTask.absoluteSource, animTask.contentRoot, animTask.importedModel, animTask.keepInModel,
                        animTask.retargetedCurrent);
                    res.absoluteSource = std::move(extracted.absoluteSource);
                    res.contentRoot = std::move(extracted.contentRoot);
                    res.importedModel = std::move(extracted.importedModel);
                    res.keepInModel = extracted.keepInModel;
                    res.embeddedTakes = std::move(extracted.embeddedTakes);
                    res.writtenLooseFiles = std::move(extracted.writtenLooseFiles);
                } catch (const std::exception& e) {
                    AE_WARNING("Editor: background animation extraction threw for {}: {}",
                                animTask.absoluteSource.filename().string(), e.what());
                } catch (...) {
                    AE_WARNING("Editor: background animation extraction threw an unknown exception for {}",
                                animTask.absoluteSource.filename().string());
                }
                trimHeapAfterHeavyImport();
                std::lock_guard<std::mutex> lock(m_bgImportMutex);
                m_bgAnimQueuedKeys.erase(animTask.absoluteSource.generic_string());
                m_bgCompletedAnims.push_back(std::move(res));
                ++m_bgAnimBatchDone;
            }

            if (cleanupCopyDirs) {
                for (const std::filesystem::path& dir : dirsToClean) {
                    std::error_code rmErr;
                    std::filesystem::remove_all(dir, rmErr);
                }
            }

            // Gentle per-item pacing between items in a multi-item batch so low-end CPUs and
            // Snapdragon 665 Android devices stay responsive and cool without thermal/RAM spikes.
            std::unique_lock<std::mutex> lock(m_bgImportMutex);
            const bool morePending = !m_bgCopyQueue.empty() || !m_bgProbeQueue.empty() ||
                                     !m_bgModelConvertQueue.empty() || !m_bgAnimQueue.empty();
            if (!morePending) {
                m_bgImportPhase = BackgroundImportPhase::Idle;
                m_bgImportCurrentItem.clear();
            } else if (!m_bgImportStop && !m_bgImportCancel && !m_bgImportHasPending) {
                m_bgImportCv.wait_for(lock, kBatchItemBreathingYield,
                                      [this]() { return m_bgImportStop || m_bgImportCancel; });
            }
        }
    });
}

void Editor::StopBackgroundModelImportWorker() {
    if (m_externalScanCancel != nullptr) {
        m_externalScanCancel->store(true, std::memory_order_relaxed);
    }
    if (m_externalScanFuture.valid()) {
        static_cast<void>(m_externalScanFuture.get());
    }
    if (m_bgImportWorker.joinable()) {
        {
            std::lock_guard<std::mutex> lock(m_bgImportMutex);
            m_bgImportStop = true;
        }
        m_bgImportCv.notify_all();
        m_bgImportWorker.join();
    }
    m_bgModelImportQueue.reset();
}

void Editor::CancelBackgroundImports() {
    bool cancelledAny = false;
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        const bool hasQueued = !m_bgCopyQueue.empty() || !m_bgProbeQueue.empty() || !m_bgModelConvertQueue.empty() ||
                               !m_bgAnimQueue.empty() || m_bgImportPhase != BackgroundImportPhase::Idle;
        if (hasQueued) {
            cancelledAny = true;
        }
        m_bgImportCancel = true;
        m_bgCopyQueue.clear();
        m_bgProbeQueue.clear();
        m_bgProbeQueuedKeys.clear();
        m_bgModelConvertQueue.clear();
        m_bgModelConvertInFlightKeys.clear();
        m_bgAnimQueue.clear();
        m_bgAnimQueuedKeys.clear();
        m_bgCopyBatchTotal = 0U;
        m_bgCopyBatchDone = 0U;
        m_bgProbeBatchTotal = 0U;
        m_bgProbeBatchDone = 0U;
        m_bgAnimBatchTotal = 0U;
        m_bgAnimBatchDone = 0U;
    }
    m_bgImportCv.notify_all();
    if (!m_pendingModelAnimations.empty() || !m_modelImportJobs.empty()) {
        cancelledAny = true;
    }
    m_pendingModelAnimations.clear();
    m_pendingModelAnimationKeys.clear();
    m_modelAnimationBatchTotal = 0U;
    m_modelAnimationBatchDone = 0U;
    m_modelImportJobs.clear();
    m_importBatchTotal = 0U;
    m_importBatchCompleted = 0U;
    if (cancelledAny) {
        m_contentStatusMessage = "Import cancelled.";
    }
}

void Editor::EnqueueBackgroundExternalCopies(
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> items,
    std::vector<std::filesystem::path> cleanupDirs) {
    if (items.empty()) {
        return;
    }
    EnsureBackgroundModelImportWorker();
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        m_bgImportCancel = false;
        m_bgCopyBatchTotal += items.size();
        for (auto& [src, dst] : items) {
            m_bgCopyQueue.push_back(BgCopyTask{std::move(src), std::move(dst)});
        }
        for (std::filesystem::path& dir : cleanupDirs) {
            m_bgCopyCleanupDirs.push_back(std::move(dir));
        }
        m_bgImportHasPending = m_startupLoading;
    }
    m_bgImportCv.notify_one();
}

void Editor::SeedObservedContentTree(const Asset::ProjectFileSnapshot& snapshot) {
    m_lastObservedContentTree.clear();
    m_lastObservedContentTree.reserve(snapshot.entries.size());
    std::uint64_t signature = 1469598103934665603ULL;
    for (const Asset::ProjectFileEntry& entry : snapshot.entries) {
        const std::string key = entry.relativePath.generic_string();
        ExternalFileStat stat;
        stat.isDirectory = (entry.kind == Asset::ProjectFileEntryKind::Directory);
        if (!stat.isDirectory) {
            const std::filesystem::path absolute = snapshot.contentRoot / entry.relativePath;
            std::error_code ec;
            const auto wt = std::filesystem::last_write_time(absolute, ec);
            if (!ec) {
                stat.mtimeTicks = static_cast<std::int64_t>(wt.time_since_epoch().count());
                stat.size = std::filesystem::file_size(absolute, ec);
            }
        }
        HashString64(signature, key);
        HashCombine64(signature, stat.isDirectory ? 1ULL : 0ULL);
        HashCombine64(signature, static_cast<std::uint64_t>(stat.size));
        HashCombine64(signature, static_cast<std::uint64_t>(stat.mtimeTicks));
        m_lastObservedContentTree.emplace(key, stat);
    }
    m_lastContentSnapshotSignature = signature;
    m_hasContentSnapshotSignature = true;
}

bool Editor::PollExternalContentChangesNow() {
    if (m_services == nullptr) {
        return false;
    }
    Asset::IProjectChangeWatcher& watcher = m_services->GetProjectChangeWatcher();
    const std::uint64_t seqBefore = watcher.GetSnapshot().latestSequence;
    static_cast<void>(watcher.PollNow(m_services->GetAssetDatabase(), m_services->GetDerivedArtifactCache()));
    const Asset::ProjectChangeSnapshot watcherSnap = watcher.GetSnapshot();

    bool treeChanged = watcherSnap.latestSequence > seqBefore || watcherSnap.rescanRequired || !m_projectFileSnapshotInitialized;
    if (!treeChanged) {
        const std::filesystem::path contentRoot = m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
        std::unordered_map<std::string, ExternalFileStat> currentTree;
        std::error_code ec;
        if (!contentRoot.empty() && std::filesystem::is_directory(contentRoot, ec)) {
            for (std::filesystem::recursive_directory_iterator it(
                     contentRoot, std::filesystem::directory_options::skip_permission_denied, ec),
                 end;
                 !ec && it != end; it.increment(ec)) {
                std::error_code stErr;
                const std::filesystem::file_status st = it->symlink_status(stErr);
                if (stErr || std::filesystem::is_symlink(st)) {
                    it.disable_recursion_pending();
                    continue;
                }
                const std::string fname = it->path().filename().string();
                if (fname.empty() || fname.front() == '.') {
                    if (std::filesystem::is_directory(st)) {
                        it.disable_recursion_pending();
                    }
                    continue;
                }
                if (std::filesystem::is_regular_file(st) && it->path().extension() == ".aecopy-tmp") {
                    continue;
                }
                const std::filesystem::path rel = std::filesystem::relative(it->path(), contentRoot, stErr);
                if (stErr || rel.empty()) {
                    continue;
                }
                ExternalFileStat stat;
                stat.isDirectory = std::filesystem::is_directory(st);
                if (!stat.isDirectory) {
                    const auto wt = std::filesystem::last_write_time(it->path(), stErr);
                    if (!stErr) {
                        stat.mtimeTicks = static_cast<std::int64_t>(wt.time_since_epoch().count());
                        stat.size = std::filesystem::file_size(it->path(), stErr);
                    }
                }
                currentTree.emplace(rel.generic_string(), stat);
            }
        }
        treeChanged = (currentTree != m_lastObservedContentTree);
    }

    if (treeChanged) {
        m_projectFileLastObservedChangeSequence = watcherSnap.latestSequence;
        RefreshProjectFileIndex();
        return true;
    }
    return false;
}

void Editor::TickExternalContentWatcher() {
    if (!m_prismUiRequested || m_services == nullptr || !m_projectFileSnapshotInitialized ||
        m_playModeState != EditorPlayModeState::Edit) {
        return;
    }

    const bool focused = IsAnyEditorWindowFocused();
    if (!m_wasAnyWindowFocused && focused) {
        m_externalWatchImmediateRequested = true;
    }
    m_wasAnyWindowFocused = focused;

    const auto now = std::chrono::steady_clock::now();

    if (m_externalScanFuture.valid() &&
        m_externalScanFuture.wait_for(std::chrono::seconds::zero()) == std::future_status::ready) {
        std::unordered_map<std::string, ExternalFileStat> scanned;
        try {
            scanned = m_externalScanFuture.get();
        } catch (const std::exception& e) {
            AE_WARNING("Editor: background content scan failed: {}", e.what());
            return;
        } catch (...) {
            AE_WARNING("Editor: background content scan failed with an unknown exception");
            return;
        }
        bool hasReadyDelta = false;

        // Detect deleted paths.
        for (const auto& entry : m_lastObservedContentTree) {
            if (scanned.find(entry.first) == scanned.end()) {
                hasReadyDelta = true;
                m_stabilizingExternalFiles.erase(entry.first);
            }
        }

        // Detect new or modified paths with 300 ms write-stability debounce for active writes.
        const auto fileNow = std::filesystem::file_time_type::clock::now();
        for (const auto& [key, newStat] : scanned) {
            const auto prevIt = m_lastObservedContentTree.find(key);
            const bool unchanged = (prevIt != m_lastObservedContentTree.end() && prevIt->second == newStat);
            if (unchanged) {
                m_stabilizingExternalFiles.erase(key);
                continue;
            }
            if (newStat.isDirectory) {
                hasReadyDelta = true;
                continue;
            }
            const auto stabIt = m_stabilizingExternalFiles.find(key);
            if (stabIt != m_stabilizingExternalFiles.end()) {
                if (stabIt->second.size != newStat.size || stabIt->second.mtimeTicks != newStat.mtimeTicks) {
                    stabIt->second.size = newStat.size;
                    stabIt->second.mtimeTicks = newStat.mtimeTicks;
                    stabIt->second.lastChangedAt = now;
                } else if (now - stabIt->second.lastChangedAt >= kExternalWriteStabilityDelay) {
                    m_stabilizingExternalFiles.erase(stabIt);
                    hasReadyDelta = true;
                }
            } else {
                const auto fileTime = std::filesystem::file_time_type(std::filesystem::file_time_type::duration(newStat.mtimeTicks));
                const bool recentlyWritten = (fileNow >= fileTime) &&
                                             ((fileNow - fileTime) < kExternalWriteStabilityDelay);
                if (recentlyWritten) {
                    m_stabilizingExternalFiles.emplace(key, StabilizingExternalFile{newStat.size, newStat.mtimeTicks, now});
                } else {
                    hasReadyDelta = true;
                }
            }
        }

        if (hasReadyDelta) {
            // Refresh index now; keep any still-writing files unacknowledged so they trigger once settled.
            RefreshProjectFileIndex();
            for (const auto& pending : m_stabilizingExternalFiles) {
                m_lastObservedContentTree.erase(pending.first);
            }
        }
    }

    if (!m_externalScanFuture.valid()) {
        const double interval = m_stabilizingExternalFiles.empty() ? kExternalWatchIdleIntervalSeconds
                                                                   : kExternalWatchStabilizingIntervalSeconds;
        const bool intervalElapsed = m_lastExternalWatchPoll == std::chrono::steady_clock::time_point{} ||
                                     std::chrono::duration<double>(now - m_lastExternalWatchPoll).count() >= interval;
        if (m_externalWatchImmediateRequested || intervalElapsed) {
            m_externalWatchImmediateRequested = false;
            m_lastExternalWatchPoll = now;
            const std::filesystem::path contentRoot = m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
            if (!contentRoot.empty()) {
                std::shared_ptr<std::atomic<bool>> cancelFlag = m_externalScanCancel;
                m_externalScanFuture = std::async(
                    std::launch::async,
                    [contentRoot, cancelFlag = std::move(cancelFlag)]() -> std::unordered_map<std::string, ExternalFileStat> {
                        std::unordered_map<std::string, ExternalFileStat> result;
                        std::error_code ec;
                        if (!std::filesystem::is_directory(contentRoot, ec)) {
                            return result;
                        }
                        for (std::filesystem::recursive_directory_iterator it(
                                 contentRoot, std::filesystem::directory_options::skip_permission_denied, ec),
                             end;
                             !ec && it != end; it.increment(ec)) {
                            if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_relaxed)) {
                                return {};
                            }
                            std::error_code stErr;
                            const std::filesystem::file_status st = it->symlink_status(stErr);
                            if (stErr || std::filesystem::is_symlink(st)) {
                                it.disable_recursion_pending();
                                continue;
                            }
                            const std::string fname = it->path().filename().string();
                            if (fname.empty() || fname.front() == '.') {
                                if (std::filesystem::is_directory(st)) {
                                    it.disable_recursion_pending();
                                }
                                continue;
                            }
                            if (std::filesystem::is_regular_file(st) && it->path().extension() == ".aecopy-tmp") {
                                continue;
                            }
                            const std::filesystem::path rel = std::filesystem::relative(it->path(), contentRoot, stErr);
                            if (stErr || rel.empty()) {
                                continue;
                            }
                            ExternalFileStat stat;
                            stat.isDirectory = std::filesystem::is_directory(st);
                            if (!stat.isDirectory) {
                                const auto wt = std::filesystem::last_write_time(it->path(), stErr);
                                if (!stErr) {
                                    stat.mtimeTicks = static_cast<std::int64_t>(wt.time_since_epoch().count());
                                    stat.size = std::filesystem::file_size(it->path(), stErr);
                                }
                            }
                            result.emplace(rel.generic_string(), stat);
                        }
                        return result;
                    });
            }
        }
    }
}

void Editor::EnqueueModelSourceIfReady(const std::string& key, const std::filesystem::path& source,
                                             const EditorModelSourceInfo& info,
                                             const std::uint32_t maxEmbeddedTextureResolution) {
    const auto stampIt = m_modelSourceStampCache.find(key);
    const bool animsAlreadyDone = (stampIt != m_modelSourceStampCache.end() && stampIt->second.animsImported);
    if (info.animationCount > 0U && !animsAlreadyDone) {
        QueueModelAnimationImport(source);
    }
    if (info.animationOnly) {
        return; // Motion with nothing to draw: there is no mesh to import.
    }
    const std::filesystem::path relativePath(key);
    const std::filesystem::path importedModelPath = GetImportedModelPath(relativePath);
    if (stampIt != m_modelSourceStampCache.end() && stampIt->second.modelImported) {
        std::error_code existsErr;
        if (std::filesystem::is_regular_file(importedModelPath, existsErr)) {
            return; // Already converted and registered for this exact source stamp in this session.
        }
    }
    // A character Retarget conformed keeps its conformed model until its source changes:
    // importing it again would put the source's own bones back under clips made for the engine's.
    if (IsRetargetedModelCurrent(relativePath)) {
        static_cast<void>(RegisterImportedModelArtifacts(importedModelPath));
        return;
    }

    Asset::AssetImportRequest request;
    request.sourcePath = source;
    request.destinationPath = importedModelPath;
    auto modelSettings = std::make_shared<Asset::ModelImportSettings>();
    modelSettings->maxEmbeddedTextureResolution = maxEmbeddedTextureResolution;
    request.settings = std::move(modelSettings);

    if (m_prismUiRequested) {
        EnsureBackgroundModelImportWorker();
        bool notifyWorker = false;
        {
            std::lock_guard<std::mutex> lock(m_bgImportMutex);
            if (m_bgModelConvertInFlightKeys.insert(key).second) {
                m_bgImportCancel = false;
                m_bgModelConvertQueue.push_back(BgModelConvertTask{key, std::move(request)});
                ++m_importBatchTotal;
                m_bgImportHasPending = m_startupLoading;
                notifyWorker = true;
            }
        }
        if (notifyWorker) {
            m_bgImportCv.notify_one();
        }
        return;
    }

    if (m_modelImportJobs.find(key) != m_modelImportJobs.end()) {
        return;
    }
    Asset::IAssetImportQueue& queue = ActiveModelImportQueue();
    if (const std::optional<Asset::AssetImportJobId> job = queue.Enqueue(std::move(request));
        job.has_value()) {
        m_modelImportJobs.emplace(key, *job);
    }
}

void Editor::QueueModelAutoImports(const Asset::ProjectFileSnapshot& snapshot) {
    // Keep headless/test sessions on the deterministic main-thread queue; run heavy FBX/model
    // probing, conversion, and animation extraction one-by-one on the serialized background worker
    // in interactive PRISM sessions to prevent UI/ANR stalls on 500+ file drops.
    if (m_prismUiRequested) {
        EnsureBackgroundModelImportWorker();
    }
    const Render::RendererProfileResolution profileRes = GetRendererProfileResolution();
    const std::uint32_t maxEmbeddedTextureResolution =
        (profileRes.effective == Platform::RendererProfile::Compatibility) ? 1024U : 2048U;

    std::unordered_set<std::string> presentKeys;
    bool notifyProbes = false;
    m_modelSources.clear();
    for (const Asset::ProjectFileEntry& entry : snapshot.entries) {
        if (entry.kind == Asset::ProjectFileEntryKind::Directory || !IsModelSourcePath(entry.relativePath)) {
            continue;
        }
        const std::string key = entry.relativePath.generic_string();
        presentKeys.insert(key);
        const std::filesystem::path source = snapshot.contentRoot / entry.relativePath;
        const std::string stamp = SourceStamp(source);
        std::error_code sizeError;
        const std::uintmax_t fileSize = std::filesystem::file_size(source, sizeError);

        const auto cached = m_modelSourceStampCache.find(key);
        if (cached != m_modelSourceStampCache.end() && !stamp.empty() && !sizeError &&
            cached->second.stamp == stamp && cached->second.size == fileSize) {
            const EditorModelSourceInfo& info = m_modelSources[key] = cached->second.info;
            EnqueueModelSourceIfReady(key, source, info, maxEmbeddedTextureResolution);
            continue;
        }

        if (m_prismUiRequested) {
            std::lock_guard<std::mutex> lock(m_bgImportMutex);
            if (m_bgProbeQueuedKeys.insert(key).second) {
                m_bgImportCancel = false;
                m_bgProbeQueue.push_back(BgModelProbeTask{key, source, stamp, sizeError ? 0U : fileSize});
                ++m_bgProbeBatchTotal;
                m_bgImportHasPending = m_startupLoading;
                notifyProbes = true;
            }
            continue;
        }

        EditorModelSourceInfo parsedInfo = ReadModelSourceInfo(source);
        if (!stamp.empty() && !sizeError) {
            m_modelSourceStampCache[key] = CachedModelSourceStamp{stamp, fileSize, parsedInfo};
        }
        const EditorModelSourceInfo& info = m_modelSources[key] = std::move(parsedInfo);
        EnqueueModelSourceIfReady(key, source, info, maxEmbeddedTextureResolution);
    }
    for (auto it = m_modelSourceStampCache.begin(); it != m_modelSourceStampCache.end();) {
        if (presentKeys.find(it->first) == presentKeys.end()) {
            it = m_modelSourceStampCache.erase(it);
        } else {
            ++it;
        }
    }
    if (notifyProbes) {
        m_bgImportCv.notify_one();
    }
}

Asset::AssetGuid Editor::RegisterImportedModelArtifacts(const std::filesystem::path& importedModel) {
    Asset::IAssetDatabase& database = m_services->GetAssetDatabase();
    std::error_code error;
    if (!std::filesystem::is_regular_file(importedModel, error)) {
        return Asset::kInvalidAssetGuid;
    }
    const Asset::AssetGuid meshGuid = database.Register(importedModel);
    const std::filesystem::path directory = importedModel.parent_path();
    std::filesystem::directory_iterator it(directory, error);
    if (error) {
        return meshGuid;
    }
    const std::filesystem::directory_iterator end{};
    while (it != end) {
        std::string extension = it->path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
        // Everything an import publishes beside the mesh it converted. Registering a GUID twice is
        // how the database answers an existing path, so this is idempotent by construction.
        if (extension == ".aemat" || extension == ".aematerial" || extension == ".aetex" ||
            extension == ".aeskel") {
            static_cast<void>(database.Register(it->path()));
        }
        it.increment(error);
        if (error) {
            return meshGuid;
        }
    }
    return meshGuid;
}

void Editor::QueueModelAnimationImport(const std::filesystem::path& absoluteSource) {
    if (!m_prismUiRequested) {
        static_cast<void>(ImportModelAnimations(absoluteSource));
        return;
    }
    EnsureBackgroundModelImportWorker();
    const Asset::ProjectFileSnapshot projectSnapshot = m_services->GetProjectFileIndex().GetSnapshot();
    std::error_code error;
    std::filesystem::path relativeSource = std::filesystem::relative(absoluteSource, projectSnapshot.contentRoot, error);
    if (error) {
        relativeSource.clear();
    }
    const EditorModelSourceInfo* const knownInfo =
        !relativeSource.empty() ? FindModelSourceInfo(relativeSource) : nullptr;
    const bool keepInModel = !relativeSource.empty() && knownInfo != nullptr && !knownInfo->animationOnly;
    const std::filesystem::path importedModel = keepInModel ? GetImportedModelPath(relativeSource) : std::filesystem::path{};
    const bool retargetedCurrent = keepInModel && IsRetargetedModelCurrent(relativeSource);

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        if (m_bgAnimQueuedKeys.insert(absoluteSource.generic_string()).second) {
            m_bgImportCancel = false;
            m_bgAnimQueue.push_back(BgAnimExtractTask{
                absoluteSource, projectSnapshot.contentRoot, importedModel, keepInModel, retargetedCurrent});
            ++m_bgAnimBatchTotal;
            m_bgImportHasPending = m_startupLoading;
            notify = true;
        }
    }
    if (notify) {
        m_bgImportCv.notify_one();
    }
}

void Editor::ProcessPendingModelAnimationImports(const double budgetSeconds) {
    const auto began = std::chrono::steady_clock::now();
    while (!m_pendingModelAnimations.empty()) {
        const std::filesystem::path source = std::move(m_pendingModelAnimations.front());
        m_pendingModelAnimations.pop_front();
        m_pendingModelAnimationKeys.erase(source.generic_string());
        static_cast<void>(ImportModelAnimations(source));
        ++m_modelAnimationBatchDone;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() >= budgetSeconds) {
            break;
        }
    }
    if (m_pendingModelAnimations.empty()) {
        m_modelAnimationBatchTotal = 0U;
        m_modelAnimationBatchDone = 0U;
    }
}

void Editor::UpdateStartupLoading() {
    const auto now = std::chrono::steady_clock::now();
    if (m_startupBegan == std::chrono::steady_clock::time_point{}) {
        m_startupBegan = now;
        m_startupStepBegan = now;
    }
    const auto advance = [this, now] {
        ++m_startupStep;
        m_startupStepBegan = now;
    };
    const double inStep = std::chrono::duration<double>(now - m_startupStepBegan).count();
    bool bgBusy = false;
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        bgBusy = !m_bgCopyQueue.empty() || !m_bgProbeQueue.empty() || !m_bgModelConvertQueue.empty() ||
                 !m_bgModelConvertInFlightKeys.empty() || !m_bgAnimQueue.empty() ||
                 !m_bgCompletedCopies.empty() || !m_bgCompletedProbes.empty() ||
                 !m_bgCompletedModels.empty() || !m_bgCompletedAnims.empty() ||
                 m_bgImportPhase != BackgroundImportPhase::Idle;
    }
    switch (m_startupStep) {
    case 0: // The project's files.
        if (m_projectFileSnapshotInitialized) {
            advance();
        }
        break;
    case 1: // Its models and the takes inside them.
        if (!bgBusy && m_modelImportJobs.empty() && m_pendingModelAnimations.empty()) {
            advance();
        }
        break;
    case 2: // The first animation previews (a few frames for the browser to ask for them).
        m_startupIconPeak = std::max(m_startupIconPeak, PendingAnimationIconCount());
        if ((inStep > 0.5 && PendingAnimationIconCount() == 0U) || inStep > 8.0) {
            advance();
        }
        break;
    default:
        m_startupLoading = false;
        break;
    }
    // Never held longer than this: what is left goes on behind the editor.
    if (std::chrono::duration<double>(now - m_startupBegan).count() > 180.0) {
        m_startupLoading = false;
    }
    if (!m_startupLoading) {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        m_bgImportHasPending = false; // enable gentle 15 ms pacing for post-startup interactive batches
    }
}

Editor::EditorLoadingState Editor::GetLoadingState() const {
    EditorLoadingState state;
    BackgroundImportPhase bgPhase = BackgroundImportPhase::Idle;
    std::string bgItem;
    std::size_t copyTotal = 0U;
    std::size_t copyDone = 0U;
    std::size_t probeTotal = 0U;
    std::size_t probeDone = 0U;
    std::size_t bgModelInFlight = 0U;
    std::size_t animBgTotal = 0U;
    std::size_t animBgDone = 0U;
    bool bgActive = false;
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        bgPhase = m_bgImportPhase;
        bgItem = m_bgImportCurrentItem;
        copyTotal = m_bgCopyBatchTotal;
        copyDone = m_bgCopyBatchDone;
        probeTotal = m_bgProbeBatchTotal;
        probeDone = m_bgProbeBatchDone;
        bgModelInFlight = m_bgModelConvertInFlightKeys.size();
        animBgTotal = m_bgAnimBatchTotal;
        animBgDone = m_bgAnimBatchDone;
        bgActive = bgPhase != BackgroundImportPhase::Idle || !m_bgCopyQueue.empty() || !m_bgProbeQueue.empty() ||
                   !m_bgModelConvertQueue.empty() || !m_bgModelConvertInFlightKeys.empty() || !m_bgAnimQueue.empty();
    }

    const std::size_t modelInFlight = m_modelImportJobs.size() + bgModelInFlight;
    const std::size_t modelTotal = std::max(m_importBatchTotal, modelInFlight + m_importBatchCompleted);
    const std::size_t animTotal = m_modelAnimationBatchTotal + animBgTotal;
    const std::size_t animDone = m_modelAnimationBatchDone + animBgDone;
    const std::size_t total = copyTotal + probeTotal + modelTotal + animTotal;
    const std::size_t done = std::min(total, copyDone + probeDone + m_importBatchCompleted + animDone);
    const float work = total > 0U ? std::clamp(static_cast<float>(done) / static_cast<float>(total), 0.0F, 1.0F) : 1.0F;

    std::string phaseLabel;
    if (bgPhase == BackgroundImportPhase::Copying || copyTotal > copyDone) {
        phaseLabel = "Copying assets";
    } else if (bgPhase == BackgroundImportPhase::Probing || probeTotal > probeDone) {
        phaseLabel = "Scanning models";
    } else if (bgPhase == BackgroundImportPhase::ImportingModel || modelInFlight > 0U) {
        phaseLabel = "Importing models";
    } else if (bgPhase == BackgroundImportPhase::ExtractingAnimations || animTotal > animDone ||
               !m_pendingModelAnimations.empty()) {
        phaseLabel = "Importing animations";
        if (bgItem.empty() && !m_pendingModelAnimations.empty()) {
            bgItem = m_pendingModelAnimations.front().filename().string();
        }
    }

    const std::string countText =
        total > 0U ? (std::to_string(std::min(done + (bgActive ? 1U : 0U), total)) + " / " + std::to_string(total))
                   : std::string{};

    if (m_startupLoading && m_state == EditorState::Running) {
        state.startup = true;
        state.done = done;
        state.total = total;
        state.currentItem = bgItem;
        switch (m_startupStep) {
        case 0:
            state.step = "Scanning project files";
            state.progress = 0.08F;
            break;
        case 1:
            state.step = phaseLabel.empty() ? "Importing models" : phaseLabel;
            state.detail = !countText.empty() && !bgItem.empty() ? (countText + " · " + bgItem)
                                                                  : (!countText.empty() ? countText : bgItem);
            state.progress = 0.15F + 0.60F * work;
            break;
        case 2: {
            state.step = "Preparing animation previews";
            const std::size_t left = PendingAnimationIconCount();
            const std::size_t peak = std::max(m_startupIconPeak, left);
            state.detail = left > 0U ? std::to_string(peak - left) + " / " + std::to_string(peak) : std::string{};
            state.progress = 0.75F + 0.23F * (peak > 0U ? static_cast<float>(peak - left) / static_cast<float>(peak) : 1.0F);
            break;
        }
        default:
            state.step = "Opening editor";
            state.progress = 1.0F;
            break;
        }
        return state;
    }

    if (bgActive || !phaseLabel.empty()) {
        state.busy = true;
        state.cancellable = true;
        state.done = done;
        state.total = total;
        state.currentItem = std::move(bgItem);
        state.step = phaseLabel.empty() ? "Importing assets" : std::move(phaseLabel);
        state.detail = countText;
        state.progress = work;
    } else if (m_animLibraryAddQueue.has_value() && !m_animLibraryAddQueue->pendingClips.empty()) {
        const AnimationLibraryAddQueueState& q = *m_animLibraryAddQueue;
        const std::u8string u8 = q.pendingClips.front().stem().u8string();
        state.busy = true;
        state.cancellable = false;
        state.done = q.processedCount;
        state.total = q.totalCount;
        state.currentItem = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        state.step = "Adding animations to library";
        state.detail = q.totalCount > 0U
                           ? (std::to_string(std::min(q.processedCount + 1U, q.totalCount)) + " / " +
                              std::to_string(q.totalCount))
                           : std::string{};
        state.progress = q.totalCount > 0U
                             ? std::clamp(static_cast<float>(q.processedCount) / static_cast<float>(q.totalCount),
                                          0.0F, 1.0F)
                             : 1.0F;
    }
    return state;
}

void Editor::PollModelImportJobs() {
    std::vector<std::filesystem::path> completedCopies;
    std::vector<BgModelProbeResult> completedProbes;
    std::vector<BgModelConvertResult> completedModels;
    std::vector<BgAnimExtractResult> completedAnims;
    bool copyQueueEmpty = true;
    bool bgCompletelyIdle = true;
    {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        completedCopies.swap(m_bgCompletedCopies);
        completedProbes.swap(m_bgCompletedProbes);
        completedModels.swap(m_bgCompletedModels);
        completedAnims.swap(m_bgCompletedAnims);
        copyQueueEmpty = m_bgCopyQueue.empty();
        for (const BgModelConvertResult& res : completedModels) {
            m_bgModelConvertInFlightKeys.erase(res.key);
        }
        bgCompletelyIdle = m_bgCopyQueue.empty() && m_bgProbeQueue.empty() && m_bgModelConvertQueue.empty() &&
                           m_bgModelConvertInFlightKeys.empty() && m_bgAnimQueue.empty() &&
                           m_bgImportPhase == BackgroundImportPhase::Idle;
    }

    bool databaseDirty = false;
    bool needsIndexRefresh = false;
    bool importedNewMesh = false;

    if (!completedCopies.empty()) {
        Asset::IAssetDatabase& database = m_services->GetAssetDatabase();
        for (const std::filesystem::path& copiedPath : completedCopies) {
            static_cast<void>(database.Register(copiedPath));
            ++m_bgCopiesSinceRefresh;
        }
        databaseDirty = true;
        if (m_bgCopiesSinceRefresh >= kExternalCopyRefreshStride || copyQueueEmpty) {
            m_bgCopiesSinceRefresh = 0U;
            needsIndexRefresh = true;
        }
    }

    if (!completedProbes.empty()) {
        const Render::RendererProfileResolution profileRes = GetRendererProfileResolution();
        const std::uint32_t maxEmbeddedTextureResolution =
            (profileRes.effective == Platform::RendererProfile::Compatibility) ? 1024U : 2048U;
        for (BgModelProbeResult& probe : completedProbes) {
            if (!probe.stamp.empty()) {
                m_modelSourceStampCache[probe.key] = CachedModelSourceStamp{probe.stamp, probe.size, probe.info};
            }
            const EditorModelSourceInfo& stored = m_modelSources[probe.key] = std::move(probe.info);
            EnqueueModelSourceIfReady(probe.key, probe.source, stored, maxEmbeddedTextureResolution);
        }
    }

    if (!completedModels.empty()) {
        const std::filesystem::path contentRoot = m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
        for (const BgModelConvertResult& outcome : completedModels) {
            if (outcome.succeeded) {
                static_cast<void>(RegisterImportedModelArtifacts(GetImportedModelPath(outcome.key)));
                if (const auto stampIt = m_modelSourceStampCache.find(outcome.key);
                    stampIt != m_modelSourceStampCache.end()) {
                    stampIt->second.modelImported = true;
                }
                if (const auto info = m_modelSources.find(outcome.key);
                    info != m_modelSources.end() && info->second.animationCount > 0U) {
                    if (const auto stampIt = m_modelSourceStampCache.find(outcome.key);
                        stampIt != m_modelSourceStampCache.end()) {
                        stampIt->second.animsImported = false;
                    }
                    QueueModelAnimationImport(contentRoot / outcome.key);
                }
                databaseDirty = true;
                importedNewMesh = importedNewMesh || !outcome.cacheHit;
                m_modelImportFailures.erase(outcome.key);
            } else {
                m_modelImportFailures[outcome.key] = outcome.errorReason;
                AE_WARNING("Editor: could not import model {}: {}", outcome.key, outcome.errorReason);
            }
            ++m_importBatchCompleted;
        }
    }

    if (!completedAnims.empty()) {
        Asset::IAssetDatabase& database = m_services->GetAssetDatabase();
        for (const BgAnimExtractResult& anim : completedAnims) {
            const std::vector<std::filesystem::path> registered = RegisterExtractedModelAnimations(
                database, anim.absoluteSource, anim.contentRoot, anim.importedModel, anim.keepInModel,
                anim.embeddedTakes, anim.writtenLooseFiles, false);
            std::error_code relErr;
            const std::filesystem::path rel = std::filesystem::relative(anim.absoluteSource, anim.contentRoot, relErr);
            if (!relErr && !rel.empty()) {
                const bool modelReady = !anim.keepInModel || std::filesystem::is_regular_file(anim.importedModel, relErr);
                if (modelReady) {
                    if (const auto stampIt = m_modelSourceStampCache.find(rel.generic_string());
                        stampIt != m_modelSourceStampCache.end()) {
                        stampIt->second.animsImported = true;
                    }
                }
            }
            if (!registered.empty()) {
                databaseDirty = true;
                if (!anim.keepInModel) {
                    needsIndexRefresh = true;
                }
            }
        }
    }

    // Legacy / headless main-thread model import queue path (used when !m_prismUiRequested).
    if (!m_modelImportJobs.empty()) {
        if (m_importBatchTotal < m_modelImportJobs.size() + m_importBatchCompleted) {
            m_importBatchTotal = m_modelImportJobs.size() + m_importBatchCompleted;
        }
        const std::vector<Asset::AssetImportJob> jobs = ActiveModelImportQueue().GetJobs();
        for (auto it = m_modelImportJobs.begin(); it != m_modelImportJobs.end();) {
            const auto job = std::find_if(jobs.begin(), jobs.end(),
                                          [&it](const Asset::AssetImportJob& candidate) { return candidate.id == it->second; });
            if (job == jobs.end() || job->state == Asset::AssetImportJobState::Failed) {
                if (job != jobs.end()) {
                    std::string reason = "the importer reported no reason";
                    for (const Asset::AssetImportDiagnostic& diagnostic : job->diagnostics) {
                        if (diagnostic.severity == Asset::AssetImportDiagnosticSeverity::Error && !diagnostic.message.empty()) {
                            reason = diagnostic.message;
                        }
                    }
                    m_modelImportFailures[it->first] = std::move(reason);
                    AE_WARNING("Editor: could not import model {}: {}", it->first, m_modelImportFailures[it->first]);
                }
                ++m_importBatchCompleted;
                it = m_modelImportJobs.erase(it);
            } else if (job->state == Asset::AssetImportJobState::Succeeded) {
                static_cast<void>(RegisterImportedModelArtifacts(GetImportedModelPath(it->first)));
                if (const auto info = m_modelSources.find(it->first); info != m_modelSources.end() && info->second.animationCount > 0U) {
                    QueueModelAnimationImport(m_services->GetProjectFileIndex().GetSnapshot().contentRoot / it->first);
                }
                databaseDirty = true;
                importedNewMesh = importedNewMesh || !job->cacheHit;
                m_modelImportFailures.erase(it->first);
                ++m_importBatchCompleted;
                it = m_modelImportJobs.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (databaseDirty) {
        static_cast<void>(m_services->GetAssetDatabase().Save());
    }
    if (importedNewMesh) {
        ClearMeshThumbnailCache(); // A freshly converted mesh has a thumbnail now.
    }
    if (needsIndexRefresh) {
        RefreshProjectFileIndex();
    }

    if (bgCompletelyIdle && m_modelImportJobs.empty()) {
        std::lock_guard<std::mutex> lock(m_bgImportMutex);
        if (m_bgCopyQueue.empty() && m_bgProbeQueue.empty() && m_bgModelConvertQueue.empty() &&
            m_bgModelConvertInFlightKeys.empty() && m_bgAnimQueue.empty() &&
            m_bgImportPhase == BackgroundImportPhase::Idle) {
            m_bgCopyBatchTotal = 0U;
            m_bgCopyBatchDone = 0U;
            m_bgProbeBatchTotal = 0U;
            m_bgProbeBatchDone = 0U;
            m_bgAnimBatchTotal = 0U;
            m_bgAnimBatchDone = 0U;
            m_importBatchTotal = 0U;
            m_importBatchCompleted = 0U;
        }
    }
}

void Editor::RefreshProjectFileIndex() {
    Asset::IProjectFileIndex& projectFileIndex = m_services->GetProjectFileIndex();
    Asset::IProjectChangeWatcher& projectChangeWatcher = m_services->GetProjectChangeWatcher();
    const Asset::ProjectChangeSnapshot changesBeforeRefresh = projectChangeWatcher.GetSnapshot();
    m_projectFileLastRefreshSucceeded = projectFileIndex.Refresh(m_services->GetAssetDatabase());
    m_projectFileSnapshotInitialized = true;
    if (m_projectFileLastRefreshSucceeded) {
        projectChangeWatcher.AcknowledgeThrough(changesBeforeRefresh.latestSequence);
        m_projectFileRefreshAttemptedForRescan = false;
        if (changesBeforeRefresh.rescanRequired) {
            // A successful full index refresh is the explicit boundary that safely clears watcher overflow.
            projectChangeWatcher.AcknowledgeRescan();
        }
        const Asset::ProjectFileSnapshot refreshed = projectFileIndex.GetSnapshot();
        const std::uint64_t previousSignature = m_lastContentSnapshotSignature;
        const bool hadPreviousSignature = m_hasContentSnapshotSignature;
        SeedObservedContentTree(refreshed);
        // Only clear cached thumbnails when on-disk content actually changed.
        if (!hadPreviousSignature || m_lastContentSnapshotSignature != previousSignature) {
            ClearTextureThumbnailCache();
            ClearMeshThumbnailCache();
            ClearMaterialThumbnailCache();
        }
        QueueModelAutoImports(refreshed);
    } else {
        m_projectFileRefreshAttemptedForRescan = changesBeforeRefresh.rescanRequired;
    }
}

} // namespace AE::Editor
