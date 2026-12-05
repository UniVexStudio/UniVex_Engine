// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "asset_guid.h"
#include "i_asset_database.h"

namespace AE::Asset {

/// The source-kind vocabulary is intentionally explicit; format-specific importers extend this
/// classification rather than hiding parser authority inside generic copy behavior.
enum class AssetImportSourceKind {
    Unknown,
    PlainText,
    SceneEnvelope,
    PrefabEnvelope,
    MeshEnvelope,
    TextureEnvelope,
    ShaderEnvelope,
    MaterialEnvelope,
    AnimationEnvelope,
    SkeletonEnvelope,
    AnimationLibraryEnvelope,
    FontEnvelope,
    MotionMontageEnvelope,
    MontageLibraryEnvelope,
    BlueprintEnvelope,
    ParticleSystemEnvelope,
    PoseDatabaseEnvelope,
    DataTableEnvelope,
    AudioEnvelope,
    RawModel,
    RawTexture,
    RawMaterial,
    RawShader,
    RawAudio,
    RawFont,
};

/// Value-only classification of an import source. It describes the source format and current
/// importer/parser authority; it does not perform conversion or transfer filesystem ownership.
struct AssetImportSourceClassification final {
    AssetImportSourceKind kind = AssetImportSourceKind::Unknown;
    std::string normalizedExtension;
    bool importerRegistered = false;
    bool requiresFormatSpecificParser = false;
    std::string diagnostic;
};

/// Base for per-asset-type import settings. Format-specific importers derive from this and add
/// only settings that affect conversion; the bounded text parser below is the first such importer.
/// Import() therefore keeps one stable settings parameter as future formats add their own policy.
struct AssetImportSettings {
    virtual ~AssetImportSettings() = default;

    /// Stable cache discriminator for all import behavior represented by this settings object.
    /// Future format-specific settings override this when a conversion option changes derived
    /// output. The default keeps the current generic copy-and-register importer deterministic.
    [[nodiscard]] virtual std::string GetCacheVersion() const { return "generic-v1"; }
};

enum class TextImportLineEnding : std::uint8_t {
    Preserve,
    LineFeed,
    CarriageReturnLineFeed,
};

/// Settings for the bounded text-source parser. The parser rejects NUL bytes, normalizes CR/CRLF
/// according to this policy, and can add one terminal line ending. It does not infer encodings,
/// rewrite arbitrary Unicode, or become a general-purpose text-processing runtime.
struct TextImportSettings final : AssetImportSettings {
    TextImportLineEnding lineEnding = TextImportLineEnding::Preserve;
    bool ensureTrailingLineEnding = false;

    [[nodiscard]] std::string GetCacheVersion() const override;
};

/// Settings for raw 3D model importers (FBX/glTF/OBJ), bounding embedded texture size according
/// to the project's active renderer profile so 4K maps do not OOM-crash low-RAM mobile devices.
struct ModelImportSettings final : AssetImportSettings {
    std::uint32_t maxEmbeddedTextureResolution = 2048U;

    [[nodiscard]] std::string GetCacheVersion() const override {
        return "model-v1-tex" + std::to_string(maxEmbeddedTextureResolution);
    }
};

/// IAssetImporter is the spec's "import pipeline with settings per asset type" (Part 7.4):
/// register an import function per source file extension, then Import() any source file
/// through whichever one matches. Built-in registrations include the bounded text parser for `.txt`,
/// deterministic generic envelope copying for AE-owned formats, including `.aeanim`, and bounded PNG/BMP/TGA-to-`.aetex`,
/// OBJ-to-`.aemodel` (publishing the MTL materials and textures the OBJ uses), MTL-to-`.aemat`,
/// glTF/GLB-to-`.aemodel` (publishing the primitive's material and every texture it samples), and
/// JPEG-to-`.aetex` bridges. FBX conversion, raw animation decoding, multi-primitive glTF scenes and
/// dynamic material variants remain independently registered through RegisterImporter().

/// Thread-safety: thread-safe. Every method is guarded by an internal mutex, matching
/// ConfigManager's/AssetDatabase's contract.
class IAssetImporter {
public:
    virtual ~IAssetImporter() = default;

    /// Registers `importFunc` for `sourceExtension` (matched case-insensitively, with or without
    /// a leading dot — ".png" and "png" register the same key): `importFunc(source, destination,
    /// settings)` should copy/convert `source` to `destination` and return true on success.
    /// Replaces any importer already registered for that extension, including a built-in one. Empty
    /// normalized extensions and empty callbacks are rejected without changing an existing importer.
    virtual void RegisterImporter(
        std::string sourceExtension,
        std::function<bool(const std::filesystem::path&, const std::filesystem::path&,
                            const AssetImportSettings&)>
            importFunc) = 0;

    /// Importer callback that also receives the asset database (Foundation WP7). Importers that
    /// publish MORE than the destination file - the FBX importer writes one `.aemat` per material
    /// and must know those GUIDs before it writes the `.aemodel` that references them - register
    /// through this overload; `Import` hands them the same database it registers the
    /// destination in afterwards. Everything else about the contract matches `RegisterImporter`.
    using DatabaseAwareImportFunc =
        std::function<bool(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath,
                           IAssetDatabase& assetDatabase, const AssetImportSettings& settings)>;

    /// Registers a database-aware importer for `sourceExtension` (same key normalisation and
    /// replacement rules as `RegisterImporter`; the two registrations share one key space, so
    /// the latest registration of either kind wins). The default refuses: a double that cannot
    /// pass a database to an importer must not pretend to have registered one.
    virtual void RegisterDatabaseAwareImporter(std::string sourceExtension, DatabaseAwareImportFunc importFunc) {
        static_cast<void>(sourceExtension);
        static_cast<void>(importFunc);
    }

    /// Classifies a source path without touching the filesystem. Raw model/texture/material/shader/audio kinds
    /// explicitly report that a format-specific parser is required; current built-in AE envelope
    /// kinds report deterministic generic copy authority, while PlainText reports the
    /// bounded text parser authority.
    [[nodiscard]] virtual AssetImportSourceClassification ClassifySource(
        const std::filesystem::path& sourcePath) const {
        static_cast<void>(sourcePath);
        return {};
    }

    /// Imports `sourcePath` to `destinationPath` using whichever importer is registered for
    /// `sourcePath`'s extension, registers `destinationPath` in `assetDatabase`, and returns its
    /// GUID. Returns `kInvalidAssetGuid` (logging the reason) if no importer is registered for
    /// that extension, or if the registered importer itself reports failure.
    [[nodiscard]] virtual AssetGuid Import(const std::filesystem::path& sourcePath,
                                                  const std::filesystem::path& destinationPath,
                                                  IAssetDatabase& assetDatabase,
                                                  const AssetImportSettings& settings = {}) = 0;
};

} // namespace AE::Asset
