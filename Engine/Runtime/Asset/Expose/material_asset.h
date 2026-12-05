// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <map>
#include <filesystem>

#include "asset_guid.h"
#include "quaternion.h"
#include "vector2.h"
#include "vector3.h"
#include "color.h"

namespace AE::Asset {

/// How a material turns its mesh to face the camera. Disabled keeps the authored pose.
enum class MaterialBillboardMode : std::uint8_t {
    Disabled = 0,
    /// Local +Z faces the camera.
    Enabled,
    /// Local +Z faces the camera around world Y only.
    Y,
};

enum class MaterialTextureChannel : std::uint8_t {
    Red = 0,
    Green = 1,
    Blue = 2,
    Alpha = 3,
    Rgb = 4,
};

enum class MaterialAlphaSource : std::uint8_t {
    AlbedoAlpha = 0,
    SeparateTextureChannel = 1,
    None = 2,
};

enum class MaterialCullMode : std::uint8_t {
    Back = 0,
    Front = 1,
    Disabled = 2,
};

enum class MaterialBlendMode : std::uint8_t {
    Opaque = 0,
    AlphaBlend = 1,
    PremultipliedAlpha = 2,
    Additive = 3,
    Subtractive = 4,
    Multiply = 5,
};

/// True for every mode that composites against what is already in the colour target. This is the
/// single question both the render queue (which bucket draws after the opaque pass, back to front)
/// and the renderer (which pipeline state, whether the material can cast into a shadow map) ask,
/// so it lives here rather than being spelled out as `!= Opaque` in each of them.
[[nodiscard]] constexpr bool IsMaterialBlendModeTranslucent(const MaterialBlendMode mode) noexcept {
    return mode != MaterialBlendMode::Opaque;
}

enum class MaterialDepthDrawMode : std::uint8_t {
    OpaqueOnly = 0,
    Always = 1,
    Never = 2,
    DepthPrePass = 3,
};

/// The authoring preset a material was created as. Every kind still shades through the same
/// physically based path, so switching never changes how a material renders by itself:
/// Standard uses the metallic/roughness scalars with an optional packed map multiplying them; ORM
/// is the same path authored around the packed occlusion/roughness/metallic map (metallic 1,
/// occlusion 1) with the scalars acting as multipliers; Shader means the material supplies its own
/// shader code (`useCustomShaderCode`). Persisted so the Inspector can show which preset a file was
/// authored with; files written before this field existed load as Standard.
enum class MaterialKind : std::uint8_t {
    Standard = 0,
    Orm = 1,
    Shader = 2,
};

/// How one texture map of a material is read, on top of the material's UV1/UV2 transform: its own
/// tiling and offset, the channel it is read from, whether it is inverted, and how strongly it acts
/// (0 leaves the map's neutral value - white, a flat normal or no emission - and 1 the map as authored).
struct MaterialMapSettings final {
    Math::Vector2 tiling{1.0F, 1.0F};
    Math::Vector2 offset{0.0F, 0.0F};
    /// Rgb reads the map as it is; a single channel is read as grey (for a packed or mask map).
    MaterialTextureChannel channel = MaterialTextureChannel::Rgb;
    bool invert = false;
    float strength = 1.0F;
    /// The map reads UV2 instead of UV1.
    bool onUv2 = false;
    [[nodiscard]] bool operator==(const MaterialMapSettings&) const noexcept = default;
};

/// The maps whose reading MaterialMapSettings describes, in `MaterialAsset::maps` order.
enum class MaterialMap : std::uint8_t {
    Albedo = 0,
    Normal = 1,
    MetallicRoughness = 2,
    Occlusion = 3,
    Emissive = 4,
    Metallic = 5,
    Roughness = 6,
    Count = 7,
};

/// The CPU-side, engine-native representation of a `.aemat` asset (Part 2's file-format table):
/// a PBR material — Albedo, Normal, Metallic, Roughness, AO, Emissive (Part 7.2's
/// `MaterialSystem` workflow). Textures and shaders are referenced by `AssetGuid`, never a
/// file path — matching the master spec's "No file path dependencies in scenes" rule
/// (`IAssetDatabase`'s own contract). `kInvalidAssetGuid` on any texture reference means
/// "unset, use the corresponding flat value/no effect instead" (there's no dedicated
/// "has texture" flag — an invalid GUID already means exactly that). Referential integrity of
/// these GUIDs (whether the referenced asset is actually loaded) is deliberately not this type's
/// concern — a referenced texture/shader may simply not be loaded yet, which isn't an error here;
/// a future `MeshRenderer` (Increment 13) is what decides how to handle that at render time.
inline constexpr std::size_t kMaximumMaterialGraphValues = 256U;

struct MaterialAsset {
    Math::Color albedoColor{1.0F, 1.0F, 1.0F};
    AssetGuid albedoTexture;
    AssetGuid normalTexture;
    float metallic = 0.0F;
    float roughness = 0.5F;
    AssetGuid aoTexture;
    Math::Color emissiveColor{0.0F, 0.0F, 0.0F};
    AssetGuid vertexShader;
    AssetGuid fragmentShader;
    /// Drives `RenderQueue`'s opaque/transparent bucketing (Increment 13).
    bool isTransparent = false;
    /// Appended: Disabled keeps the authored pose. Enabled / Y rewrite it at draw so a textured
    /// card faces the camera.
    MaterialBillboardMode billboardMode = MaterialBillboardMode::Disabled;
    /// Packed map: G roughness, B metallic. Multiplies the scalars. Unset is a white fallback.
    AssetGuid metallicRoughnessTexture;
    AssetGuid emissiveTexture;
    /// Multiplies `emissiveColor` (and the emissive texture). 1 leaves the colour as authored.
    float emissiveEnergy = 1.0F;
    /// Scales the tangent-space normal's XY. 1 is the map as authored; 0 flattens it.
    float normalScale = 1.0F;
    /// How much the AO map darkens cavities. 1 full, 0 ignores the map.
    float occlusionStrength = 1.0F;
    Math::Vector2 uvScale{1.0F, 1.0F};
    Math::Vector2 uvOffset{0.0F, 0.0F};
    /// Albedo only, no lighting. For cards that should not pick up the scene lights.
    bool unshaded = false;
    /// Discard fragments whose albedo alpha is below this. 0 never discards.
    float alphaCutoff = 0.0F;

    // Part 4 extended material properties (defaulted so existing aggregate initialisers stay valid).
    float albedoAlpha = 1.0F;
    AssetGuid metallicTexture;
    AssetGuid roughnessTexture;
    MaterialAlphaSource alphaSource = MaterialAlphaSource::AlbedoAlpha;
    bool alphaHashingEnabled = false;
    bool useVertexColorAsAlbedo = false;
    bool vertexColorIsSrgb = true;
    MaterialCullMode cullMode = MaterialCullMode::Back;
    MaterialBlendMode blendMode = MaterialBlendMode::Opaque;
    MaterialDepthDrawMode depthDrawMode = MaterialDepthDrawMode::OpaqueOnly;
    bool depthTestEnabled = true;
    bool depthWriteEnabled = true;
    std::int32_t renderPriority = 0;
    bool disableAmbientLight = false;
    bool disableFog = false;
    float dielectricSpecular = 0.5F;
    bool normalFlipGreen = false;
    bool aoAffectsDirectLight = false;
    AssetGuid heightTexture;
    float heightScale = 0.05F;
    std::uint8_t parallaxMinLayers = 8U;
    std::uint8_t parallaxMaxLayers = 32U;
    float rimAmount = 0.0F;
    Math::Color rimTint{1.0F, 1.0F, 1.0F};
    float clearcoatAmount = 0.0F;
    float clearcoatRoughness = 0.1F;
    float anisotropyAmount = 0.0F;
    float subsurfaceStrength = 0.0F;
    float refractionAmount = 0.0F;
    // UV1 is uvScale / uvOffset with the three triplanar fields below; UV2 is the same texture
    // coordinates with their own scale, offset and triplanar mode (Godot's uv1 / uv2), used by AO
    // and Emission when they are "on UV2".
    Math::Vector2 uv2Scale{1.0F, 1.0F};
    Math::Vector2 uv2Offset{0.0F, 0.0F};
    /// UV1 triplanar: projected along the object's (or with worldSpaceTriplanar, the world's) axes.
    bool triplanarEnabled = false;
    bool worldSpaceTriplanar = false;
    float triplanarBlendSharpness = 1.0F;
    bool uv2Triplanar = false;
    bool uv2WorldTriplanar = false;
    float uv2TriplanarSharpness = 1.0F;
    /// The AO map and the emission map read UV2 instead of UV1.
    bool aoOnUv2 = false;
    bool emissionOnUv2 = false;
    float proximityFadeDistance = 0.0F;
    float distanceFadeNear = 0.0F;
    float distanceFadeFar = 0.0F;
    bool receiveShadows = true;
    std::uint32_t renderLayerMask = 0xFFFFFFFFU;
    AssetGuid parentMaterial;
    AssetGuid nextPassMaterial;

    /// Advanced custom shader code injection and texture overrides
    bool useCustomShaderCode = false;
    AssetGuid customShader;
    /// A material graph (`.aematgraph`): when set, the graph decides the surface (colour, metal, rough, glow, opacity, occlusion) in the lit shader.
    AssetGuid shaderGraph;
    /// What this material sets for the graph's named values (a node's parameter name) and its texture slots; a name not listed
    /// keeps what the graph holds. Four numbers each (a float uses the first, a colour or vector the first three).
    std::map<std::string, std::array<float, 4>> graphParameters;
    std::map<std::string, AssetGuid> graphTextures;
    Math::Color textureTint{1.0F, 1.0F, 1.0F};
    float textureTileX = 1.0F;
    float textureTileY = 1.0F;

    /// The preset this material was authored as (see MaterialKind). Appended so existing
    /// aggregate initialisers stay valid.
    MaterialKind kind = MaterialKind::Standard;

    /// Each map's own reading (tiling, offset, channel, invert, strength), by MaterialMap. The
    /// separate Metallic and Roughness maps apply theirs when they are packed into the ORM map.
    std::array<MaterialMapSettings, static_cast<std::size_t>(MaterialMap::Count)> maps{};
    [[nodiscard]] MaterialMapSettings& Map(const MaterialMap map) noexcept { return maps[static_cast<std::size_t>(map)]; }
    [[nodiscard]] const MaterialMapSettings& Map(const MaterialMap map) const noexcept { return maps[static_cast<std::size_t>(map)]; }
};

/// Returns true when the material should be bucketed into the transparent render pass (Part 3.7 / 4.1).
[[nodiscard]] constexpr bool ShouldBucketMaterialTransparent(const MaterialAsset& material) noexcept {
    return material.isTransparent || material.albedoAlpha < 1.0F ||
           material.blendMode != MaterialBlendMode::Opaque;
}

/// Validates the CPU material descriptor before persistence or renderer handoff. Albedo channels,
/// metallic/roughness, occlusion strength and alpha cutoff are finite in [0,1]; emissive channels
/// and energy, and normal scale, are finite and nonnegative; UV scale/offset are finite; GUID
/// references may be invalid to represent an intentionally unset texture or shader. Billboard is a
/// known enumerator.
[[nodiscard]] bool IsMaterialAssetValid(const MaterialAsset& material) noexcept;

/// Writes a rotation that points local +Z at the camera. Disabled, a degenerate view, or
/// non-finite inputs return false and leave `outRotation` untouched.
[[nodiscard]] bool TryMakeMaterialBillboardRotation(MaterialBillboardMode mode,
                                                       const Math::Vector3& objectPosition,
                                                       const Math::Vector3& cameraPosition,
                                                       Math::Quaternion& outRotation) noexcept;

/// Loads `path` as a `.ae*` envelope with `AssetKind::Material`, filling `outMaterial`.
/// Returns false (logging the reason) if the file is missing/malformed, isn't actually a
/// Material asset, or is missing an expected field.
[[nodiscard]] bool LoadMaterialAsset(const std::filesystem::path& path, MaterialAsset& outMaterial);

/// Writes `material` to `path` as a `.ae*` envelope with `AssetKind::Material`. Returns false
/// (logging the reason) for invalid finite/range fields or a file publication failure; invalid
/// descriptors are rejected before opening the destination.
[[nodiscard]] bool SaveMaterialAsset(const MaterialAsset& material, const std::filesystem::path& path);

} // namespace AE::Asset
