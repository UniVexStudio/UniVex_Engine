// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "renderer_3d.h"
#include "bind_group.h"

#include <algorithm>
#include <cstdio>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "asset_load_completed_event.h"
#include "profiler_diagnostics.h"
#include "asset_reloaded_event.h"
#include "material_asset.h"
#include "material_graph_asset.h"
#include "scene_capture_component.h"
#include "mesh_asset.h"
#include "mesh_skinning.h"
#include "shader_asset.h"
#include "texture_asset.h"
#include "texture_compression.h"
#include "camera_component.h"
#include "canvas_component.h"
#include "ui_view_3d_component.h"
#include "hierarchy_component.h"
#include "mesh_component.h"
#include "primitive_mesh_component.h"
#include "visibility_component.h"
#include "world_transform_component.h"
#include "i_entity_manager.h"
#include "engine_assert.h"
#include "logging_macros.h"
#include "aabb.h"
#include "color.h"
#include "frustum.h"
#include "matrix3x3.h"
#include "matrix4x4.h"
#include "quaternion.h"
#include "scalar.h"
#include "vector2.h"
#include "vector3.h"
#include "vector4.h"
#include "all_objects_3d.h"
#include "compute_system.h"
#include "contact_shadows.h"
#include "decal_draw_command.h"
#include "decal_renderer.h"
#include "light_cluster_grid.h"
#include "taa_math.h"
#include "frustum_cull_indirect.h"
#include "gi_reflection_probes.h"
#include "i_light_system.h"
#include "light_shadow_planner.h"
#include "particle_draw_command.h"
#include "particle_render_bridge.h"
#include "material_pipeline_state.h"
#include "primitive_geometry.h"
#include "render_batch.h"
#include "render_graph.h"
#include "render_queue.h"
#include "renderer_3d_frame_diagnostics.h"
#include "shadow_atlas_manager.h"
#include "built_in_shaders.h"
#include "shader_program_desc.h"
#include "shader_program.h"
#include "ui_runtime.h"
#include "vfx_sprite_renderer.h"
#include "hiz_occlusion.h"
#include "mesh_skin_compute.h"
#include "terrain_3d.h"
#include "texture_residency_planner.h"
#include "water_3d.h"

namespace AE::Render {


/// Hidden - by its own switch or an ancestor's - as the scene graph resolved it last update. An
/// entity without a Visibility component is always drawn, the same rule the mesh renderer uses.
[[nodiscard]] inline bool IsHiddenInHierarchy(Scene::IEntityManager& entityManager, const Scene::Entity entity) {
    return entityManager.HasComponent<Scene::VisibilityComponent>(entity) &&
           !entityManager.GetComponent<Scene::VisibilityComponent>(entity).visibleInHierarchy;
}

[[nodiscard]] inline bool IsFiniteMatrix(const Math::Matrix4x4& matrix) noexcept {
    for (const auto& row : matrix.m) {
        for (const float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] inline Math::Matrix4x4 FlipProjectionClipY(Math::Matrix4x4 matrix) noexcept {
    for (int col = 0; col < 4; ++col) {
        matrix.m[1][col] = -matrix.m[1][col];
    }
    return matrix;
}

[[nodiscard]] inline bool IsOrderedFiniteAabb(const Math::Aabb& bounds) noexcept {
    return Math::IsFinite(bounds.min) && Math::IsFinite(bounds.max) && bounds.min.x <= bounds.max.x &&
           bounds.min.y <= bounds.max.y && bounds.min.z <= bounds.max.z;
}

/// True when `skinned` - the bounds of a freshly skinned mesh - can be trusted as a description of
/// that mesh, judged against the bind-pose bounds `rest` of the same mesh. A pose whose bone
/// translations or scale disagree with the mesh's inverse-bind matrices (an FBX in centimetres on a
/// metre rig, 100x or 0.01x) skins every vertex to a finite but absurd place: the box is
/// ordered and finite, yet hundreds of times the model's size or collapsed to a point, so the mesh
/// is drawn off screen and the frustum test then rejects it. Bounds that are not ordered and finite,
/// or that differ from the bind pose by more than animation plausibly explains, are not trusted.
/// `travel` is how far the skeleton's root joint has moved from its bind position, and
/// `characterDiagonal` the size of the whole skeleton: a small part (a head, a hat) of a character
/// that walks or jumps far is judged by where it is on the character, not by how far it went.
[[nodiscard]] inline bool IsPlausibleSkinnedBounds(const Math::Aabb& skinned, const Math::Aabb& rest,
                                               const Math::Vector3 travel = Math::Vector3{},
                                               const float characterDiagonal = 0.0F) noexcept {
    if (!IsOrderedFiniteAabb(skinned)) {
        return false;
    }
    if (!IsOrderedFiniteAabb(rest)) {
        return true; // Nothing sound to compare against; the caller falls back on its own checks.
    }
    const float restDiagonal = Math::Length(rest.max - rest.min);
    if (!std::isfinite(restDiagonal) || restDiagonal <= 1.0e-4F) {
        return true; // A point-sized bind pose has no scale to compare the pose's against.
    }
    const float skinnedDiagonal = Math::Length(skinned.max - skinned.min);
    constexpr float kMinimumSizeRatio = 0.05F; // 20x smaller than the bind pose
    constexpr float kMaximumSizeRatio = 20.0F; // 20x larger than the bind pose
    constexpr float kMaximumCenterDriftInDiagonals = 10.0F;
    if (!std::isfinite(skinnedDiagonal) || skinnedDiagonal < restDiagonal * kMinimumSizeRatio ||
        skinnedDiagonal > restDiagonal * kMaximumSizeRatio) {
        return false;
    }
    const float scale = std::isfinite(characterDiagonal) ? std::max(restDiagonal, characterDiagonal) : restDiagonal;
    const Math::Vector3 shift = Math::IsFinite(travel) ? travel : Math::Vector3{};
    return Math::Length(skinned.GetCenter() - shift - rest.GetCenter()) <= scale * kMaximumCenterDriftInDiagonals;
}

[[nodiscard]] inline Math::Aabb ComputeLightSpaceCameraBounds(const CameraFrustumCorners& cameraCorners,
                                                              const Math::Matrix4x4& lightView) noexcept {
    Math::Vector3 minimum = Math::TransformPoint(lightView, cameraCorners[0]);
    Math::Vector3 maximum = minimum;
    for (std::size_t cornerIndex = 1; cornerIndex < cameraCorners.size(); ++cornerIndex) {
        const Math::Vector3 corner = Math::TransformPoint(lightView, cameraCorners[cornerIndex]);
        minimum.x = std::min(minimum.x, corner.x);
        minimum.y = std::min(minimum.y, corner.y);
        minimum.z = std::min(minimum.z, corner.z);
        maximum.x = std::max(maximum.x, corner.x);
        maximum.y = std::max(maximum.y, corner.y);
        maximum.z = std::max(maximum.z, corner.z);
    }
    return Math::Aabb{minimum, maximum};
}

/// Expands and snaps the XY center of a light-space orthographic box to the shadow-map texel grid.
/// The half extents are widened by one texel on each side before snapping, so the resulting box
/// remains conservative even when the snapped center moves by up to half a texel.
/// Z remains fitted exactly: directional-shadow resolution is only two-dimensional, while the
/// existing padded near/far bounds already protect depth coverage.
[[nodiscard]] inline Math::Aabb StabilizeLightSpaceShadowBounds(const Math::Aabb& fittedBounds, float padding,
                                                               std::uint32_t shadowMapResolution) noexcept {
    const float clampedPadding = std::max(padding, 0.0F);
    const float minimumX = fittedBounds.min.x - clampedPadding;
    const float maximumX = fittedBounds.max.x + clampedPadding;
    const float minimumY = fittedBounds.min.y - clampedPadding;
    const float maximumY = fittedBounds.max.y + clampedPadding;

    const auto stabilizeAxis = [shadowMapResolution](float minimum, float maximum) noexcept {
        const float center = (minimum + maximum) * 0.5F;
        const float halfExtent = (maximum - minimum) * 0.5F;
        if (shadowMapResolution <= 2U || halfExtent <= 0.0F) {
            return std::array<float, 2>{minimum, maximum};
        }

        const float resolution = static_cast<float>(shadowMapResolution);
        const float stabilizedHalfExtent = halfExtent * resolution / (resolution - 2.0F);
        const float texelExtent = (stabilizedHalfExtent * 2.0F) / resolution;
        const float snappedCenter = std::floor(center / texelExtent) * texelExtent;
        return std::array<float, 2>{snappedCenter - stabilizedHalfExtent, snappedCenter + stabilizedHalfExtent};
    };

    const std::array<float, 2> stabilizedX = stabilizeAxis(minimumX, maximumX);
    const std::array<float, 2> stabilizedY = stabilizeAxis(minimumY, maximumY);
    return Math::Aabb{{stabilizedX[0], stabilizedY[0], fittedBounds.min.z - clampedPadding},
                         {stabilizedX[1], stabilizedY[1], fittedBounds.max.z + clampedPadding}};
}

/// A mesh's uploaded GPU buffers, cached by MeshAsset's AssetGuid.
struct MeshGpuResources {
    BufferHandle vertexBuffer;
    BufferHandle indexBuffer;
    std::uint32_t indexCount = 0;
};

[[nodiscard]] inline bool IsValidMeshGpuResources(const MeshGpuResources& resources) noexcept {
    return resources.vertexBuffer != kInvalidBufferHandle && resources.indexBuffer != kInvalidBufferHandle &&
           resources.indexCount > 0U;
}

/// How many indices an item draws. `indexCount == 0` on the item means the mesh's whole index
/// buffer - the shape every item had before meshes could be split into surfaces - so the answer is
/// the uploaded buffer's own count.
[[nodiscard]] inline std::uint32_t ResolveItemIndexCount(const RenderItem& item,
                                                     const MeshGpuResources& meshResources) noexcept {
    return item.indexCount == 0U ? meshResources.indexCount : item.indexCount;
}

/// Where an item's index range begins. Only meaningful together with ResolveItemIndexCount: an
/// item that draws the whole buffer starts at zero by definition.
[[nodiscard]] inline std::uint32_t ResolveItemFirstIndex(const RenderItem& item) noexcept {
    return item.indexCount == 0U ? 0U : item.firstIndex;
}

/// Renderer-owned primitive draw data. It deliberately contains no AssetHandle: primitive
/// geometry is immutable renderer cache data, while authored kind/color remain ECS component state.
/// A primitive's MATERIAL reference is a plain GUID here for the same reason - the handle that
/// keeps that material loaded for the frame lives in `primitiveMaterialHandles`, keyed by this
/// GUID, because AssetHandle has no default constructor and a draw item must be aggregate-
/// initialisable without an asset manager.
struct PrimitiveRenderItem {
    Math::Matrix4x4 worldMatrix;
    Scene::PrimitiveMeshKind kind = Scene::PrimitiveMeshKind::Cube;
    Math::Vector3 baseColor{};
    float sortDepth = 0.0F;
    /// 1 solid, 0 invisible. SurfaceInstance transparency inverted, times a Self fade.
    float opacity = 1.0F;
    /// Set for an imported mesh drawn without a material (see ExtractUnmaterialedMeshItems):
    /// the geometry then comes from that mesh asset instead of the built-in `kind`. The mesh stays
    /// loaded through `unmaterialedMeshHandles` for as long as an item can name it.
    Asset::AssetGuid meshGuid = Asset::kInvalidAssetGuid;
    const Asset::MeshAsset* mesh = nullptr;
    /// Set for a skinned mesh posed by a skeleton this frame: that entity's own vertex buffer.
    const MeshGpuResources* skinned = nullptr;
    /// The material this primitive is shaded with, or kInvalidAssetGuid for the built-in lit
    /// material (kDefaultLitMaterial). Only authored primitives set this; the unmaterialed-mesh
    /// items above leave it unset, so they draw through the same default material a primitive with
    /// no material assigned does.
    Asset::AssetGuid materialGuid = Asset::kInvalidAssetGuid;
    /// RenderInstance layers this item is on; 1 when the entity has no RenderInstance. Same value,
    /// same meaning and same default as RenderItem::renderLayers - the lit shader reads it for
    /// reflection-probe layer filtering.
    std::uint32_t renderLayers = 1U;
    /// First index in the index buffer for this surface draw.
    std::uint32_t firstIndex = 0U;
    /// Number of indices for this surface draw, or 0U to draw the whole index buffer.
    std::uint32_t indexCount = 0U;
};

/// The material a primitive with no authored material is shaded with, and the same one an imported
/// mesh with no material of its own draws through. It is a plain MaterialAsset so the PBR path
/// has exactly one input type: neutral white albedo, fully dielectric, mid roughness. `baseColor`
/// on the primitive replaces the albedo, which is why this stays white rather than grey - a
/// tinted default would silently darken every primitive whose author never touched the colour.
inline const Asset::MaterialAsset kDefaultLitMaterial{};

/// Identity of a primitive's placement inputs. Two placements with equal keys must produce equal
/// world matrices and bounds, so every input the extraction reads appears here.
///
/// Exact float equality, matching MeshPlacementKey deliberately rather than using a tolerance:
/// a tolerance would let an object drift arbitrarily far in steps below it, and NaN comparing
/// unequal is the outcome we want twice over - recomputation is what rejects it, and a key that
/// "matched" two NaNs would be claiming a broken transform is unchanged.
struct PrimitivePlacementKey {
    Math::Vector3 worldPosition{};
    Math::Quaternion worldRotation{};
    Math::Vector3 worldScale{};
    Scene::PrimitiveMeshKind kind = Scene::PrimitiveMeshKind::Cube;

    [[nodiscard]] bool Matches(const PrimitivePlacementKey& other) const noexcept {
        // Kind first: a single enum compare, and the field whose change invalidates the geometry
        // wholesale, so it rejects earliest for least work.
        return kind == other.kind && worldPosition.x == other.worldPosition.x &&
               worldPosition.y == other.worldPosition.y && worldPosition.z == other.worldPosition.z &&
               worldRotation.x == other.worldRotation.x && worldRotation.y == other.worldRotation.y &&
               worldRotation.z == other.worldRotation.z && worldRotation.w == other.worldRotation.w &&
               worldScale.x == other.worldScale.x && worldScale.y == other.worldScale.y &&
               worldScale.z == other.worldScale.z;
    }
};

/// A cached primitive placement. `placed` false records a REJECTION - a non-finite transform, an
/// unnormalizable rotation, degenerate bounds - which is worth caching exactly as much as a
/// success: it costs the same recompute to rediscover, every frame, forever.
struct PrimitivePlacementCacheEntry {
    PrimitivePlacementKey key{};
    Math::Matrix4x4 worldMatrix{};
    Math::Aabb worldBounds{};
    bool placed = false;
    std::uint64_t lastSeenFrame = 0U;
};

/// CPU-expanded particle vertex consumed by the minimal built-in particle pipeline. The four
/// color floats carry a stable warm tint plus lifetime-derived alpha; keeping this as a private
/// renderer DTO prevents particle authoring data from crossing the RHI boundary.
struct ParticleVertex {
    Math::Vector3 position{};
    float red = 1.0F;
    float green = 0.45F;
    float blue = 0.08F;
    float alpha = 1.0F;
};

/// CPU-expanded vertex consumed by the built-in UI overlay pipeline (ui_overlay.glsl) - one
/// screen-space position/texcoord pair plus a per-vertex tint, matching UI::UIQuad's own field
/// shape directly (kept as a private renderer DTO for the same reason ParticleVertex is).
struct UIVertex {
    float x = 0.0F;
    float y = 0.0F;
    float u = 0.0F;
    float v = 0.0F;
    float red = 1.0F;
    float green = 1.0F;
    float blue = 1.0F;
    float alpha = 1.0F;
};

/// Why a material's graph could not be applied. Kept as stable strings because they are logged and
/// compared (see Renderer3D::Impl::ReportGraphFailure).
inline constexpr const char* kGraphReasonUnreadable = "graph file missing or unreadable";
inline constexpr const char* kGraphReasonCompileFailed = "graph failed to compile";
inline constexpr const char* kGraphReasonMarkerMissing = "shader has no AE_MATERIAL_GRAPH_DECLARATIONS marker";
/// Upper bound on cached graph programs. Each graph save produces a new snippet and therefore a new
/// program; without a bound an editing session keeps one linked program per save alive.
inline constexpr std::size_t kMaxGraphPrograms = 64U;

/// SSBO slots the instanced lit variant reads its per-instance transforms from. These mirror the
/// `layout(std430, binding = N)` lines in lit_shadowed_3d.glsl's AE_INSTANCED block; the two must
/// agree, and a source-level test in the shader suite pins the shader half.
inline constexpr std::uint32_t kInstanceTransformSlot = 0U;
inline constexpr std::uint32_t kInstanceNormalTransformSlot = 1U;
inline constexpr std::uint32_t kInstanceBaseSlot = 2U;
inline constexpr std::uint32_t kInstanceVisibleIndexSlot = 3U;
inline constexpr std::uint32_t kClusteredLightSlot = 4U;
inline constexpr std::uint32_t kClusteredCellSlot = 5U;
inline constexpr std::uint32_t kClusteredIndexSlot = 6U;

/// The most instances one frame may upload. Bounds the per-frame upload the same way
/// kMaximumParticleGpuDrawCommands bounds particles; a batch that would exceed it is recorded
/// per-object instead, which is slower but never wrong.
inline constexpr std::size_t kMaximumInstancesPerFrame = 262'144U;

/// Whether a material's vertex source actually implements the instancing contract.
///
/// Deliberately a source-text check rather than a flag on MaterialAsset: a flag would let a
/// material CLAIM instancing support that its shader does not implement, and the failure mode for
/// that lie is silent (every instance drawn at the first one's transform). The source either reads
/// the instance buffer or it does not, and that is the only thing worth trusting here.
[[nodiscard]] inline bool VertexSourceSupportsInstancing(const std::string_view vertexSource) noexcept {
    return vertexSource.contains("uInstanceBaseIndex") &&
           vertexSource.contains("gl_InstanceID");
}

inline constexpr std::size_t kMaximumParticleGpuDrawCommands = 32'768U;
inline constexpr std::size_t kParticleVerticesPerCommand = 6U;
inline constexpr float kParticleHalfExtent = 0.05F;

inline constexpr std::size_t kMaximumUIQuads = 32'768U;
inline constexpr std::size_t kUIVerticesPerQuad = 6U;

/// A material's manager-owned linked program plus its resolved texture handles, cached by
/// MaterialAsset's AssetGuid. `program` owns its linked pipeline through ShaderManager;
/// Renderer3D only retains a shared reference and must never destroy that pipeline directly.
/// The source GUIDs let AssetReloaded events invalidate exactly the materials that reference a
/// changed vertex or fragment shader. Texture handles are never kInvalidTextureHandle once
/// cached — an unset MaterialAsset texture GUID resolves to one of Renderer3D's two
/// fallback textures (see ResolveTextureGpuHandle()'s doc comment).
struct MaterialGpuResources {
    std::shared_ptr<Shader::ShaderProgram> program;
    /// True only when this material's own vertex source actually declares the instancing
    /// contract. Instancing is OPT-IN per material and DETECTED, never assumed: material shaders
    /// come from `.aeshader` assets a project authors, so most of them know nothing about
    /// gl_InstanceID. Drawing such a material with instanceCount > 1 would not fail - it would
    /// silently stack every instance on top of the first one's uModel, which looks like missing
    /// objects rather than like a bug in the renderer.
    bool supportsInstancing = false;
    Asset::AssetGuid vertexShaderGuid;
    Asset::AssetGuid fragmentShaderGuid;
    Asset::AssetGuid albedoTextureGuid;
    Asset::AssetGuid normalTextureGuid;
    Asset::AssetGuid aoTextureGuid;
    Asset::AssetGuid metallicRoughnessTextureGuid;
    Asset::AssetGuid emissiveTextureGuid;
    TextureHandle albedoTexture;
    TextureHandle normalTexture;
    TextureHandle aoTexture;
    TextureHandle metallicRoughnessTexture;
    TextureHandle emissiveTexture;
    /// Depth-write off, source-alpha blend. Used when SurfaceInstance3D fades the mesh or draws
    /// an overlay; the ordinary program stays opaque so solid draws keep early-z.
    std::shared_ptr<Shader::ShaderProgram> blendedProgram;
    /// Same lit source with the alpha-cutout test compiled out and early_fragment_tests declared,
    /// so an opaque draw rejects hidden fragments before shading them instead of after. Only built
    /// for materials that never cut out (alphaCutoff <= 0), which is what makes dropping the test
    /// correct; every other material keeps `program`.
    std::shared_ptr<Shader::ShaderProgram> earlyZProgram{};
    /// The depth program that builds this material's shadow from the surface its graph actually
    /// draws: World Offset moves the vertex, so the plain shadow program would cast the shadow of
    /// a shape the object no longer has. Null for every material whose graph does not write that
    /// pin, which keeps them on the shared program the pass instances.
    std::shared_ptr<Shader::ShaderProgram> shadowProgram{};
    /// A material graph's extra texture slots (not the material's own maps): the lit map unit each one is read
    /// from, its name (a Scene Capture with that slot name supplies the picture) and the texture it falls back to.
    struct GraphSlotBinding final {
        std::string name;
        std::uint32_t unit = 0U;
        TextureHandle texture = kInvalidTextureHandle;
    };
    std::vector<GraphSlotBinding> graphSlots{};
    /// The graph's named values with what this material sets for each (its own, else the graph's), set on the program
    /// every time the material is drawn.
    struct GraphParameterValue final {
        std::string uniform;
        Asset::MaterialPinType type = Asset::MaterialPinType::Float;
        std::array<float, 4> value{};
    };
    std::vector<GraphParameterValue> graphParameters{};
    /// The graph the material ASSIGNED (kInvalidAssetGuid when it has none), whether or not it
    /// compiled, and the graph this entry's program was actually built from (invalid on the plain
    /// lit fallback). Both are tracked so a graph reload can drop the materials that named it, and
    /// so the fallback stays visible in the frame diagnostics instead of being a silent success.
    Asset::AssetGuid assignedGraphGuid = Asset::kInvalidAssetGuid;
    Asset::AssetGuid shaderGraphGuid = Asset::kInvalidAssetGuid;
    bool graphCompileFailed = false;
};

/// Picks the program a material draws with. `blended` is true for anything that must not write
/// depth - a fading SurfaceInstance, a SurfaceInstance overlay, or a primitive drawn at partial
/// opacity - and is a plain flag rather than a RenderItem so the primitive path (which has no
/// RenderItem) resolves it through the same rule the mesh path does.
[[nodiscard]] inline Shader::ShaderProgram* MeshColorProgram(const MaterialGpuResources& resources,
                                                           bool blended) noexcept {
    if (blended) {
        if (resources.blendedProgram == nullptr || !resources.blendedProgram->IsValid()) {
            return nullptr;
        }
        return resources.blendedProgram.get();
    }
    if (resources.earlyZProgram != nullptr && resources.earlyZProgram->IsValid()) {
        return resources.earlyZProgram.get();
    }
    if (resources.program == nullptr || !resources.program->IsValid()) {
        return nullptr;
    }
    return resources.program.get();
}

/// Fixed texture-unit slots used by the built-in lit path: three core material maps, shadow cascades
/// (3-5), reflection-probe faces (6-11), two remaining material maps (12-13), and the world ambient
/// environment map (14). Slot 14 stays within GLES3's minimum 16 fragment texture units (0-15).
constexpr std::uint32_t kAlbedoTextureSlot = 0;
constexpr std::uint32_t kNormalTextureSlot = 1;
constexpr std::uint32_t kAoTextureSlot = 2;
constexpr std::uint32_t kMetallicRoughnessTextureSlot = 12;
constexpr std::uint32_t kEmissiveTextureSlot = 13;
constexpr std::uint32_t kAmbientEnvironmentTextureSlot = 14U;

/// Slot the directional-light shadow map is bound to for the main color pass (Increment 26) —
/// the next slot after the three material texture slots above, following the same fixed-constant
/// convention.
constexpr std::uint32_t kShadowMapTextureSlot = 3U;

/// The render layers the main view draws. Every layer, because CameraComponent carries no layer
/// filter yet - when it grows one, this becomes the camera's mask and the decal pass already tests
/// its decals against it. Until then a decal whose cullMask omits EVERY layer is the only decal the
/// main view cannot see, which is exactly what an authored mask that matches nothing means.
constexpr std::uint32_t kMainViewReceiverLayerMask = 0xFFFFFFFFU;

// The renderer always clears its scene target. Desktop uses HDR RGBA16F while Android uses the
// GLES3-safe RGBA8 variant below. This neutral charcoal is the intentional empty-scene environment
// baseline; it is not an editor overlay and never counts as primitive presentation evidence in the
// real-GL fixture tests.
constexpr std::array<float, 4> kDefaultSceneClearColor{0.050F, 0.050F, 0.050F, 1.0F};
// Select HDR RGBA16Float whenever the active RHI backend advertises half-float color-attachment
// renderability (all desktop GL 3.3+, Vulkan, Null model, and modern Android GPUs exposing
// GL_EXT_color_buffer_float / GL_EXT_color_buffer_half_float), falling back to core RGBA8Unorm
// only on constrained ES 3.0 implementations without float render target extensions.
[[nodiscard]] inline TextureFormat SceneColorTargetFormat(
    const IRenderDevice& renderDevice,
    const Platform::RendererProfile effectiveProfile = Platform::RendererProfile::ForwardPlus) noexcept {
    if (effectiveProfile == Platform::RendererProfile::Compatibility) {
        return TextureFormat::RGBA8Unorm;
    }
    return renderDevice.GetCapabilities().halfFloatColorTargets != RenderFeatureSupport::Unsupported
               ? TextureFormat::RGBA16Float
               : TextureFormat::RGBA8Unorm;
}
constexpr std::size_t kShadowCascadeCount = 3;
constexpr std::uint32_t kShadowCascadeFirstTextureSlot = kShadowMapTextureSlot;
constexpr std::uint32_t kReflectionProbeFirstTextureSlot = 6U;
constexpr std::uint32_t kReflectionProbeSecondaryTextureSlot = 7U;
constexpr std::uint32_t kBrdfLutTextureSlot = 8U;
constexpr std::uint32_t kSkyTextureSlot = 1U;
constexpr std::uint32_t kToneMappingLutTextureSlot = 2U;
constexpr std::uint32_t kToneMappingFroxelFogTextureSlot = 9U;
constexpr std::uint32_t kToneMappingSsaoTextureSlot = 14U;
constexpr std::uint32_t kToneMappingContactShadowTextureSlot = 11U;
constexpr std::uint32_t kToneMappingSsrTextureSlot = 12U;
constexpr std::uint32_t kToneMappingBloomTextureSlot = 13U;

[[nodiscard]] inline std::vector<std::uint8_t> BuildBrdfLutRgba8(const std::uint32_t size = 64U) {
    constexpr std::uint32_t kSamples = 32U;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size * 4U, 255U);
    const auto radicalInverseVdc = [](std::uint32_t bits) noexcept -> float {
        bits = (bits << 16U) | (bits >> 16U);
        bits = ((bits & 0x55555555U) << 1U) | ((bits & 0xAAAAAAAAU) >> 1U);
        bits = ((bits & 0x33333333U) << 2U) | ((bits & 0xCCCCCCCCU) >> 2U);
        bits = ((bits & 0x0F0F0F0FU) << 4U) | ((bits & 0xF0F0F0F0U) >> 4U);
        bits = ((bits & 0x00FF00FFU) << 8U) | ((bits & 0xFF00FF00U) >> 8U);
        return static_cast<float>(bits) * 2.3283064365386963e-10F;
    };
    const auto geometrySchlickIbl = [](const float nDotV, const float roughness) noexcept -> float {
        const float k = (roughness * roughness) * 0.5F;
        return nDotV / std::max(nDotV * (1.0F - k) + k, 1.0e-5F);
    };
    for (std::uint32_t y = 0U; y < size; ++y) {
        const float roughness =
            std::clamp((static_cast<float>(y) + 0.5F) / static_cast<float>(size), 0.02F, 1.0F);
        const float alpha = roughness * roughness;
        const float alpha2 = alpha * alpha;
        for (std::uint32_t x = 0U; x < size; ++x) {
            const float nDotV =
                std::clamp((static_cast<float>(x) + 0.5F) / static_cast<float>(size), 0.01F, 1.0F);
            const Math::Vector3 view{std::sqrt(std::max(1.0F - nDotV * nDotV, 0.0F)), 0.0F, nDotV};
            float accumA = 0.0F;
            float accumB = 0.0F;
            for (std::uint32_t sampleIdx = 0U; sampleIdx < kSamples; ++sampleIdx) {
                const float xi1 = static_cast<float>(sampleIdx) / static_cast<float>(kSamples);
                const float xi2 = radicalInverseVdc(sampleIdx);
                const float phi = 2.0F * Math::kPi * xi1;
                const float cosTheta =
                    std::sqrt(std::max((1.0F - xi2) / (1.0F + (alpha2 - 1.0F) * xi2), 0.0F));
                const float sinTheta = std::sqrt(std::max(1.0F - cosTheta * cosTheta, 0.0F));
                const Math::Vector3 half{std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta};
                const float vDotH = std::max(Math::Dot(view, half), 0.0F);
                const Math::Vector3 lightDir = half * (2.0F * vDotH) - view;
                const float nDotL = std::max(lightDir.z, 0.0F);
                const float nDotH = std::max(half.z, 1.0e-5F);
                if (nDotL > 0.0F) {
                    const float g = geometrySchlickIbl(nDotV, roughness) * geometrySchlickIbl(nDotL, roughness);
                    const float gVis = (g * vDotH) / std::max(nDotH * nDotV, 1.0e-5F);
                    const float fc = std::pow(std::clamp(1.0F - vDotH, 0.0F, 1.0F), 5.0F);
                    accumA += (1.0F - fc) * gVis;
                    accumB += fc * gVis;
                }
            }
            const float scale = std::clamp(accumA / static_cast<float>(kSamples), 0.0F, 1.0F);
            const float bias = std::clamp(accumB / static_cast<float>(kSamples), 0.0F, 1.0F);
            const std::size_t idx = (static_cast<std::size_t>(y) * size + x) * 4U;
            pixels[idx + 0U] = static_cast<std::uint8_t>(std::lround(scale * 255.0F));
            pixels[idx + 1U] = static_cast<std::uint8_t>(std::lround(bias * 255.0F));
            pixels[idx + 2U] = 0U;
            pixels[idx + 3U] = 255U;
        }
    }
    return pixels;
}

// Phase 2b post-process defaults. User-facing SSAO radius, intensity, power, and sample quality live
// in PostProcessSettings; without a WorldEnvironment the renderer keeps bloom's legacy hard knee.
constexpr float kBloomThreshold = 1.0F;
constexpr float kBloomSoftKnee = 0.0F;
constexpr std::uint32_t kDefaultBloomMipCount = 1U;
constexpr std::uint32_t kMaximumBloomMipCount = Scene::kMaximumWorldEnvironmentBloomMipCount;
constexpr float kSsaoBias = 0.025F;
constexpr std::array<std::int32_t, 3U> kSsaoSamplesPerQuality{4, 8, 12};

[[nodiscard]] constexpr std::uint32_t HalfExtent(const std::uint32_t extent) noexcept {
    return std::max(1U, extent / 2U);
}

[[nodiscard]] constexpr std::uint32_t MaximumBloomMipCountForTarget(const std::uint32_t targetWidth,
                                                                         const std::uint32_t targetHeight) noexcept {
    std::uint32_t width = HalfExtent(targetWidth);
    std::uint32_t height = HalfExtent(targetHeight);
    std::uint32_t count = 1U;
    while (count < kMaximumBloomMipCount && (width > 1U || height > 1U)) {
        width = HalfExtent(width);
        height = HalfExtent(height);
        ++count;
    }
    return count;
}

using ShadowCascadeMatrices = std::array<Math::Matrix4x4, kShadowCascadeCount>;
using ShadowCascadeSplits = std::array<float, kShadowCascadeCount>;

struct LightUniformNames {
    std::string type;
    std::string position;
    std::string direction;
    std::string color;
    std::string intensity;
    std::string range;
    std::string spotAngleDegrees;
    std::string cullMask;
    std::string specular;
    std::string areaParams;
    std::string axisX;
    std::string axisY;
};

struct FogVolumeUniformNames {
    std::string position;
    std::string axisX;
    std::string axisY;
    std::string axisZ;
    std::string scale;
    std::string size;
    std::string albedo;
    std::string emission;
    std::string density;
    std::string heightFalloff;
    std::string edgeFade;
    std::string shape;
};

struct RendererUniformNames {
    std::array<LightUniformNames, kMaxLights> lights{};
    std::array<FogVolumeUniformNames, Scene::kMaximumFogVolumesPerFrame> fogVolumes{};
    std::string legacyLightSpaceMatrix;
    std::array<std::string, kShadowCascadeCount> lightSpaceMatrices{};
    std::array<std::string, kShadowCascadeCount> shadowCascadeSplits{};
    std::array<std::string, kShadowCascadeCount> shadowMapTextures{};
    std::array<std::string, kShadowCascadeCount> shadowPasses{};
    // Tier 2.3: one cube uniform (slots 7..11, once the other five faces, are now unused).
    std::string reflectionProbeCube;
    // Increment 32: the per-light atlas shadow contract, indexed by uLights[] slot exactly like
    // the shader's own fixed-size arrays. A spot light reads one matrix + one rect; a point light
    // reads six cube rects, at [lightIndex * 6 + faceIndex].
    std::array<std::string, kMaxShadowedLights> lightShadowMatrices{};
    std::array<std::string, kMaxShadowedLights> lightShadowTileRects{};
    std::array<std::string, kMaxShadowedLights> lightShadowEnabled{};
    std::array<std::string, kMaxShadowedLights> lightShadowDepthRanges{};
    std::array<std::string, kMaxShadowTiles> lightShadowCubeRects{};
    std::array<std::string, kMaxLights> lightShadowSlots{};
    std::array<std::string, 9U> giShL2{};
    std::string shadowAtlasTexelSize;

    RendererUniformNames() : legacyLightSpaceMatrix("uLightSpaceMatrix") {
        for (std::size_t lightIndex = 0; lightIndex < kMaxLights; ++lightIndex) {
            const std::string indexStr = std::to_string(lightIndex);
            const std::string prefix = "uLights[" + indexStr + "].";
            lights[lightIndex] = LightUniformNames{
                prefix + "type", prefix + "position", prefix + "direction", prefix + "color",
                prefix + "intensity", prefix + "range", prefix + "spotAngleDegrees",
                prefix + "cullMask", prefix + "specular",
                "uLightAreaParams[" + indexStr + "]",
                "uLightAxisX[" + indexStr + "]",
                "uLightAxisY[" + indexStr + "]"};
        }
        for (std::size_t shIndex = 0; shIndex < 9U; ++shIndex) {
            giShL2[shIndex] = "uGiShL2[" + std::to_string(shIndex) + "]";
        }
        for (std::size_t volumeIndex = 0; volumeIndex < Scene::kMaximumFogVolumesPerFrame; ++volumeIndex) {
            const std::string prefix = "uFogVolumes[" + std::to_string(volumeIndex) + "].";
            fogVolumes[volumeIndex] = FogVolumeUniformNames{
                prefix + "position", prefix + "axisX", prefix + "axisY", prefix + "axisZ", prefix + "scale",
                prefix + "size", prefix + "albedo", prefix + "emission", prefix + "density",
                prefix + "heightFalloff", prefix + "edgeFade", prefix + "shape"};
        }
        for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
            const std::string index = std::to_string(cascadeIndex);
            lightSpaceMatrices[cascadeIndex] = "uLightSpaceMatrices[" + index + "]";
            shadowCascadeSplits[cascadeIndex] = "uShadowCascadeSplits[" + index + "]";
            shadowMapTextures[cascadeIndex] = "uShadowMapTextures[" + index + "]";
            shadowPasses[cascadeIndex] = "DirectionalShadowCascade" + index;
        }
        reflectionProbeCube = "uReflectionProbeCube";
        for (std::size_t lightSlot = 0; lightSlot < kMaxShadowedLights; ++lightSlot) {
            const std::string index = std::to_string(lightSlot);
            lightShadowMatrices[lightSlot] = "uLightShadowMatrices[" + index + "]";
            lightShadowTileRects[lightSlot] = "uLightShadowTileRects[" + index + "]";
            lightShadowEnabled[lightSlot] = "uLightShadowEnabled[" + index + "]";
            lightShadowDepthRanges[lightSlot] = "uLightShadowDepthRange[" + index + "]";
        }
        for (std::size_t lightIndex = 0; lightIndex < kMaxLights; ++lightIndex) {
            lightShadowSlots[lightIndex] = "uLightShadowSlot[" + std::to_string(lightIndex) + "]";
        }
        for (std::size_t tileSlot = 0; tileSlot < kMaxShadowTiles; ++tileSlot) {
            lightShadowCubeRects[tileSlot] = "uLightShadowCubeRects[" + std::to_string(tileSlot) + "]";
        }
        shadowAtlasTexelSize = "uShadowAtlasTexelSize";
    }
};

[[nodiscard]] inline const RendererUniformNames& GetRendererUniformNames() {
    static const RendererUniformNames names;
    return names;
}

[[nodiscard]] inline float SanitizeFiniteNonNegative(float value, float fallback, std::string_view name) noexcept {
    const bool finite = std::isfinite(value);
    AE_ASSERT(finite);
    if (!finite) {
        AE_ERROR("Renderer3D: {} must be finite; using {}", name, fallback);
        return fallback;
    }
    return std::max(value, 0.0F);
}

[[nodiscard]] inline float SanitizeFiniteClamped(float value, float fallback, float minimum, float maximum,
                                              std::string_view name) noexcept {
    const bool finite = std::isfinite(value);
    AE_ASSERT(finite);
    if (!finite) {
        AE_ERROR("Renderer3D: {} must be finite; using {}", name, fallback);
        return fallback;
    }
    return std::clamp(value, minimum, maximum);
}

[[nodiscard]] inline ShadowCascadeSplits ComputeCascadeSplits(float nearPlane, float farPlane,
                                                              float splitLambda) noexcept {
    const bool validPlanes = std::isfinite(nearPlane) && nearPlane > 0.0F && std::isfinite(farPlane) &&
                              farPlane > nearPlane;
    const bool validLambda = std::isfinite(splitLambda);
    AE_ASSERT(validPlanes && validLambda);
    if (!validPlanes) {
        AE_ERROR("Renderer3D: ComputeCascadeSplits received invalid shadow clip planes");
        return ShadowCascadeSplits{};
    }
    if (!validLambda) {
        AE_ERROR("Renderer3D: ComputeCascadeSplits received a non-finite split lambda; using 0.5");
    }
    ShadowCascadeSplits splits{};
    const float clampedLambda = std::clamp(validLambda ? splitLambda : 0.5F, 0.0F, 1.0F);
    float previousSplit = nearPlane;
    for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
        if (cascadeIndex + 1U == kShadowCascadeCount) {
            splits[cascadeIndex] = farPlane;
            break;
        }
        const float progress = static_cast<float>(cascadeIndex + 1U) / static_cast<float>(kShadowCascadeCount);
        const float uniformSplit = nearPlane + (farPlane - nearPlane) * progress;
        const float logarithmicSplit = nearPlane * std::pow(farPlane / nearPlane, progress);
        const float rawSplit = uniformSplit * (1.0F - clampedLambda) + logarithmicSplit * clampedLambda;
        splits[cascadeIndex] = std::clamp(rawSplit, std::nextafter(previousSplit, farPlane), farPlane);
        previousSplit = splits[cascadeIndex];
    }
    return splits;
}

[[nodiscard]] inline bool AreCascadeSplitsValid(const ShadowCascadeSplits& splits, float nearPlane,
                                             float farPlane) noexcept {
    const float maxAllowed = farPlane + std::max(1.0e-4F, std::abs(farPlane) * 1.0e-5F);
    float previousSplit = nearPlane;
    for (const float split : splits) {
        if (!std::isfinite(split) || split <= previousSplit || split > maxAllowed) {
            return false;
        }
        previousSplit = split;
    }
    return true;
}

[[nodiscard]] inline CameraFrustumCorners ComputeCascadeFrustumCorners(
    const CameraFrustumCorners& fullCameraCorners, float nearRatio, float farRatio) noexcept {
    CameraFrustumCorners cascadeCorners{};
    for (std::size_t cornerIndex = 0; cornerIndex < 4; ++cornerIndex) {
        const Math::Vector3 nearCorner = fullCameraCorners[cornerIndex];
        const Math::Vector3 farCorner = fullCameraCorners[cornerIndex + 4U];
        cascadeCorners[cornerIndex] = nearCorner + (farCorner - nearCorner) * nearRatio;
        cascadeCorners[cornerIndex + 4U] = nearCorner + (farCorner - nearCorner) * farRatio;
    }
    return cascadeCorners;
}

/// 1x1 RGBA8Unorm pixel data for the two fallback textures created once per Renderer3D
/// instance (see Impl::fallbackWhiteTexture/fallbackNormalTexture's own doc comments).
constexpr std::array<std::uint8_t, 4> kWhitePixel{0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::array<std::uint8_t, 4> kFlatNormalPixel{0x80, 0x80, 0xFF, 0xFF};

/// Translates a loaded TextureAsset's format into the RHI's own TextureFormat (a
/// deliberately separate enum — see Asset::TextureAssetFormat's own doc comment for why). Asset
/// textures never use Depth32Float (that's only ever created directly as a GPU render target), so
/// this mapping is exhaustive over Asset::TextureAssetFormat's two enumerators.
[[nodiscard]] inline TextureFormat ToRenderTextureFormat(Asset::TextureAssetFormat format) noexcept {
    switch (format) {
        case Asset::TextureAssetFormat::RGBA8Unorm:
            return TextureFormat::RGBA8Unorm;
        case Asset::TextureAssetFormat::RGBA16Float:
            return TextureFormat::RGBA16Float;
    }
    AE_ASSERT(false && "Unhandled Asset::TextureAssetFormat");
    return TextureFormat::RGBA8Unorm;
}

[[nodiscard]] inline TextureColorSpace ToRenderTextureColorSpace(
    Asset::TextureAssetColorSpace colorSpace) noexcept {
    switch (colorSpace) {
        case Asset::TextureAssetColorSpace::Linear:
            return TextureColorSpace::Linear;
        case Asset::TextureAssetColorSpace::Srgb:
            return TextureColorSpace::Srgb;
    }
    AE_ASSERT(false && "Unhandled Asset::TextureAssetColorSpace");
    return TextureColorSpace::Linear;
}

[[nodiscard]] inline std::optional<TextureFormat> ToRenderTranscodeFormat(
    const Asset::TextureTranscodeTarget target) noexcept {
    switch (target) {
        case Asset::TextureTranscodeTarget::Rgba8Unorm:
            return TextureFormat::RGBA8Unorm;
        case Asset::TextureTranscodeTarget::Bc1Rgb:
            return TextureFormat::BC1RGB;
        case Asset::TextureTranscodeTarget::Bc3Rgba:
            return TextureFormat::BC3RGBA;
        case Asset::TextureTranscodeTarget::Bc7Rgba:
            return TextureFormat::BC7RGBA;
        case Asset::TextureTranscodeTarget::Etc2Rgb:
            return TextureFormat::ETC2RGB8;
        case Asset::TextureTranscodeTarget::Etc2Rgba:
            return TextureFormat::ETC2RGBA8;
        case Asset::TextureTranscodeTarget::Astc4x4Rgba:
            return TextureFormat::ASTC4x4RGBA;
    }
    return std::nullopt;
}

[[nodiscard]] inline bool BuildTextureAssetUpload(const Asset::TextureAsset& textureAsset,
                                               IRenderDevice& renderDevice,
                                               TextureDesc& outDesc,
                                               std::vector<std::byte>& outUploadData) {
    const TextureColorSpace colorSpace = ToRenderTextureColorSpace(textureAsset.colorSpace);
    if (textureAsset.payloadEncoding == Asset::TexturePayloadEncoding::RawPixels) {
        std::size_t uploadByteCount = textureAsset.pixels.size();
        const std::size_t maximumUploadBytes = std::vector<std::byte>{}.max_size();
        for (const Asset::TextureMipLevel& mipLevel : textureAsset.mipLevels) {
            if (mipLevel.pixels.size() > maximumUploadBytes - uploadByteCount) {
                return false;
            }
            uploadByteCount += mipLevel.pixels.size();
        }
        std::vector<std::byte> uploadData;
        uploadData.reserve(uploadByteCount);
        uploadData.insert(uploadData.end(), textureAsset.pixels.begin(), textureAsset.pixels.end());
        for (const Asset::TextureMipLevel& mipLevel : textureAsset.mipLevels) {
            uploadData.insert(uploadData.end(), mipLevel.pixels.begin(), mipLevel.pixels.end());
        }
        const TextureDesc desc{textureAsset.width, textureAsset.height,
                                  ToRenderTextureFormat(textureAsset.format),
                                  static_cast<std::uint32_t>(textureAsset.mipLevels.size() + 1U), colorSpace};
        if (!ValidateTextureUpload(desc, uploadData)) {
            return false;
        }
        outDesc = desc;
        outUploadData = std::move(uploadData);
        return true;
    }
    if (textureAsset.payloadEncoding != Asset::TexturePayloadEncoding::BasisUniversalKtx2) {
        return false;
    }

    Asset::TextureCompressionInfo compressionInfo;
    if (!Asset::GetTextureCompressionInfo(textureAsset, compressionInfo)) {
        return false;
    }
    const std::array<Asset::TextureTranscodeTarget, 5U> opaqueTargets{
        Asset::TextureTranscodeTarget::Bc7Rgba,
        Asset::TextureTranscodeTarget::Bc1Rgb,
        Asset::TextureTranscodeTarget::Bc3Rgba,
        Asset::TextureTranscodeTarget::Etc2Rgb,
        Asset::TextureTranscodeTarget::Astc4x4Rgba};
    const std::array<Asset::TextureTranscodeTarget, 4U> alphaTargets{
        Asset::TextureTranscodeTarget::Bc7Rgba,
        Asset::TextureTranscodeTarget::Bc3Rgba,
        Asset::TextureTranscodeTarget::Astc4x4Rgba,
        Asset::TextureTranscodeTarget::Etc2Rgba};
    const auto tryTarget = [&](const Asset::TextureTranscodeTarget target) {
        const std::optional<TextureFormat> format = ToRenderTranscodeFormat(target);
        if (!format.has_value() || !renderDevice.SupportsTextureFormat(*format, colorSpace)) {
            return false;
        }
        Asset::TextureTranscodedMipChain transcoded;
        if (!Asset::TranscodeTextureAsset(textureAsset, target, transcoded)) {
            return false;
        }
        const TextureDesc desc{transcoded.width, transcoded.height, *format, transcoded.mipLevels, colorSpace};
        if (!ValidateTextureUpload(desc, transcoded.pixels)) {
            return false;
        }
        outDesc = desc;
        outUploadData = std::move(transcoded.pixels);
        return true;
    };
    if (compressionInfo.hasAlpha) {
        for (const Asset::TextureTranscodeTarget target : alphaTargets) {
            if (tryTarget(target)) {
                return true;
            }
        }
    } else {
        for (const Asset::TextureTranscodeTarget target : opaqueTargets) {
            if (tryTarget(target)) {
                return true;
            }
        }
    }

    // Portable data is useful on every backend, even when that backend has no block-compressed
    // target. Keep all KTX2 mip levels and let the regular RGBA upload path provide the fallback.
    return tryTarget(Asset::TextureTranscodeTarget::Rgba8Unorm);
}

/// Finds the first active Directional light in `lights` for the shadow depth pre-pass (Increment
/// 26) — Point/Spot shadows are out of scope this increment (see docs/CODING_STANDARDS.md). A
/// simple linear scan, no sorting: the same first-N-encountered spirit as
/// ILightSystem::ExtractActiveLights() itself, not a distance- or importance-based
/// selection. Returns nullptr if no active (intensity > 0) Directional light exists this frame.
[[nodiscard]] inline const LightData* FindShadowCaster(const LightList& lights) noexcept {
    for (const LightData& light : lights) {
        if (light.type == Scene::LightType::Directional && light.intensity > 0.0F && light.castsShadows) {
            return &light;
        }
    }
    return nullptr;
}

[[nodiscard]] inline bool AreShadowMapTargetsValid(
    const std::array<TextureHandle, kShadowCascadeCount>& shadowMapTargets) noexcept {
    return std::all_of(shadowMapTargets.cbegin(), shadowMapTargets.cend(),
                       [](const TextureHandle target) { return target != kInvalidTextureHandle; });
}

inline void DestroyTextureIfValid(IRenderDevice& renderDevice, const TextureHandle texture) {
    if (texture != kInvalidTextureHandle) {
        renderDevice.DestroyTexture(texture);
    }
}

inline void DestroySamplerIfValid(IRenderDevice& renderDevice, const SamplerHandle sampler) {
    if (sampler != kInvalidSamplerHandle) {
        renderDevice.DestroySampler(sampler);
    }
}

inline void DestroyBufferIfValid(IRenderDevice& renderDevice, const BufferHandle buffer) {
    if (buffer != kInvalidBufferHandle) {
        renderDevice.DestroyBuffer(buffer);
    }
}

/// MeshVertex's binary layout (position, normal, UV, tangent, handedness — see
/// mesh_asset_ae.h), described once here for CreatePipeline(). MeshVertex is a
/// standard-layout aggregate of Math::Vector3 (itself standard-layout) and floats, so offsetof()
/// is well-defined.
inline const std::vector<VertexAttribute>& MeshVertexLayout() {
    static const std::vector<VertexAttribute> layout = {
        VertexAttribute{"POSITION", VertexAttributeFormat::Float3, offsetof(Asset::MeshVertex, position)},
        VertexAttribute{"NORMAL", VertexAttributeFormat::Float3, offsetof(Asset::MeshVertex, normal)},
        VertexAttribute{"TEXCOORD0", VertexAttributeFormat::Float2, offsetof(Asset::MeshVertex, u)},
        VertexAttribute{"TANGENT", VertexAttributeFormat::Float4, offsetof(Asset::MeshVertex, tangent)},
    };
    return layout;
}

/// The three depth-pass instrumentation slots a shadow pass writes to. Directional cascades and
/// atlas tiles report separately: "the cascade batcher merged 200 items into 12 draws" and "one
/// spot light drew 3 objects" are different facts, and averaging them into one number describes
/// neither.
struct ShadowPassCounters {
    std::size_t* batchesRecorded;
    std::size_t* batchedItems;
    std::size_t* instancedDrawCalls;
};

/// Frame-constant uniform data threaded into RecordItems() for every item this frame: the
/// view-projection matrix, the rendering camera's world position (Increment 24 — the view vector
/// a specular term needs), up to kMaxLights active lights (Increment 25 — Point/Spot +
/// multi-light; trailing unused slots hold the "no light" LightData{} sentinel from
/// ILightSystem::ExtractActiveLights()), and the global ambient term. Bundled into one
/// struct — mirroring PipelineDesc's/RenderPassDesc's own precedent for grouping related
/// descriptor data — rather than growing RecordItems's parameter list to six positional
/// parameters. Module-private: never crosses the RHI boundary, unlike PipelineDesc.
struct FrameUniforms {
    Math::Matrix4x4 viewProjection;
    Math::Vector3 viewPosition;
    LightList lights;
    Math::Vector3 ambientColor;
    Math::Vector3 skyAmbient;
    Math::Vector3 groundAmbient;
    Scene::WorldEnvironmentAmbientSource ambientSource = Scene::WorldEnvironmentAmbientSource::Sky;
    TextureHandle ambientEnvironmentTexture = kInvalidTextureHandle;
    bool ambientEnvironmentMapEnabled = false;

    /// Fixed three-cascade directional-shadow contract. A zero cascadeCount is the no-directional
    /// light sentinel; all maps remain cleared to 1.0 and material shaders naturally evaluate lit.
    ShadowCascadeMatrices lightSpaceMatrices{};
    ShadowCascadeSplits cascadeSplits{};
    std::int32_t cascadeCount = 0;
    float cascadeBlendRatio = 0.0F;
    float shadowDistanceFadeRange = 0.0F;
    float shadowBias = 0.0025F;
    float shadowNormalBias = 1.0F;
    float shadowOpacity = 1.0F;
    std::int32_t shadowPcfKernelRadius = 0;

    /// Atlas shadows for this frame, already indexed by `uLights[]` slot. A zero tile rect and a
    /// zero enable flag are the "this slot has no atlas shadow" defaults the shader tests first, so
    /// a light that stopped casting last frame cannot leave a stale tile bound. The cube rects are
    /// indexed [lightIndex * 6 + face] and stay all-zero for spot lights, which never read them.
    std::array<Math::Matrix4x4, kMaxShadowedLights> lightShadowMatrices{};
    std::array<Math::Vector4, kMaxShadowedLights> lightShadowTileRects{};
    std::array<std::int32_t, kMaxShadowedLights> lightShadowEnabled{};
    std::array<Math::Vector2, kMaxShadowedLights> lightShadowDepthRanges{};
    std::array<Math::Vector4, kMaxShadowTiles> lightShadowCubeRects{};
    /// Quality-tier ceiling on lights the shader loops over (Renderer3D::SetScalabilityMode).
    std::size_t activeLightCap = kMaxLights;
    bool clusteredLightingEnabled = false;
    float clusterNear = 0.1F;
    float clusterFar = 1000.0F;
    float viewportWidth = 1.0F;
    float viewportHeight = 1.0F;
    Math::Vector3 giIndirectIrradiance{0.0F, 0.0F, 0.0F};
    /// Per light: 0-based shadow slot + 1, or -1 when the light owns no slot (see lit_shadowed_3d.glsl).
    std::array<std::int32_t, kMaxLights> lightShadowSlots = [] {
        std::array<std::int32_t, kMaxLights> slots{};
        slots.fill(-1);
        return slots;
    }();
    /// True when at least one point light owns a tile. The 24 cube-rect uploads are skipped when it
    /// is false - a spot-only or directional-only frame should not pay 96 float uploads per draw for
    /// an array no light reads. Skipping is safe precisely because `uLightShadowEnabled[]` is still
    /// uploaded every frame and gates every read of those rects.
    bool pointShadowTilesActive = false;
    /// Valid only while at least one light owns a tile this frame. BindMaterialTextures binds
    /// the atlas only when this is valid; every consumer of the slot is gated by
    /// uLightShadowEnabled[] first, so an unbound unit is never sampled.
    TextureHandle shadowAtlasTexture = kInvalidTextureHandle;
    /// 1 / atlas resolution, so the PCF tap spacing has one source of truth instead of a literal in
    /// the shader that silently disagrees with the atlas the renderer actually allocated.
    Math::Vector2 shadowAtlasTexelSize{1.0F / static_cast<float>(kShadowAtlasResolution),
                                          1.0F / static_cast<float>(kShadowAtlasResolution)};

    /// Sky reflections, appended rather than placed beside the other ambient fields so the long
    /// positional aggregate initialiser at the build site keeps meaning what it says. Set right
    /// after that initialiser, exactly like the shadow arrays above.
    bool skyReflectionsLinked = false;
    Math::Vector3 skyReflectionSky{};
    Math::Vector3 skyReflectionHorizon{};
    Math::Vector3 skyReflectionGround{};
    bool isOrthographic = false;
    Math::Vector3 cameraForward{0.0F, 0.0F, -1.0F};
    /// Seconds a material graph's Time node reads (`uGraphTime`). Zero for materials without a graph.
    float graphTimeSeconds = 0.0F;
    std::array<Math::Vector3, 9U> giShL2{};
    bool giShEnabled = false;
    float reflectionProbeMaxMip = 0.0F;
};


struct Renderer3D::Impl {
    IRenderDevice& renderDevice;
    IRenderSystem& renderSystem;
    IMeshRenderer& meshRenderer;
    ICameraSystem& cameraSystem;
    ILightSystem& lightSystem;
    Shader::IShaderManager& shaderManager;
    Asset::IAssetManager& assetManager;
    Asset::IAssetDatabase& assetDatabase;
    Events::IEventSystem& eventSystem;
    const RendererUniformNames& uniformNames;
    std::uint32_t targetWidth;
    std::uint32_t targetHeight;

    /// One complete set of size-dependent offscreen targets, kept so a renderer that alternates
    /// between a few sizes can switch between them instead of reallocating. Each set has six base
    /// targets; optional extra bloom scales are allocated lazily only for sizes that request them.
    ///
    /// This exists because of ViewportManager::RenderAllPanes(): it drives ONE shared
    /// renderer across every pane, resizing it to each pane's pixel size in turn. Without a cache,
    /// a split view of differently-sized panes destroyed and recreated all SIX base textures per
    /// pane per frame, forever - not a warm-up cost, a permanent one. That churn is what the
    /// ViewportManager header documents as "a per-pane cached target pool would avoid".
    ///
    /// Keyed by size rather than by pane, deliberately: the renderer has no pane concept and
    /// should not acquire one, and two panes that happen to share a size should share a set.
    struct BloomMipTargets final {
        TextureHandle bright = kInvalidTextureHandle;
        TextureHandle blurA = kInvalidTextureHandle;
        TextureHandle blurB = kInvalidTextureHandle;
    };

    struct SizedTargetSet final {
        TextureHandle colorTarget = kInvalidTextureHandle;
        TextureHandle depthTarget = kInvalidTextureHandle;
        std::array<BloomMipTargets, kMaximumBloomMipCount> bloomMipTargets{};
        std::uint32_t bloomMipTargetCount = 0U;
        TextureHandle ssaoTarget = kInvalidTextureHandle;
        TextureHandle ssaoBlurTarget = kInvalidTextureHandle;
        TextureHandle contactShadowTarget = kInvalidTextureHandle;
        TextureHandle ssrTarget = kInvalidTextureHandle;
        std::array<TextureHandle, 2> taaHistoryTargets{kInvalidTextureHandle, kInvalidTextureHandle};
        bool taaHistoryValid = false;
        std::uint32_t taaHistoryWriteIndex = 0U;
        TextureHandle wboitAccumTarget = kInvalidTextureHandle;
        TextureHandle wboitRevealTarget = kInvalidTextureHandle;
        TextureHandle gBufferNormalTarget = kInvalidTextureHandle;
        TextureHandle velocityTarget = kInvalidTextureHandle;
        TextureHandle waterBackdropTarget = kInvalidTextureHandle;
    };

    /// Bounded on purpose. A caller that resizes to a genuinely new size every frame - a window
    /// being dragged - must not accumulate texture sets without limit, so the cache is cleared
    /// once it exceeds this and rebuilt from the sizes actually in use. Small, because the case
    /// this serves is a handful of panes, not an arbitrary set of resolutions.
    static constexpr std::size_t kMaximumCachedTargetSets = 8U;

    /// Size -> its target set. The ACTIVE set's handles are also mirrored into the colorTarget/
    /// depthTarget/... members below, so every pass that reads them is untouched by this cache.
    std::map<std::pair<std::uint32_t, std::uint32_t>, SizedTargetSet> targetSetCache;

    /// Copied only through IRenderer3D::GetLastFrameDiagnostics(). Recorded counts are
    /// CPU-side renderer facts; the OpenGL-issued count never asserts completed presentation.
    Renderer3DFrameDiagnostics lastFrameDiagnostics;
    /// New meshes a frame may upload (0: no limit), and this frame's deferred ones (each counted once).
    std::size_t meshUploadBudget = 0U;
    std::vector<std::uint64_t> deferredMeshesThisFrame;

    /// Flat ambient term added to every rendered item every frame, regardless of whether an
    /// active light exists this frame (see EngineConfig::ambientColor, Increment 23).
    Math::Vector3 ambientColor;

    /// Shadow depth pre-pass tuning (see EngineConfig::shadowMapResolution/shadowMapHalfExtent/
    /// shadowMapNearPlane/shadowMapFarPlane, Increment 26).
    std::uint32_t shadowMapResolution;
    float shadowMapHalfExtent;
    float shadowMapNearPlane;
    float shadowMapFarPlane;
    float shadowFrustumPadding;
    float shadowCascadeSplitLambda;
    float shadowBiasDefault = 0.1F;
    float shadowNormalBiasDefault = 1.0F;

    /// Fraction of each non-final cascade range that cross-fades into the following cascade.
    /// The constructor keeps it bounded so canonical shader sampling has a predictable cost.
    float shadowCascadeBlendRatio;

    /// Bounded per-fragment PCF radius supplied to the canonical directional-shadow material
    /// shader. Zero keeps a hard comparison; the constructor clamps larger requested values to 2.
    std::int32_t shadowPcfKernelRadius;

    TextureHandle colorTarget;
    TextureHandle depthTarget;

    /// Persistent depth-only render target the shadow depth pre-pass renders into every frame
    /// (Increment 26) — unlike depthTarget above (the main pass's own depth buffer, written and
    /// never sampled), this is later bound as a sampled texture input during the main color pass.
    std::array<TextureHandle, kShadowCascadeCount> shadowMapTargets{};

    /// Tier 2.2 point sampler bound alongside every shadow cascade and depth texture read:
    /// manual PCF and depth reconstruction tap texel centers, so point sampling is required.
    SamplerHandle shadowPointSampler{};
    /// Trilinear sampler for material albedo/normal/AO/ORM/emissive maps (repeat + anisotropy).
    SamplerHandle materialRepeatSampler{};
    /// Linear clamp-to-edge sampler for decals, UI, bloom, and post-process color reads.
    SamplerHandle clampLinearSampler{};
    /// Equirectangular environment/sky sampler (repeat horizontally across longitude, clamp poles).
    SamplerHandle environmentEquirectSampler{};
    SamplerWrap materialTextureWrap = SamplerWrap::Repeat;
    float materialMaxAnisotropy = 8.0F;

    void RebuildMaterialRepeatSampler() {
        DestroySamplerIfValid(renderDevice, materialRepeatSampler);
        materialRepeatSampler = kInvalidSamplerHandle;
        SamplerDesc desc;
        desc.magFilter = SamplerFilter::Linear;
        desc.minFilter = SamplerFilter::Linear;
        desc.mipMode = SamplerMipMode::Linear;
        const SamplerWrap wrap = materialTextureWrap;
        desc.wrapU = wrap;
        desc.wrapV = wrap;
        desc.wrapW = wrap;
        desc.maxAnisotropy = std::clamp(materialMaxAnisotropy, 1.0F, 16.0F);
        materialRepeatSampler = renderDevice.CreateSampler(desc);
    }

    /// The built-in shadow-depth vertex+fragment program (engine/render/shader/built_in/
    /// shadow_depth.glsl), compiled once via shaderManager at construction — not tied to any
    /// MaterialAsset, matching EngineCore's demo-triangle precedent for a built-in
    /// (non-material) shader. May still be compiling (IsReady() == false) or have failed
    /// (IsValid() == false) on any given frame; RecordShadowPass() checks IsValid()
    /// before every use, exactly like RenderDemoTriangle() does.
    std::shared_ptr<Shader::ShaderProgram> shadowProgram;
    /// The AE_INSTANCED build of the same shadow source. Null-checked at use; the non-instanced
    /// program is the fallback, so a link failure costs speed rather than shadows.
    std::shared_ptr<Shader::ShaderProgram> instancedShadowProgram;
    /// Batch scratch for the shadow cascades, one per cascade so consecutive cascades do not
    /// thrash a single set's capacity.
    std::array<RenderBatchSet, kShadowCascadeCount> shadowBatches;
    /// This frame's frustum-independent candidate set, reused across frames so a scene-sized
    /// vector is not reallocated every frame.
    MeshVisibilitySet visibilitySet;

    /// The unified spot/point shadow atlas. Held by std::optional and created LAZILY: a 4096x4096
    /// Depth32F attachment is 64 MiB, which is not a cost an empty scene - or a scene with only a
    /// directional light - should pay for a feature it never uses. Created on the first frame that
    /// has a spot-light candidate, and kept afterwards so the allocation is not per frame.
    std::optional<ShadowAtlasManager> shadowAtlas;
    /// Tile edge requested by EngineConfig::pointSpotShadowResolution (the project-settings
    /// "rendering.shadows.pointSpotCubeResolution" key). Sanitized on assignment.
    std::uint32_t shadowAtlasTileResolution = 1024U;
    /// One cull queue per atlas tile - up to 24, since a point light spends six. Same
    /// reuse-per-frame rationale as shadowQueues: the vectors keep their capacity across frames.
    std::array<RenderQueue, kMaxShadowTiles> shadowAtlasQueues;
    /// Per-tile batch scratch, matching shadowBatches.
    std::array<RenderBatchSet, kMaxShadowTiles> shadowAtlasBatches;
    /// Decides whether the atlas is worth creating this frame, before one exists to allocate from.
    std::size_t spotShadowCandidatesThisFrame = 0U;
    std::size_t pointShadowCandidatesThisFrame = 0U;
    std::shared_ptr<Shader::ShaderProgram> toneMappingProgram;
    /// Fog-free variant of the tone mapper (ShaderProgramDesc::extraDefines AE_TM_LEAN).
    std::shared_ptr<Shader::ShaderProgram> toneMappingLeanProgram;
    /// AE_TONE_MAPPING_LEAN=0 forces the full tone mapper, so the lean variant can be A/B'd
    /// on target hardware without rebuilding.
    bool toneMappingLeanAllowed = true;
    std::shared_ptr<Shader::ShaderProgram> proceduralSkyProgram;

    /// Project-selected presentation clear color used when no world environment supplies a sky.
    std::array<float, 4U> sceneClearColor = kDefaultSceneClearColor;

    /// Phase 2b post-process toggles, consulted while building each frame's render graph (see
    /// RenderFrame()) - disabling either skips that group of passes entirely, not just their
    /// visual contribution.
    PostProcessSettings postProcessSettings{};

    /// Frustum-culling controls for the main colour view (see CullingSettings). Consulted every
    /// frame rather than baked into the render graph, so a host can freeze culling between frames.
    CullingSettings cullingSettings{};
    std::int32_t shadingMode = 0;
    std::int32_t scalabilityMode = 2;
    std::size_t activeMaxInstancesPerFrame = 131'072U;
    std::size_t activeMaxLightsPerFrame = kMaxLights;
    std::size_t activeMaxClusteredLights = kMaxClusteredLights;
    std::uint32_t taaFrameIndex = 0U;
    std::size_t activeMaxParticleGpuDrawCommands = kMaximumParticleGpuDrawCommands;
    bool humanEyeEnabled = false;
    float humanEyeCenterScale = 1.0F;
    float humanEyeTexelX = 0.0F;
    float humanEyeTexelY = 0.0F;
    Scene::WorldEnvironmentFrame environmentFrame{};
    /// Editor preview environment applied only when the scene resolves to no WorldEnvironment of
    /// its own, so authored lighting is never overridden - see SetPreviewEnvironment.
    std::optional<Scene::WorldEnvironmentFrame> previewEnvironment{};
    Asset::AssetGuid skyTextureGuid{};
    TextureHandle skyTextureHandle = kInvalidTextureHandle;
    bool skyTextureEnabled = false;
    Asset::AssetGuid lutTextureGuid{};
    TextureHandle lutTextureHandle = kInvalidTextureHandle;
    bool lutTextureEnabled = false;
    /// See IRenderer3D::GetLastSceneDepth().
    SceneDepthExport lastSceneDepth{};
    float environmentCameraNear = 0.1F;
    float environmentCameraFar = 250.0F;
    float environmentAspect = 1.0F;
    Math::Matrix4x4 previousMotionBlurViewProjection{};
    Scene::Entity previousMotionBlurCameraEntity = Scene::kInvalidEntity;
    float previousMotionBlurAspect = 0.0F;
    bool motionBlurHistoryValid = false;
    Math::Vector3 environmentCameraPosition{};
    float skyTanHalfFov = 0.57735026919F;
    Math::Vector3 skyCameraRight{1.0F, 0.0F, 0.0F};
    Math::Vector3 skyCameraUp{0.0F, 1.0F, 0.0F};
    Math::Vector3 skyCameraForward{0.0F, 0.0F, -1.0F};
    Math::Vector3 sunDirection{0.0F, 1.0F, 0.0F};
    Math::Vector3 sunColor{1.0F, 1.0F, 1.0F};
    float sunEnergy = 0.0F;
    /// Elapsed wall-clock seconds, advanced once per frame and clamped per step. The sky needs it
    /// to move its cloud deck; nothing in the renderer otherwise keeps a clock, and a fixed step
    /// per frame would make the wind speed depend on the frame rate.
    float skyTimeSeconds = 0.0F;
    std::chrono::steady_clock::time_point skyClockLast{};
    /// The graph clock: seconds a material graph's Time node reads through `uGraphTime`. Its own
    /// clock so a graph animates even when the sky is told not to.
    float graphTimeSeconds = 0.0F;
    std::chrono::steady_clock::time_point graphClockLast{};
    /// The disc the sky draws where `sunDirection` points. Owned by the active directional light
    /// (DirectionalLight3D or Preview Sun), so a scene with only an environment and no sun draws no disc.
    float sunDiscAngularDiameterDegrees = 0.0F;
    float sunDiscIntensity = 0.0F;
    float sunDiscLimbDarkening = 0.0F;
    float sunVolumetricFogEnergy = 0.0F;
    std::array<Scene::FogVolume3DFrame, Scene::kMaximumFogVolumesPerFrame> fogVolumes{};
    std::size_t fogVolumeCount = 0;

    struct ReflectionProbeGpuCache {
        // Tier 2.3: one cubemap — capture renders each face into its layer (face == layer).
        TextureHandle cube = kInvalidTextureHandle;
        std::uint32_t captureGeneration = 0;
        std::uint32_t captureResolution = 0U;
        std::uint32_t mipLevels = 1U;
        bool ready = false;
    };
    TextureHandle brdfLutTexture = kInvalidTextureHandle;
    SamplerHandle reflectionProbeSampler = kInvalidSamplerHandle;
    float reflectionProbeMaxMip = 0.0F;
    TextureHandle froxelFogTexture = kInvalidTextureHandle;
    TextureHandle gBufferNormalTarget = kInvalidTextureHandle;
    TextureHandle velocityTarget = kInvalidTextureHandle;
    TextureHandle waterBackdropTarget = kInvalidTextureHandle;
    std::shared_ptr<Shader::ShaderProgram> gBufferMotionProgram;
    std::shared_ptr<Shader::ShaderProgram> waterProgram;
    BufferHandle waterGridVertexBuffer = kInvalidBufferHandle;
    BufferHandle waterGridIndexBuffer = kInvalidBufferHandle;
    std::uint32_t waterGridIndexCount = 0U;
    struct TerrainGpuCache final {
        BufferHandle vertexBuffer = kInvalidBufferHandle;
        BufferHandle indexBuffer = kInvalidBufferHandle;
        std::uint32_t indexCount = 0U;
        std::uint64_t geometryHash = 0U;
        Math::Aabb localBounds{};
        std::uint64_t lastSeenFrame = 0U;
    };
    std::unordered_map<std::uint64_t, TerrainGpuCache> terrainCache;
    std::unique_ptr<MeshSkinCompute> meshSkinCompute;
    struct TextureResidencyEntry final {
        std::uint32_t width = 0U;
        std::uint32_t height = 0U;
        std::uint32_t mipLevels = 1U;
        std::uint32_t residentMip = 0U;
        float screenSizePixels = 0.0F;
    };
    std::unordered_map<Asset::AssetGuid, TextureResidencyEntry> textureResidency;
    HiZDepthPyramid hiZPyramid;
    Math::Matrix4x4 previousHiZViewProjection{};
    bool hiZHistoryValid = false;
    PipelineHandle ssrComputeProgram = kInvalidPipelineHandle;
    PipelineHandle froxelFogComputeProgram = kInvalidPipelineHandle;
    std::unordered_map<Scene::Entity, ReflectionProbeGpuCache> reflectionProbeCaptures;
    // Keep one shared depth texture per tier alive for the renderer's lifetime. Captures submit
    // recorded command buffers before Present replays them, so destroying a depth texture while
    // moving between probe tiers in the same frame could invalidate an earlier capture's handle.
    std::unordered_map<std::uint32_t, TextureHandle> reflectionProbeCaptureDepths;
    bool probeCaptureViewActive = false;
    std::uint32_t probeCaptureVisibilityLayers = 0xFFFFFFFFU;
    Math::Vector3 probeCapturePosition{};
    Math::Quaternion probeCaptureRotation{};
    float probeCaptureNear = 0.05F;
    float probeCaptureFar = 50.0F;
    /// A capture's vertical lens (a probe face is 90 degrees; a 3D View's is its own).
    float probeCaptureFovY = Math::kPi * 0.5F;
    /// A 3D View capture: no sky, and alpha 0 wherever nothing was drawn.
    bool captureTransparentBackground = false;
    /// A 3D View is being captured (not a reflection probe).
    bool uiViewCaptureActive = false;
    /// Each 3D View's own picture (UIView3DComponent), by its widget.
    struct UIViewCapture final {
        TextureHandle color = kInvalidTextureHandle;
        TextureHandle depth = kInvalidTextureHandle;
        std::uint32_t width = 0U;
        std::uint32_t height = 0U;
        bool ready = false;
    };
    std::unordered_map<std::uint64_t, UIViewCapture> uiViewCaptures;
    /// Each Scene Capture's own picture (SceneCaptureComponent), by its entity, and the ones already drawn
    /// this frame by the texture slot a material graph reads them in. A capture is listed by slot only after
    /// it is drawn, so a surface that shows a capture never reads the picture being drawn into.
    std::unordered_map<std::uint64_t, UIViewCapture> sceneCaptures;
    std::unordered_map<std::string, TextureHandle> sceneCaptureBySlot;
    void DestroyUIViewCapture(UIViewCapture& capture) {
        if (capture.color != kInvalidTextureHandle) {
            renderDevice.DestroyTexture(capture.color);
        }
        if (capture.depth != kInvalidTextureHandle) {
            renderDevice.DestroyTexture(capture.depth);
        }
        capture = UIViewCapture{};
    }
    int reflectionProbeEnabled = 0;
    Math::Vector3 reflectionProbePosition{};
    Math::Vector3 reflectionProbeAxisX{1.0F, 0.0F, 0.0F};
    Math::Vector3 reflectionProbeAxisY{0.0F, 1.0F, 0.0F};
    Math::Vector3 reflectionProbeAxisZ{0.0F, 0.0F, 1.0F};
    Math::Vector3 reflectionProbeHalfExtents{};
    TextureHandle reflectionProbeCube = kInvalidTextureHandle;
    TextureHandle reflectionProbeSecondaryCube = kInvalidTextureHandle;
    float reflectionProbeBlendWeight = 0.0F;

    std::optional<StudioFloorSettings> studioFloorSettings{};
    std::shared_ptr<Shader::ShaderProgram> studioFloorProgram;
    BufferHandle studioFloorVertexBuffer = kInvalidBufferHandle;
    BufferHandle studioFloorIndexBuffer = kInvalidBufferHandle;
    TextureHandle studioFloorAlbedoTexture = kInvalidTextureHandle;
    TextureHandle studioFloorNormalTexture = kInvalidTextureHandle;
    TextureHandle studioFloorOrmTexture = kInvalidTextureHandle;

    void DestroyStudioFloorResources() {
        DestroyBufferIfValid(renderDevice, studioFloorVertexBuffer);
        DestroyBufferIfValid(renderDevice, studioFloorIndexBuffer);
        DestroyTextureIfValid(renderDevice, studioFloorAlbedoTexture);
        DestroyTextureIfValid(renderDevice, studioFloorNormalTexture);
        DestroyTextureIfValid(renderDevice, studioFloorOrmTexture);
        studioFloorVertexBuffer = kInvalidBufferHandle;
        studioFloorIndexBuffer = kInvalidBufferHandle;
        studioFloorAlbedoTexture = kInvalidTextureHandle;
        studioFloorNormalTexture = kInvalidTextureHandle;
        studioFloorOrmTexture = kInvalidTextureHandle;
        studioFloorProgram.reset();
    }

    [[nodiscard]] bool EnsureStudioFloorResources() {
        if (!studioFloorProgram) {
            Shader::ShaderProgramDesc floorDesc;
            floorDesc.virtualFilePath = std::string(Shader::BuiltIn::kStudioFloorPbrVirtualPath);
            floorDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kStudioFloorPbrSource);
            floorDesc.vertexLayout = MeshVertexLayout();
            floorDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
            floorDesc.depthTestEnabled = true;
            floorDesc.depthWriteEnabled = true;
            floorDesc.depthCompare = DepthCompare::LessOrEqual;
            floorDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
            floorDesc.cullMode = CullMode::None;
            floorDesc.debugName = "StudioFloorPBR";
            studioFloorProgram = shaderManager.CreateProgram(floorDesc);
        }
        if (studioFloorVertexBuffer == kInvalidBufferHandle ||
            studioFloorIndexBuffer == kInvalidBufferHandle) {
            constexpr float kExtent = 48.0F;
            const std::array<Asset::MeshVertex, 4U> vertices{{
                Asset::MeshVertex{{-kExtent, 0.0F, -kExtent}, {0.0F, 1.0F, 0.0F}, 0.0F, 0.0F, {1.0F, 0.0F, 0.0F}, 1.0F},
                Asset::MeshVertex{{-kExtent, 0.0F,  kExtent}, {0.0F, 1.0F, 0.0F}, 0.0F, 1.0F, {1.0F, 0.0F, 0.0F}, 1.0F},
                Asset::MeshVertex{{ kExtent, 0.0F,  kExtent}, {0.0F, 1.0F, 0.0F}, 1.0F, 1.0F, {1.0F, 0.0F, 0.0F}, 1.0F},
                Asset::MeshVertex{{ kExtent, 0.0F, -kExtent}, {0.0F, 1.0F, 0.0F}, 1.0F, 0.0F, {1.0F, 0.0F, 0.0F}, 1.0F},
            }};
            const std::array<std::uint32_t, 6U> indices{{0U, 1U, 2U, 0U, 2U, 3U}};
            DestroyBufferIfValid(renderDevice, studioFloorVertexBuffer);
            DestroyBufferIfValid(renderDevice, studioFloorIndexBuffer);
            studioFloorVertexBuffer = renderDevice.CreateBuffer(
                BufferDesc{sizeof(vertices), BufferUsage::Vertex},
                std::as_bytes(std::span<const Asset::MeshVertex>{vertices}));
            studioFloorIndexBuffer = renderDevice.CreateBuffer(
                BufferDesc{sizeof(indices), BufferUsage::Index},
                std::as_bytes(std::span<const std::uint32_t>{indices}));
        }
        if (studioFloorAlbedoTexture == kInvalidTextureHandle ||
            studioFloorNormalTexture == kInvalidTextureHandle ||
            studioFloorOrmTexture == kInvalidTextureHandle) {
            constexpr std::uint32_t kTexSize = 256U;
            constexpr std::size_t kTexPixels = static_cast<std::size_t>(kTexSize) * kTexSize;
            std::vector<float> heightMap(kTexPixels, 0.0F);
            std::vector<std::uint8_t> albedoBytes(kTexPixels * 4U, 0U);
            std::vector<std::uint8_t> normalBytes(kTexPixels * 4U, 0U);
            std::vector<std::uint8_t> ormBytes(kTexPixels * 4U, 0U);

            const auto hashGrid = [](const int x, const int y, const int period, const std::uint32_t seed) noexcept -> float {
                const int wx = ((x % period) + period) % period;
                const int wy = ((y % period) + period) % period;
                std::uint32_t h = static_cast<std::uint32_t>(wx) * 374761393U +
                                  static_cast<std::uint32_t>(wy) * 668265263U + seed * 2246822519U;
                h = (h ^ (h >> 13U)) * 1274126177U;
                h ^= (h >> 16U);
                return static_cast<float>(h & 0xFFFFU) / 65535.0F;
            };
            const auto sampleTileNoise = [&](const float u, const float v, const int period, const std::uint32_t seed) noexcept -> float {
                const float gx = u * static_cast<float>(period);
                const float gy = v * static_cast<float>(period);
                const int x0 = static_cast<int>(std::floor(gx));
                const int y0 = static_cast<int>(std::floor(gy));
                const float fx = gx - static_cast<float>(x0);
                const float fy = gy - static_cast<float>(y0);
                const float sx = fx * fx * (3.0F - 2.0F * fx);
                const float sy = fy * fy * (3.0F - 2.0F * fy);
                const float n00 = hashGrid(x0, y0, period, seed);
                const float n10 = hashGrid(x0 + 1, y0, period, seed);
                const float n01 = hashGrid(x0, y0 + 1, period, seed);
                const float n11 = hashGrid(x0 + 1, y0 + 1, period, seed);
                return (n00 * (1.0F - sx) + n10 * sx) * (1.0F - sy) +
                       (n01 * (1.0F - sx) + n11 * sx) * sy;
            };

            for (std::uint32_t y = 0U; y < kTexSize; ++y) {
                const float v = (static_cast<float>(y) + 0.5F) / static_cast<float>(kTexSize);
                for (std::uint32_t x = 0U; x < kTexSize; ++x) {
                    const float u = (static_cast<float>(x) + 0.5F) / static_cast<float>(kTexSize);
                    const float nMacro = sampleTileNoise(u, v, 8, 11U);
                    const float nMid = sampleTileNoise(u, v, 24, 37U);
                    const float nFine = sampleTileNoise(u, v, 64, 73U);
                    const float nMicro = sampleTileNoise(u, v, 128, 131U);
                    // Subtle brushed concrete/basalt micro-grain along X.
                    const float brushed = sampleTileNoise(u * 0.25F, v, 96, 197U);
                    const float fbm = 0.36F * nMacro + 0.28F * nMid + 0.20F * nFine + 0.16F * nMicro;

                    // Subtle recessed 2x2 architectural slab seam (no bright grid lines).
                    const float tileU = std::fmod(u * 2.0F, 1.0F);
                    const float tileV = std::fmod(v * 2.0F, 1.0F);
                    const float edgeDist = std::min({tileU, 1.0F - tileU, tileV, 1.0F - tileV});
                    const float seamMask = std::clamp(edgeDist / 0.014F, 0.0F, 1.0F);
                    const float seamSmooth = seamMask * seamMask * (3.0F - 2.0F * seamMask);

                    const float height = (fbm * 0.78F + brushed * 0.22F) * (0.65F + 0.35F * seamSmooth);
                    const std::size_t idx = static_cast<std::size_t>(y) * kTexSize + x;
                    heightMap[idx] = height;

                    // Dark studio slate-basalt albedo (sRGB ~29..41 out of 255) with subtle mineral variation.
                    const float baseTone = (0.118F + 0.038F * (fbm - 0.5F) + 0.012F * (brushed - 0.5F)) *
                                           (0.86F + 0.14F * seamSmooth);
                    const auto toByte = [](const float c) noexcept -> std::uint8_t {
                        return static_cast<std::uint8_t>(std::lround(std::clamp(c, 0.0F, 1.0F) * 255.0F));
                    };
                    albedoBytes[idx * 4U + 0U] = toByte(baseTone * 0.96F);
                    albedoBytes[idx * 4U + 1U] = toByte(baseTone * 0.99F);
                    albedoBytes[idx * 4U + 2U] = toByte(baseTone * 1.06F);
                    albedoBytes[idx * 4U + 3U] = 255U;

                    const float ao = std::clamp((0.88F + 0.12F * nFine) * (0.82F + 0.18F * seamSmooth), 0.0F, 1.0F);
                    const float roughness = std::clamp(0.74F - 0.10F * (fbm - 0.5F) + 0.06F * (1.0F - seamSmooth), 0.45F, 0.92F);
                    ormBytes[idx * 4U + 0U] = toByte(ao);
                    ormBytes[idx * 4U + 1U] = toByte(roughness);
                    ormBytes[idx * 4U + 2U] = 0U;
                    ormBytes[idx * 4U + 3U] = 255U;
                }
            }

            for (std::uint32_t y = 0U; y < kTexSize; ++y) {
                const std::uint32_t yPrev = (y + kTexSize - 1U) % kTexSize;
                const std::uint32_t yNext = (y + 1U) % kTexSize;
                for (std::uint32_t x = 0U; x < kTexSize; ++x) {
                    const std::uint32_t xPrev = (x + kTexSize - 1U) % kTexSize;
                    const std::uint32_t xNext = (x + 1U) % kTexSize;
                    const float hL = heightMap[static_cast<std::size_t>(y) * kTexSize + xPrev];
                    const float hR = heightMap[static_cast<std::size_t>(y) * kTexSize + xNext];
                    const float hD = heightMap[static_cast<std::size_t>(yPrev) * kTexSize + x];
                    const float hU = heightMap[static_cast<std::size_t>(yNext) * kTexSize + x];
                    constexpr float kBumpStrength = 1.65F;
                    const Math::Vector3 n = Math::Normalize(
                        Math::Vector3{(hL - hR) * kBumpStrength, (hD - hU) * kBumpStrength, 1.0F});
                    const auto toByte = [](const float c) noexcept -> std::uint8_t {
                        return static_cast<std::uint8_t>(std::lround(std::clamp(c, 0.0F, 1.0F) * 255.0F));
                    };
                    const std::size_t idx = static_cast<std::size_t>(y) * kTexSize + x;
                    normalBytes[idx * 4U + 0U] = toByte(n.x * 0.5F + 0.5F);
                    normalBytes[idx * 4U + 1U] = toByte(n.y * 0.5F + 0.5F);
                    normalBytes[idx * 4U + 2U] = toByte(n.z * 0.5F + 0.5F);
                    normalBytes[idx * 4U + 3U] = 255U;
                }
            }

            DestroyTextureIfValid(renderDevice, studioFloorAlbedoTexture);
            DestroyTextureIfValid(renderDevice, studioFloorNormalTexture);
            DestroyTextureIfValid(renderDevice, studioFloorOrmTexture);
            studioFloorAlbedoTexture = renderDevice.CreateTexture(
                TextureDesc{kTexSize, kTexSize, TextureFormat::RGBA8Unorm, 1U, TextureColorSpace::Srgb},
                std::as_bytes(std::span<const std::uint8_t>{albedoBytes}));
            studioFloorNormalTexture = renderDevice.CreateTexture(
                TextureDesc{kTexSize, kTexSize, TextureFormat::RGBA8Unorm, 1U, TextureColorSpace::Linear},
                std::as_bytes(std::span<const std::uint8_t>{normalBytes}));
            studioFloorOrmTexture = renderDevice.CreateTexture(
                TextureDesc{kTexSize, kTexSize, TextureFormat::RGBA8Unorm, 1U, TextureColorSpace::Linear},
                std::as_bytes(std::span<const std::uint8_t>{ormBytes}));
        }
        return studioFloorProgram != nullptr && studioFloorProgram->IsValid() &&
               studioFloorVertexBuffer != kInvalidBufferHandle &&
               studioFloorIndexBuffer != kInvalidBufferHandle &&
               studioFloorAlbedoTexture != kInvalidTextureHandle &&
               studioFloorNormalTexture != kInvalidTextureHandle &&
               studioFloorOrmTexture != kInvalidTextureHandle;
    }

    void DestroyReflectionProbeGpuCache(ReflectionProbeGpuCache& cache) {
        DestroyTextureIfValid(renderDevice, cache.cube);
        cache.cube = kInvalidTextureHandle;
        cache.captureGeneration = 0U;
        cache.captureResolution = 0U;
        cache.mipLevels = 1U;
        cache.ready = false;
    }

    [[nodiscard]] bool EnsureReflectionProbeCube(ReflectionProbeGpuCache& cache,
                                                    const std::uint32_t resolution) {
        if (cache.captureResolution != resolution) {
            DestroyReflectionProbeGpuCache(cache);
            cache.captureResolution = resolution;
        }
        if (cache.cube == kInvalidTextureHandle) {
            const TextureFormat sceneColorFormat =
                SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
            const std::uint32_t requestedMips =
                renderDevice.GetCapabilities().mipGeneration != RenderFeatureSupport::Unsupported
                    ? std::min<std::uint32_t>(5U, MaximumTextureMipLevelCount(resolution, resolution, 1U))
                    : 1U;
            TextureDesc cubeDesc{resolution, resolution, sceneColorFormat, requestedMips};
            cubeDesc.type = TextureType::Cubemap;
            cubeDesc.arrayLayers =
                static_cast<std::uint32_t>(Scene::kReflectionProbeCubemapFaceCount);
            std::uint64_t expectedMipBytes = 0U;
            if (requestedMips > 1U && CalculateTextureUploadByteCount(cubeDesc, expectedMipBytes) &&
                expectedMipBytes > 0U) {
                std::vector<std::byte> zeroMips(static_cast<std::size_t>(expectedMipBytes), std::byte{0});
                cache.cube = renderDevice.CreateTexture(cubeDesc, zeroMips);
                if (cache.cube == kInvalidTextureHandle && sceneColorFormat != TextureFormat::RGBA8Unorm) {
                    TextureDesc fallbackRgbDesc = cubeDesc;
                    fallbackRgbDesc.format = TextureFormat::RGBA8Unorm;
                    std::uint64_t fallbackBytes = 0U;
                    if (CalculateTextureUploadByteCount(fallbackRgbDesc, fallbackBytes) &&
                        fallbackBytes > 0U) {
                        std::vector<std::byte> fallbackZeroMips(
                            static_cast<std::size_t>(fallbackBytes), std::byte{0});
                        cache.cube = renderDevice.CreateTexture(fallbackRgbDesc, fallbackZeroMips);
                        if (cache.cube != kInvalidTextureHandle) {
                            cubeDesc = fallbackRgbDesc;
                        }
                    }
                }
            } else {
                cache.cube = renderDevice.CreateTexture(cubeDesc);
            }
            if (cache.cube == kInvalidTextureHandle && requestedMips > 1U) {
                cubeDesc.mipLevels = 1U;
                cache.cube = renderDevice.CreateTexture(cubeDesc);
            }
            if (cache.cube == kInvalidTextureHandle && sceneColorFormat != TextureFormat::RGBA8Unorm) {
                cubeDesc.format = TextureFormat::RGBA8Unorm;
                cubeDesc.mipLevels = 1U;
                cache.cube = renderDevice.CreateTexture(cubeDesc);
            }
            if (cache.cube != kInvalidTextureHandle) {
                cache.mipLevels = cubeDesc.mipLevels;
            }
        }
        if (cache.cube == kInvalidTextureHandle) {
            DestroyReflectionProbeGpuCache(cache);
            return false;
        }
        return true;
    }

    [[nodiscard]] TextureHandle EnsureReflectionProbeCaptureDepth(const std::uint32_t resolution) {
        const auto existing = reflectionProbeCaptureDepths.find(resolution);
        if (existing != reflectionProbeCaptureDepths.end()) {
            return existing->second;
        }
        const TextureHandle depth = renderDevice.CreateTexture(
            TextureDesc{resolution, resolution, TextureFormat::Depth32Float, 1});
        if (depth != kInvalidTextureHandle) {
            reflectionProbeCaptureDepths.emplace(resolution, depth);
        }
        return depth;
    }

    void ClearBoundReflectionProbe() {
        reflectionProbeEnabled = 0;
        reflectionProbePosition = {};
        reflectionProbeAxisX = Math::Vector3{1.0F, 0.0F, 0.0F};
        reflectionProbeAxisY = Math::Vector3{0.0F, 1.0F, 0.0F};
        reflectionProbeAxisZ = Math::Vector3{0.0F, 0.0F, 1.0F};
        reflectionProbeHalfExtents = {};
        reflectionProbeCube = kInvalidTextureHandle;
        reflectionProbeSecondaryCube = kInvalidTextureHandle;
        reflectionProbeBlendWeight = 0.0F;
        reflectionProbeMaxMip = 0.0F;
    }

    void EvictDeadReflectionProbeCaptures(Scene::IEntityManager& entityManager) {
        for (auto it = reflectionProbeCaptures.begin(); it != reflectionProbeCaptures.end();) {
            if (!entityManager.IsAlive(it->first) ||
                !entityManager.HasComponent<Scene::ReflectionProbe3DComponent>(it->first)) {
                DestroyReflectionProbeGpuCache(it->second);
                it = reflectionProbeCaptures.erase(it);
            } else {
                ++it;
            }
        }
    }

    void BindReflectionProbeForView(Scene::IEntityManager& entityManager, const Math::Vector3& viewPosition) {
        ClearBoundReflectionProbe();
        std::array<Scene::ReflectionProbe3DFrame, Scene::kMaximumReflectionProbesPerFrame> frames{};
        const std::size_t count = Scene::CollectReflectionProbe3DFrames(entityManager, viewPosition, frames);
        float primaryWeight = 0.0F;
        for (std::size_t i = 0; i < count; ++i) {
            const Scene::ReflectionProbe3DFrame& frame = frames[i];
            if (!frame.capturedOnce || frame.entity == Scene::kInvalidEntity) {
                continue;
            }
            const auto cacheIt = reflectionProbeCaptures.find(frame.entity);
            if (cacheIt == reflectionProbeCaptures.end() || !cacheIt->second.ready ||
                cacheIt->second.captureResolution != frame.captureResolution) {
                continue;
            }
            if (reflectionProbeEnabled == 0) {
                reflectionProbeEnabled = 1;
                reflectionProbePosition = frame.worldPosition;
                reflectionProbeAxisX = frame.axisX;
                reflectionProbeAxisY = frame.axisY;
                reflectionProbeAxisZ = frame.axisZ;
                reflectionProbeHalfExtents = frame.halfExtents;
                reflectionProbeCube = cacheIt->second.cube;
                reflectionProbeMaxMip =
                    cacheIt->second.mipLevels > 1U ? static_cast<float>(cacheIt->second.mipLevels - 1U) : 0.0F;
                lastFrameDiagnostics.pmremProbeMipLevels =
                    std::max(lastFrameDiagnostics.pmremProbeMipLevels, cacheIt->second.mipLevels);
                primaryWeight = std::max(frame.influenceWeight, 1.0e-4F);
            } else {
                reflectionProbeSecondaryCube = cacheIt->second.cube;
                const float secondaryWeight = std::max(frame.influenceWeight, 0.0F);
                reflectionProbeBlendWeight =
                    std::clamp(secondaryWeight / (primaryWeight + secondaryWeight), 0.0F, 0.5F);
                break;
            }
        }
    }

    /// Bloom targets start at half the main color resolution and form a lazily allocated chain of
    /// progressively smaller scales. Each level owns a bright/downsample image and two HDR blur
    /// ping-pong images; the active array mirrors the current entry in targetSetCache.
    std::array<BloomMipTargets, kMaximumBloomMipCount> bloomMipTargets{};
    std::uint32_t bloomMipTargetCount = 0U;
    std::shared_ptr<Shader::ShaderProgram> bloomBrightPassProgram;
    std::shared_ptr<Shader::ShaderProgram> bloomDownsampleProgram;
    std::shared_ptr<Shader::ShaderProgram> bloomBlurProgram;

    /// Half-resolution R8Unorm SSAO target and ping-pong bilateral blur target.
    TextureHandle ssaoTarget;
    TextureHandle ssaoBlurTarget;
    std::shared_ptr<Shader::ShaderProgram> ssaoProgram;
    /// Opaque fullscreen_copy.glsl used for the two-pass separable depth-aware bilateral SSAO blur.
    std::shared_ptr<Shader::ShaderProgram> ssaoBlurProgram;

    /// Full-resolution R8Unorm screen-space contact-shadow visibility term.
    TextureHandle contactShadowTarget;
    std::shared_ptr<Shader::ShaderProgram> contactShadowProgram;

    /// Half-resolution HDR screen-space reflections term (composited bilaterally in ToneMapping).
    TextureHandle ssrTarget;
    std::shared_ptr<Shader::ShaderProgram> ssrProgram;
    std::shared_ptr<Shader::ShaderProgram> taaResolveProgram;
    std::shared_ptr<Shader::ShaderProgram> wboitLitProgram;
    std::shared_ptr<Shader::ShaderProgram> wboitCompositeProgram;
    BufferHandle clusteredLightBuffer;
    BufferHandle clusteredCellBuffer;
    BufferHandle clusteredIndexBuffer;
    LightClusterGridData clusteredLightGrid;

    /// Minimal built-in particle program and reusable CPU-expanded vertex buffer. ShaderManager
    /// owns the linked pipeline lifetime; Renderer3D owns only the buffer and releases it in its
    /// destructor. The fixed capacity bounds both per-frame upload bytes and draw vertices.
    std::shared_ptr<Shader::ShaderProgram> particleProgram;
    BufferHandle particleVertexBuffer;
    std::vector<ParticleVertex> particleVertexStaging;

    /// GPU instancing state, rebuilt every frame. Each pass/bucket acquires its own slot from
    /// `instancePassBuffers` and each instanced batch acquires its own 4-byte slot from
    /// `instanceBaseBuffers` so deferred-replay backends (Vulkan) never see a later UpdateBuffer
    /// overwrite an earlier pass or batch before Present() replays the command stream.
    struct InstancePassBuffers final {
        BufferHandle transformBuffer = kInvalidBufferHandle;
        BufferHandle normalTransformBuffer = kInvalidBufferHandle;
        std::size_t capacity = 0U;
    };
    std::vector<InstancePassBuffers> instancePassBuffers;
    std::uint64_t lastPoolResetPresentEpoch = ~std::uint64_t{0U};
    std::size_t nextInstancePassBufferIndex = 0U;
    std::vector<BufferHandle> instanceBaseBuffers;
    std::vector<std::int32_t> instanceBaseCachedValues;
    std::size_t nextInstanceBaseBufferIndex = 0U;
    RenderBatchSet opaqueBatches;
    RenderBatchSet transparentBatches;
    RenderBatchSet primitiveBatches;
    std::vector<Math::Matrix4x4> instanceNormalMatrixStaging;
    std::vector<Math::Matrix4x4> instanceTransposeStaging;
    /// Reset at the top of every frame and copied into the frame diagnostics at the end. These
    /// name what instancing actually did this frame rather than what it was asked to do: a scene
    /// of legacy materials reports zero, which is the honest answer.
    std::size_t instancedDrawCallsThisFrame = 0U;
    std::size_t instancedObjectsThisFrame = 0U;
    /// Shadow-pass instanced draws across every depth-only shadow pass this frame (cascades and
    /// atlas tiles alike). Counted separately from the
    /// main pass because the shadow passes are where the draw-call count was actually worst - one
    /// per caster per cascade - and a single combined number would hide which half improved.
    std::size_t shadowInstancedDrawCallsThisFrame = 0U;
    std::size_t indirectInstancedDrawCallsThisFrame = 0U;

    /// CS8 Compute indirect instancing systems.
    ComputeSystem computeSystem;
    FrustumCullIndirect indirectCull;
    std::vector<std::unique_ptr<FrustumCullIndirect>> indirectCullPool;
    std::size_t nextIndirectCullIndex = 0U;
    std::vector<FrustumCullIndirect*> opaquePreparedIndirectCulls;
    std::vector<FrustumCullIndirect*> transparentPreparedIndirectCulls;
    std::vector<Math::Aabb> instanceBoundsScratch;

    [[nodiscard]] FrustumCullIndirect* AcquireIndirectCull() {
        if (nextIndirectCullIndex == 0U) {
            ++nextIndirectCullIndex;
            if (!indirectCull.IsReady()) {
                static_cast<void>(indirectCull.Initialize());
            }
            return indirectCull.IsReady() ? &indirectCull : nullptr;
        }
        const std::size_t poolSlot = nextIndirectCullIndex - 1U;
        ++nextIndirectCullIndex;
        if (poolSlot < indirectCullPool.size()) {
            FrustumCullIndirect* const pooled = indirectCullPool[poolSlot].get();
            if (pooled != nullptr && !pooled->IsReady()) {
                static_cast<void>(pooled->Initialize());
            }
            return (pooled != nullptr && pooled->IsReady()) ? pooled : nullptr;
        }
        auto newCull = std::make_unique<FrustumCullIndirect>(renderDevice, computeSystem);
        if (!newCull->Initialize()) {
            return nullptr;
        }
        FrustumCullIndirect* const rawPtr = newCull.get();
        indirectCullPool.push_back(std::move(newCull));
        return rawPtr;
    }

    /// The built-in lit program plus white/normal fallback textures that stand in for a material
    /// nobody assigned. One instance serves every primitive with no material AND every material
    /// asset whose shader GUIDs are unset (the Standard preset), so those two cases cannot shade
    /// differently. Its `.program` is null only before program creation has run.
    MaterialGpuResources defaultLitMaterialResources;
    /// The stage description the shared built-in lit program is built from, kept so a material that
    /// asks for a different blend/cull/depth state can have the SAME source linked with that state.
    Shader::ShaderProgramStagesDesc defaultLitStagesDesc;
    /// Built-in lit programs by (effectiveProfile << 16) | MaterialPipelineState::Pack().
    std::unordered_map<std::uint32_t, std::shared_ptr<Shader::ShaderProgram>> standardLitPrograms;
    /// Lit programs with a material graph spliced in, keyed by the graph's code and the pipeline state.
    std::unordered_map<std::uint64_t, std::shared_ptr<Shader::ShaderProgram>> graphLitPrograms;
    /// The shadow-depth twins, keyed by the same snippet hash. Only a graph that writes World
    /// Offset has one, because only that output changes where the vertex ends up.
    std::unordered_map<std::uint64_t, std::shared_ptr<Shader::ShaderProgram>> graphShadowPrograms;
    /// Why each material last failed to apply its graph, so the warning is logged once per reason
    /// instead of once per frame.
    std::unordered_map<std::uint64_t, const char*> graphFailureReasons;
    /// Opaque-only early-z twins of `standardLitPrograms`, keyed the same way.
    std::unordered_map<std::uint32_t, std::shared_ptr<Shader::ShaderProgram>> standardLitEarlyZPrograms;
    std::array<std::shared_ptr<Shader::ShaderProgram>, 3U> defaultLitProgramsByProfile{};
    std::array<std::shared_ptr<Shader::ShaderProgram>, 3U> defaultLitBlendedProgramsByProfile{};
    std::array<std::shared_ptr<Shader::ShaderProgram>, 3U> defaultLitEarlyZProgramsByProfile{};
    RendererProfileResolution rendererProfileResolution{};
    /// Programs that already received this render pass's frame-wide lighting & shadow uniforms.
    std::vector<const Shader::ShaderProgram*> frameUniformUploadedPrograms;
    void BeginFrameUniformScope() noexcept { frameUniformUploadedPrograms.clear(); }
    /// Material handles the primitive path is drawing this frame, keyed by GUID and pruned to the
    /// GUIDs extraction named. Mirrors `unmaterialedMeshHandles`: the handle owns the reference
    /// that keeps the payload loaded between extraction and the colour pass, which a
    /// PrimitiveRenderItem cannot do without an asset manager to construct it.
    std::unordered_map<Asset::AssetGuid, Asset::AssetHandle<Asset::MaterialAsset>>
        primitiveMaterialHandles;
    std::unordered_map<Asset::AssetGuid, bool> namedPrimitiveMaterials;
    std::size_t pendingPrimitiveMaterials = 0U;
    std::size_t failedPrimitiveMaterials = 0U;

    /// Foundation WP3: the GPU occlusion stage's proxy program (built_in/occlusion_proxy.glsl).
    /// Depth-tested LessOrEqual against everything the main pass has written, no depth write, and
    /// an additive all-zero colour, so the attachments are untouched and only the query bracket
    /// around each proxy draw observes it.
    std::shared_ptr<Shader::ShaderProgram> occlusionProxyProgram;
    /// One probe per opaque mesh item, keyed by mesh GUID + world matrix bits: a moved object is a
    /// new probe, so no stale verdict can hide it. Two query slots alternate between frames - the
    /// frame that records slot N reads slot N^1 - so a bracket is never re-recorded (which resets
    /// it in queue order) before its result was consumed.
    struct OcclusionProbe final {
        std::array<QueryHandle, 2U> queries{};
        std::array<bool, 2U> issued{{false, false}};
        std::array<Math::Matrix4x4, 2U> viewProjections{};
        std::uint64_t lastSeenFrame = 0U;
    };
    struct OcclusionProxyDraw final {
        std::uint64_t key = 0U;
        Math::Matrix4x4 worldMatrix;
        std::uint32_t slot = 0U;
    };
    std::unordered_map<std::uint64_t, OcclusionProbe> occlusionProbes;
    std::vector<OcclusionProxyDraw> occlusionProxyDraws;
    // Reuse filter capacity across frames. Clear elements after swapping so culled assets
    // are released immediately; retaining capacity trades peak storage for fewer allocations.
    std::vector<RenderItem> occlusionKeptItems;
    std::uint64_t occlusionFrame = 0U;
    bool occlusionQueryCreationFailed = false;

    static constexpr std::size_t kGpuTimestampRingFrames = 3U;
    static constexpr std::size_t kMaximumTimedGpuPasses = 32U;
    struct GpuPassTimingSlot final {
        std::string name;
        QueryHandle beginQuery{};
        QueryHandle endQuery{};
        bool active = false;
    };
    struct GpuFrameTimingSlot final {
        QueryHandle frameBeginQuery{};
        QueryHandle frameEndQuery{};
        bool frameActive = false;
        std::uint64_t cpuFrameAnchorNs = 0U;
        std::uint64_t frameNumber = 0U;
        std::vector<GpuPassTimingSlot> passes;
    };
    std::array<GpuFrameTimingSlot, kGpuTimestampRingFrames> gpuTimingSlots{};
    std::array<std::uint64_t, kMaximumTimedGpuPasses> activePassCpuBeginNs{};
    std::uint64_t gpuTimingFrame = 0U;
    float lastResolvedGpuFrameMs = 0.0F;
    std::uint32_t lastResolvedGpuPassCount = 0U;
    bool gpuTimestampCreationFailed = false;

    void DestroyGpuTimestampRing() {
        for (GpuFrameTimingSlot& slot : gpuTimingSlots) {
            if (slot.frameBeginQuery != kInvalidQueryHandle) {
                static_cast<void>(renderDevice.DestroyQuery(slot.frameBeginQuery));
                slot.frameBeginQuery = kInvalidQueryHandle;
            }
            if (slot.frameEndQuery != kInvalidQueryHandle) {
                static_cast<void>(renderDevice.DestroyQuery(slot.frameEndQuery));
                slot.frameEndQuery = kInvalidQueryHandle;
            }
            for (GpuPassTimingSlot& pass : slot.passes) {
                if (pass.beginQuery != kInvalidQueryHandle) {
                    static_cast<void>(renderDevice.DestroyQuery(pass.beginQuery));
                }
                if (pass.endQuery != kInvalidQueryHandle) {
                    static_cast<void>(renderDevice.DestroyQuery(pass.endQuery));
                }
            }
            slot.passes.clear();
            slot.frameActive = false;
        }
    }

    /// A 1x1 opaque-white texture, used whenever a material leaves albedoTexture/aoTexture unset
    /// (kInvalidAssetGuid) — sampling it always yields {1,1,1,1}, so
    /// `texture(uAlbedoTexture, uv) * uAlbedoColor == uAlbedoColor` and
    /// `texture(uAOTexture, uv).r == 1.0` (no occlusion), with no shader-side branching needed.
    TextureHandle fallbackWhiteTexture;
    /// Tier 2.3: a 1x1-white CUBEMAP fallback — bound wherever a samplerCube uniform (the
    /// reflection probe) has no captured cube yet. Never destroyed explicitly, exactly like its
    /// 2D siblings above (device teardown reaps renderer-owned textures).
    TextureHandle fallbackWhiteCubeTexture;

    /// A 1x1 flat tangent-space "up" normal texture ({0.5,0.5,1.0} encoded as {128,128,255}),
    /// used whenever a material leaves normalTexture unset. Bound/sampled for
    /// forward-compatibility with a future lighting increment; unused in this increment's unlit
    /// color output.
    TextureHandle fallbackNormalTexture;

    std::unordered_map<Asset::AssetGuid, MeshGpuResources> meshCache;
    /// Textures still loading, held so their loads are not dropped (ResolveTextureGpuHandle).
    std::unordered_map<Asset::AssetGuid, Asset::AssetHandle<Asset::TextureAsset>> pendingTextureHandles;
    /// Per-entity vertex buffers of skinned meshes, re-skinned every frame. The index buffer is the
    /// mesh's shared one. Entries an extraction did not touch are released at the next one.
    struct SkinnedMeshGpu final {
        MeshGpuResources resources;
        std::size_t vertexBytes = 0U;
        std::uint64_t frame = 0U;
        Asset::AssetGuid meshGuid = Asset::kInvalidAssetGuid;
        std::vector<Math::Matrix4x4> lastLocals;
        Math::Aabb localBounds;
        std::vector<std::uint32_t> jointToBoneIndex;
        std::size_t cachedSkeletonBoneCount = 0U;
        std::uint64_t cachedSkeletonNameHash = 0U;
    };
    std::unordered_map<std::uint64_t, SkinnedMeshGpu> skinnedMeshCache;
    std::vector<Math::Matrix4x4> skinLocalsScratch;
    std::vector<Math::Matrix4x4> skinMatricesScratch;
    std::vector<Asset::MeshVertex> skinVerticesScratch;
    std::vector<Math::Matrix4x4> skinModelSpaceScratch;
    std::uint64_t skinnedFrame = 0U;
    std::size_t skinnedMeshesThisFrame = 0U;
    std::unordered_map<std::uint8_t, MeshGpuResources> primitiveMeshCache;
    /// Keeps each imported mesh that is drawn without a material loaded between frames. Pruned
    /// when no entity names the mesh any more.
    std::unordered_map<Asset::AssetGuid, Asset::AssetHandle<Asset::MeshAsset>> unmaterialedMeshHandles;
    std::unordered_map<Asset::AssetGuid, MaterialGpuResources> materialCache;

    /// GPU textures uploaded from a loaded TextureAsset, cached by that texture's own
    /// AssetGuid — independent of materialCache, so two materials sharing an albedo texture
    /// GUID upload it only once.
    std::unordered_map<Asset::AssetGuid, TextureHandle> textureCache;
    /// Permanent texture-resolution failures (asset load or GPU upload) remain on the fallback
    /// path until an explicit texture asset reload event. This prevents repeated failed-handle
    /// diagnostics and repeated invalid GPU uploads after a material cache rebuild.
    std::unordered_set<Asset::AssetGuid> failedTextureGuids;
    RenderGraph renderGraph;
    RenderQueue frameQueue;

    /// The decal pass and what it published this frame. Held rather than rebuilt per call for the
    /// same reason the queue is: the vectors keep their capacity, and the pass clears them at the
    /// top of every build rather than making the allocator do it.
    DecalRenderer decalRenderer;
    DecalDrawList decalDraws;
    /// This frame's decal geometry and the commands that draw it, built from decalDraws in the same
    /// frame step and consumed by the MainColor pass.
    DecalDrawPlan decalPlan;
    /// The program Decal3D's patches are painted with - unlit paint blended over the shaded surface,
    /// so a decal needs no material shader to be visible.
    std::shared_ptr<Shader::ShaderProgram> decalProgram;
    /// Per-decal vertex and index buffers, re-uploaded every frame because the patches are rebuilt
    /// every frame - a receiver can move, and so can the decal. Mirrors skinnedMeshCache below it:
    /// keyed by entity, sized to the geometry it currently holds, and entries no plan touched are
    /// released at the next one.
    struct DecalGpu final {
        BufferHandle vertexBuffer = kInvalidBufferHandle;
        BufferHandle indexBuffer = kInvalidBufferHandle;
        std::size_t vertexBytes = 0U;
        std::size_t indexBytes = 0U;
        std::uint64_t frame = 0U;
    };
    std::unordered_map<std::uint64_t, DecalGpu> decalBuffers;
    std::uint64_t decalFrame = 0U;
    struct ShadowPrimitiveDraw final {
        Math::Matrix4x4 worldMatrix = Math::Matrix4x4::Identity();
        Scene::PrimitiveMeshKind kind = Scene::PrimitiveMeshKind::Cube;
        Asset::AssetGuid meshGuid = Asset::kInvalidAssetGuid;
        const Asset::MeshAsset* mesh = nullptr;
        const MeshGpuResources* skinned = nullptr;
        /// The primitive's own material, so a graph that displaces its vertices can displace them
        /// in the shadow map too. A per-surface override is a path, not a GUID, and is not resolved
        /// here: such a draw keeps the component's material or the plain shadow program.
        Asset::AssetGuid materialGuid = Asset::kInvalidAssetGuid;
    };
    std::array<RenderQueue, kShadowCascadeCount> shadowQueues;
    std::array<std::vector<ShadowPrimitiveDraw>, kShadowCascadeCount> shadowPrimitiveQueues;
    std::array<std::vector<ShadowPrimitiveDraw>, kMaxShadowTiles> shadowAtlasPrimitiveQueues;
    std::vector<PrimitiveRenderItem> primitiveItems;
    struct ActiveSkeletonEntry final {
        Scene::Entity entity = Scene::kInvalidEntity;
        Scene::Entity parent = Scene::kInvalidEntity;
        const Scene::Skeleton3DComponent* component = nullptr;
    };
    std::vector<ActiveSkeletonEntry> frameSkeletons;

    /// Last frame's primitive placement per entity, reused when nothing about that entity changed.
    ///
    /// WHY THIS EXISTS. The mesh path already caches placement; the primitive path was left
    /// recomputing the same TRS compose and bounds transform every frame for objects that had not
    /// moved. Measured on this engine's own maths: recomputing a primitive placement costs about
    /// 123 us per 1000, comparing the key and reusing the answer about 1.8 us - roughly 67x.
    /// Primitives are overwhelmingly static scene dressing, so nearly all of that work was
    /// recomputing the previous frame's answer.
    ///
    /// Keyed by Entity, which is generational, so a destroyed entity whose index is reused gets
    /// a different key and cannot inherit the dead entity's bounds. Bounded by the same
    /// seen-this-frame prune the mesh cache uses - without it a long session retains an entry for
    /// every primitive the scene ever had.
    std::unordered_map<Scene::Entity, PrimitivePlacementCacheEntry> primitivePlacementCache;

    /// Monotonic stamp for the prune above. Starts at 0 and is pre-incremented, so a live entry
    /// always has a non-zero lastSeenFrame and "never populated" stays distinguishable.
    std::uint64_t primitiveFrameIndex = 0U;
    ParticleDrawRecording particleDrawRecording;
    Events::EventSubscription reloadSubscription;
    /// Reloads announced by AssetReloadedEvent whose AssetLoadCompletedEvent has not arrived
    /// yet. See OnAssetReloaded for why the announcement alone cannot invalidate correctly.
    Events::EventSubscription loadCompletedSubscription;
    std::unordered_set<Asset::AssetGuid> reloadsInFlight;
    const Scene::ParticleRuntime* particleRuntimeForFrame = nullptr;

    /// Set only for the duration of a RenderFrameToRegion() call (Phase 3's ViewportManager
    /// split-view support), mirroring particleRuntimeForFrame's own scoped-field pattern just
    /// above. The ToneMapping pass reads this when building its RenderPassDesc, so a full-frame
    /// RenderFrame() call (this field left nullopt) is unaffected.
    std::optional<ViewportRect> destinationViewportOverride;

    /// Set only for the duration of a RenderFrameToTarget() call, mirroring
    /// destinationViewportOverride's own scoped-field pattern directly above. The ToneMapping pass
    /// reads this when building its RenderPassDesc's colorAttachment/depthAttachment, so a
    /// full-frame RenderFrame() call (this field left nullopt) still targets the presentation
    /// surface exactly as before.
    std::optional<std::pair<TextureHandle, TextureHandle>> destinationTextureOverride;
    /// Tier 2.3: layers of the override pair the current RenderFrameToTarget() call renders
    /// (probe capture aims faces at cube layers). Read only when destinationTextureOverride is
    /// set; plain zeros (not optionals) so the pass builders below stay branch-symmetric.
    std::uint32_t destinationColorLayerOverride = 0U;
    std::uint32_t destinationDepthLayerOverride = 0U;

    /// Set only alongside destinationTextureOverride, from RenderFrameToTarget()'s own
    /// width/height parameters - TextureHandle has no queryable size on IRenderDevice, so the
    /// UIOverlay pass's orthographic projection needs this supplied directly rather than read from
    /// targetWidth/targetHeight (which describe this renderer's own internal color/depth targets,
    /// not the caller-supplied destination texture pair). A zero width/height in either slot means
    /// "not usable for UI" (see the UIOverlay pass's own gating), matching the interface's
    /// documented default of skipping UI when the size is unknown.
    std::optional<std::pair<std::uint32_t, std::uint32_t>> destinationTextureSizeOverride;

    /// Set via SetUIRuntime(); read fresh by the "UIOverlay" pass every RenderFrame* call.
    const UI::UIRuntime* uiRuntimeForFrame = nullptr;
    /// Built-in UI overlay program (engine/render/shader/built_in/ui_overlay.glsl) - position +
    /// texcoord + vertex color, alpha-blended, samples whichever texture is bound (the font atlas
    /// for glyph quads, fallbackWhiteTexture for solid quads, and resolved asset textures for images -
    /// see RecordUIOverlayItems).
    std::shared_ptr<Shader::ShaderProgram> uiOverlayProgram;
    /// The font atlas's baked RGBA8 bitmap, uploaded to the GPU lazily on first use (the bitmap
    /// never changes after baking, so one upload for the renderer's whole lifetime suffices).
    TextureHandle uiFontAtlasTexture = kInvalidTextureHandle;
    BufferHandle uiVertexBuffer = kInvalidBufferHandle;
    std::vector<BufferHandle> uiVertexBuffers;
    std::size_t nextUiVertexBufferIndex = 0U;
    std::vector<UIVertex> uiVertexStaging;

    const VfxDrawList* vfxDrawListForFrame = nullptr;
    VfxSpriteRenderer vfxSpriteRenderer;
    VfxSpriteFrameContext vfxFrameContext{};
    std::unordered_map<Asset::AssetGuid, Asset::AssetHandle<Asset::MaterialAsset>> vfxMaterialHandles;
    std::unordered_set<Asset::AssetGuid> vfxReferencedTextureGuids;

    Impl(IRenderDevice& renderDeviceIn, IRenderSystem& renderSystemIn, IMeshRenderer& meshRendererIn,
            ICameraSystem& cameraSystemIn, ILightSystem& lightSystemIn,
            Shader::IShaderManager& shaderManagerIn, Asset::IAssetManager& assetManagerIn,
            Asset::IAssetDatabase& assetDatabaseIn, Events::IEventSystem& eventSystemIn,
            std::uint32_t targetWidthIn, std::uint32_t targetHeightIn, Math::Vector3 ambientColorIn,
            std::uint32_t shadowMapResolutionIn, float shadowMapHalfExtentIn, float shadowMapNearPlaneIn,
            float shadowMapFarPlaneIn, float shadowFrustumPaddingIn, float shadowCascadeSplitLambdaIn,
            float shadowCascadeBlendRatioIn, std::uint32_t shadowPcfKernelRadiusIn)
        : renderDevice(renderDeviceIn), renderSystem(renderSystemIn), meshRenderer(meshRendererIn),
          cameraSystem(cameraSystemIn), lightSystem(lightSystemIn), shaderManager(shaderManagerIn),
          assetManager(assetManagerIn), assetDatabase(assetDatabaseIn), eventSystem(eventSystemIn),
          uniformNames(GetRendererUniformNames()), targetWidth(targetWidthIn), targetHeight(targetHeightIn), ambientColor(ambientColorIn),
          shadowMapResolution(shadowMapResolutionIn), shadowMapHalfExtent(shadowMapHalfExtentIn),
          shadowMapNearPlane(shadowMapNearPlaneIn), shadowMapFarPlane(shadowMapFarPlaneIn),
          shadowFrustumPadding(SanitizeFiniteNonNegative(shadowFrustumPaddingIn, 0.0F,
                                                             "shadowFrustumPadding")),
          shadowCascadeSplitLambda(SanitizeFiniteClamped(shadowCascadeSplitLambdaIn, 0.6F, 0.0F, 1.0F,
                                                            "shadowCascadeSplitLambda")),
          shadowCascadeBlendRatio(SanitizeFiniteClamped(shadowCascadeBlendRatioIn, 0.0F, 0.0F, 0.25F,
                                                            "shadowCascadeBlendRatio")),
          shadowPcfKernelRadius(static_cast<std::int32_t>(std::min(shadowPcfKernelRadiusIn, 2U))),
          computeSystem(renderDeviceIn),
          indirectCull(renderDeviceIn, computeSystem) {}

    /// Creates the base target set for `width`x`height`, or returns nullopt having destroyed any
    /// partial allocation. The six base targets are created together because a half-built set is
    /// not usable; higher bloom scales are added later, only when requested.
    [[nodiscard]] std::optional<SizedTargetSet> CreateTargetSet(const std::uint32_t width,
                                                                      const std::uint32_t height) {
        const TextureFormat sceneColorFormat =
            SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
        SizedTargetSet set;
        set.colorTarget =
            renderDevice.CreateTexture(TextureDesc{width, height, sceneColorFormat, 1});
        set.depthTarget =
            renderDevice.CreateTexture(TextureDesc{width, height, TextureFormat::Depth32Float, 1});
        const std::uint32_t halfWidth = HalfExtent(width);
        const std::uint32_t halfHeight = HalfExtent(height);
        BloomMipTargets& baseBloomTargets = set.bloomMipTargets[0U];
        baseBloomTargets.bright =
            renderDevice.CreateTexture(TextureDesc{halfWidth, halfHeight, sceneColorFormat, 1});
        baseBloomTargets.blurA =
            renderDevice.CreateTexture(TextureDesc{halfWidth, halfHeight, sceneColorFormat, 1});
        baseBloomTargets.blurB =
            renderDevice.CreateTexture(TextureDesc{halfWidth, halfHeight, sceneColorFormat, 1});
        const auto createSingleChannelTarget = [this](const std::uint32_t targetW, const std::uint32_t targetH) {
            TextureHandle handle =
                renderDevice.CreateTexture(TextureDesc{targetW, targetH, TextureFormat::R8Unorm, 1});
            if (handle == kInvalidTextureHandle) {
                handle = renderDevice.CreateTexture(TextureDesc{targetW, targetH, TextureFormat::RGBA8Unorm, 1});
            }
            return handle;
        };
        set.ssaoTarget = createSingleChannelTarget(halfWidth, halfHeight);
        set.ssaoBlurTarget = createSingleChannelTarget(halfWidth, halfHeight);
        set.contactShadowTarget = createSingleChannelTarget(width, height);
        set.ssrTarget =
            renderDevice.CreateTexture(TextureDesc{halfWidth, halfHeight, sceneColorFormat, 1});
        if (set.ssrTarget == kInvalidTextureHandle && sceneColorFormat != TextureFormat::RGBA8Unorm) {
            set.ssrTarget =
                renderDevice.CreateTexture(TextureDesc{halfWidth, halfHeight, TextureFormat::RGBA8Unorm, 1});
        }

        // Color and depth are load-bearing: without them there is no frame at all. The
        // post-process targets are not - RenderFrame() guards on their validity and skips those
        // passes - so a set missing only those is still returned and still usable, preserving the
        // pre-cache behavior exactly.
        if (set.colorTarget == kInvalidTextureHandle || set.depthTarget == kInvalidTextureHandle) {
            DestroyTargetSet(set);
            return std::nullopt;
        }
        if (baseBloomTargets.bright == kInvalidTextureHandle ||
            baseBloomTargets.blurA == kInvalidTextureHandle ||
            baseBloomTargets.blurB == kInvalidTextureHandle || set.ssaoTarget == kInvalidTextureHandle ||
            set.contactShadowTarget == kInvalidTextureHandle) {
            for (BloomMipTargets& bloomTargets : set.bloomMipTargets) {
                DestroyTextureIfValid(renderDevice, bloomTargets.bright);
                DestroyTextureIfValid(renderDevice, bloomTargets.blurA);
                DestroyTextureIfValid(renderDevice, bloomTargets.blurB);
                bloomTargets = BloomMipTargets{};
            }
            DestroyTextureIfValid(renderDevice, set.ssaoTarget);
            DestroyTextureIfValid(renderDevice, set.ssaoBlurTarget);
            DestroyTextureIfValid(renderDevice, set.contactShadowTarget);
            DestroyTextureIfValid(renderDevice, set.ssrTarget);
            set.bloomMipTargetCount = 0U;
            set.ssaoTarget = kInvalidTextureHandle;
            set.ssaoBlurTarget = kInvalidTextureHandle;
            set.contactShadowTarget = kInvalidTextureHandle;
            set.ssrTarget = kInvalidTextureHandle;
            AE_WARNING("Renderer3D: post-process target creation failed at {}x{}; bloom/SSAO/contact "
                        "shadow passes will be skipped at this size",
                        halfWidth, halfHeight);
        } else {
            set.bloomMipTargetCount = 1U;
        }
        return set;
    }

    void DestroyTargetSet(const SizedTargetSet& set) {
        DestroyTextureIfValid(renderDevice, set.colorTarget);
        DestroyTextureIfValid(renderDevice, set.depthTarget);
        for (const BloomMipTargets& bloomTargets : set.bloomMipTargets) {
            DestroyTextureIfValid(renderDevice, bloomTargets.bright);
            DestroyTextureIfValid(renderDevice, bloomTargets.blurA);
            DestroyTextureIfValid(renderDevice, bloomTargets.blurB);
        }
        DestroyTextureIfValid(renderDevice, set.ssaoTarget);
        DestroyTextureIfValid(renderDevice, set.ssaoBlurTarget);
        DestroyTextureIfValid(renderDevice, set.contactShadowTarget);
        DestroyTextureIfValid(renderDevice, set.ssrTarget);
        DestroyTextureIfValid(renderDevice, set.taaHistoryTargets[0]);
        DestroyTextureIfValid(renderDevice, set.taaHistoryTargets[1]);
        DestroyTextureIfValid(renderDevice, set.wboitAccumTarget);
        DestroyTextureIfValid(renderDevice, set.wboitRevealTarget);
        DestroyTextureIfValid(renderDevice, set.gBufferNormalTarget);
        DestroyTextureIfValid(renderDevice, set.velocityTarget);
        DestroyTextureIfValid(renderDevice, set.waterBackdropTarget);
    }

    void RecreateTargetSetsForProfileFormatChange() {
        const std::uint32_t activeW = targetWidth;
        const std::uint32_t activeH = targetHeight;
        for (const auto& [sizeKey, set] : targetSetCache) {
            DestroyTargetSet(set);
        }
        targetSetCache.clear();
        colorTarget = kInvalidTextureHandle;
        depthTarget = kInvalidTextureHandle;
        bloomMipTargets = {};
        bloomMipTargetCount = 0U;
        ssaoTarget = kInvalidTextureHandle;
        ssaoBlurTarget = kInvalidTextureHandle;
        contactShadowTarget = kInvalidTextureHandle;
        ssrTarget = kInvalidTextureHandle;
        gBufferNormalTarget = kInvalidTextureHandle;
        velocityTarget = kInvalidTextureHandle;
        waterBackdropTarget = kInvalidTextureHandle;
        if (activeW > 0U && activeH > 0U) {
            if (std::optional<SizedTargetSet> recreated = CreateTargetSet(activeW, activeH);
                recreated.has_value()) {
                const auto inserted = targetSetCache.emplace(std::pair{activeW, activeH}, *recreated);
                ActivateTargetSet(inserted.first->second, activeW, activeH);
            }
        }
    }

    void EnsureShadowMapResolution(const std::uint32_t requestedResolution) {
        const std::uint32_t clamped = std::clamp(requestedResolution, 256U, 4096U);
        if (clamped == shadowMapResolution && AreShadowMapTargetsValid(shadowMapTargets)) {
            return;
        }
        for (TextureHandle& target : shadowMapTargets) {
            DestroyTextureIfValid(renderDevice, target);
            target = renderDevice.CreateTexture(
                TextureDesc{clamped, clamped, TextureFormat::Depth32Float, 1});
        }
        shadowMapResolution = clamped;
    }

    [[nodiscard]] Shader::ShaderProgramStagesDesc MakeLitStagesDescForProfile(
        const Platform::RendererProfile profile) const {
        Shader::ShaderProgramStagesDesc desc = defaultLitStagesDesc;
        if (profile == Platform::RendererProfile::Compatibility) {
            desc.vertexSource.extraDefines.emplace_back("AE_COMPATIBILITY", "1");
            desc.fragmentSource.extraDefines.emplace_back("AE_COMPATIBILITY", "1");
        } else if (profile == Platform::RendererProfile::Mobile) {
            desc.vertexSource.extraDefines.emplace_back("AE_MOBILE_PROFILE", "1");
            desc.fragmentSource.extraDefines.emplace_back("AE_MOBILE_PROFILE", "1");
        }
        return desc;
    }

    void EnsureDefaultLitProgramsForProfile(const Platform::RendererProfile profile) {
        if (defaultLitStagesDesc.vertexLayout.empty()) {
            return;
        }
        const std::size_t idx = std::min<std::size_t>(static_cast<std::size_t>(profile), 2U);
        if (defaultLitProgramsByProfile[idx] == nullptr) {
            Shader::ShaderProgramStagesDesc desc = MakeLitStagesDescForProfile(profile);
            desc.debugName = "BuiltInLit default (" +
                                std::string(Platform::GetRendererProfileName(profile)) + ")";
            defaultLitProgramsByProfile[idx] = shaderManager.CreateProgramFromStages(desc);
            const std::uint32_t key =
                (static_cast<std::uint32_t>(idx) << 16U) |
                MaterialPipelineState{desc.blendMode, desc.cullMode, desc.depthTestEnabled, desc.depthWriteEnabled}
                    .Pack();
            standardLitPrograms.emplace(key, defaultLitProgramsByProfile[idx]);

            Shader::ShaderProgramStagesDesc blendedDesc = desc;
            blendedDesc.depthWriteEnabled = false;
            blendedDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
            blendedDesc.depthCompare = DepthCompare::LessOrEqual;
            blendedDesc.debugName = desc.debugName + " blended";
            defaultLitBlendedProgramsByProfile[idx] = shaderManager.CreateProgramFromStages(blendedDesc);
        }
        defaultLitMaterialResources.program = defaultLitProgramsByProfile[idx];
        defaultLitMaterialResources.blendedProgram = defaultLitBlendedProgramsByProfile[idx];
        if (defaultLitEarlyZProgramsByProfile[idx] == nullptr) {
            Shader::ShaderProgramStagesDesc earlyZDesc = MakeLitStagesDescForProfile(profile);
            earlyZDesc.fragmentSource.extraDefines.emplace_back("AE_EARLY_Z", "1");
            earlyZDesc.debugName = "BuiltInLit default (" +
                                  std::string(Platform::GetRendererProfileName(profile)) + ") early-z";
            defaultLitEarlyZProgramsByProfile[idx] = shaderManager.CreateProgramFromStages(earlyZDesc);
        }
        defaultLitMaterialResources.earlyZProgram = defaultLitEarlyZProgramsByProfile[idx];
    }

    [[nodiscard]] SizedTargetSet* ActiveTargetSetMutable() noexcept {
        const auto it = targetSetCache.find({targetWidth, targetHeight});
        return it == targetSetCache.end() ? nullptr : &it->second;
    }

    [[nodiscard]] bool EnsureTaaTargets() {
        SizedTargetSet* const set = ActiveTargetSetMutable();
        if (set == nullptr || targetWidth == 0U || targetHeight == 0U) {
            return false;
        }
        if (set->taaHistoryTargets[0] != kInvalidTextureHandle &&
            set->taaHistoryTargets[1] != kInvalidTextureHandle) {
            return true;
        }
        const TextureFormat sceneColorFormat =
            SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
        for (TextureHandle& handle : set->taaHistoryTargets) {
            if (handle == kInvalidTextureHandle) {
                handle = renderDevice.CreateTexture(
                    TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
            }
        }
        if (set->taaHistoryTargets[0] == kInvalidTextureHandle ||
            set->taaHistoryTargets[1] == kInvalidTextureHandle) {
            DestroyTextureIfValid(renderDevice, set->taaHistoryTargets[0]);
            DestroyTextureIfValid(renderDevice, set->taaHistoryTargets[1]);
            set->taaHistoryTargets = {kInvalidTextureHandle, kInvalidTextureHandle};
            set->taaHistoryValid = false;
            return false;
        }
        set->taaHistoryValid = false;
        return true;
    }

    [[nodiscard]] bool EnsureWboitTargets() {
        SizedTargetSet* const set = ActiveTargetSetMutable();
        if (set == nullptr || targetWidth == 0U || targetHeight == 0U) {
            return false;
        }
        if (set->wboitAccumTarget != kInvalidTextureHandle &&
            set->wboitRevealTarget != kInvalidTextureHandle) {
            return true;
        }
        const TextureFormat sceneColorFormat =
            SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
        if (set->wboitAccumTarget == kInvalidTextureHandle) {
            set->wboitAccumTarget = renderDevice.CreateTexture(
                TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
        }
        if (set->wboitRevealTarget == kInvalidTextureHandle) {
            set->wboitRevealTarget = renderDevice.CreateTexture(
                TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
        }
        if (set->wboitAccumTarget == kInvalidTextureHandle ||
            set->wboitRevealTarget == kInvalidTextureHandle) {
            DestroyTextureIfValid(renderDevice, set->wboitAccumTarget);
            DestroyTextureIfValid(renderDevice, set->wboitRevealTarget);
            set->wboitAccumTarget = kInvalidTextureHandle;
            set->wboitRevealTarget = kInvalidTextureHandle;
            return false;
        }
        return true;
    }

    [[nodiscard]] bool EnsureGBufferAndMotionTargets() {
        SizedTargetSet* const set = ActiveTargetSetMutable();
        if (set == nullptr || targetWidth == 0U || targetHeight == 0U) {
            return false;
        }
        if (set->gBufferNormalTarget != kInvalidTextureHandle &&
            set->velocityTarget != kInvalidTextureHandle) {
            return true;
        }
        const TextureFormat sceneColorFormat =
            SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
        if (set->gBufferNormalTarget == kInvalidTextureHandle) {
            set->gBufferNormalTarget = renderDevice.CreateTexture(
                TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
            if (set->gBufferNormalTarget == kInvalidTextureHandle &&
                sceneColorFormat != TextureFormat::RGBA8Unorm) {
                set->gBufferNormalTarget = renderDevice.CreateTexture(
                    TextureDesc{targetWidth, targetHeight, TextureFormat::RGBA8Unorm, 1});
            }
        }
        if (set->velocityTarget == kInvalidTextureHandle) {
            set->velocityTarget = renderDevice.CreateTexture(
                TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
            if (set->velocityTarget == kInvalidTextureHandle &&
                sceneColorFormat != TextureFormat::RGBA8Unorm) {
                set->velocityTarget = renderDevice.CreateTexture(
                    TextureDesc{targetWidth, targetHeight, TextureFormat::RGBA8Unorm, 1});
            }
        }
        if (set->gBufferNormalTarget == kInvalidTextureHandle ||
            set->velocityTarget == kInvalidTextureHandle) {
            DestroyTextureIfValid(renderDevice, set->gBufferNormalTarget);
            DestroyTextureIfValid(renderDevice, set->velocityTarget);
            set->gBufferNormalTarget = kInvalidTextureHandle;
            set->velocityTarget = kInvalidTextureHandle;
            return false;
        }
        gBufferNormalTarget = set->gBufferNormalTarget;
        velocityTarget = set->velocityTarget;
        return true;
    }

    [[nodiscard]] bool EnsureWaterBackdropTarget() {
        SizedTargetSet* const set = ActiveTargetSetMutable();
        if (set == nullptr || targetWidth == 0U || targetHeight == 0U) {
            return false;
        }
        if (set->waterBackdropTarget == kInvalidTextureHandle) {
            const TextureFormat sceneColorFormat =
                SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
            set->waterBackdropTarget = renderDevice.CreateTexture(
                TextureDesc{targetWidth, targetHeight, sceneColorFormat, 1});
            if (set->waterBackdropTarget == kInvalidTextureHandle &&
                sceneColorFormat != TextureFormat::RGBA8Unorm) {
                set->waterBackdropTarget = renderDevice.CreateTexture(
                    TextureDesc{targetWidth, targetHeight, TextureFormat::RGBA8Unorm, 1});
            }
        }
        if (set->waterBackdropTarget == kInvalidTextureHandle) {
            return false;
        }
        waterBackdropTarget = set->waterBackdropTarget;
        return true;
    }

    [[nodiscard]] bool EnsureWaterGridMesh() {
        if (waterGridVertexBuffer != kInvalidBufferHandle &&
            waterGridIndexBuffer != kInvalidBufferHandle && waterGridIndexCount > 0U) {
            return true;
        }
        constexpr std::uint32_t kGridDivs = 16U;
        constexpr std::uint32_t kVertsPerSide = kGridDivs + 1U;
        std::vector<Asset::MeshVertex> vertices;
        std::vector<std::uint32_t> indices;
        vertices.reserve(static_cast<std::size_t>(kVertsPerSide) * kVertsPerSide);
        indices.reserve(static_cast<std::size_t>(kGridDivs) * kGridDivs * 6U);
        for (std::uint32_t r = 0U; r < kVertsPerSide; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(kGridDivs);
            const float z = v - 0.5F;
            for (std::uint32_t c = 0U; c < kVertsPerSide; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(kGridDivs);
                const float x = u - 0.5F;
                vertices.push_back(Asset::MeshVertex{
                    Math::Vector3{x, 0.0F, z}, Math::Vector3{0.0F, 1.0F, 0.0F}, u, v});
            }
        }
        for (std::uint32_t r = 0U; r < kGridDivs; ++r) {
            for (std::uint32_t c = 0U; c < kGridDivs; ++c) {
                const std::uint32_t i00 = r * kVertsPerSide + c;
                const std::uint32_t i10 = i00 + 1U;
                const std::uint32_t i01 = (r + 1U) * kVertsPerSide + c;
                const std::uint32_t i11 = i01 + 1U;
                indices.push_back(i00);
                indices.push_back(i01);
                indices.push_back(i10);
                indices.push_back(i10);
                indices.push_back(i01);
                indices.push_back(i11);
            }
        }
        const std::span<const std::byte> vBytes =
            std::as_bytes(std::span<const Asset::MeshVertex>(vertices));
        const std::span<const std::byte> iBytes =
            std::as_bytes(std::span<const std::uint32_t>(indices));
        waterGridVertexBuffer =
            renderDevice.CreateBuffer(BufferDesc{vBytes.size(), BufferUsage::Vertex}, vBytes);
        waterGridIndexBuffer =
            renderDevice.CreateBuffer(BufferDesc{iBytes.size(), BufferUsage::Index}, iBytes);
        if (waterGridVertexBuffer == kInvalidBufferHandle ||
            waterGridIndexBuffer == kInvalidBufferHandle) {
            DestroyBufferIfValid(renderDevice, waterGridVertexBuffer);
            DestroyBufferIfValid(renderDevice, waterGridIndexBuffer);
            waterGridVertexBuffer = kInvalidBufferHandle;
            waterGridIndexBuffer = kInvalidBufferHandle;
            waterGridIndexCount = 0U;
            return false;
        }
        waterGridIndexCount = static_cast<std::uint32_t>(indices.size());
        return true;
    }

    [[nodiscard]] bool EnsureClusteredLightBuffers() {
        if (rendererProfileResolution.effective != Platform::RendererProfile::ForwardPlus ||
            renderDevice.GetCapabilities().storageBuffers == RenderFeatureSupport::Unsupported) {
            return false;
        }
        if (clusteredLightBuffer != kInvalidBufferHandle &&
            clusteredCellBuffer != kInvalidBufferHandle &&
            clusteredIndexBuffer != kInvalidBufferHandle) {
            return true;
        }
        if (clusteredLightBuffer == kInvalidBufferHandle) {
            clusteredLightBuffer = renderDevice.CreateBuffer(BufferDesc{
                kMaxClusteredLights * sizeof(ClusteredGpuLight), BufferUsage::Storage});
        }
        if (clusteredCellBuffer == kInvalidBufferHandle) {
            clusteredCellBuffer = renderDevice.CreateBuffer(BufferDesc{
                kTotalLightClusters * sizeof(LightClusterCell), BufferUsage::Storage});
        }
        if (clusteredIndexBuffer == kInvalidBufferHandle) {
            clusteredIndexBuffer = renderDevice.CreateBuffer(BufferDesc{
                kMaxClusterLightIndices * sizeof(std::uint32_t), BufferUsage::Storage});
        }
        if (clusteredLightBuffer == kInvalidBufferHandle ||
            clusteredCellBuffer == kInvalidBufferHandle ||
            clusteredIndexBuffer == kInvalidBufferHandle) {
            DestroyBufferIfValid(renderDevice, clusteredLightBuffer);
            DestroyBufferIfValid(renderDevice, clusteredCellBuffer);
            DestroyBufferIfValid(renderDevice, clusteredIndexBuffer);
            clusteredLightBuffer = kInvalidBufferHandle;
            clusteredCellBuffer = kInvalidBufferHandle;
            clusteredIndexBuffer = kInvalidBufferHandle;
            return false;
        }
        return true;
    }

    /// Points the active target members at `set`. Every render pass reads these members, so
    /// switching sets is exactly this and nothing more - the cache is invisible to the passes.
    void ActivateTargetSet(const SizedTargetSet& set, const std::uint32_t width,
                              const std::uint32_t height) noexcept {
        colorTarget = set.colorTarget;
        depthTarget = set.depthTarget;
        bloomMipTargets = set.bloomMipTargets;
        bloomMipTargetCount = set.bloomMipTargetCount;
        ssaoTarget = set.ssaoTarget;
        ssaoBlurTarget = set.ssaoBlurTarget;
        contactShadowTarget = set.contactShadowTarget;
        ssrTarget = set.ssrTarget;
        gBufferNormalTarget = set.gBufferNormalTarget;
        velocityTarget = set.velocityTarget;
        waterBackdropTarget = set.waterBackdropTarget;
        targetWidth = width;
        targetHeight = height;
    }

    /// Adds any requested downsample levels to this size's cached target set. Additional levels
    /// are allocated lazily so the default one-scale bloom and other cached view sizes pay no cost.
    [[nodiscard]] std::uint32_t EnsureBloomMipTargets(const std::uint32_t requestedMipCount) {
        const std::pair<std::uint32_t, std::uint32_t> key{targetWidth, targetHeight};
        const auto cachedIt = targetSetCache.find(key);
        if (cachedIt == targetSetCache.end()) {
            return 0U;
        }
        SizedTargetSet& set = cachedIt->second;
        if (set.bloomMipTargetCount == 0U) {
            return 0U;
        }

        const std::uint32_t targetMipCount = std::min(
            requestedMipCount, MaximumBloomMipCountForTarget(targetWidth, targetHeight));
        std::uint32_t mipWidth = HalfExtent(targetWidth);
        std::uint32_t mipHeight = HalfExtent(targetHeight);
        const TextureFormat sceneColorFormat =
            SceneColorTargetFormat(renderDevice, rendererProfileResolution.effective);
        for (std::uint32_t mipIndex = 1U; mipIndex < targetMipCount; ++mipIndex) {
            mipWidth = HalfExtent(mipWidth);
            mipHeight = HalfExtent(mipHeight);
            if (set.bloomMipTargetCount > mipIndex) {
                continue;
            }

            BloomMipTargets targets;
            targets.bright = renderDevice.CreateTexture(
                TextureDesc{mipWidth, mipHeight, sceneColorFormat, 1});
            targets.blurA = renderDevice.CreateTexture(
                TextureDesc{mipWidth, mipHeight, sceneColorFormat, 1});
            targets.blurB = renderDevice.CreateTexture(
                TextureDesc{mipWidth, mipHeight, sceneColorFormat, 1});
            if (targets.bright == kInvalidTextureHandle || targets.blurA == kInvalidTextureHandle ||
                targets.blurB == kInvalidTextureHandle) {
                DestroyTextureIfValid(renderDevice, targets.bright);
                DestroyTextureIfValid(renderDevice, targets.blurA);
                DestroyTextureIfValid(renderDevice, targets.blurB);
                AE_WARNING("Renderer3D: Bloom mip {} target allocation failed at {}x{}; using {} levels",
                            mipIndex, mipWidth, mipHeight, set.bloomMipTargetCount);
                break;
            }
            set.bloomMipTargets[mipIndex] = targets;
            set.bloomMipTargetCount = mipIndex + 1U;
        }
        ActivateTargetSet(set, targetWidth, targetHeight);
        return std::min(targetMipCount, set.bloomMipTargetCount);
    }

    [[nodiscard]] bool ResizeTargets(const std::uint32_t newWidth, const std::uint32_t newHeight) {
        if (newWidth == 0U || newHeight == 0U) {
            return false;
        }
        if (targetWidth == newWidth && targetHeight == newHeight &&
            colorTarget != kInvalidTextureHandle) {
            return true;
        }

        const std::pair<std::uint32_t, std::uint32_t> key{newWidth, newHeight};
        const auto cachedIt = targetSetCache.find(key);
        if (cachedIt != targetSetCache.end()) {
            // The whole point: a size seen before costs a handful of pointer assignments, not
            // texture allocations. This is the path a steady-state split view takes every frame.
            ActivateTargetSet(cachedIt->second, newWidth, newHeight);
            return true;
        }

        // A genuinely new size. Evict first if the cache has grown past its bound - a window being
        // dragged produces a new size every frame, and those sets are dead the moment they are
        // made. Clearing wholesale rather than evicting one entry keeps this simple and cannot
        // free a set that is about to be reactivated, because the active set is re-created
        // immediately below.
        if (targetSetCache.size() >= kMaximumCachedTargetSets) {
            for (const auto& [cachedSize, cachedSet] : targetSetCache) {
                static_cast<void>(cachedSize);
                DestroyTargetSet(cachedSet);
            }
            targetSetCache.clear();
            colorTarget = kInvalidTextureHandle;
            depthTarget = kInvalidTextureHandle;
            bloomMipTargets = {};
            bloomMipTargetCount = 0U;
            ssaoTarget = kInvalidTextureHandle;
            ssaoBlurTarget = kInvalidTextureHandle;
            contactShadowTarget = kInvalidTextureHandle;
            ssrTarget = kInvalidTextureHandle;
            gBufferNormalTarget = kInvalidTextureHandle;
            velocityTarget = kInvalidTextureHandle;
        }

        std::optional<SizedTargetSet> created = CreateTargetSet(newWidth, newHeight);
        if (!created.has_value()) {
            AE_WARNING("Renderer3D: adaptive target resize rejected ({}x{}); retaining {}x{}",
                        newWidth, newHeight, targetWidth, targetHeight);
            return false;
        }

        const auto inserted = targetSetCache.emplace(key, *created);
        ActivateTargetSet(inserted.first->second, newWidth, newHeight);
        AE_INFO("Renderer3D: adaptive targets resized to {}x{}", targetWidth, targetHeight);
        return true;
    }

    void EvictUnreferencedTextureCacheEntries() {
        std::unordered_set<Asset::AssetGuid> referencedTextureGuids;
        for (const auto& [materialGuid, resources] : materialCache) {
            static_cast<void>(materialGuid);
            if (resources.albedoTextureGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(resources.albedoTextureGuid);
            }
            if (resources.normalTextureGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(resources.normalTextureGuid);
            }
            if (resources.aoTextureGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(resources.aoTextureGuid);
            }
            if (resources.metallicRoughnessTextureGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(resources.metallicRoughnessTextureGuid);
            }
            if (resources.emissiveTextureGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(resources.emissiveTextureGuid);
            }
        }
        if (skyTextureGuid != Asset::kInvalidAssetGuid) {
            referencedTextureGuids.insert(skyTextureGuid);
        }
        if (lutTextureGuid != Asset::kInvalidAssetGuid) {
            referencedTextureGuids.insert(lutTextureGuid);
        }
        for (const Asset::AssetGuid vfxTexGuid : vfxReferencedTextureGuids) {
            if (vfxTexGuid != Asset::kInvalidAssetGuid) {
                referencedTextureGuids.insert(vfxTexGuid);
            }
        }
        for (auto textureIt = textureCache.begin(); textureIt != textureCache.end();) {
            if (!referencedTextureGuids.contains(textureIt->first)) {
                DestroyTextureIfValid(renderDevice, textureIt->second);
                textureIt = textureCache.erase(textureIt);
            } else {
                ++textureIt;
            }
        }
    }

    [[nodiscard]] VfxResolvedBatchAppearance ResolveVfxBatchAppearance(
        const std::string_view texturePath,
        const std::string_view materialPath) {
        VfxResolvedBatchAppearance result{};
        result.albedoTexture = fallbackWhiteTexture;
        result.materialTint = Math::Vector4{1.0F, 1.0F, 1.0F, 1.0F};
        result.materialEmissive = Math::Vector3{0.0F, 0.0F, 0.0F};
        result.ready = true;

        if (!materialPath.empty()) {
            const Asset::AssetGuid matGuid = assetDatabase.Register(materialPath);
            if (matGuid != Asset::kInvalidAssetGuid) {
                auto matIt = vfxMaterialHandles.find(matGuid);
                if (matIt == vfxMaterialHandles.end()) {
                    matIt = vfxMaterialHandles
                                .emplace(matGuid,
                                         assetManager.Load<Asset::MaterialAsset>(matGuid, assetDatabase))
                                .first;
                }
                const Asset::AssetHandle<Asset::MaterialAsset>& matHandle = matIt->second;
                if (!matHandle.IsReady() && !matHandle.HasFailed()) {
                    result.ready = false;
                    return result;
                }
                if (matHandle.IsReady()) {
                    const Asset::MaterialAsset* const mat = matHandle.TryGet();
                    if (mat != nullptr && Asset::IsMaterialAssetValid(*mat)) {
                        result.materialTint = Math::Vector4{
                            mat->albedoColor.r,
                            mat->albedoColor.g,
                            mat->albedoColor.b,
                            std::clamp(mat->albedoAlpha, 0.0F, 1.0F),
                        };
                        const float emissiveEnergy = std::max(0.0F, mat->emissiveEnergy);
                        result.materialEmissive = Math::Vector3{
                            mat->emissiveColor.r * emissiveEnergy,
                            mat->emissiveColor.g * emissiveEnergy,
                            mat->emissiveColor.b * emissiveEnergy,
                        };
                        if (mat->albedoTexture != Asset::kInvalidAssetGuid) {
                            vfxReferencedTextureGuids.insert(mat->albedoTexture);
                            const std::optional<TextureHandle> matTex =
                                ResolveTextureGpuHandle(mat->albedoTexture, fallbackWhiteTexture);
                            if (!matTex.has_value()) {
                                result.ready = false;
                                return result;
                            }
                            result.albedoTexture = *matTex;
                        }
                    }
                }
            }
        }

        if (!texturePath.empty()) {
            const Asset::AssetGuid texGuid = assetDatabase.Register(texturePath);
            if (texGuid != Asset::kInvalidAssetGuid) {
                vfxReferencedTextureGuids.insert(texGuid);
                const std::optional<TextureHandle> resolvedTex =
                    ResolveTextureGpuHandle(texGuid, fallbackWhiteTexture);
                if (!resolvedTex.has_value()) {
                    result.ready = false;
                    return result;
                }
                result.albedoTexture = *resolvedTex;
            }
        }

        return result;
    }

    /// True when anything this renderer has cached was derived from `guid`: the sky texture, a
    /// mesh's GPU buffers, a material's resolved program plus texture handles (or the shaders one
    /// of those materials is built from), a texture upload, or a failed-upload memo.
    [[nodiscard]] bool CachedStateDependsOn(const Asset::AssetGuid guid) const {
        if (guid == skyTextureGuid || meshCache.contains(guid) || textureCache.contains(guid) ||
            failedTextureGuids.contains(guid) || materialCache.contains(guid) ||
            vfxMaterialHandles.contains(guid) || vfxReferencedTextureGuids.contains(guid)) {
            return true;
        }
        // A shader asset has no cache entry of its own, but every material built from it does.
        // A material graph is the same shape of dependency: its compiled snippet is baked into the
        // cached program, so a graph edit invalidates every material that assigned it.
        for (const auto& entry : materialCache) {
            if (entry.second.vertexShaderGuid == guid || entry.second.fragmentShaderGuid == guid ||
                entry.second.assignedGraphGuid == guid) {
                return true;
            }
        }
        return false;
    }

    /// Drops every piece of cached GPU state derived from `guid`. Split out from the event
    /// handlers because it is deliberately run twice per reload - see OnAssetReloaded.
    void InvalidateReloadedAsset(const Asset::AssetGuid guid) {
        if (guid == skyTextureGuid) {
            skyTextureHandle = kInvalidTextureHandle;
            skyTextureEnabled = false;
        }
        vfxMaterialHandles.erase(guid);
        const auto meshIt = meshCache.find(guid);
        if (meshIt != meshCache.end()) {
            DestroyBufferIfValid(renderDevice, meshIt->second.vertexBuffer);
            DestroyBufferIfValid(renderDevice, meshIt->second.indexBuffer);
            meshCache.erase(meshIt);
        }
        for (auto& [entityKey, skinned] : skinnedMeshCache) {
            static_cast<void>(entityKey);
            if (skinned.meshGuid == guid) {
                skinned.lastLocals.clear();
            }
        }
        // A material asset reload, or a reload of either of its separate shader assets, drops the
        // renderer cache entry. The shared managed program then releases naturally; ShaderManager
        // remains the sole owner of the linked pipeline lifecycle. Texture source GUIDs are retained
        // in each record so entries no longer referenced by a reloaded material can be retired.
        bool materialAssetReloaded = false;
        bool graphReloaded = false;
        for (auto materialIt = materialCache.begin(); materialIt != materialCache.end();) {
            const MaterialGpuResources& resources = materialIt->second;
            if (materialIt->first == guid || resources.vertexShaderGuid == guid ||
                resources.fragmentShaderGuid == guid || resources.assignedGraphGuid == guid) {
                materialAssetReloaded = materialAssetReloaded || materialIt->first == guid;
                graphReloaded = graphReloaded || resources.assignedGraphGuid == guid;
                materialIt = materialCache.erase(materialIt);
            } else {
                ++materialIt;
            }
        }
        if (graphReloaded) {
            // Programs are keyed by the compiled snippet, so the new bytes would link a new program
            // anyway; dropping the old ones keeps an editing session's cache from growing with every
            // save the graph editor makes. The logged reasons go too: a fixed graph that breaks
            // again must say so again.
            graphLitPrograms.clear();
            graphShadowPrograms.clear();
            graphFailureReasons.clear();
        }

        const bool textureFailureMemoErased = failedTextureGuids.erase(guid) > 0U;
        const auto textureIt = textureCache.find(guid);
        if (textureIt != textureCache.end()) {
            DestroyTextureIfValid(renderDevice, textureIt->second);
            textureCache.erase(textureIt);

            // MaterialGpuResources doesn't track which texture GUIDs it resolved from, so
            // there's no cheap way to know which cached materials referenced this one — clear the
            // whole cache instead. Every material's pipeline and resolved texture handles get
            // recomputed lazily next frame they're drawn (mostly cache hits against textureCache
            // for anything unaffected). Coarse but simple and obviously correct, matching this
            // codebase's existing preference for whole-unit invalidation over fine-grained
            // dependency tracking (compare ShaderManager's own hot-reload).
            materialCache.clear();
        } else if (materialAssetReloaded) {
            // Shader reloads intentionally retain valid texture uploads; only a material payload
            // swap can make a previously cached texture definitively unreferenced here.
            EvictUnreferencedTextureCacheEntries();
        } else if (textureFailureMemoErased) {
            // A failed upload has no textureCache entry, but a material rebuilt after that failure
            // can still cache fallback handles. Rebuild it after the explicit texture reload so the
            // asset gets one deliberate retry instead of remaining on a stale fallback forever.
            materialCache.clear();
        }
    }

    /// AssetReloadedEvent says a reload was *started*, and the reload runs on a worker thread:
    /// the payload swap may still be minutes-of-code away when this arrives. Invalidating only here
    /// therefore had a real failure mode - the caches were dropped, the very next frame rebuilt
    /// them from the payload that was about to be replaced, and nothing ever told the renderer
    /// again, so an edited material (a swapped albedo map, a shader GUID, a new `isTransparent`)
    /// kept drawing the old files for the rest of the session. Invalidate now for responsiveness -
    /// if the swap already landed this is the only invalidation needed - and register the GUID so
    /// OnAssetLoadCompleted can do it again once the new payload is actually installed.
    void OnAssetReloaded(const Asset::AssetReloadedEvent& event) {
        // Only assets this renderer actually derived state from need to be remembered; that keeps
        // the set bounded by the caches below instead of by every reload in the project.
        if (!CachedStateDependsOn(event.guid)) {
            return;
        }
        reloadsInFlight.insert(event.guid);
        InvalidateReloadedAsset(event.guid);
    }

    /// The reload's real news: the manager has installed the new payload (or, failure-atomic, kept
    /// the last-known-good one and reported the diagnostic). Re-invalidating here is what makes the
    /// caches observe the bytes that were just loaded.
    void OnAssetLoadCompleted(const Asset::AssetLoadCompletedEvent& event) {
        if (reloadsInFlight.erase(event.guid) == 0U) {
            return; // A first load, not a reload: nothing cached under this GUID could be stale.
        }
        if (!event.success) {
            // The manager only reaches this branch with the last-known-good payload still
            // installed, so everything the caches were built from is still current. Dropping them
            // would just rebuild identical entries from identical data.
            return;
        }
        InvalidateReloadedAsset(event.guid);
    }

    /// Returns the cached (creating-if-needed) GPU buffers for `item`'s mesh. `item.meshHandle`
    /// is always ready by construction (MeshRenderer::ExtractRenderQueue only includes
    /// asset-ready items), so this never fails.
    [[nodiscard]] const MeshGpuResources& ResolveMeshGpuResources(const RenderItem& item) {
        return ResolveMeshGpuResources(item.meshHandle.GetGuid(), item.meshHandle.TryGet());
    }

    /// The same cache, for a caller that already holds the ready mesh. Both paths draw the same
    /// vertex layout, so an imported mesh is uploaded once whichever path draws it.
    [[nodiscard]] const MeshGpuResources& ResolveMeshGpuResources(const Asset::AssetGuid guid,
                                                                       const Asset::MeshAsset* const mesh) {
        const auto existingIt = meshCache.find(guid);
        if (existingIt != meshCache.end()) {
            return existingIt->second;
        }
        // Over this frame's upload budget: drawn from a later frame, when its turn comes.
        if (meshUploadBudget > 0U && lastFrameDiagnostics.meshUploads >= meshUploadBudget) {
            if (std::find(deferredMeshesThisFrame.begin(), deferredMeshesThisFrame.end(), guid.value) == deferredMeshesThisFrame.end()) {
                deferredMeshesThisFrame.push_back(guid.value);
                ++lastFrameDiagnostics.meshUploadsDeferred;
            }
            static const MeshGpuResources kNotYet{};
            return kNotYet;
        }
        if (lastFrameDiagnostics.meshUploads < lastFrameDiagnostics.uploadedMeshes.size()) {
            lastFrameDiagnostics.uploadedMeshes[lastFrameDiagnostics.meshUploads] = guid;
        }
        ++lastFrameDiagnostics.meshUploads;

        // Asset loaders derive tangents for legacy `.aemodel` payloads, but runtime/custom mesh
        // loaders may construct MeshAsset directly. Regenerate into this one-time GPU-upload copy
        // so every material draw has the canonical TBN input without mutating shared asset data.
        std::vector<Asset::MeshVertex> vertices = mesh->vertices;
        Asset::GenerateMeshTangents(vertices, mesh->indices);
        const std::span<const Asset::MeshVertex> vertexSpan(vertices);
        const std::span<const std::uint32_t> indexSpan(mesh->indices);
        const std::span<const std::byte> vertexBytes = std::as_bytes(vertexSpan);
        const std::span<const std::byte> indexBytes = std::as_bytes(indexSpan);

        const BufferHandle vertexBuffer =
            renderDevice.CreateBuffer(BufferDesc{vertexBytes.size(), BufferUsage::Vertex}, vertexBytes);
        const BufferHandle indexBuffer =
            renderDevice.CreateBuffer(BufferDesc{indexBytes.size(), BufferUsage::Index}, indexBytes);
        MeshGpuResources resources{vertexBuffer, indexBuffer, static_cast<std::uint32_t>(mesh->indices.size())};
        if (!IsValidMeshGpuResources(resources)) {
            DestroyBufferIfValid(renderDevice, vertexBuffer);
            DestroyBufferIfValid(renderDevice, indexBuffer);
            AE_ERROR("Renderer3D: mesh GPU buffer allocation failed; caching a no-draw result");
            resources = MeshGpuResources{};
        }

        const auto insertResult = meshCache.emplace(guid, resources);
        return insertResult.first->second;
    }

    /// Returns the cached immutable GPU buffers for one built-in primitive kind. Geometry is copied
    /// only for one-time tangent generation; the canonical catalog stays immutable and shared.
    [[nodiscard]] const MeshGpuResources& ResolvePrimitiveMeshGpuResources(
        const Scene::PrimitiveMeshKind kind) {
        const std::uint8_t key = static_cast<std::uint8_t>(kind);
        const auto existingIt = primitiveMeshCache.find(key);
        if (existingIt != primitiveMeshCache.end()) {
            return existingIt->second;
        }

        // Tangent-complete geometry: the material path samples normal maps through the TBN basis,
        // and the geometry tables themselves carry only a placeholder tangent. The derivation and
        // its cache live in the geometry module, so every consumer of a primitive sees the same basis.
        const PrimitiveGeometry& geometry = GetPrimitiveLitGeometry(kind);
        const std::span<const Asset::MeshVertex> vertexSpan(geometry.vertices);
        const std::span<const std::uint32_t> indexSpan(geometry.indices);
        const BufferHandle vertexBuffer = renderDevice.CreateBuffer(
            BufferDesc{std::as_bytes(vertexSpan).size(), BufferUsage::Vertex}, std::as_bytes(vertexSpan));
        const BufferHandle indexBuffer = renderDevice.CreateBuffer(
            BufferDesc{std::as_bytes(indexSpan).size(), BufferUsage::Index}, std::as_bytes(indexSpan));
        MeshGpuResources resources{vertexBuffer, indexBuffer, static_cast<std::uint32_t>(geometry.indices.size())};
        if (!IsValidMeshGpuResources(resources)) {
            DestroyBufferIfValid(renderDevice, vertexBuffer);
            DestroyBufferIfValid(renderDevice, indexBuffer);
            AE_ERROR("Renderer3D: primitive GPU buffer allocation failed; caching a no-draw result");
            resources = MeshGpuResources{};
        }
        const auto insertResult = primitiveMeshCache.emplace(key, resources);
        return insertResult.first->second;
    }

    /// Returns the GPU handle for `textureGuid`, or std::nullopt if it's still loading (caller
    /// should abort this frame's resolution without caching anything, and retry next frame — the
    /// same async-non-blocking convention as the shader/mesh/material readiness checks
    /// elsewhere in this file). `kInvalidAssetGuid` (unset in the source MaterialAsset)
    /// returns `fallbackHandle` immediately, no load ever attempted. A texture whose load has
    /// permanently failed (HasFailed()) also resolves to `fallbackHandle` — logged once — since
    /// retrying a failed load forever would never succeed.
    [[nodiscard]] std::optional<TextureHandle> ResolveTextureGpuHandle(Asset::AssetGuid textureGuid,
                                                                              TextureHandle fallbackHandle) {
        if (textureGuid == Asset::kInvalidAssetGuid) {
            return fallbackHandle;
        }
        const auto existingIt = textureCache.find(textureGuid);
        if (existingIt != textureCache.end()) {
            return existingIt->second;
        }
        if (failedTextureGuids.contains(textureGuid)) {
            ++lastFrameDiagnostics.textureFallbacks;
            return fallbackHandle;
        }

        // The handle is kept while the texture loads: a load nobody holds is dropped when it
        // finishes, so asking again every frame would start it over and over and a large texture
        // would never arrive.
        auto pendingIt = pendingTextureHandles.find(textureGuid);
        if (pendingIt == pendingTextureHandles.end()) {
            pendingIt = pendingTextureHandles.emplace(textureGuid, assetManager.Load<Asset::TextureAsset>(textureGuid, assetDatabase)).first;
        }
        Asset::AssetHandle<Asset::TextureAsset> textureHandle = pendingIt->second;
        if (textureHandle.HasFailed() || textureHandle.IsReady()) {
            pendingTextureHandles.erase(pendingIt);
        }
        if (textureHandle.HasFailed()) {
            failedTextureGuids.insert(textureGuid);
            ++lastFrameDiagnostics.textureFallbacks;
            AE_WARNING("Renderer3D: texture asset load failed - falling back to the default texture");
            return fallbackHandle;
        }
        if (!textureHandle.IsReady()) {
            return std::nullopt;
        }

        const Asset::TextureAsset* const textureAsset = textureHandle.TryGet();
        const bool textureAssetPresent = textureAsset != nullptr;
        AE_ASSERT(textureAssetPresent);
        if (!textureAssetPresent) {
            failedTextureGuids.insert(textureGuid);
            ++lastFrameDiagnostics.textureFallbacks;
            AE_ERROR("Renderer3D: ready texture handle has no payload - falling back to the default texture");
            return fallbackHandle;
        }
        // Asset payloads can come from disk, custom loaders, or hot reload. Treat malformed texture
        // contents as a recoverable load/upload failure rather than an assertion on a render thread.
        const bool textureAssetValid = Asset::IsTextureAssetValid(*textureAsset);
        if (!textureAssetValid) {
            failedTextureGuids.insert(textureGuid);
            ++lastFrameDiagnostics.textureFallbacks;
            AE_ERROR("Renderer3D: ready texture payload has an invalid format, sampling metadata, "
                      "base image, or mip chain - falling back to the default texture");
            return fallbackHandle;
        }

        TextureDesc desc;
        std::vector<std::byte> uploadData;
        if (!BuildTextureAssetUpload(*textureAsset, renderDevice, desc, uploadData)) {
            failedTextureGuids.insert(textureGuid);
            ++lastFrameDiagnostics.textureFallbacks;
            AE_ERROR("Renderer3D: texture could not be staged or transcoded for this device - "
                      "falling back to the default texture");
            return fallbackHandle;
        }
        const TextureHandle handle =
            renderDevice.CreateTexture(desc, std::span<const std::byte>(uploadData));
        if (handle == kInvalidTextureHandle) {
            failedTextureGuids.insert(textureGuid);
            ++lastFrameDiagnostics.textureFallbacks;
            AE_ERROR("Renderer3D: texture asset upload failed - falling back to the default texture");
            return fallbackHandle;
        }
        textureCache.emplace(textureGuid, handle);
        textureResidency[textureGuid] = TextureResidencyEntry{
            desc.width, desc.height, std::max(desc.mipLevels, 1U), 0U,
            static_cast<float>(std::max(desc.width, desc.height))};
        return handle;
    }

    /// Returns the cached (creating-if-needed) managed program + resolved textures for the
    /// material behind `materialHandle`, or nullptr if that material's payload or textures have not
    /// finished loading yet. The cached program may still be preprocessing or linking;
    /// RecordItems checks IsValid() and skips that frame without blocking, then renders
    /// automatically once ShaderManager completes the request.
    ///
    /// A material that names no shader assets is NOT a broken reference: MaterialAsset's own
    /// contract treats an unset shader GUID as "intentionally unset", which is exactly what a
    /// Standard material created from the Inspector looks like. Those materials shade through the
    /// engine's built-in lit program - the same program a primitive with no material assigned uses -
    /// so assigning a fresh material changes a surface's look instead of making it disappear.
    ///
    /// The shared built-in lit program for `material`'s pipeline state, created on first use.
    ///
    /// Returns null only before the session's program creation has run, which is the same contract
    /// the single shared program had. The Opaque/disabled-cull combination is pre-registered to
    /// that shared program, so the ordinary case allocates nothing.
    [[nodiscard]] std::shared_ptr<Shader::ShaderProgram> StandardLitProgram(
        const Asset::MaterialAsset& material) {
        const MaterialPipelineState state = ResolveMaterialPipelineState(material);
        const std::uint32_t profileSlot =
            std::min<std::uint32_t>(static_cast<std::uint32_t>(rendererProfileResolution.effective), 2U);
        const std::uint32_t key = (profileSlot << 16U) | state.Pack();
        if (const auto cached = standardLitPrograms.find(key); cached != standardLitPrograms.end()) {
            return cached->second;
        }
        if (defaultLitStagesDesc.vertexLayout.empty()) {
            return nullptr; // Program creation has not run yet this session.
        }
        Shader::ShaderProgramStagesDesc desc = MakeLitStagesDescForProfile(rendererProfileResolution.effective);
        desc.blendMode = state.blendMode;
        desc.cullMode = state.cullMode;
        desc.depthTestEnabled = state.depthTestEnabled;
        desc.depthWriteEnabled = state.depthWriteEnabled;
        if (state.blendMode != PipelineBlendMode::Opaque) {
            // Coplanar translucent geometry at LESS loses one of the two surfaces; EQUAL keeps it,
            // matching what the per-material blended variant has always done.
            desc.depthCompare = DepthCompare::LessOrEqual;
        }
        desc.debugName = "BuiltInLit material state " + std::to_string(key);
        std::shared_ptr<Shader::ShaderProgram> program = shaderManager.CreateProgramFromStages(desc);
        standardLitPrograms.emplace(key, program);
        return program;
    }

    /// Logs the first occurrence of a given failure reason per material. A visible material is
    /// re-resolved every frame, and repeating the same warning thousands of times buries the one
    /// line an author needs. The diagnostics report the resulting state instead (see
    /// GetLastFrameDiagnostics), so the counters do not depend on when the log was deduplicated.
    void ReportGraphFailure(const Asset::AssetGuid materialGuid, const char* reason) {
        const auto existing = graphFailureReasons.find(materialGuid.value);
        if (existing != graphFailureReasons.end() && std::string_view{existing->second} == reason) {
            return;
        }
        graphFailureReasons[materialGuid.value] = reason;
        AE_WARNING("Renderer3D: material graph not applied to material {}: {} (falling back to the lit program)",
                   static_cast<unsigned long long>(materialGuid.value), reason);
    }

    /// The lit program with a material graph's surface function spliced in (AE_MATERIAL_GRAPH). Null when the
    /// graph cannot be read or does not compile, so the material falls back to the plain lit program.
    [[nodiscard]] std::shared_ptr<Shader::ShaderProgram> GraphLitProgram(const Asset::AssetGuid materialGuid,
                                                                          const Asset::MaterialAsset& material,
                                                                          std::vector<Asset::MaterialGraphTextureSlot>* slots = nullptr,
                                                                          std::string* snippetOut = nullptr,
                                                                          bool* writesWorldOffsetOut = nullptr,
                                                                          std::vector<Asset::MaterialGraphParameter>* parametersOut = nullptr) {
        const std::filesystem::path graphPath = assetDatabase.Resolve(material.shaderGraph);
        Asset::MaterialGraphAsset graph;
        if (graphPath.empty() || !Asset::LoadMaterialGraphAsset(graphPath, graph)) {
            ReportGraphFailure(materialGuid, kGraphReasonUnreadable);
            return nullptr;
        }
        const Asset::MaterialGraphCompileResult compiled = Asset::CompileMaterialGraphToGlsl(graph);
        if (!compiled.ok) {
            ReportGraphFailure(materialGuid, kGraphReasonCompileFailed);
            return nullptr;
        }
        if (defaultLitStagesDesc.vertexLayout.empty()) {
            return nullptr; // Program creation has not run yet this session: not the graph's fault.
        }
        if (slots != nullptr) {
            *slots = compiled.textureSlots;
        }
        if (snippetOut != nullptr) {
            *snippetOut = compiled.snippet;
        }
        if (parametersOut != nullptr) {
            *parametersOut = compiled.parameters;
        }
        if (writesWorldOffsetOut != nullptr) {
            *writesWorldOffsetOut = compiled.writesWorldOffset;
        }
        const MaterialPipelineState state = ResolveMaterialPipelineState(material);
        // FNV-1a rather than std::hash: the key only has to distinguish snippets within this
        // process, but a stable hash keeps the generated debug names reproducible across builds.
        std::uint64_t snippetHash = 1469598103934665603ULL;
        for (const char c : compiled.snippet) {
            snippetHash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
            snippetHash *= 1099511628211ULL;
        }
        const std::uint64_t key = (snippetHash << 8U) ^
                                  static_cast<std::uint64_t>(state.Pack()) ^
                                  (static_cast<std::uint64_t>(rendererProfileResolution.effective) << 60U);
        if (const auto cached = graphLitPrograms.find(key); cached != graphLitPrograms.end()) {
            return cached->second;
        }
        Shader::ShaderProgramStagesDesc desc = MakeLitStagesDescForProfile(rendererProfileResolution.effective);
        desc.blendMode = state.blendMode;
        desc.cullMode = state.cullMode;
        desc.depthTestEnabled = state.depthTestEnabled;
        desc.depthWriteEnabled = state.depthWriteEnabled;
        if (state.blendMode != PipelineBlendMode::Opaque) {
            desc.depthCompare = DepthCompare::LessOrEqual;
        }
        constexpr std::string_view kMarker = "// AE_MATERIAL_GRAPH_DECLARATIONS";
        constexpr std::string_view kVertexMarker = "// AE_MATERIAL_GRAPH_VERTEX_DECLARATIONS";
        for (Shader::ShaderSourceCompileDesc* stage : {&desc.vertexSource, &desc.fragmentSource}) {
            stage->virtualFilePath = "shaders/lit_material_graph_" + std::to_string(key) + ".glsl";   // never on disk: the embedded text is used
            stage->hotReloadEnabled = false;
            stage->extraDefines.emplace_back("AE_MATERIAL_GRAPH", "1");
        }
        std::string& source = desc.fragmentSource.embeddedFallbackSourceCode;
        if (const std::size_t at = source.find(kMarker); at != std::string::npos) {
            source.replace(at, kMarker.size(), compiled.snippet);
        } else {
            // The marker is what makes the splice happen at all; a shader edited without it would
            // otherwise compile a graph that never runs, which reads as "the graph does nothing".
            ReportGraphFailure(materialGuid, kGraphReasonMarkerMissing);
            return nullptr;
        }
        if (compiled.writesWorldOffset) {
            // World Offset moves the vertex itself, so the graph has to run in the vertex stage as
            // well; a graph that leaves that pin empty never pays for a second evaluation.
            std::string vertexSource = desc.vertexSource.embeddedFallbackSourceCode;
            const std::size_t at = vertexSource.find(kVertexMarker);
            if (at == std::string::npos) {
                ReportGraphFailure(materialGuid, kGraphReasonMarkerMissing);
                return nullptr;
            }
            vertexSource.replace(at, kVertexMarker.size(), compiled.snippet);
            desc.vertexSource.embeddedFallbackSourceCode = std::move(vertexSource);
            desc.vertexSource.extraDefines.emplace_back("AE_MATERIAL_GRAPH_VERTEX", "1");
        } else {
            desc.vertexSource.embeddedFallbackSourceCode = source;
        }
        desc.debugName = "BuiltInLit material graph " + std::to_string(key);
        std::shared_ptr<Shader::ShaderProgram> program = shaderManager.CreateProgramFromStages(desc);
        if (graphLitPrograms.size() >= kMaxGraphPrograms) {
            // Every save in the graph editor produces a new snippet, hence a new key. Bounded by
            // whole-cache eviction: the entries are cheap to rebuild and this keeps a long editing
            // session from pinning one program per save.
            graphLitPrograms.clear();
        }
        graphLitPrograms.emplace(key, program);
        return program;
    }

    /// The shadow-depth program with the same graph displacement spliced in. Built only for a graph
    /// that writes World Offset: the shadow map has to be rasterized from the surface the material
    /// actually draws, or the object casts the shadow of a shape it no longer has. Everything else
    /// about the graph is fragment work, which a depth-only pass does not do.
    [[nodiscard]] std::shared_ptr<Shader::ShaderProgram> GraphShadowProgram(const std::string& snippet) {
        std::uint64_t snippetHash = 1469598103934665603ULL;
        for (const char c : snippet) {
            snippetHash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
            snippetHash *= 1099511628211ULL;
        }
        if (const auto cached = graphShadowPrograms.find(snippetHash); cached != graphShadowPrograms.end()) {
            return cached->second;
        }
        Shader::ShaderProgramStagesDesc desc;
        const std::string virtualPath{Shader::BuiltIn::kShadowDepthVirtualPath};
        for (Shader::ShaderSourceCompileDesc* stage : {&desc.vertexSource, &desc.fragmentSource}) {
            stage->virtualFilePath = virtualPath + ".graph" + std::to_string(snippetHash);
            stage->embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kShadowDepthSource);
            stage->hotReloadEnabled = false;
        }
        desc.vertexSource.extraDefines.emplace_back("AE_MATERIAL_GRAPH", "1");
        desc.vertexSource.extraDefines.emplace_back("AE_MATERIAL_GRAPH_VERTEX", "1");
        constexpr std::string_view kVertexMarker = "// AE_MATERIAL_GRAPH_VERTEX_DECLARATIONS";
        std::string& source = desc.vertexSource.embeddedFallbackSourceCode;
        const std::size_t at = source.find(kVertexMarker);
        if (at == std::string::npos) {
            return nullptr;   // the plain shadow program still draws: an undisplaced shadow beats none
        }
        source.replace(at, kVertexMarker.size(), snippet);
        desc.vertexLayout = MeshVertexLayout();
        desc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
        desc.debugName = "ShadowDepth material graph " + std::to_string(snippetHash);
        std::shared_ptr<Shader::ShaderProgram> program = shaderManager.CreateProgramFromStages(desc);
        if (graphShadowPrograms.size() >= kMaxGraphPrograms) {
            graphShadowPrograms.clear();
        }
        graphShadowPrograms.emplace(snippetHash, program);
        return program;
    }

    /// Early-z twin of StandardLitProgram, for materials that never alpha-cut out. Returns null for
    /// any state where an early depth test changes nothing (blended or depth-writing off), so those
    /// keep the ordinary program.
    [[nodiscard]] std::shared_ptr<Shader::ShaderProgram> StandardLitEarlyZProgram(
        const Asset::MaterialAsset& material) {
        const MaterialPipelineState state = ResolveMaterialPipelineState(material);
        if (state.blendMode != PipelineBlendMode::Opaque || !state.depthWriteEnabled) {
            return nullptr;
        }
        const std::uint32_t profileSlot =
            std::min<std::uint32_t>(static_cast<std::uint32_t>(rendererProfileResolution.effective), 2U);
        const std::uint32_t key = (profileSlot << 16U) | state.Pack();
        if (const auto cached = standardLitEarlyZPrograms.find(key); cached != standardLitEarlyZPrograms.end()) {
            return cached->second;
        }
        if (const auto standard = standardLitPrograms.find(key);
            standard != standardLitPrograms.end() && standard->second == defaultLitProgramsByProfile[profileSlot] &&
            defaultLitEarlyZProgramsByProfile[profileSlot] != nullptr) {
            return defaultLitEarlyZProgramsByProfile[profileSlot];
        }
        if (defaultLitStagesDesc.vertexLayout.empty()) {
            return nullptr; // Program creation has not run yet this session.
        }
        Shader::ShaderProgramStagesDesc desc = MakeLitStagesDescForProfile(rendererProfileResolution.effective);
        desc.blendMode = state.blendMode;
        desc.cullMode = state.cullMode;
        desc.depthTestEnabled = state.depthTestEnabled;
        desc.depthWriteEnabled = state.depthWriteEnabled;
        desc.fragmentSource.extraDefines.emplace_back("AE_EARLY_Z", "1");
        desc.debugName = "BuiltInLit early-z material state " + std::to_string(key);
        std::shared_ptr<Shader::ShaderProgram> program = shaderManager.CreateProgramFromStages(desc);
        standardLitEarlyZPrograms.emplace(key, program);
        return program;
    }

    [[nodiscard]] const MaterialGpuResources* ResolveMaterialGpuResources(
        const Asset::AssetHandle<Asset::MaterialAsset>& materialHandle) {
        const Asset::AssetGuid guid = materialHandle.GetGuid();
        const auto existingIt = materialCache.find(guid);
        if (existingIt != materialCache.end()) {
            return &existingIt->second;
        }

        const Asset::MaterialAsset* const material = materialHandle.TryGet();
        const bool validMaterial = material != nullptr && Asset::IsMaterialAssetValid(*material);
        AE_ASSERT(validMaterial);
        if (!validMaterial) {
            AE_ERROR("Renderer3D: invalid material payload skipped before GPU uniform preparation");
            return nullptr;
        }

        const std::optional<TextureHandle> albedoTexture =
            ResolveTextureGpuHandle(material->albedoTexture, fallbackWhiteTexture);
        const std::optional<TextureHandle> normalTexture =
            ResolveTextureGpuHandle(material->normalTexture, fallbackNormalTexture);
        const std::optional<TextureHandle> aoTexture =
            ResolveTextureGpuHandle(material->aoTexture, fallbackWhiteTexture);
        const std::optional<TextureHandle> metallicRoughnessTexture =
            ResolveTextureGpuHandle(material->metallicRoughnessTexture, fallbackWhiteTexture);
        const std::optional<TextureHandle> emissiveTexture =
            ResolveTextureGpuHandle(material->emissiveTexture, fallbackWhiteTexture);
        if (!albedoTexture.has_value() || !normalTexture.has_value() || !aoTexture.has_value() ||
            !metallicRoughnessTexture.has_value() || !emissiveTexture.has_value()) {
            return nullptr;
        }

        // A Standard material carries no shader of its own: the built-in lit program IS its shader,
        // shared with the default material so the two cannot shade differently. It also cannot be
        // instanced through a project-authored instancing contract, hence the explicit false.
        //
        // The program is chosen by the material's PIPELINE STATE, not handed the one shared opaque
        // program: a material that asks for additive blending or two-sided culling needs the same
        // source linked with that state, and the shared program would draw it opaque and
        // back-face-culled - the authored control silently doing nothing.
        if (material->vertexShader == Asset::kInvalidAssetGuid ||
            material->fragmentShader == Asset::kInvalidAssetGuid) {
            std::vector<Asset::MaterialGraphTextureSlot> graphSlotList;
            std::string graphSnippet;
            bool graphWritesWorldOffset = false;
            std::vector<Asset::MaterialGraphParameter> graphParameterList;
            std::shared_ptr<Shader::ShaderProgram> standardProgram =
                material->shaderGraph != Asset::kInvalidAssetGuid
                    ? GraphLitProgram(guid, *material, &graphSlotList, &graphSnippet, &graphWritesWorldOffset, &graphParameterList)
                    : nullptr;
            const bool usesGraph = standardProgram != nullptr;
            if (!usesGraph) {
                standardProgram = StandardLitProgram(*material);
            }
            if (standardProgram == nullptr) {
                return nullptr; // Program creation has not run yet this session.
            }
            const auto insertResult = materialCache.emplace(
                guid, MaterialGpuResources{standardProgram,
                                              false,
                                              Asset::kInvalidAssetGuid,
                                              Asset::kInvalidAssetGuid,
                                              material->albedoTexture,
                                              material->normalTexture,
                                              material->aoTexture,
                                              material->metallicRoughnessTexture,
                                              material->emissiveTexture,
                                              *albedoTexture,
                                              *normalTexture,
                                              *aoTexture,
                                              *metallicRoughnessTexture,
                                              *emissiveTexture,
                                              defaultLitMaterialResources.blendedProgram});
            MaterialGpuResources& resources = insertResult.first->second;
            resources.assignedGraphGuid = material->shaderGraph;
            if (material->alphaCutoff <= 0.0F && !usesGraph) {   // a graph may change the opacity
                resources.earlyZProgram = StandardLitEarlyZProgram(*material);
            }
            if (usesGraph) {
                resources.shaderGraphGuid = material->shaderGraph;
                if (graphWritesWorldOffset) {
                    // The shadow map is built from the displaced vertices, so it follows the graph.
                    resources.shadowProgram = GraphShadowProgram(graphSnippet);
                }
                // A slot with a name of its own is filled by a picture: a Scene Capture's, at draw time.
                for (const Asset::MaterialGraphTextureSlot& slot : graphSlotList) {
                    if (!slot.standard) {
                        // The material's own texture for the slot, when it names one (a picture a Scene Capture supplies
                        // by the slot's name still wins at draw time).
                        TextureHandle fallback = fallbackWhiteTexture;
                        if (const auto named = material->graphTextures.find(slot.name);
                            named != material->graphTextures.end() && named->second != Asset::kInvalidAssetGuid) {
                            if (const std::optional<TextureHandle> own = ResolveTextureGpuHandle(named->second, fallbackWhiteTexture)) {
                                fallback = *own;
                            }
                        }
                        resources.graphSlots.push_back(MaterialGpuResources::GraphSlotBinding{slot.name, slot.unit, fallback});
                    }
                }
                for (const Asset::MaterialGraphParameter& parameter : graphParameterList) {
                    MaterialGpuResources::GraphParameterValue value{parameter.uniform, parameter.type, parameter.defaultValue};
                    if (const auto own = material->graphParameters.find(parameter.name); own != material->graphParameters.end()) {
                        value.value = own->second;
                    }
                    resources.graphParameters.push_back(std::move(value));
                }
            } else if (material->shaderGraph != Asset::kInvalidAssetGuid) {
                // Assigned a graph but drew without it: record why, so the diagnostics can say so.
                const auto failure = graphFailureReasons.find(guid.value);
                resources.graphCompileFailed = failure != graphFailureReasons.end() &&
                                               std::string_view{failure->second} == kGraphReasonCompileFailed;
            }
            return &insertResult.first->second;
        }

        Asset::AssetHandle<Asset::ShaderAsset> vertexShaderHandle =
            assetManager.Load<Asset::ShaderAsset>(material->vertexShader, assetDatabase);
        Asset::AssetHandle<Asset::ShaderAsset> fragmentShaderHandle =
            assetManager.Load<Asset::ShaderAsset>(material->fragmentShader, assetDatabase);
        if (!vertexShaderHandle.IsReady() || !fragmentShaderHandle.IsReady()) {
            return nullptr;
        }

        const Asset::ShaderAsset* const vertexShaderAsset = vertexShaderHandle.TryGet();
        const Asset::ShaderAsset* const fragmentShaderAsset = fragmentShaderHandle.TryGet();
        if (vertexShaderAsset == nullptr || fragmentShaderAsset == nullptr) {
            return nullptr;
        }

        // `.aeshader` assets are envelope files rather than raw GLSL files, so their already
        // decoded source is supplied as the manager fallback and the root virtual path stays empty.
        // Includes inside that source still use the normal virtual include paths and participate in
        // program-level dependency tracking; AssetReloaded events invalidate root shader assets.
        Shader::ShaderProgramStagesDesc programDesc;
        programDesc.vertexSource.stage = ShaderStage::Vertex;
        programDesc.vertexSource.embeddedFallbackSourceCode = vertexShaderAsset->sourceCode;
        programDesc.vertexSource.entryPointName = vertexShaderAsset->entryPointName;
        programDesc.vertexSource.debugName =
            "Material vertex " + assetDatabase.Resolve(material->vertexShader).string();
        programDesc.fragmentSource.stage = ShaderStage::Fragment;
        programDesc.fragmentSource.embeddedFallbackSourceCode = fragmentShaderAsset->sourceCode;
        programDesc.fragmentSource.entryPointName = fragmentShaderAsset->entryPointName;
        programDesc.fragmentSource.debugName =
            "Material fragment " + assetDatabase.Resolve(material->fragmentShader).string();
        programDesc.vertexLayout = MeshVertexLayout();
        programDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
        // Same state table as the built-in path: a project-authored shader is still a material, and
        // its blend/cull/depth fields meant nothing here either.
        const MaterialPipelineState pipelineState = ResolveMaterialPipelineState(*material);
        programDesc.depthTestEnabled = pipelineState.depthTestEnabled;
        programDesc.depthWriteEnabled = pipelineState.depthWriteEnabled;
        programDesc.blendMode = pipelineState.blendMode;
        programDesc.cullMode = pipelineState.cullMode;
        if (pipelineState.blendMode != PipelineBlendMode::Opaque) {
            programDesc.depthCompare = DepthCompare::LessOrEqual;
        }
        programDesc.debugName = "Material " + assetDatabase.Resolve(guid).string();
        const std::shared_ptr<Shader::ShaderProgram> program = shaderManager.CreateProgramFromStages(programDesc);
        // The fade/overlay variant stays what it always was: a straight alpha blend that writes no
        // depth, regardless of the material's own mode. An object fading out is translucent even if
        // the material composites additively at full opacity.
        Shader::ShaderProgramStagesDesc blendedDesc = programDesc;
        blendedDesc.depthWriteEnabled = false;
        blendedDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
        // Tier 2.1: overlays pass at EQUAL depth so coplanar blends survive the unified LESS
        // default (Vulkan's old LESS_OR_EQUAL behavior, now opt-in per pipeline).
        blendedDesc.depthCompare = DepthCompare::LessOrEqual;
        blendedDesc.debugName = programDesc.debugName + " blended";
        const std::shared_ptr<Shader::ShaderProgram> blendedProgram =
            shaderManager.CreateProgramFromStages(blendedDesc);

        const auto insertResult = materialCache.emplace(
            guid, MaterialGpuResources{program,
                                          VertexSourceSupportsInstancing(vertexShaderAsset->sourceCode),
                                          material->vertexShader, material->fragmentShader,
                                          material->albedoTexture, material->normalTexture, material->aoTexture,
                                          material->metallicRoughnessTexture, material->emissiveTexture,
                                          *albedoTexture, *normalTexture, *aoTexture,
                                          *metallicRoughnessTexture, *emissiveTexture, blendedProgram});
        return &insertResult.first->second;
    }

    /// Renders one directional-light shadow depth pass. The caller records it only when a valid
    /// directional caster and linked shadow program exist; otherwise the main pass receives the
    /// zero-cascade sentinel and no shadow-map work is submitted. Draws every opaque item in the
    /// cascade queue (no additional light-frustum culling beyond queue extraction).
    /// Uploads shadow instance transforms. Only the model matrix, transposed - a depth-only pass
    /// has no normals, so the normal-matrix buffer the main pass fills is left untouched here.
    [[nodiscard]] bool UploadShadowInstanceTransforms(
        const BufferHandle transformBuffer,
        const std::vector<Math::Matrix4x4>& modelMatrices) {
        instanceTransposeStaging.clear();
        instanceTransposeStaging.reserve(modelMatrices.size());
        for (const Math::Matrix4x4& model : modelMatrices) {
            instanceTransposeStaging.push_back(Math::Transpose(model));
        }
        return renderDevice.UpdateBuffer(transformBuffer,
                                            std::as_bytes(std::span(instanceTransposeStaging)));
    }

    /// Binds the five maps a displaced graph samples while it evaluates, on the units the lit pass
    /// uses for them, with the material sampler. The shadow pass binds no textures otherwise: this
    /// is the one thing a depth-only pass needs from the material, and only for a graph that reads
    /// a map to decide how far to move a vertex.
    void BindShadowGraphMaps(ICommandBuffer& commandBuffer, const MaterialGpuResources& resources) {
        std::array<TextureHandle, 5> mapTextures{resources.albedoTexture, resources.normalTexture,
                                                 resources.metallicRoughnessTexture, resources.aoTexture,
                                                 resources.emissiveTexture};
        for (const MaterialGpuResources::GraphSlotBinding& slot : resources.graphSlots) {
            if (slot.unit < mapTextures.size() && slot.texture != kInvalidTextureHandle) {
                mapTextures[slot.unit] = slot.texture;
            }
        }
        const std::array<ResourceBinding, 5> bindings{
            BindTextureCommand{mapTextures[0], kAlbedoTextureSlot},
            BindTextureCommand{mapTextures[1], kNormalTextureSlot},
            BindTextureCommand{mapTextures[3], kAoTextureSlot},
            BindTextureCommand{mapTextures[2], kMetallicRoughnessTextureSlot},
            BindTextureCommand{mapTextures[4], kEmissiveTextureSlot}};
        constexpr std::array<BindGroupSlot, 5> layout{{
            {ResourceBindingKind::Texture, kAlbedoTextureSlot},
            {ResourceBindingKind::Texture, kNormalTextureSlot},
            {ResourceBindingKind::Texture, kAoTextureSlot},
            {ResourceBindingKind::Texture, kMetallicRoughnessTextureSlot},
            {ResourceBindingKind::Texture, kEmissiveTextureSlot}}};
        BindGroup(commandBuffer, {bindings, layout});
        if (materialRepeatSampler != kInvalidSamplerHandle) {
            commandBuffer.BindSampler(materialRepeatSampler, kAlbedoTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kNormalTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kAoTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kMetallicRoughnessTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kEmissiveTextureSlot);
        }
    }

    /// Records one depth-only shadow pass.
    ///
    /// `viewportOverride` confines an atlas tile pass to its own rectangle; `depthLoadOp` defaults
    /// to Clear because a standalone cascade map is the common case, and is Load for everything
    /// that shares the atlas. That distinction is load-bearing and not a style choice: the atlas is
    /// cleared ONCE per frame by a dedicated full-attachment pass, because a Vulkan attachment
    /// clear ignores the scissor and a per-tile Clear would wipe every tile rendered before it.
    [[nodiscard]] std::size_t RecordShadowPass(
        const std::vector<RenderItem>& items,
        const std::vector<ShadowPrimitiveDraw>& primitiveDraws,
        const Math::Matrix4x4& lightSpaceMatrix,
        TextureHandle shadowMapTarget, bool hasCaster, RenderBatchSet& batchSet,
        ICommandBuffer& commandBuffer, const ShadowPassCounters& counters,
        std::optional<ViewportRect> viewportOverride = std::nullopt,
        LoadOp depthLoadOp = LoadOp::Clear) {
        std::size_t drawCalls = 0U;
        RenderPassDesc passDesc;
        passDesc.colorAttachment = kInvalidTextureHandle;
        passDesc.depthAttachment = shadowMapTarget;
        passDesc.depthLoadOp = depthLoadOp;
        passDesc.clearDepth = 1.0F;
        passDesc.viewportOverride = viewportOverride;
        commandBuffer.BeginRenderPass(passDesc);

        if (hasCaster && shadowProgram->IsValid()) {
            // Instanced where possible. This pass matters more than its low profile suggests: it
            // runs ONCE PER CASCADE, so an uninstanced 200-object scene issued 600 shadow draws
            // against 200 main-pass ones - the shadow passes cost more than the frame they
            // shadow. It also batches better than the main pass does, because a depth-only draw
            // does not care about the material: two objects sharing a mesh batch together even
            // with completely different materials.
            //
            // The one material fact this pass does care about: a graph that writes World Offset
            // moves the vertex, so its casters cannot share the plain depth program OR a batch
            // with casters that do not move. Those draw one at a time through their own spliced
            // program. The partition is only built when such a caster exists, so a scene that
            // authors no displacement pays nothing for this.
            const std::vector<RenderItem>* plainItems = &items;
            std::vector<RenderItem> undisplacedItems;
            for (const RenderItem& item : items) {
                const MaterialGpuResources* const resources = ResolveMaterialGpuResources(item.materialHandle);
                if (resources == nullptr || resources->shadowProgram == nullptr) {
                    continue;
                }
                undisplacedItems.reserve(items.size());
                for (const RenderItem& candidate : items) {
                    const MaterialGpuResources* const candidateResources =
                        ResolveMaterialGpuResources(candidate.materialHandle);
                    if (candidateResources == nullptr || candidateResources->shadowProgram == nullptr) {
                        undisplacedItems.push_back(candidate);
                    }
                }
                plainItems = &undisplacedItems;
                break;
            }
            bool meshItemsDrawnInstanced = false;
            const bool instancedShadows =
                instancedShadowProgram != nullptr && instancedShadowProgram->IsValid();
            if (instancedShadows) {
                BuildShadowBatches(*plainItems, batchSet);
                // Counted here rather than at the draw loop below, because what is being reported
                // is how well the ORDER batched - a batch that is later skipped for an unresolved
                // mesh still tells the truth about the merge.
                *counters.batchesRecorded += batchSet.batches.size();
                *counters.batchedItems += plainItems->size();
                InstancePassBuffers* const passBuffers =
                    (!batchSet.batches.empty() &&
                     batchSet.instanceMatrices.size() <= activeMaxInstancesPerFrame)
                        ? AcquireInstancePassBuffers(batchSet.instanceMatrices.size(), false)
                        : nullptr;
                if (passBuffers != nullptr &&
                    UploadShadowInstanceTransforms(passBuffers->transformBuffer,
                                                   batchSet.instanceMatrices)) {
                    instancedShadowProgram->SetMatrix4x4("uLightSpaceMatrix", lightSpaceMatrix);
                    for (const RenderBatch& batch : batchSet.batches) {
                        const MeshGpuResources& meshResources =
                            ResolveMeshGpuResources((*plainItems)[batch.firstItem]);
                        if (!IsValidMeshGpuResources(meshResources)) {
                            continue;
                        }
                        const BufferHandle baseBuffer =
                            AcquireInstanceBaseBuffer(static_cast<std::int32_t>(batch.firstItem));
                        if (baseBuffer == kInvalidBufferHandle) {
                            continue;
                        }
                        instancedShadowProgram->ApplyTo(commandBuffer);
                        commandBuffer.BindStorageBuffer(passBuffers->transformBuffer, kInstanceTransformSlot);
                        commandBuffer.BindStorageBuffer(baseBuffer, kInstanceBaseSlot);
                        commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                        commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                        commandBuffer.DrawIndexed(
                            ResolveItemIndexCount((*plainItems)[batch.firstItem], meshResources),
                            static_cast<std::uint32_t>(batch.itemCount),
                            ResolveItemFirstIndex((*plainItems)[batch.firstItem]));
                        ++*counters.instancedDrawCalls;
                        ++drawCalls;
                    }
                    meshItemsDrawnInstanced = true;
                }
            }

            if (!meshItemsDrawnInstanced) {
                // Fallback: correct, just one draw per caster. Reached when the instanced program did
                // not link, or a buffer step failed.
                shadowProgram->SetMatrix4x4("uLightSpaceMatrix", lightSpaceMatrix);
                for (const RenderItem& item : *plainItems) {
                    const MeshGpuResources& meshResources = ResolveMeshGpuResources(item);
                    if (!IsValidMeshGpuResources(meshResources)) {
                        continue;
                    }
                    shadowProgram->SetMatrix4x4("uModel", item.worldMatrix);
                    shadowProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                    commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                    commandBuffer.DrawIndexed(ResolveItemIndexCount(item, meshResources), 1U,
                                                 ResolveItemFirstIndex(item));
                    ++drawCalls;
                }
            }

            if (plainItems != &items) {
                // The casters a graph displaces. One draw each - the program differs per material,
                // so there is nothing to instance them through - and only the graph's own uniforms
                // travel with them: the displacement is all this pass reads from it.
                for (const RenderItem& item : items) {
                    const MaterialGpuResources* const resources = ResolveMaterialGpuResources(item.materialHandle);
                    if (resources == nullptr || resources->shadowProgram == nullptr ||
                        !resources->shadowProgram->IsValid()) {
                        continue;
                    }
                    const MeshGpuResources& meshResources = ResolveMeshGpuResources(item);
                    if (!IsValidMeshGpuResources(meshResources)) {
                        continue;
                    }
                    Shader::ShaderProgram* const displacedProgram = resources->shadowProgram.get();
                    displacedProgram->SetMatrix4x4("uLightSpaceMatrix", lightSpaceMatrix);
                    displacedProgram->SetMatrix4x4("uModel", item.worldMatrix);
                    displacedProgram->SetMatrix3x3("uNormalMatrix", ComputeNormalMatrix(item.worldMatrix));
                    displacedProgram->SetFloat("uGraphTime", graphTimeSeconds);
                    ApplyGraphParameters(*displacedProgram, *resources);
                    BindShadowGraphMaps(commandBuffer, *resources);
                    displacedProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                    commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                    commandBuffer.DrawIndexed(ResolveItemIndexCount(item, meshResources), 1U,
                                                 ResolveItemFirstIndex(item));
                    ++drawCalls;
                }
            }

            if (!primitiveDraws.empty()) {
                if (meshItemsDrawnInstanced) {
                    shadowProgram->SetMatrix4x4("uLightSpaceMatrix", lightSpaceMatrix);
                }
                for (const ShadowPrimitiveDraw& primDraw : primitiveDraws) {
                    const MeshGpuResources& meshResources =
                        primDraw.skinned != nullptr ? *primDraw.skinned
                        : primDraw.mesh != nullptr  ? ResolveMeshGpuResources(primDraw.meshGuid, primDraw.mesh)
                                                    : ResolvePrimitiveMeshGpuResources(primDraw.kind);
                    if (!IsValidMeshGpuResources(meshResources)) {
                        continue;
                    }
                    // A primitive whose material displaces its vertices has to be cast the same way.
                    Shader::ShaderProgram* program = shadowProgram.get();
                    const MaterialGpuResources* displaced = nullptr;
                    if (primDraw.materialGuid != Asset::kInvalidAssetGuid) {
                        const auto handleIt = primitiveMaterialHandles.find(primDraw.materialGuid);
                        if (handleIt != primitiveMaterialHandles.end()) {
                            const MaterialGpuResources* const resources =
                                ResolveMaterialGpuResources(handleIt->second);
                            if (resources != nullptr && resources->shadowProgram != nullptr &&
                                resources->shadowProgram->IsValid()) {
                                displaced = resources;
                                program = resources->shadowProgram.get();
                            }
                        }
                    }
                    program->SetMatrix4x4("uModel", primDraw.worldMatrix);
                    if (displaced != nullptr) {
                        program->SetMatrix4x4("uLightSpaceMatrix", lightSpaceMatrix);
                        program->SetMatrix3x3("uNormalMatrix", ComputeNormalMatrix(primDraw.worldMatrix));
                        program->SetFloat("uGraphTime", graphTimeSeconds);
                        ApplyGraphParameters(*program, *displaced);
                        BindShadowGraphMaps(commandBuffer, *displaced);
                    }
                    program->ApplyTo(commandBuffer);
                    commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                    commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                    commandBuffer.DrawIndexed(meshResources.indexCount, 1U, 0U);
                    ++drawCalls;
                }
            }
        }

        commandBuffer.EndRenderPass();
        return drawCalls;
    }

    /// Builds this frame's visible primitive list.
    ///
    /// Split deliberately into two halves. Everything that depends only on the ENTITY - normalized
    /// rotation, world matrix, world bounds - is cached across frames and keyed on the transform
    /// that produced it. Everything that depends on the VIEW - the frustum test and the sort depth
    /// - is recomputed every frame, because the camera moves even when nothing in the scene does.
    /// Caching the view-dependent half would be a correctness bug, not an optimization.
    /// An imported mesh whose MeshInstance3D has no material yet is still drawn, with the built-in
    /// lit shader in a neutral grey - so a model brought in from a DCC tool shows up the moment it
    /// is assigned, instead of staying invisible until a material and its shaders are authored.
    /// Appended to the primitive items; call after ExtractPrimitiveItems and before sorting.
    /// Poses `mesh` with the nearest Skeleton3D above `entity` and uploads the result into that
    /// entity's own vertex buffer. Null when there is no skeleton, a joint has no bone of its name,
    /// or skinning fails - the mesh is then drawn in its bind pose. `outBounds` receives the posed
    /// mesh's local bounds, which the rest pose's no longer contain.
    [[nodiscard]] const MeshGpuResources* SkinForEntity(Scene::IEntityManager& entityManager,
                                                              const Scene::Entity entity,
                                                              const Asset::AssetGuid guid,
                                                              const Asset::MeshAsset& mesh, Math::Aabb& outBounds) {
        // Every return below leaves outBounds describing what will actually be drawn: the bind
        // pose's own bounds unless a skinned result replaces them, so a caller that gets nullptr
        // never inherits a half-written box.
        outBounds = mesh.localBounds;
        const Scene::Skeleton3DComponent* skeleton = nullptr;
        // Search entity itself, child, sibling, or parent
        if (entityManager.HasComponent<Scene::Skeleton3DComponent>(entity)) {
            skeleton = &entityManager.GetComponent<Scene::Skeleton3DComponent>(entity);
        }
        if (skeleton == nullptr && !frameSkeletons.empty()) {
            const Scene::Entity entityParent =
                entityManager.HasComponent<Scene::HierarchyComponent>(entity)
                    ? entityManager.GetComponent<Scene::HierarchyComponent>(entity).parent
                    : Scene::kInvalidEntity;
            for (const ActiveSkeletonEntry& entry : frameSkeletons) {
                if (entry.entity == entity || entry.parent == entity) {
                    skeleton = entry.component;
                    break;
                }
                if (entityParent != Scene::kInvalidEntity &&
                    (entry.parent == entityParent || entry.entity == entityParent)) {
                    skeleton = entry.component;
                    break;
                }
            }
        }
        if (skeleton == nullptr && !frameSkeletons.empty() &&
            entityManager.HasComponent<Scene::HierarchyComponent>(entity)) {
            // A mesh inside a group (Geo > Soldier_head) with the skeleton beside the group: the nearest
            // ancestor that has a skeleton as a child. Nearest first, so two characters in one scene each bind to
            // their own rig, and the far ancestors are only a last resort.
            Scene::Entity ancestor = entityManager.GetComponent<Scene::HierarchyComponent>(entity).parent;
            for (std::size_t depth = 0U; depth < 64U && skeleton == nullptr && ancestor != Scene::kInvalidEntity; ++depth) {
                for (const ActiveSkeletonEntry& entry : frameSkeletons) {
                    if (entry.parent == ancestor) {
                        skeleton = entry.component;
                        break;
                    }
                }
                ancestor = entityManager.HasComponent<Scene::HierarchyComponent>(ancestor)
                               ? entityManager.GetComponent<Scene::HierarchyComponent>(ancestor).parent
                               : Scene::kInvalidEntity;
            }
        }
        if (skeleton == nullptr) {
            Scene::Entity cursor = entity;
            for (std::size_t depth = 0U; depth < 256U && cursor != Scene::kInvalidEntity; ++depth) {
                if (entityManager.HasComponent<Scene::Skeleton3DComponent>(cursor)) {
                    skeleton = &entityManager.GetComponent<Scene::Skeleton3DComponent>(cursor);
                    break;
                }
                cursor = entityManager.HasComponent<Scene::HierarchyComponent>(cursor)
                             ? entityManager.GetComponent<Scene::HierarchyComponent>(cursor).parent
                             : Scene::kInvalidEntity;
            }
        }
        if (skeleton == nullptr || !skeleton->enabled || skeleton->bones.empty()) {
            return nullptr;
        }
        const std::vector<Scene::SkeletonBonePose> pose = Scene::GetSkeletonCurrentPose(*skeleton);
        const MeshGpuResources& shared = ResolveMeshGpuResources(guid, &mesh);
        if (!IsValidMeshGpuResources(shared)) {
            return nullptr;
        }
        const std::uint64_t key = (static_cast<std::uint64_t>(entity.generation) << 32U) | entity.index;
        SkinnedMeshGpu& entry = skinnedMeshCache[key];

        // Hash bone names to detect rig edits without rebuilding SkeletonBoneLookup every frame.
        std::uint64_t nameHash = 1469598103934665603ULL;
        for (const Scene::SkeletonBone& bone : skeleton->bones) {
            for (const unsigned char ch : bone.name) {
                nameHash = (nameHash ^ ch) * 1099511628211ULL;
            }
            nameHash = (nameHash ^ 0xFFU) * 1099511628211ULL;
        }
        constexpr std::uint32_t kUnmappedJointBone = std::numeric_limits<std::uint32_t>::max();
        if (entry.meshGuid != guid || entry.jointToBoneIndex.size() != mesh.joints.size() ||
            entry.cachedSkeletonBoneCount != skeleton->bones.size() ||
            entry.cachedSkeletonNameHash != nameHash) {
            Scene::SkeletonBoneLookup boneLookup;
            boneLookup.Build(*skeleton);
            entry.jointToBoneIndex.assign(mesh.joints.size(), kUnmappedJointBone);
            for (std::size_t jointIndex = 0U; jointIndex < mesh.joints.size(); ++jointIndex) {
                std::uint32_t foundIndex = 0U;
                if (boneLookup.TryFind(mesh.joints[jointIndex].name, foundIndex)) {
                    entry.jointToBoneIndex[jointIndex] = foundIndex;
                }
            }
            entry.cachedSkeletonBoneCount = skeleton->bones.size();
            entry.cachedSkeletonNameHash = nameHash;
        }

        auto& locals = skinLocalsScratch;
        locals.clear();
        locals.reserve(mesh.joints.size());
        for (std::size_t jointIndex = 0U; jointIndex < mesh.joints.size(); ++jointIndex) {
            const Asset::MeshJoint& joint = mesh.joints[jointIndex];
            const std::uint32_t foundIndex = entry.jointToBoneIndex[jointIndex];
            if (foundIndex == kUnmappedJointBone || foundIndex >= pose.size()) {
                Math::Matrix4x4 bind;
                Math::Matrix4x4 rest = Math::Matrix4x4::Identity();
                if (Math::TryInverse(joint.inverseBindMatrix, bind)) {
                    rest = bind;
                    if (joint.parentIndex != Asset::kInvalidJointParent && joint.parentIndex < jointIndex) {
                        rest = mesh.joints[joint.parentIndex].inverseBindMatrix * bind;
                    }
                }
                locals.push_back(rest);
                continue;
            }
            const Scene::SkeletonBonePose& local = pose[foundIndex];
            locals.push_back(Math::Matrix4x4::ComposeTrs(local.position, local.rotation, local.scale));
        }
        if (entry.resources.vertexBuffer.value != 0U && entry.meshGuid == guid &&
            entry.lastLocals.size() == locals.size() &&
            std::memcmp(entry.lastLocals.data(), locals.data(), locals.size() * sizeof(Math::Matrix4x4)) == 0) {
            entry.resources.indexBuffer = shared.indexBuffer;
            entry.resources.indexCount = shared.indexCount;
            entry.frame = skinnedFrame;
            outBounds = entry.localBounds;
            ++skinnedMeshesThisFrame;
            return &entry.resources;
        }
        auto& skinning = skinMatricesScratch;
        auto& vertices = skinVerticesScratch;
        skinning.clear();
        vertices.clear();
        if (!Asset::TryResolvePose(mesh.joints, locals, skinning)) {
            return nullptr;
        }
        // Reconcile 100x / 0.01x FBX unit-scale mismatches between the skeleton pose and the mesh's
        // inverseBindMatrix (e.g. a unit-scale RigFromMesh skeleton on a cm-scaled FBX bind matrix,
        // or a cm-scaled FBX animation clip playing on a conformed unit-scale mesh).
        auto& modelSpace = skinModelSpaceScratch;
        modelSpace.clear();
        for (std::size_t index = 0U; index < skinning.size(); ++index) {
            const Math::Matrix4x4& sk = skinning[index];
            const float skinScale =
                std::sqrt(sk.m[0][0] * sk.m[0][0] + sk.m[1][0] * sk.m[1][0] + sk.m[2][0] * sk.m[2][0]);
            if (skinScale > 1e-6F && (skinScale < 0.1F || skinScale > 10.0F)) {
                if (modelSpace.empty()) {
                    modelSpace.reserve(mesh.joints.size());
                    for (std::size_t j = 0U; j < mesh.joints.size(); ++j) {
                        const std::uint32_t parent = mesh.joints[j].parentIndex;
                        // A parent at or after its child (or out of range) is a malformed table: treat the
                        // joint as a root rather than indexing past what has been built so far.
                        modelSpace.push_back(parent == Asset::kInvalidJointParent || parent >= j
                                                 ? locals[j]
                                                 : modelSpace[parent] * locals[j]);
                    }
                }
                Math::Matrix4x4 correctedModel = modelSpace[index];
                const float invScale = 1.0F / skinScale;
                for (std::size_t row = 0U; row < 3U; ++row) {
                    for (std::size_t col = 0U; col < 4U; ++col) {
                        correctedModel.m[row][col] *= invScale;
                    }
                }
                skinning[index] = correctedModel * mesh.joints[index].inverseBindMatrix;
            }
        }
        bool skinnedOnGpu = false;
        if (mesh.vertices.size() >= 64U && meshSkinCompute != nullptr &&
            meshSkinCompute->IsReady()) {
            skinnedOnGpu = meshSkinCompute->Skin(mesh, skinning, vertices);
            if (skinnedOnGpu) {
                ++lastFrameDiagnostics.gpuSkinnedMeshes;
            }
        }
        if (!skinnedOnGpu &&
            (!Asset::TrySkinMesh(mesh, skinning, vertices) || vertices.empty())) {
            return nullptr;
        }
        Math::Aabb skinnedBounds{vertices.front().position, vertices.front().position};
        bool verticesFinite = true;
        for (const Asset::MeshVertex& vertex : vertices) {
            if (!Math::IsFinite(vertex.position)) {
                verticesFinite = false;
                break;
            }
            skinnedBounds.min = Math::Vector3{std::min(skinnedBounds.min.x, vertex.position.x),
                                                 std::min(skinnedBounds.min.y, vertex.position.y),
                                                 std::min(skinnedBounds.min.z, vertex.position.z)};
            skinnedBounds.max = Math::Vector3{std::max(skinnedBounds.max.x, vertex.position.x),
                                                 std::max(skinnedBounds.max.y, vertex.position.y),
                                                 std::max(skinnedBounds.max.z, vertex.position.z)};
        }
        // How far the character's root joint travelled, and how big the whole rig is (every joint's
        // bind position), so a small part is judged as part of the character.
        Math::Vector3 travel{};
        float characterDiagonal = 0.0F;
        {
            Math::Aabb rig{};
            bool any = false;
            for (std::size_t j = 0U; j < mesh.joints.size() && j < skinning.size(); ++j) {
                Math::Matrix4x4 bind;
                if (!Math::TryInverse(mesh.joints[j].inverseBindMatrix, bind)) {
                    continue;
                }
                const Math::Vector3 at = Math::TransformPoint(bind, Math::Vector3{});
                if (!any) {
                    rig = Math::Aabb{at, at};
                    travel = Math::TransformPoint(skinning[j], at) - at;   // the first placed joint: the root
                    any = true;
                } else {
                    rig.min = Math::Vector3{std::min(rig.min.x, at.x), std::min(rig.min.y, at.y), std::min(rig.min.z, at.z)};
                    rig.max = Math::Vector3{std::max(rig.max.x, at.x), std::max(rig.max.y, at.y), std::max(rig.max.z, at.z)};
                }
            }
            if (any) {
                characterDiagonal = Math::Length(rig.max - rig.min);
            }
        }
        if (!verticesFinite || !IsPlausibleSkinnedBounds(skinnedBounds, mesh.localBounds, travel, characterDiagonal)) {
            // NaN / infinite vertices, or a pose whose scale or translation disagrees with the mesh's
            // bind matrices and flings the skin far from (or collapses it onto) the model. Uploading
            // that buffer is what made a character vanish a frame after it first appeared, leaving only
            // its bones on screen. The bind pose is always a valid picture of the model, so draw that.
            outBounds = mesh.localBounds;
            return nullptr;
        }
        outBounds = skinnedBounds;

        const std::span<const std::byte> bytes = std::as_bytes(std::span<const Asset::MeshVertex>(vertices));
        if (entry.resources.vertexBuffer.value == 0U || entry.vertexBytes != bytes.size()) {
            DestroyBufferIfValid(renderDevice, entry.resources.vertexBuffer);
            entry.resources.vertexBuffer =
                renderDevice.CreateBuffer(BufferDesc{bytes.size(), BufferUsage::Vertex,
                                                     BufferMemory::Auto, BufferUpdateFrequency::Dynamic},
                                          bytes);
            entry.vertexBytes = bytes.size();
        } else if (!renderDevice.UpdateBuffer(entry.resources.vertexBuffer, bytes)) {
            return nullptr;
        }
        entry.resources.indexBuffer = shared.indexBuffer;
        entry.resources.indexCount = shared.indexCount;
        entry.frame = skinnedFrame;
        entry.meshGuid = guid;
        entry.lastLocals = locals;
        entry.localBounds = outBounds;
        if (!IsValidMeshGpuResources(entry.resources)) {
            return nullptr;
        }
        ++skinnedMeshesThisFrame;
        return &entry.resources;
    }

    /// `frustumCullingFrozen` is this frame's debug-freeze verdict from RenderFrame: when true the
    /// frustum rejection below is skipped so off-screen meshes are still submitted. Occlusion, layer,
    /// hierarchy-visibility and partition verdicts are separate systems and keep running.
    void ExtractUnmaterialedMeshItems(Scene::IEntityManager& entityManager, const Math::Frustum& frustum,
                                          const Math::Vector3& viewPosition, bool frustumCullingFrozen,
                                          std::vector<PrimitiveRenderItem>& outItems) {
        static constexpr Math::Vector3 kUnmaterialedColor{0.72F, 0.72F, 0.74F};
        std::unordered_map<Asset::AssetGuid, bool> named;
        if (!probeCaptureViewActive) {
            // Skinned buffers nobody drew last frame belong to entities that are gone or hidden.
            for (auto it = skinnedMeshCache.begin(); it != skinnedMeshCache.end();) {
                if (it->second.frame != skinnedFrame) {
                    DestroyBufferIfValid(renderDevice, it->second.resources.vertexBuffer);
                    it = skinnedMeshCache.erase(it);
                } else {
                    ++it;
                }
            }
            ++skinnedFrame;
            skinnedMeshesThisFrame = 0U;
        }
        frameSkeletons.clear();
        entityManager.ForEach<Scene::Skeleton3DComponent>(
            [&](const Scene::Entity skelEntity, const Scene::Skeleton3DComponent& skelComp) {
                if (!skelComp.enabled || skelComp.bones.empty()) {
                    return;
                }
                const Scene::Entity parent =
                    entityManager.HasComponent<Scene::HierarchyComponent>(skelEntity)
                        ? entityManager.GetComponent<Scene::HierarchyComponent>(skelEntity).parent
                        : Scene::kInvalidEntity;
                frameSkeletons.push_back(ActiveSkeletonEntry{skelEntity, parent, &skelComp});
            });
        std::vector<Scene::Occluder3DSnapshot> occluders;
        Scene::CollectOccluder3DSnapshots(entityManager, occluders);
        entityManager.ForEach<Scene::WorldTransformComponent, Scene::MeshComponent>(
            [&](Scene::Entity entity, const Scene::WorldTransformComponent& worldTransform,
                const Scene::MeshComponent& meshComponent) {
                if (meshComponent.meshGuid == Asset::kInvalidAssetGuid || worldTransform.dirty ||
                    IsHiddenInHierarchy(entityManager, entity) ||
                    Scene::IsWorldPartition3DDrawHidden(entityManager, entity) ||
                    Scene::IsVisibilityRegion3DDrawHidden(entityManager, entity)) {
                    return;
                }
                if (probeCaptureViewActive) {
                    const std::uint32_t entityLayers =
                        entityManager.HasComponent<Scene::RenderInstanceComponent>(entity)
                            ? entityManager.GetComponent<Scene::RenderInstanceComponent>(entity).renderLayers
                            : meshComponent.visibilityLayers;
                    if (!Scene::IsRenderInstance3DOnViewLayers(entityLayers, probeCaptureVisibilityLayers)) {
                        return;
                    }
                }
                named[meshComponent.meshGuid] = true;
                auto handleIt = unmaterialedMeshHandles.find(meshComponent.meshGuid);
                if (handleIt == unmaterialedMeshHandles.end()) {
                    handleIt = unmaterialedMeshHandles
                                   .emplace(meshComponent.meshGuid, assetManager.Load<Asset::MeshAsset>(
                                                                        meshComponent.meshGuid, assetDatabase))
                                   .first;
                }
                const Asset::MeshAsset* const mesh = handleIt->second.TryGet();
                if (mesh == nullptr || mesh->indices.empty() || !IsOrderedFiniteAabb(mesh->localBounds) ||
                    !Math::IsFinite(worldTransform.worldPosition) || !Math::IsFinite(worldTransform.worldScale)) {
                    return;
                }
                const bool isSkinned = mesh->IsSkinned();
                if (!isSkinned) {
                    if (meshComponent.materialGuid != Asset::kInvalidAssetGuid) {
                        return;
                    }
                    const Asset::AssetGuid meshOwnMaterial = mesh->FirstSurfaceMaterialGuid();
                    if (meshOwnMaterial != Asset::kInvalidAssetGuid &&
                        !assetDatabase.Resolve(meshOwnMaterial).empty()) {
                        return;
                    }
                }
                Math::Quaternion rotation;
                if (!Math::TryNormalize(worldTransform.worldRotation, rotation)) {
                    return;
                }
                const Math::Matrix4x4 worldMatrix =
                    Math::Matrix4x4::ComposeTrs(worldTransform.worldPosition, rotation, worldTransform.worldScale);
                if (!IsFiniteMatrix(worldMatrix)) {
                    return;
                }
                Math::Aabb localBounds = mesh->localBounds;
                const MeshGpuResources* const skinned =
                    isSkinned
                        ? SkinForEntity(entityManager, entity, meshComponent.meshGuid, *mesh, localBounds)
                        : nullptr;
                if (skinned != nullptr && IsOrderedFiniteAabb(localBounds)) {
                    // The posed bounds, grown to keep the bind pose's: the culling box then never
                    // shrinks away from where the model was authored, whatever the pose does.
                    localBounds.min = Math::Vector3{std::min(localBounds.min.x, mesh->localBounds.min.x),
                                                       std::min(localBounds.min.y, mesh->localBounds.min.y),
                                                       std::min(localBounds.min.z, mesh->localBounds.min.z)};
                    localBounds.max = Math::Vector3{std::max(localBounds.max.x, mesh->localBounds.max.x),
                                                       std::max(localBounds.max.y, mesh->localBounds.max.y),
                                                       std::max(localBounds.max.z, mesh->localBounds.max.z)};
                } else {
                    // Drawn in bind pose (no skeleton yet, or the pose was rejected as implausible): the
                    // bind pose's own bounds are exactly the geometry on screen.
                    localBounds = mesh->localBounds;
                }
                Math::Aabb worldBounds = localBounds.Transform(worldMatrix);
                if (!IsOrderedFiniteAabb(worldBounds)) {
                    worldBounds = mesh->localBounds.Transform(worldMatrix);
                }

                const Scene::SurfaceInstanceComponent* surfaceInstance =
                    entityManager.HasComponent<Scene::SurfaceInstanceComponent>(entity)
                        ? &entityManager.GetComponent<Scene::SurfaceInstanceComponent>(entity)
                        : nullptr;

                float opacity = 1.0F;
                if (surfaceInstance != nullptr) {
                    if (surfaceInstance->extraCullMargin > 0.0F) {
                        worldBounds.min -= Math::Vector3{surfaceInstance->extraCullMargin, surfaceInstance->extraCullMargin, surfaceInstance->extraCullMargin};
                        worldBounds.max += Math::Vector3{surfaceInstance->extraCullMargin, surfaceInstance->extraCullMargin, surfaceInstance->extraCullMargin};
                    }
                    const float cameraDistance = Math::Length(worldTransform.worldPosition - viewPosition);
                    if (Scene::IsSurfaceInstance3DOutsideVisibilityRange(*surfaceInstance, cameraDistance) ||
                        !Scene::SurfaceInstance3DDrawsInView(*surfaceInstance)) {
                        return;
                    }
                    opacity = Scene::SurfaceInstance3DOpacity(*surfaceInstance) *
                              Scene::SurfaceInstance3DVisibilityFadeWeight(*surfaceInstance, cameraDistance);
                    if (opacity <= 0.0F) {
                        return;
                    }
                }

                if (!IsOrderedFiniteAabb(worldBounds) ||
                    (!frustumCullingFrozen && !frustum.Intersects(worldBounds)) ||
                    (!(surfaceInstance != nullptr && surfaceInstance->ignoreOcclusionCulling) &&
                     Scene::IsOccluder3DAabbDrawHidden(occluders, viewPosition, worldBounds))) {
                    return;
                }
                if (!probeCaptureViewActive && !frustumCullingFrozen && hiZHistoryValid &&
                    hiZPyramid.IsValid() &&
                    !(surfaceInstance != nullptr && surfaceInstance->ignoreOcclusionCulling) &&
                    !hiZPyramid.TestWorldAabbVisible(worldBounds, previousHiZViewProjection)) {
                    ++lastFrameDiagnostics.hizCulledItems;
                    return;
                }
                const float sortDepth = frustum.planes[4U].GetSignedDistance(worldBounds.GetCenter());
                if (!std::isfinite(sortDepth)) {
                    return;
                }

                const std::uint32_t renderLayers =
                    entityManager.HasComponent<Scene::RenderInstanceComponent>(entity)
                        ? entityManager.GetComponent<Scene::RenderInstanceComponent>(entity).renderLayers
                        : meshComponent.visibilityLayers;

                Asset::AssetGuid objectMaterialGuid = meshComponent.materialGuid;
                if (surfaceInstance != nullptr && !surfaceInstance->materialOverridePath.empty()) {
                    const Asset::AssetGuid overrideGuid = assetDatabase.Register(surfaceInstance->materialOverridePath);
                    if (overrideGuid != Asset::kInvalidAssetGuid) {
                        objectMaterialGuid = overrideGuid;
                    }
                }

                const std::size_t surfaceCount = mesh->SurfaceCount();
                for (std::size_t surfaceIndex = 0U; surfaceIndex < surfaceCount; ++surfaceIndex) {
                    const Asset::MeshSurface surface = mesh->GetSurface(surfaceIndex);
                    Asset::AssetGuid materialGuid = objectMaterialGuid;
                    if (materialGuid == Asset::kInvalidAssetGuid && surfaceInstance != nullptr &&
                        surfaceIndex < surfaceInstance->surfaceMaterialOverridePaths.size() &&
                        !surfaceInstance->surfaceMaterialOverridePaths[surfaceIndex].empty()) {
                        materialGuid = assetDatabase.Register(surfaceInstance->surfaceMaterialOverridePaths[surfaceIndex]);
                    }
                    if (materialGuid == Asset::kInvalidAssetGuid) {
                        materialGuid = mesh->SurfaceMaterialGuid(surfaceIndex);
                    }
                    if (materialGuid != Asset::kInvalidAssetGuid) {
                        if (assetDatabase.Resolve(materialGuid).empty()) {
                            materialGuid = Asset::kInvalidAssetGuid;
                        } else {
                            namedPrimitiveMaterials[materialGuid] = true;
                            auto materialIt = primitiveMaterialHandles.find(materialGuid);
                            if (materialIt == primitiveMaterialHandles.end()) {
                                materialIt = primitiveMaterialHandles
                                                 .emplace(materialGuid, assetManager.Load<Asset::MaterialAsset>(
                                                                            materialGuid, assetDatabase))
                                                 .first;
                            }
                            if (materialIt->second.TryGet() == nullptr) {
                                if (materialIt->second.HasFailed()) {
                                    ++failedPrimitiveMaterials;
                                } else {
                                    ++pendingPrimitiveMaterials;
                                }
                            }
                        }
                    }

                    PrimitiveRenderItem item{worldMatrix, Scene::PrimitiveMeshKind::Cube, kUnmaterialedColor,
                                                sortDepth, opacity};
                    item.meshGuid = meshComponent.meshGuid;
                    item.mesh = mesh;
                    item.skinned = skinned;
                    item.materialGuid = materialGuid;
                    item.renderLayers = renderLayers;
                    item.firstIndex = surface.firstIndex;
                    item.indexCount = surface.indexCount;
                    outItems.push_back(item);
                }
            });
        for (auto it = unmaterialedMeshHandles.begin(); it != unmaterialedMeshHandles.end();) {
            if (named.find(it->first) == named.end()) {
                it = unmaterialedMeshHandles.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = primitiveMaterialHandles.begin(); it != primitiveMaterialHandles.end();) {
            if (namedPrimitiveMaterials.find(it->first) == namedPrimitiveMaterials.end()) {
                it = primitiveMaterialHandles.erase(it);
            } else {
                ++it;
            }
        }
        lastFrameDiagnostics.primitiveMaterialPending = pendingPrimitiveMaterials;
        lastFrameDiagnostics.primitiveMaterialFailed = failedPrimitiveMaterials;
        std::sort(outItems.begin(), outItems.end(),
                  [](const PrimitiveRenderItem& lhs, const PrimitiveRenderItem& rhs) {
                      const bool lhsTransparent = lhs.opacity < 1.0F;
                      const bool rhsTransparent = rhs.opacity < 1.0F;
                      if (lhsTransparent != rhsTransparent) {
                          return !lhsTransparent;
                      }
                      return lhs.sortDepth < rhs.sortDepth;
                  });
    }

    /// `frustumCullingFrozen` is this frame's debug-freeze verdict from RenderFrame, honoured by
    /// the per-item frustum test below; see ExtractUnmaterialedMeshItems for what stays enabled.
    void ExtractPrimitiveItems(Scene::IEntityManager& entityManager, const Math::Frustum& frustum,
                                   const Math::Vector3& viewPosition, bool frustumCullingFrozen,
                                   std::vector<PrimitiveRenderItem>& outItems) {
        outItems.clear();
        namedPrimitiveMaterials.clear();
        pendingPrimitiveMaterials = 0U;
        failedPrimitiveMaterials = 0U;
        ++primitiveFrameIndex;
        std::vector<Scene::Occluder3DSnapshot> occluders;
        Scene::CollectOccluder3DSnapshots(entityManager, occluders);
        entityManager.ForEach<Scene::WorldTransformComponent, Scene::PrimitiveMeshComponent>(
            [&](Scene::Entity entity, const Scene::WorldTransformComponent& worldTransform,
                const Scene::PrimitiveMeshComponent& primitive) {
                if (worldTransform.dirty || !Scene::IsPrimitiveMeshComponentValid(primitive) ||
                    IsHiddenInHierarchy(entityManager, entity) ||
                    Scene::IsWorldPartition3DDrawHidden(entityManager, entity) ||
                    Scene::IsVisibilityRegion3DDrawHidden(entityManager, entity)) {
                    // Returning before the cache is touched leaves any existing entry unstamped,
                    // so an entity that stays dirty or invalid is pruned rather than kept alive by
                    // a placement nobody can use.
                    return;
                }
                // Read once and reused: the probe view test and the shader's own reflection-probe
                // layer filter must see the same layers, and an entity without a RenderInstance
                // sits on layer 0 (value 1), exactly as RenderItem::renderLayers defaults.
                const std::uint32_t renderLayers =
                    entityManager.HasComponent<Scene::RenderInstanceComponent>(entity)
                        ? entityManager.GetComponent<Scene::RenderInstanceComponent>(entity).renderLayers
                        : 1U;
                if (probeCaptureViewActive) {
                    if (!Scene::IsRenderInstance3DOnViewLayers(renderLayers, probeCaptureVisibilityLayers)) {
                        return;
                    }
                }

                const Scene::SurfaceInstanceComponent* surface = nullptr;
                if (entityManager.HasComponent<Scene::SurfaceInstanceComponent>(entity)) {
                    const Scene::SurfaceInstanceComponent& surfaceComponent =
                        entityManager.GetComponent<Scene::SurfaceInstanceComponent>(entity);
                    if (!Scene::IsSurfaceInstanceComponentValid(surfaceComponent)) {
                        return;
                    }
                    surface = &surfaceComponent;
                }

                ++lastFrameDiagnostics.primitiveCandidates;

                const PrimitivePlacementKey key{worldTransform.worldPosition, worldTransform.worldRotation,
                                                   worldTransform.worldScale, primitive.kind};
                PrimitivePlacementCacheEntry& cacheEntry = primitivePlacementCache[entity];
                if (cacheEntry.lastSeenFrame != 0U && cacheEntry.key.Matches(key)) {
                    ++lastFrameDiagnostics.primitivePlacementCacheHits;
                } else {
                    ++lastFrameDiagnostics.primitivePlacementCacheMisses;
                    cacheEntry.key = key;
                    cacheEntry.placed = TryComputePrimitivePlacement(worldTransform, primitive,
                                                                        cacheEntry.worldMatrix,
                                                                        cacheEntry.worldBounds);
                }
                // Stamped on hit as well as miss: the stamp records "seen this frame", which is
                // what the prune reads. Only stamping misses would evict every stationary object -
                // precisely the objects the cache exists to serve.
                cacheEntry.lastSeenFrame = primitiveFrameIndex;

                if (!cacheEntry.placed) {
                    return;
                }

                // Resolved here rather than at draw time for the same reason the mesh path resolves
                // at extraction: the handle owns the reference that keeps the payload alive until
                // the colour pass consumes it.
                Asset::AssetGuid materialGuid = Asset::kInvalidAssetGuid;
                // A MeshInstance3D drawing a built-in shape keeps its material on the mesh slot (the
                // one its Details show); the shape's own slot wins when both are set.
                Asset::AssetGuid chosenMaterial = primitive.materialGuid;
                if (chosenMaterial == Asset::kInvalidAssetGuid && entityManager.HasComponent<Scene::MeshComponent>(entity)) {
                    chosenMaterial = entityManager.GetComponent<Scene::MeshComponent>(entity).materialGuid;
                }
                if (chosenMaterial != Asset::kInvalidAssetGuid) {
                    materialGuid = chosenMaterial;
                    namedPrimitiveMaterials[materialGuid] = true;
                    auto materialIt = primitiveMaterialHandles.find(materialGuid);
                    if (materialIt == primitiveMaterialHandles.end()) {
                        materialIt =
                            primitiveMaterialHandles
                                .emplace(materialGuid, assetManager.Load<Asset::MaterialAsset>(
                                                           materialGuid, assetDatabase))
                                .first;
                    }
                    if (materialIt->second.TryGet() == nullptr) {
                        // No silent fallback to the default material: a primitive whose material is
                        // still loading would flash white and then pop into its real look. Skipping
                        // is what the mesh path does for the same reason.
                        if (materialIt->second.HasFailed()) {
                            ++failedPrimitiveMaterials;
                        } else {
                            ++pendingPrimitiveMaterials;
                        }
                        return;
                    }
                }

                float opacity = 1.0F;
                if (surface != nullptr) {
                    const float cameraDistance = Math::Length(worldTransform.worldPosition - viewPosition);
                    if (Scene::IsSurfaceInstance3DOutsideVisibilityRange(*surface, cameraDistance) ||
                        !Scene::SurfaceInstance3DDrawsInView(*surface)) {
                        return;
                    }
                    opacity = Scene::SurfaceInstance3DOpacity(*surface) *
                              Scene::SurfaceInstance3DVisibilityFadeWeight(*surface, cameraDistance);
                    if (opacity <= 0.0F) {
                        return;
                    }
                }

                // View-dependent from here down. Never cached. Extra cull grows the tests, not the
                // placement: a shader that moves vertices still sits at the same authored pose.
                Math::Aabb cullBounds = cacheEntry.worldBounds;
                if (surface != nullptr) {
                    Scene::ExpandSurfaceInstance3DCullBounds(*surface, cullBounds);
                }
                // Same freeze the mesh path honours, read from the same setting: primitives and
                // surface instances are drawn by the colour view too, so a frozen frame that kept
                // rejecting them would only be half frozen.
                if (!frustumCullingFrozen && !frustum.Intersects(cullBounds)) {
                    return;
                }
                if (!(surface != nullptr && surface->ignoreOcclusionCulling) &&
                    Scene::IsOccluder3DAabbDrawHidden(occluders, viewPosition, cullBounds)) {
                    return;
                }
                if (!probeCaptureViewActive && !frustumCullingFrozen && hiZHistoryValid &&
                    hiZPyramid.IsValid() &&
                    !(surface != nullptr && surface->ignoreOcclusionCulling) &&
                    !hiZPyramid.TestWorldAabbVisible(cullBounds, previousHiZViewProjection)) {
                    ++lastFrameDiagnostics.hizCulledItems;
                    return;
                }
                const float sortDepth = frustum.planes[4U].GetSignedDistance(cacheEntry.worldBounds.GetCenter());
                if (!std::isfinite(sortDepth)) {
                    return;
                }
                PrimitiveRenderItem item{cacheEntry.worldMatrix, primitive.kind,
                                            primitive.baseColor, sortDepth, opacity};
                item.materialGuid = materialGuid;
                item.renderLayers = renderLayers;
                outItems.push_back(item);
            });

        // Erase-while-iterating over an unordered_map, safe for the erased element only, so the
        // iterator is advanced before the erase and never after. Mirrors
        // MeshVisibilitySet::PruneUnseenPlacements.
        for (auto it = primitivePlacementCache.begin(); it != primitivePlacementCache.end();) {
            if (it->second.lastSeenFrame != primitiveFrameIndex) {
                it = primitivePlacementCache.erase(it);
            } else {
                ++it;
            }
        }

        std::sort(outItems.begin(), outItems.end(),
                  [](const PrimitiveRenderItem& lhs, const PrimitiveRenderItem& rhs) {
                      const bool lhsTransparent = lhs.opacity < 1.0F;
                      const bool rhsTransparent = rhs.opacity < 1.0F;
                      if (lhsTransparent != rhsTransparent) {
                          return !lhsTransparent;
                      }
                      return lhs.sortDepth < rhs.sortDepth;
                  });
    }

    /// The entity-dependent half of primitive extraction, factored out so the cache stores the
    /// result of exactly one function and the miss path cannot drift from what the key promises.
    /// Returns false for any input that cannot produce finite geometry; the caller caches that
    /// rejection rather than rediscovering it every frame.
    [[nodiscard]] static bool TryComputePrimitivePlacement(const Scene::WorldTransformComponent& worldTransform,
                                                              const Scene::PrimitiveMeshComponent& primitive,
                                                              Math::Matrix4x4& outWorldMatrix,
                                                              Math::Aabb& outWorldBounds) {
        if (!Math::IsFinite(worldTransform.worldPosition) || !Math::IsFinite(worldTransform.worldScale) ||
            !Math::IsFinite(worldTransform.worldRotation)) {
            return false;
        }
        Math::Quaternion normalizedRotation;
        if (!Math::TryNormalize(worldTransform.worldRotation, normalizedRotation)) {
            return false;
        }
        const PrimitiveGeometry& geometry = GetPrimitiveGeometry(primitive.kind);
        if (!IsOrderedFiniteAabb(geometry.localBounds)) {
            return false;
        }
        outWorldMatrix = Math::Matrix4x4::ComposeTrs(worldTransform.worldPosition, normalizedRotation,
                                                           worldTransform.worldScale);
        if (!IsFiniteMatrix(outWorldMatrix)) {
            return false;
        }
        outWorldBounds = geometry.localBounds.Transform(outWorldMatrix);
        return IsOrderedFiniteAabb(outWorldBounds);
    }

    /// Collects shadow-casting built-in primitives, unmaterialed MeshInstance3D objects, and skinned
    /// meshes (Character3D / Player3D) for a shadow cascade or shadow atlas tile frustum without
    /// perturbing main-view primitive placement cache or diagnostic counters.
    void CollectShadowPrimitiveDraws(Scene::IEntityManager& entityManager,
                                        const Math::Frustum& lightFrustum,
                                        std::vector<ShadowPrimitiveDraw>& outDraws) {
        outDraws.clear();
        entityManager.ForEach<Scene::WorldTransformComponent, Scene::PrimitiveMeshComponent>(
            [&](Scene::Entity entity, const Scene::WorldTransformComponent& worldTransform,
                const Scene::PrimitiveMeshComponent& primitive) {
                if (worldTransform.dirty || !Scene::IsPrimitiveMeshComponentValid(primitive) ||
                    IsHiddenInHierarchy(entityManager, entity) ||
                    Scene::IsWorldPartition3DDrawHidden(entityManager, entity) ||
                    Scene::IsVisibilityRegion3DDrawHidden(entityManager, entity)) {
                    return;
                }
                const Scene::SurfaceInstanceComponent* surface = nullptr;
                if (entityManager.HasComponent<Scene::SurfaceInstanceComponent>(entity)) {
                    const Scene::SurfaceInstanceComponent& surfaceComponent =
                        entityManager.GetComponent<Scene::SurfaceInstanceComponent>(entity);
                    if (!Scene::IsSurfaceInstanceComponentValid(surfaceComponent) ||
                        !Scene::SurfaceInstance3DCastsShadow(surfaceComponent) ||
                        Scene::SurfaceInstance3DOpacity(surfaceComponent) <= 0.0F) {
                        return;
                    }
                    surface = &surfaceComponent;
                }
                Math::Matrix4x4 worldMatrix{};
                Math::Aabb worldBounds{};
                if (!TryComputePrimitivePlacement(worldTransform, primitive, worldMatrix, worldBounds)) {
                    return;
                }
                if (surface != nullptr) {
                    Scene::ExpandSurfaceInstance3DCullBounds(*surface, worldBounds);
                }
                if (!lightFrustum.Intersects(worldBounds)) {
                    return;
                }
                outDraws.push_back(ShadowPrimitiveDraw{
                    worldMatrix, primitive.kind, Asset::kInvalidAssetGuid, nullptr, nullptr,
                    primitive.materialGuid});
            });

        entityManager.ForEach<Scene::WorldTransformComponent, Scene::MeshComponent>(
            [&](Scene::Entity entity, const Scene::WorldTransformComponent& worldTransform,
                const Scene::MeshComponent& meshComponent) {
                if (meshComponent.meshGuid == Asset::kInvalidAssetGuid || worldTransform.dirty ||
                    IsHiddenInHierarchy(entityManager, entity) ||
                    Scene::IsWorldPartition3DDrawHidden(entityManager, entity) ||
                    Scene::IsVisibilityRegion3DDrawHidden(entityManager, entity)) {
                    return;
                }
                const auto handleIt = unmaterialedMeshHandles.find(meshComponent.meshGuid);
                if (handleIt == unmaterialedMeshHandles.end()) {
                    return;
                }
                const Asset::MeshAsset* const mesh = handleIt->second.TryGet();
                if (mesh == nullptr || mesh->indices.empty() || !IsOrderedFiniteAabb(mesh->localBounds) ||
                    !Math::IsFinite(worldTransform.worldPosition) || !Math::IsFinite(worldTransform.worldScale)) {
                    return;
                }
                const bool isSkinned = mesh->IsSkinned();
                if (!isSkinned) {
                    if (meshComponent.materialGuid != Asset::kInvalidAssetGuid) {
                        return;
                    }
                    const Asset::AssetGuid meshOwnMaterial = mesh->FirstSurfaceMaterialGuid();
                    if (meshOwnMaterial != Asset::kInvalidAssetGuid &&
                        !assetDatabase.Resolve(meshOwnMaterial).empty()) {
                        return;
                    }
                }
                if (entityManager.HasComponent<Scene::SurfaceInstanceComponent>(entity)) {
                    const Scene::SurfaceInstanceComponent& surfaceComponent =
                        entityManager.GetComponent<Scene::SurfaceInstanceComponent>(entity);
                    if (!Scene::IsSurfaceInstanceComponentValid(surfaceComponent) ||
                        !Scene::SurfaceInstance3DCastsShadow(surfaceComponent) ||
                        Scene::SurfaceInstance3DOpacity(surfaceComponent) <= 0.0F) {
                        return;
                    }
                }
                Math::Quaternion rotation;
                if (!Math::TryNormalize(worldTransform.worldRotation, rotation)) {
                    return;
                }
                const Math::Matrix4x4 worldMatrix =
                    Math::Matrix4x4::ComposeTrs(worldTransform.worldPosition, rotation, worldTransform.worldScale);
                if (!IsFiniteMatrix(worldMatrix)) {
                    return;
                }
                Math::Aabb localBounds = mesh->localBounds;
                const MeshGpuResources* skinned = nullptr;
                if (isSkinned) {
                    const std::uint64_t key =
                        (static_cast<std::uint64_t>(entity.generation) << 32U) | entity.index;
                    const auto skinnedIt = skinnedMeshCache.find(key);
                    if (skinnedIt != skinnedMeshCache.end() &&
                        skinnedIt->second.resources.vertexBuffer.value != 0U &&
                        skinnedIt->second.meshGuid == meshComponent.meshGuid) {
                        skinned = &skinnedIt->second.resources;
                        if (IsOrderedFiniteAabb(skinnedIt->second.localBounds)) {
                            localBounds.min = Math::Vector3{
                                std::min(skinnedIt->second.localBounds.min.x, mesh->localBounds.min.x),
                                std::min(skinnedIt->second.localBounds.min.y, mesh->localBounds.min.y),
                                std::min(skinnedIt->second.localBounds.min.z, mesh->localBounds.min.z)};
                            localBounds.max = Math::Vector3{
                                std::max(skinnedIt->second.localBounds.max.x, mesh->localBounds.max.x),
                                std::max(skinnedIt->second.localBounds.max.y, mesh->localBounds.max.y),
                                std::max(skinnedIt->second.localBounds.max.z, mesh->localBounds.max.z)};
                        }
                    }
                }
                Math::Aabb worldBounds = localBounds.Transform(worldMatrix);
                if (!IsOrderedFiniteAabb(worldBounds)) {
                    worldBounds = mesh->localBounds.Transform(worldMatrix);
                }
                if (!IsOrderedFiniteAabb(worldBounds) || !lightFrustum.Intersects(worldBounds)) {
                    return;
                }
                outDraws.push_back(ShadowPrimitiveDraw{
                    worldMatrix, Scene::PrimitiveMeshKind::Cube, meshComponent.meshGuid, mesh, skinned,
                    Asset::kInvalidAssetGuid});
            });
    }

    /// transpose(inverse(model)), falling back to the model matrix itself when it is singular -
    /// the same rule the per-object path has always used, factored out so the instanced path
    /// cannot quietly adopt a different one. A singular world matrix means the item would not
    /// project to visible geometry anyway.
    /// The computation is honestly 3x3 (normals are directions, so translation must not reach
    /// them); callers embed the result in a 4x4 for the mat4-only uniform/buffer upload.
    [[nodiscard]] static Math::Matrix3x3 ComputeNormalMatrix(const Math::Matrix4x4& worldMatrix) {
        Math::Matrix3x3 inverseUpper{};
        if (Math::TryInverse(Math::ToMatrix3x3(worldMatrix), inverseUpper)) {
            return Math::Transpose(inverseUpper);
        }
        return Math::ToMatrix3x3(worldMatrix);
    }

    /// Acquires the next per-pass instance transform buffer slot for this frame, growing it to hold
    /// `instanceCount` transforms (and optionally normal matrices). Each pass gets its own slot so
    /// deferred-replay backends (Vulkan) never overwrite earlier passes before Present().
    [[nodiscard]] InstancePassBuffers* AcquireInstancePassBuffers(const std::size_t instanceCount,
                                                                  const bool needNormals) {
        if (instanceCount == 0U) {
            return nullptr;
        }
        const std::size_t slotIndex = nextInstancePassBufferIndex++;
        if (slotIndex >= instancePassBuffers.size()) {
            instancePassBuffers.resize(slotIndex + 1U);
        }
        InstancePassBuffers& slot = instancePassBuffers[slotIndex];
        const bool needGrow = slot.transformBuffer == kInvalidBufferHandle || slot.capacity < instanceCount;
        if (needGrow) {
            DestroyBufferIfValid(renderDevice, slot.transformBuffer);
            DestroyBufferIfValid(renderDevice, slot.normalTransformBuffer);
            slot.transformBuffer = kInvalidBufferHandle;
            slot.normalTransformBuffer = kInvalidBufferHandle;
            slot.capacity = 0U;
            const BufferDesc desc{instanceCount * sizeof(Math::Matrix4x4), BufferUsage::Storage,
                                  BufferMemory::Auto, BufferUpdateFrequency::Dynamic};
            slot.transformBuffer = renderDevice.CreateBuffer(desc);
            if (slot.transformBuffer == kInvalidBufferHandle) {
                return nullptr;
            }
            if (needNormals) {
                slot.normalTransformBuffer = renderDevice.CreateBuffer(desc);
                if (slot.normalTransformBuffer == kInvalidBufferHandle) {
                    return nullptr;
                }
            }
            slot.capacity = instanceCount;
        } else if (needNormals && slot.normalTransformBuffer == kInvalidBufferHandle) {
            const BufferDesc desc{slot.capacity * sizeof(Math::Matrix4x4), BufferUsage::Storage,
                                  BufferMemory::Auto, BufferUpdateFrequency::Dynamic};
            slot.normalTransformBuffer = renderDevice.CreateBuffer(desc);
            if (slot.normalTransformBuffer == kInvalidBufferHandle) {
                return nullptr;
            }
        }
        return &slot;
    }

    /// Acquires a per-batch 4-byte SSBO holding `baseIndex` for this frame so Vulkan replay never
    /// sees a subsequent batch's UpdateBuffer overwrite an earlier batch's base index.
    [[nodiscard]] BufferHandle AcquireInstanceBaseBuffer(const std::int32_t baseIndex) {
        const std::size_t slotIndex = nextInstanceBaseBufferIndex++;
        if (slotIndex >= instanceBaseBuffers.size()) {
            instanceBaseBuffers.resize(slotIndex + 1U, kInvalidBufferHandle);
            instanceBaseCachedValues.resize(slotIndex + 1U, -1);
        }
        BufferHandle& handle = instanceBaseBuffers[slotIndex];
        if (handle == kInvalidBufferHandle) {
            handle = renderDevice.CreateBuffer(
                BufferDesc{sizeof(std::int32_t), BufferUsage::Storage, BufferMemory::Auto,
                           BufferUpdateFrequency::Dynamic});
            if (handle == kInvalidBufferHandle) {
                return kInvalidBufferHandle;
            }
            instanceBaseCachedValues[slotIndex] = -1;
        }
        if (instanceBaseCachedValues[slotIndex] != baseIndex) {
            const std::span<const std::byte> baseBytes{reinterpret_cast<const std::byte*>(&baseIndex),
                                                       sizeof(baseIndex)};
            if (!renderDevice.UpdateBuffer(handle, baseBytes)) {
                return kInvalidBufferHandle;
            }
            instanceBaseCachedValues[slotIndex] = baseIndex;
        }
        return handle;
    }

    /// Uploads one pass's instance transforms, TRANSPOSED - Matrix4x4 is row-major and std430
    /// mat4 is column-major. Same convention as mesh_skin.glsl, deliberately: one rule, not two.
    [[nodiscard]] bool UploadInstanceTransforms(const InstancePassBuffers& passBuffers,
                                                const std::vector<Math::Matrix4x4>& modelMatrices) {
        instanceNormalMatrixStaging.clear();
        instanceNormalMatrixStaging.reserve(modelMatrices.size());
        instanceTransposeStaging.clear();
        instanceTransposeStaging.reserve(modelMatrices.size());
        for (const Math::Matrix4x4& model : modelMatrices) {
            instanceTransposeStaging.push_back(Math::Transpose(model));
            instanceNormalMatrixStaging.push_back(Math::Transpose(Math::ToMatrix4x4(ComputeNormalMatrix(model))));
        }
        return renderDevice.UpdateBuffer(passBuffers.transformBuffer,
                                            std::as_bytes(std::span(instanceTransposeStaging))) &&
               renderDevice.UpdateBuffer(passBuffers.normalTransformBuffer,
                                            std::as_bytes(std::span(instanceNormalMatrixStaging)));
    }

    /// Sets every uniform that does not vary per object. Shared verbatim by the per-object and
    /// instanced paths so the two cannot drift in how they light a surface - the same reason the
    /// shader keeps both variants in one file.
    /// The frame-constant view and lighting state every lit program needs, and nothing else -
    /// deliberately not uViewPosition or any shadow/material uniform, so a program that lights
    /// without them (the primitive shader, which is Lambert-only) can share this without the
    /// backend warning about uniforms it does not declare.
    void ApplyLightingUniforms(Shader::ShaderProgram& program, const FrameUniforms& frameUniforms) {
        program.SetMatrix4x4("uViewProjection", frameUniforms.viewProjection);
        program.SetVector3("uAmbientColor", frameUniforms.ambientColor);
        program.SetVector3("uSkyAmbient", frameUniforms.skyAmbient);
        program.SetVector3("uGroundAmbient", frameUniforms.groundAmbient);
        program.SetInt("uAmbientSource", static_cast<std::int32_t>(frameUniforms.ambientSource));
        program.SetInt("uSkyReflectionsLinked", frameUniforms.skyReflectionsLinked ? 1 : 0);
        program.SetVector3("uSkyReflectionSky", frameUniforms.skyReflectionSky);
        program.SetVector3("uSkyReflectionHorizon", frameUniforms.skyReflectionHorizon);
        program.SetVector3("uSkyReflectionGround", frameUniforms.skyReflectionGround);
        program.SetInt("uAmbientEnvironmentMap",
                          static_cast<std::int32_t>(kAmbientEnvironmentTextureSlot));
        program.SetInt("uAmbientEnvironmentMapEnabled", frameUniforms.ambientEnvironmentMapEnabled ? 1 : 0);
        const std::size_t activeLightCount = std::min(frameUniforms.lights.Size(), frameUniforms.activeLightCap);
        program.SetInt("uActiveLightCount",
                          activeLightCount == 0U ? -1 : static_cast<std::int32_t>(activeLightCount));
        if (rendererProfileResolution.effective == Platform::RendererProfile::ForwardPlus &&
            renderDevice.GetCapabilities().storageBuffers != RenderFeatureSupport::Unsupported) {
            program.SetInt("uClusteredLightingEnabled", frameUniforms.clusteredLightingEnabled ? 1 : 0);
            if (frameUniforms.clusteredLightingEnabled) {
                program.SetVector3("uClusterGridDims",
                                      Math::Vector3{static_cast<float>(kLightClusterCountX),
                                                       static_cast<float>(kLightClusterCountY),
                                                       static_cast<float>(kLightClusterCountZ)});
                program.SetVector2("uClusterNearFar",
                                      Math::Vector2{frameUniforms.clusterNear, frameUniforms.clusterFar});
                program.SetVector2("uClusterViewportSize",
                                      Math::Vector2{frameUniforms.viewportWidth, frameUniforms.viewportHeight});
            }
        }
        for (std::size_t lightIndex = 0; lightIndex < kMaxLights; ++lightIndex) {
            program.SetInt(uniformNames.lightShadowSlots[lightIndex], frameUniforms.lightShadowSlots[lightIndex]);
            // The shader's light slots are fixed at kMaxLights, but the extracted list only
            // holds live lights — paste a default (intensity 0, contributes nothing) over the
            // unused slots so stale uniforms from an earlier frame can never leak through.
            const LightData light = lightIndex < frameUniforms.lights.Size()
                                           ? frameUniforms.lights[lightIndex]
                                           : LightData{};
            const LightUniformNames& names = uniformNames.lights[lightIndex];
            program.SetInt(names.type, static_cast<std::int32_t>(light.type));
            program.SetVector3(names.position, light.position);
            program.SetVector3(names.direction, light.direction);
            program.SetVector3(names.color, Math::ToVector3(light.color));
            program.SetFloat(names.intensity, light.intensity);
            program.SetFloat(names.range, light.range);
            program.SetFloat(names.spotAngleDegrees, light.spotAngleDegrees);
            program.SetInt(names.cullMask, static_cast<std::int32_t>(light.cullMask));
            program.SetFloat(names.specular, light.specular);
            program.SetVector4(names.areaParams,
                               Math::Vector4{light.areaWidth, light.areaHeight, light.areaRadius, 0.0F});
            program.SetVector3(names.axisX, light.axisX);
            program.SetVector3(names.axisY, light.axisY);
        }
    }

    /// `blendedVariant` is whether the FADE/OVERLAY program was chosen - not whether the material
    /// blends, which the material's own pipeline state already answers. The two together decide
    /// whether the material's alpha may reach the colour target:
    ///
    /// - An OPAQUE pipeline must write alpha 1. A cutout material with an alpha-bearing albedo map
    ///   has no blending to consume that alpha, and writing it anyway would leave holes in the
    ///   target's alpha channel for every later fullscreen pass (bloom's additive copy, SSAO's
    ///   multiply) to composite through.
    /// - The blended variant is a straight-alpha pipeline whatever the material asked for, so it
    ///   never asks the shader to premultiply, however the material composites at full opacity.
    /// A graph material's named values onto its program: what the material sets, else what the graph's nodes hold.
    static void ApplyGraphParameters(Shader::ShaderProgram& program, const MaterialGpuResources& resources) {
        for (const MaterialGpuResources::GraphParameterValue& parameter : resources.graphParameters) {
            if (parameter.type == Asset::MaterialPinType::Float) {
                program.SetFloat(parameter.uniform, parameter.value[0]);
            } else {
                program.SetVector3(parameter.uniform, Math::Vector3{parameter.value[0], parameter.value[1], parameter.value[2]});
            }
        }
    }

    void ApplyFrameAndMaterialUniforms(Shader::ShaderProgram& program,
                                          const Asset::MaterialAsset& material,
                                          const FrameUniforms& frameUniforms,
                                          const bool blendedVariant) {
        const bool frameAlreadyUploaded =
            std::find(frameUniformUploadedPrograms.begin(), frameUniformUploadedPrograms.end(), &program) !=
            frameUniformUploadedPrograms.end();
        if (!frameAlreadyUploaded) {
            ApplyLightingUniforms(program, frameUniforms);
            program.SetVector3("uViewPosition", frameUniforms.viewPosition);
            program.SetInt("uOrthographic", frameUniforms.isOrthographic ? 1 : 0);
            program.SetVector3("uCameraForward", frameUniforms.cameraForward);
            program.SetMatrix4x4(uniformNames.legacyLightSpaceMatrix, frameUniforms.lightSpaceMatrices[0]);
            program.SetInt("uShadowMapTexture", static_cast<std::int32_t>(kShadowMapTextureSlot));
            program.SetInt("uShadowCascadeCount", frameUniforms.cascadeCount);
            program.SetFloat("uShadowCascadeBlendRatio", frameUniforms.cascadeBlendRatio);
            program.SetFloat("uShadowMaxDistanceFadeRange", frameUniforms.shadowDistanceFadeRange);
            for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
                const std::uint32_t textureSlot =
                    kShadowCascadeFirstTextureSlot + static_cast<std::uint32_t>(cascadeIndex);
                program.SetMatrix4x4(uniformNames.lightSpaceMatrices[cascadeIndex],
                                        frameUniforms.lightSpaceMatrices[cascadeIndex]);
                program.SetFloat(uniformNames.shadowCascadeSplits[cascadeIndex],
                                    frameUniforms.cascadeSplits[cascadeIndex]);
                program.SetInt(uniformNames.shadowMapTextures[cascadeIndex],
                                  static_cast<std::int32_t>(textureSlot));
            }
            // The atlas contract. Uploaded for all four light slots once per program per pass so
            // cleared tiles never leak from an earlier frame.
            program.SetInt("uShadowAtlasTexture", static_cast<std::int32_t>(kShadowAtlasTextureSlot));
            program.SetVector2(uniformNames.shadowAtlasTexelSize, frameUniforms.shadowAtlasTexelSize);
            for (std::size_t lightSlot = 0; lightSlot < kMaxShadowedLights; ++lightSlot) {
                program.SetMatrix4x4(uniformNames.lightShadowMatrices[lightSlot],
                                        frameUniforms.lightShadowMatrices[lightSlot]);
                program.SetVector4(uniformNames.lightShadowTileRects[lightSlot],
                                      frameUniforms.lightShadowTileRects[lightSlot]);
                program.SetInt(uniformNames.lightShadowEnabled[lightSlot],
                                  frameUniforms.lightShadowEnabled[lightSlot]);
                program.SetVector2(uniformNames.lightShadowDepthRanges[lightSlot],
                                      frameUniforms.lightShadowDepthRanges[lightSlot]);
            }
            if (frameUniforms.pointShadowTilesActive) {
                for (std::size_t tileSlot = 0; tileSlot < kMaxShadowTiles; ++tileSlot) {
                    program.SetVector4(uniformNames.lightShadowCubeRects[tileSlot],
                                          frameUniforms.lightShadowCubeRects[tileSlot]);
                }
            }
            program.SetInt("uShadowPcfKernelRadius", frameUniforms.shadowPcfKernelRadius);
            program.SetFloat("uShadowMapResolution", static_cast<float>(shadowMapResolution));
            program.SetFloat("uShadowBias", frameUniforms.shadowBias);
            program.SetFloat("uShadowNormalBias", frameUniforms.shadowNormalBias);
            program.SetFloat("uShadowOpacity", frameUniforms.shadowOpacity);
            if (renderDevice.UsesZeroToOneDepthBuffer()) {
                program.SetFloat("uDepthNdcScale", 1.0F);
            }
            program.SetInt("uShadingMode", shadingMode);
            program.SetInt("uAlbedoTexture", static_cast<std::int32_t>(kAlbedoTextureSlot));
            program.SetInt("uNormalTexture", static_cast<std::int32_t>(kNormalTextureSlot));
            program.SetInt("uAOTexture", static_cast<std::int32_t>(kAoTextureSlot));
            program.SetInt("uMetallicRoughnessTexture",
                              static_cast<std::int32_t>(kMetallicRoughnessTextureSlot));
            program.SetInt("uEmissiveTexture", static_cast<std::int32_t>(kEmissiveTextureSlot));
            program.SetInt(uniformNames.reflectionProbeCube,
                              static_cast<std::int32_t>(kReflectionProbeFirstTextureSlot));
            program.SetInt("uReflectionProbeSecondaryCube",
                              static_cast<std::int32_t>(kReflectionProbeSecondaryTextureSlot));
            program.SetInt("uBrdfLutTexture", static_cast<std::int32_t>(kBrdfLutTextureSlot));
            program.SetInt("uBrdfLutEnabled", brdfLutTexture != kInvalidTextureHandle ? 1 : 0);
            program.SetFloat("uReflectionProbeMaxMip", frameUniforms.reflectionProbeMaxMip);
            program.SetVector3("uGiIndirectIrradiance", frameUniforms.giIndirectIrradiance);
            program.SetInt("uGiShEnabled", frameUniforms.giShEnabled ? 1 : 0);
            if (frameUniforms.giShEnabled) {
                for (std::size_t shIndex = 0U; shIndex < 9U; ++shIndex) {
                    program.SetVector3(uniformNames.giShL2[shIndex], frameUniforms.giShL2[shIndex]);
                }
            }
            frameUniformUploadedPrograms.push_back(&program);
        }
        program.SetInt("uDisableReceiveShadows", material.receiveShadows ? 0 : 1);
        program.SetVector3("uAlbedoColor", Math::ToVector3(material.albedoColor));
        program.SetFloat("uMetallic", material.metallic);
        program.SetFloat("uRoughness", material.roughness);
        program.SetVector3("uEmissiveColor", Math::ToVector3(material.emissiveColor));
        program.SetFloat("uEmissiveEnergy", material.emissiveEnergy);
        program.SetFloat("uNormalScale", material.normalScale);
        // A graph's Time node reads this; the plain lit program has no such uniform and ignores it.
        program.SetFloat("uGraphTime", frameUniforms.graphTimeSeconds);
        program.SetInt("uNormalFlipGreen", material.normalFlipGreen ? 1 : 0);
        program.SetFloat("uDielectricSpecular", std::clamp(material.dielectricSpecular, 0.0F, 1.0F));
        program.SetFloat("uClearcoatAmount", std::clamp(material.clearcoatAmount, 0.0F, 1.0F));
        program.SetFloat("uClearcoatRoughness", std::clamp(material.clearcoatRoughness, 0.04F, 1.0F));
        program.SetFloat("uAnisotropyAmount", std::clamp(material.anisotropyAmount, -1.0F, 1.0F));
        program.SetFloat("uSubsurfaceStrength", std::clamp(material.subsurfaceStrength, 0.0F, 1.0F));
        program.SetFloat("uRefractionAmount", std::clamp(material.refractionAmount, 0.0F, 1.0F));
        program.SetFloat("uRimAmount", std::clamp(material.rimAmount, 0.0F, 2.0F));
        program.SetVector3("uRimTint", Math::ToVector3(material.rimTint));
        program.SetFloat("uOcclusionStrength", material.occlusionStrength);
        program.SetVector3("uUvScale", Math::Vector3{material.uvScale.x, material.uvScale.y, material.uvScale.x});
        program.SetVector3("uUvOffset", Math::Vector3{material.uvOffset.x, material.uvOffset.y, 0.0F});
        program.SetVector3("uUv2Scale", Math::Vector3{material.uv2Scale.x, material.uv2Scale.y, material.uv2Scale.x});
        program.SetVector3("uUv2Offset", Math::Vector3{material.uv2Offset.x, material.uv2Offset.y, 0.0F});
        program.SetInt("uUv1Triplanar", material.worldSpaceTriplanar ? 2 : (material.triplanarEnabled ? 1 : 0));
        program.SetFloat("uUv1TriplanarSharpness", material.triplanarBlendSharpness);
        program.SetInt("uUv2Triplanar", material.uv2WorldTriplanar ? 2 : (material.uv2Triplanar ? 1 : 0));
        program.SetFloat("uUv2TriplanarSharpness", material.uv2TriplanarSharpness);
        program.SetInt("uAoOnUv2", material.aoOnUv2 ? 1 : 0);
        program.SetInt("uEmissionOnUv2", material.emissionOnUv2 ? 1 : 0);
        // Each map's own reading (all zero: as authored). AO and Emission also follow the material's
        // older "on UV2" switches.
        const auto setMap = [&program, &material](const char* transformName, const char* controlName,
                                                  const Asset::MaterialMap map, const Asset::AssetGuid texGuid,
                                                  const bool alsoOnUv2) {
            const Asset::MaterialMapSettings& settings = material.Map(map);
            const float channel = settings.channel == Asset::MaterialTextureChannel::Rgb
                                      ? 0.0F
                                      : static_cast<float>(static_cast<int>(settings.channel) + 1);
            const bool unboundNeutral = texGuid == Asset::kInvalidAssetGuid && !settings.invert &&
                                        settings.channel == Asset::MaterialTextureChannel::Rgb;
            const float neutralWeight =
                unboundNeutral ? 1.0F : (1.0F - std::clamp(settings.strength, 0.0F, 1.0F));
            program.SetVector4(transformName, Math::Vector4{settings.tiling.x - 1.0F, settings.tiling.y - 1.0F,
                                                                  settings.offset.x, settings.offset.y});
            program.SetVector4(controlName, Math::Vector4{channel, settings.invert ? 1.0F : 0.0F,
                                                                neutralWeight,
                                                                (settings.onUv2 || alsoOnUv2) ? 1.0F : 0.0F});
        };
        setMap("uAlbedoMapTransform", "uAlbedoMapControl", Asset::MaterialMap::Albedo, material.albedoTexture, false);
        setMap("uNormalMapTransform", "uNormalMapControl", Asset::MaterialMap::Normal, material.normalTexture, false);
        setMap("uMetallicRoughnessMapTransform", "uMetallicRoughnessMapControl",
               Asset::MaterialMap::MetallicRoughness, material.metallicRoughnessTexture, false);
        setMap("uOcclusionMapTransform", "uOcclusionMapControl", Asset::MaterialMap::Occlusion, material.aoTexture,
               material.aoOnUv2);
        setMap("uEmissiveMapTransform", "uEmissiveMapControl", Asset::MaterialMap::Emissive, material.emissiveTexture,
               material.emissionOnUv2);
        program.SetInt("uUnshaded", material.unshaded ? 1 : 0);
        program.SetFloat("uAlphaCutoff", material.alphaCutoff);
        // The material's own alpha, which until now reached nothing: only the pipeline state and
        // the SurfaceInstance fade did. See the shader's ComposeFragment for what these feed.
        program.SetFloat("uAlbedoAlpha", material.albedoAlpha);
        const bool blends = blendedVariant ||
                            ResolveMaterialPipelineState(material).blendMode != PipelineBlendMode::Opaque;
        const Asset::MaterialAlphaSource alphaSource =
            blends ? material.alphaSource : Asset::MaterialAlphaSource::None;
        program.SetInt("uAlphaSource", static_cast<std::int32_t>(alphaSource));
        program.SetInt("uPremultiplyAlpha",
                          !blendedVariant && MaterialPremultipliesAlpha(material) ? 1 : 0);
        program.SetInt("uPackIndirectWeightAlpha", blends ? 0 : 1);
        program.SetInt("uReflectionProbeEnabled", reflectionProbeEnabled);
        program.SetVector3("uReflectionProbePosition", reflectionProbePosition);
        program.SetVector3("uReflectionProbeAxisX", reflectionProbeAxisX);
        program.SetVector3("uReflectionProbeAxisY", reflectionProbeAxisY);
        program.SetVector3("uReflectionProbeAxisZ", reflectionProbeAxisZ);
        program.SetVector3("uReflectionProbeHalfExtents", reflectionProbeHalfExtents);
        program.SetFloat("uReflectionProbeBlendWeight", reflectionProbeBlendWeight);
    }

    /// Binds shadow cascades, material/probe textures, and the world ambient map for every lit draw.
    void BindMaterialTextures(const MaterialGpuResources& materialResources,
                                 const FrameUniforms& frameUniforms,
                                 ICommandBuffer& commandBuffer) {
        if (frameUniforms.cascadeCount > 0) {
            // kShadowMapTextureSlot aliases cascade 0 (slot 3), so binding the 3 cascade slots
            // covers both legacy single-map and three-cascade lookups without duplicate binds.
            for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
                const std::uint32_t slot =
                    kShadowCascadeFirstTextureSlot + static_cast<std::uint32_t>(cascadeIndex);
                commandBuffer.BindTexture(shadowMapTargets[cascadeIndex], slot);
                if (shadowPointSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(shadowPointSampler, slot);
                }
            }
        }
        // The atlas is bound only on frames that own one, exactly like the cascades above: an
        // unbound slot is not a correctness hole here, because every shader path that would read
        // it is gated by uLightShadowEnabled[] first. Vulkan's device-wide 1x1 white fallback makes
        // that gate's "no shadow" answer (1.0) the value an unbound unit samples, and GL keeps
        // whatever the previous lit pass bound - which is either the atlas itself or nothing, and
        // in both cases uLightShadowEnabled is 0, so it is never read.
        if (frameUniforms.shadowAtlasTexture != kInvalidTextureHandle) {
            commandBuffer.BindTexture(frameUniforms.shadowAtlasTexture, kShadowAtlasTextureSlot);
            if (shadowPointSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(shadowPointSampler, kShadowAtlasTextureSlot);
            }
        }
        // A graph's own slots take the lit map unit they were given; a Scene Capture drawn this frame under the
        // slot's name supplies the picture.
        std::array<TextureHandle, 5> mapTextures{materialResources.albedoTexture, materialResources.normalTexture,
                                                  materialResources.metallicRoughnessTexture, materialResources.aoTexture,
                                                  materialResources.emissiveTexture};
        for (const MaterialGpuResources::GraphSlotBinding& slot : materialResources.graphSlots) {
            const auto capture = sceneCaptureBySlot.find(slot.name);
            const TextureHandle picture = capture != sceneCaptureBySlot.end() ? capture->second : slot.texture;
            if (slot.unit < mapTextures.size() && picture != kInvalidTextureHandle) {
                mapTextures[slot.unit] = picture;
            }
        }
        const std::array<ResourceBinding, 5> materialBindings{
            BindTextureCommand{mapTextures[0], kAlbedoTextureSlot},
            BindTextureCommand{mapTextures[1], kNormalTextureSlot},
            BindTextureCommand{mapTextures[3], kAoTextureSlot},
            BindTextureCommand{mapTextures[2], kMetallicRoughnessTextureSlot},
            BindTextureCommand{mapTextures[4], kEmissiveTextureSlot}};
        constexpr std::array<BindGroupSlot, 5> materialLayout{{
            {ResourceBindingKind::Texture, kAlbedoTextureSlot},
            {ResourceBindingKind::Texture, kNormalTextureSlot},
            {ResourceBindingKind::Texture, kAoTextureSlot},
            {ResourceBindingKind::Texture, kMetallicRoughnessTextureSlot},
            {ResourceBindingKind::Texture, kEmissiveTextureSlot}}};
        BindGroup(commandBuffer, {materialBindings, materialLayout});
        if (materialRepeatSampler != kInvalidSamplerHandle) {
            commandBuffer.BindSampler(materialRepeatSampler, kAlbedoTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kNormalTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kAoTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kMetallicRoughnessTextureSlot);
            commandBuffer.BindSampler(materialRepeatSampler, kEmissiveTextureSlot);
        }
        if (reflectionProbeEnabled != 0) {
            // The fallback must be a cube too (a 2D texture under a samplerCube uniform is
            // incomplete on GL and a view-type violation on Vulkan).
            const TextureHandle probeCube = reflectionProbeCube != kInvalidTextureHandle
                                                   ? reflectionProbeCube
                                                   : fallbackWhiteCubeTexture;
            commandBuffer.BindTexture(probeCube, kReflectionProbeFirstTextureSlot);
            const TextureHandle secondaryCube =
                reflectionProbeSecondaryCube != kInvalidTextureHandle ? reflectionProbeSecondaryCube
                                                                         : fallbackWhiteCubeTexture;
            commandBuffer.BindTexture(secondaryCube, kReflectionProbeSecondaryTextureSlot);
            if (reflectionProbeSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(reflectionProbeSampler, kReflectionProbeFirstTextureSlot);
                commandBuffer.BindSampler(reflectionProbeSampler, kReflectionProbeSecondaryTextureSlot);
            }
        }
        const TextureHandle brdfLut =
            brdfLutTexture != kInvalidTextureHandle ? brdfLutTexture : fallbackWhiteTexture;
        commandBuffer.BindTexture(brdfLut, kBrdfLutTextureSlot);
        if (clampLinearSampler != kInvalidSamplerHandle) {
            commandBuffer.BindSampler(clampLinearSampler, kBrdfLutTextureSlot);
        }
        // The built-in lit shaders declare this sampler statically, so bind a valid fallback even
        // when the mode disables sampling; Vulkan still requires every active sampler descriptor.
        const TextureHandle ambientEnvironmentTexture =
            frameUniforms.ambientEnvironmentMapEnabled &&
                    frameUniforms.ambientEnvironmentTexture != kInvalidTextureHandle
                ? frameUniforms.ambientEnvironmentTexture
                : fallbackWhiteTexture;
        commandBuffer.BindTexture(ambientEnvironmentTexture, kAmbientEnvironmentTextureSlot);
        if (environmentEquirectSampler != kInvalidSamplerHandle) {
            commandBuffer.BindSampler(environmentEquirectSampler, kAmbientEnvironmentTextureSlot);
        }
        if (frameUniforms.clusteredLightingEnabled &&
            clusteredLightBuffer != kInvalidBufferHandle &&
            clusteredCellBuffer != kInvalidBufferHandle &&
            clusteredIndexBuffer != kInvalidBufferHandle) {
            commandBuffer.BindStorageBuffer(clusteredLightBuffer, kClusteredLightSlot);
            commandBuffer.BindStorageBuffer(clusteredCellBuffer, kClusteredCellSlot);
            commandBuffer.BindStorageBuffer(clusteredIndexBuffer, kClusteredIndexSlot);
        }
    }

    /// Records `items` as instanced draws where the material supports it, falling back to the
    /// per-object path for everything else. Returns the number of draw calls recorded.
    ///
    /// The fallback is per BATCH, not per frame: a scene mixing instancing-aware and legacy
    /// materials draws each with whichever path is correct for it, rather than giving up on
    /// instancing entirely because one material is old.
    /// Runs GPU indirect frustum culling BEFORE BeginRenderPass so compute dispatches never
    /// clobber an active GL graphics program/SSBO binding or trigger a mid-pass Vulkan flush.
    void PrepareIndirectCullsForBatches(const std::vector<RenderItem>& items,
                                        const RenderBatchSet& batchSet,
                                        const FrameUniforms& frameUniforms,
                                        std::vector<FrustumCullIndirect*>& outPrepared,
                                        ICommandBuffer* const externalCommands = nullptr) {
        outPrepared.assign(batchSet.batches.size(), nullptr);
        if (!cullingSettings.frustumCullingEnabled || batchSet.batches.empty() ||
            batchSet.instanceMatrices.size() > activeMaxInstancesPerFrame) {
            return;
        }
        const Math::Frustum cullFrustum =
            Math::Frustum::FromViewProjection(frameUniforms.viewProjection);
        for (std::size_t batchIndex = 0U; batchIndex < batchSet.batches.size(); ++batchIndex) {
            const RenderBatch& batch = batchSet.batches[batchIndex];
            const RenderItem& representative = items[batch.firstItem];
            const MaterialGpuResources* const materialResources =
                ResolveMaterialGpuResources(representative.materialHandle);
            if (materialResources == nullptr || !materialResources->supportsInstancing) {
                continue;
            }
            const MeshGpuResources& meshResources = ResolveMeshGpuResources(representative);
            if (!IsValidMeshGpuResources(meshResources)) {
                continue;
            }
            const Asset::MaterialAsset* const material = representative.materialHandle.TryGet();
            const bool blendedVariant = representative.opacity < 1.0F || representative.overlay;
            if (material == nullptr || MeshColorProgram(*materialResources, blendedVariant) == nullptr) {
                continue;
            }
            FrustumCullIndirect* const cullIndirect = AcquireIndirectCull();
            if (cullIndirect == nullptr || !cullIndirect->IsReady()) {
                continue;
            }
            const Asset::MeshAsset* const meshAsset = representative.meshHandle.TryGet();
            const Math::Aabb localBounds =
                meshAsset != nullptr ? meshAsset->localBounds : Math::Aabb{};
            instanceBoundsScratch.resize(batch.itemCount);
            for (std::size_t i = 0U; i < batch.itemCount; ++i) {
                instanceBoundsScratch[i] =
                    localBounds.Transform(items[batch.firstItem + i].worldMatrix);
            }
            DrawIndexedIndirectCommand meshParams{};
            meshParams.indexCount = ResolveItemIndexCount(representative, meshResources);
            meshParams.instanceCount = 0U;
            meshParams.firstIndex = ResolveItemFirstIndex(representative);
            meshParams.vertexOffset = 0;
            meshParams.firstInstance = 0U;
            const bool ok = externalCommands != nullptr
                ? cullIndirect->RecordPrepare(*externalCommands, instanceBoundsScratch,
                                              cullFrustum, meshParams)
                : cullIndirect->Prepare(instanceBoundsScratch, cullFrustum, meshParams);
            if (ok) {
                outPrepared[batchIndex] = cullIndirect;
            }
        }
    }

    [[nodiscard]] std::size_t RecordItemsInstanced(
        const std::vector<RenderItem>& items,
        const RenderBatchSet& batchSet,
        const std::vector<FrustumCullIndirect*>& preparedIndirectCulls,
        const FrameUniforms& frameUniforms,
        ICommandBuffer& commandBuffer,
        std::size_t* const outTrianglesRecorded = nullptr) {
        if (batchSet.batches.empty()) {
            return 0U;
        }

        // Skip CPU 3x3 normal-matrix inversion and SSBO upload completely when no batch in this
        // bucket uses an instancing-aware material.
        bool anyInstancedBatch = false;
        for (const RenderBatch& batch : batchSet.batches) {
            const MaterialGpuResources* const materialResources =
                ResolveMaterialGpuResources(items[batch.firstItem].materialHandle);
            if (materialResources != nullptr && materialResources->supportsInstancing) {
                anyInstancedBatch = true;
                break;
            }
        }

        InstancePassBuffers* const passBuffers =
            (anyInstancedBatch && batchSet.instanceMatrices.size() <= activeMaxInstancesPerFrame)
                ? AcquireInstancePassBuffers(batchSet.instanceMatrices.size(), true)
                : nullptr;
        const bool instancingUsable =
            passBuffers != nullptr &&
            UploadInstanceTransforms(*passBuffers, batchSet.instanceMatrices);

        std::size_t drawCalls = 0U;
        for (std::size_t batchIndex = 0U; batchIndex < batchSet.batches.size(); ++batchIndex) {
            const RenderBatch& batch = batchSet.batches[batchIndex];
            const RenderItem& representative = items[batch.firstItem];
            const MaterialGpuResources* const materialResources =
                ResolveMaterialGpuResources(representative.materialHandle);
            if (materialResources == nullptr) {
                continue;
            }
            const MeshGpuResources& meshResources = ResolveMeshGpuResources(representative);
            if (!IsValidMeshGpuResources(meshResources)) {
                continue;
            }
            const Asset::MaterialAsset* const material = representative.materialHandle.TryGet();
            // Fade/overlay only: the material's own blend state is already baked into the program
            // MeshColorProgram returns, so folding it in here would swap an additive material for
            // the straight-alpha fade variant at full opacity.
            const bool blendedVariant = representative.opacity < 1.0F || representative.overlay;
            Shader::ShaderProgram* const program = MeshColorProgram(*materialResources, blendedVariant);
            if (material == nullptr || program == nullptr) {
                continue; // Still compiling or invalid: never bind a stale raw material pipeline.
            }

            if (!instancingUsable || !materialResources->supportsInstancing) {
                // Correct, just not batched. Every item in the run still gets its own uModel.
                drawCalls += RecordItemRangeUnbatched(items, batch.firstItem, batch.itemCount,
                                                         frameUniforms, commandBuffer,
                                                         outTrianglesRecorded);
                continue;
            }

            const BufferHandle baseBuffer =
                AcquireInstanceBaseBuffer(static_cast<std::int32_t>(batch.firstItem));
            if (baseBuffer == kInvalidBufferHandle) {
                drawCalls += RecordItemRangeUnbatched(items, batch.firstItem, batch.itemCount,
                                                         frameUniforms, commandBuffer,
                                                         outTrianglesRecorded);
                continue;
            }

            ApplyFrameAndMaterialUniforms(*program, *material, frameUniforms, blendedVariant);
            ApplyGraphParameters(*program, *materialResources);
            program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(representative.renderLayers));
            program->SetFloat("uSurfaceOpacity", representative.opacity);
            program->ApplyTo(commandBuffer);
            BindMaterialTextures(*materialResources, frameUniforms, commandBuffer);
            commandBuffer.BindStorageBuffer(passBuffers->transformBuffer, kInstanceTransformSlot);
            commandBuffer.BindStorageBuffer(passBuffers->normalTransformBuffer, kInstanceNormalTransformSlot);
            commandBuffer.BindStorageBuffer(baseBuffer, kInstanceBaseSlot);
            commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
            commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
            const std::uint32_t indexCount = ResolveItemIndexCount(representative, meshResources);
            FrustumCullIndirect* const cullIndirect =
                batchIndex < preparedIndirectCulls.size() ? preparedIndirectCulls[batchIndex] : nullptr;
            if (cullIndirect != nullptr) {
                commandBuffer.BindStorageBuffer(cullIndirect->GetVisibleIndexBuffer(),
                                                   kInstanceVisibleIndexSlot);
                commandBuffer.DrawIndexedIndirect(cullIndirect->GetDrawCommandBuffer(), 0U);
                ++drawCalls;
                instancedDrawCallsThisFrame += 1U;
                indirectInstancedDrawCallsThisFrame += 1U;
                instancedObjectsThisFrame += batch.itemCount;
                if (outTrianglesRecorded != nullptr) {
                    *outTrianglesRecorded += static_cast<std::size_t>(indexCount / 3U) * batch.itemCount;
                }
            } else {
                commandBuffer.DrawIndexed(indexCount,
                                             static_cast<std::uint32_t>(batch.itemCount),
                                             ResolveItemFirstIndex(representative));
                ++drawCalls;
                instancedDrawCallsThisFrame += 1U;
                instancedObjectsThisFrame += batch.itemCount;
                if (outTrianglesRecorded != nullptr) {
                    *outTrianglesRecorded += static_cast<std::size_t>(indexCount / 3U) * batch.itemCount;
                }
            }
        }
        return drawCalls;
    }

    [[nodiscard]] std::size_t RecordItems(const std::vector<RenderItem>& items,
                                              const FrameUniforms& frameUniforms,
                                              ICommandBuffer& commandBuffer) {
        return RecordItemRangeUnbatched(items, 0U, items.size(), frameUniforms, commandBuffer);
    }

    /// The original one-draw-per-object path, now expressed over a sub-range so the instanced path
    /// can delegate a single batch to it when that batch's material cannot be instanced. Behavior
    /// for the whole-bucket case is unchanged.
    [[nodiscard]] std::size_t RecordItemRangeUnbatched(const std::vector<RenderItem>& items,
                                                          const std::size_t firstItem,
                                                          const std::size_t itemCount,
                                                          const FrameUniforms& frameUniforms,
                                                          ICommandBuffer& commandBuffer,
                                                          std::size_t* const outTrianglesRecorded = nullptr) {
        std::size_t drawCalls = 0U;
        const Shader::ShaderProgram* lastProgram = nullptr;
        const Asset::MaterialAsset* lastMaterial = nullptr;
        const MaterialGpuResources* lastMaterialResources = nullptr;
        bool lastBlendedVariant = false;
        BufferHandle lastVertexBuffer = kInvalidBufferHandle;
        BufferHandle lastIndexBuffer = kInvalidBufferHandle;
        std::uint32_t lastRenderLayers = 0U;
        float lastOpacity = -1.0F;
        for (std::size_t itemIndex = firstItem; itemIndex < firstItem + itemCount; ++itemIndex) {
            const RenderItem& item = items[itemIndex];
            const MaterialGpuResources* const materialResources = ResolveMaterialGpuResources(item.materialHandle);
            if (materialResources == nullptr) {
                continue;
            }
            const MeshGpuResources& meshResources = ResolveMeshGpuResources(item);
            if (!IsValidMeshGpuResources(meshResources)) {
                continue;
            }
            const Asset::MaterialAsset* const material = item.materialHandle.TryGet();
            const bool blendedVariant = item.opacity < 1.0F || item.overlay;
            Shader::ShaderProgram* const program = MeshColorProgram(*materialResources, blendedVariant);
            if (material == nullptr || program == nullptr) {
                continue; // Still compiling or invalid: never bind a stale raw material pipeline.
            }

            const Math::Matrix3x3 normalMatrix = ComputeNormalMatrix(item.worldMatrix);
            const bool stateChanged = program != lastProgram || material != lastMaterial ||
                                      materialResources != lastMaterialResources ||
                                      blendedVariant != lastBlendedVariant;
            if (stateChanged) {
                program->SetMatrix4x4("uModel", item.worldMatrix);
                // Normal matrix = transpose(inverse(model)); see ComputeNormalMatrix, which the
                // instanced path shares so the two cannot disagree about how a normal is transformed.
                program->SetMatrix3x3("uNormalMatrix", normalMatrix);
                ApplyFrameAndMaterialUniforms(*program, *material, frameUniforms, blendedVariant);
            ApplyGraphParameters(*program, *materialResources);
                program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                program->SetFloat("uSurfaceOpacity", item.opacity);
                program->ApplyTo(commandBuffer);
                BindMaterialTextures(*materialResources, frameUniforms, commandBuffer);
                lastProgram = program;
                lastMaterial = material;
                lastMaterialResources = materialResources;
                lastBlendedVariant = blendedVariant;
                lastRenderLayers = item.renderLayers;
                lastOpacity = item.opacity;
            } else if (commandBuffer.RetainsUniformStatePerPipeline()) {
                program->SetMatrix4x4("uModel", item.worldMatrix);
                program->SetMatrix3x3("uNormalMatrix", normalMatrix);
                if (item.renderLayers != lastRenderLayers) {
                    program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                    lastRenderLayers = item.renderLayers;
                }
                if (item.opacity != lastOpacity) {
                    program->SetFloat("uSurfaceOpacity", item.opacity);
                    lastOpacity = item.opacity;
                }
                program->ApplyTo(commandBuffer);
            } else {
                commandBuffer.SetUniformMatrix4x4("uModel", item.worldMatrix);
                commandBuffer.SetUniformMatrix4x4("uNormalMatrix", Math::ToMatrix4x4(normalMatrix));
                if (item.renderLayers != lastRenderLayers) {
                    commandBuffer.SetUniformInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                    lastRenderLayers = item.renderLayers;
                }
                if (item.opacity != lastOpacity) {
                    commandBuffer.SetUniformFloat("uSurfaceOpacity", item.opacity);
                    lastOpacity = item.opacity;
                }
            }
            if (meshResources.vertexBuffer != lastVertexBuffer) {
                commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                lastVertexBuffer = meshResources.vertexBuffer;
            }
            if (meshResources.indexBuffer != lastIndexBuffer) {
                commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                lastIndexBuffer = meshResources.indexBuffer;
            }
            const std::uint32_t indexCount = ResolveItemIndexCount(item, meshResources);
            commandBuffer.DrawIndexed(indexCount, 1U, ResolveItemFirstIndex(item));
            ++drawCalls;
            if (outTrianglesRecorded != nullptr) {
                *outTrianglesRecorded += indexCount / 3U;
            }
        }
        return drawCalls;
    }

    /// Uploads one decal command's window of the plan into that decal's own buffers, creating them
    /// the first time it paints and re-uploading afterwards. Returns nullptr when the device refuses
    /// the upload, in which case the decal is skipped rather than drawn from stale geometry.
    [[nodiscard]] const DecalGpu* UploadDecalGeometry(const DecalDrawCommand& command,
                                                            const std::span<const Asset::MeshVertex> vertices,
                                                            const std::span<const std::uint32_t> indices) {
        const std::uint64_t key = (static_cast<std::uint64_t>(command.decal.generation) << 32U) |
                                  static_cast<std::uint64_t>(command.decal.index);
        DecalGpu& entry = decalBuffers[key];
        const std::span<const std::byte> vertexBytes = std::as_bytes(vertices);
        const std::span<const std::byte> indexBytes = std::as_bytes(indices);

        if (entry.vertexBuffer == kInvalidBufferHandle || entry.vertexBytes != vertexBytes.size()) {
            DestroyBufferIfValid(renderDevice, entry.vertexBuffer);
            entry.vertexBuffer = renderDevice.CreateBuffer(
                BufferDesc{vertexBytes.size(), BufferUsage::Vertex, BufferMemory::Auto,
                           BufferUpdateFrequency::Dynamic}, vertexBytes);
            entry.vertexBytes = vertexBytes.size();
        } else if (!renderDevice.UpdateBuffer(entry.vertexBuffer, vertexBytes)) {
            return nullptr;
        }
        if (entry.indexBuffer == kInvalidBufferHandle || entry.indexBytes != indexBytes.size()) {
            DestroyBufferIfValid(renderDevice, entry.indexBuffer);
            entry.indexBuffer = renderDevice.CreateBuffer(
                BufferDesc{indexBytes.size(), BufferUsage::Index, BufferMemory::Auto,
                           BufferUpdateFrequency::Dynamic}, indexBytes);
            entry.indexBytes = indexBytes.size();
        } else if (!renderDevice.UpdateBuffer(entry.indexBuffer, indexBytes)) {
            return nullptr;
        }
        if (entry.vertexBuffer == kInvalidBufferHandle || entry.indexBuffer == kInvalidBufferHandle) {
            return nullptr;
        }
        entry.frame = decalFrame;
        return &entry;
    }

    /// Records this frame's decal patches, one draw per decal, in the plan's own (back-to-front)
    /// order so overlapping decals blend in the order the artist sees them. Returns the number of
    /// draw calls recorded.
    ///
    /// The pass runs inside the main color pass, after the meshes it paints over and before the
    /// effects that sit on top of them: a decal is blended into the shaded surface it landed on, so
    /// it has to be recorded once that surface exists.
    [[nodiscard]] std::size_t RecordDecalItems(const DecalDrawPlan& plan,
                                                  const FrameUniforms& frameUniforms,
                                                  ICommandBuffer& commandBuffer) {
        if (!decalProgram->IsValid() || plan.commands.empty()) {
            return 0U;
        }
        // Frame constants once: the per-decal values below overwrite only their own names, and
        // ApplyTo() flushes the whole pending set on every draw.
        decalProgram->SetMatrix4x4("uViewProjection", frameUniforms.viewProjection);
        decalProgram->SetVector3("uViewPosition", frameUniforms.viewPosition);

        std::size_t drawCalls = 0U;
        for (const DecalDrawCommand& command : plan.commands) {
            const std::span<const Asset::MeshVertex> vertices(plan.vertices.data() + command.firstVertex,
                                                                 command.vertexCount);
            const std::span<const std::uint32_t> indices(plan.indices.data() + command.firstIndex,
                                                         command.indexCount);
            const DecalGpu* const geometry = UploadDecalGeometry(command, vertices, indices);
            if (geometry == nullptr) {
                continue;
            }

            // The material's texture, resolved exactly as the mesh path resolves one: a GUID that
            // is unset, still loading or failed gets the 1x1 white fallback, which leaves the flat
            // colour and the full alpha intact rather than dropping the decal for the frame.
            const TextureHandle albedoTexture =
                ResolveTextureGpuHandle(command.albedoTextureGuid, fallbackWhiteTexture)
                    .value_or(fallbackWhiteTexture);
            decalProgram->SetInt("uAlbedoTexture", static_cast<std::int32_t>(kAlbedoTextureSlot));
            decalProgram->SetMatrix4x4("uWorldToUnit", command.worldToUnit);
            decalProgram->SetVector3("uProjectionDirection", command.projectionDirection);
            decalProgram->SetVector3("uBaseColor", command.baseColor);
            decalProgram->SetVector3("uEmissionColor", command.emissionColor);
            decalProgram->SetFloat("uAlphaScale", command.alphaScale);
            decalProgram->SetFloat("uNormalFade", command.normalFade);
            decalProgram->SetFloat("uUpperFade", command.upperFade);
            decalProgram->SetFloat("uLowerFade", command.lowerFade);
            decalProgram->SetFloat("uDistanceFadeEnabled", command.distanceFadeEnabled ? 1.0F : 0.0F);
            decalProgram->SetFloat("uDistanceFadeBegin", command.distanceFadeBegin);
            decalProgram->SetFloat("uDistanceFadeLength", command.distanceFadeLength);
            decalProgram->ApplyTo(commandBuffer);
            commandBuffer.BindTexture(albedoTexture, kAlbedoTextureSlot);
            if (clampLinearSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(clampLinearSampler, kAlbedoTextureSlot);
            }
            commandBuffer.BindVertexBuffer(geometry->vertexBuffer);
            commandBuffer.BindIndexBuffer(geometry->indexBuffer);
            commandBuffer.DrawIndexed(command.indexCount);
            ++drawCalls;
        }
        return drawCalls;
    }

    [[nodiscard]] std::size_t RecordParticleItems(const ParticleDrawRecording& recording,
                                                       const FrameUniforms& frameUniforms,
                                                       ICommandBuffer& commandBuffer) {
        if (!particleProgram->IsValid() || recording.commands.empty() ||
            particleVertexBuffer == kInvalidBufferHandle) {
            return 0U;
        }

        const std::size_t commandCount =
            std::min(recording.commands.size(), activeMaxParticleGpuDrawCommands);
        particleVertexStaging.clear();
        particleVertexStaging.reserve(commandCount * kParticleVerticesPerCommand);
        const auto appendVertex = [this](const ParticleDrawCommand& command, float xOffset, float yOffset) {
            const float alpha = std::clamp(command.remainingLifetimeSeconds, 0.15F, 1.0F);
            particleVertexStaging.push_back(ParticleVertex{
                Math::Vector3{command.position.x + xOffset, command.position.y + yOffset, command.position.z},
                1.0F, 0.45F, 0.08F, alpha});
        };
        for (std::size_t commandIndex = 0U; commandIndex < commandCount; ++commandIndex) {
            const ParticleDrawCommand& command = recording.commands[commandIndex];
            appendVertex(command, -kParticleHalfExtent, -kParticleHalfExtent);
            appendVertex(command, kParticleHalfExtent, -kParticleHalfExtent);
            appendVertex(command, kParticleHalfExtent, kParticleHalfExtent);
            appendVertex(command, -kParticleHalfExtent, -kParticleHalfExtent);
            appendVertex(command, kParticleHalfExtent, kParticleHalfExtent);
            appendVertex(command, -kParticleHalfExtent, kParticleHalfExtent);
        }

        if (!renderDevice.UpdateBuffer(particleVertexBuffer, std::as_bytes(std::span(particleVertexStaging)))) {
            return 0U;
        }
        particleProgram->SetMatrix4x4("uViewProjection", frameUniforms.viewProjection);
        particleProgram->ApplyTo(commandBuffer);
        commandBuffer.BindVertexBuffer(particleVertexBuffer);
        commandBuffer.Draw(static_cast<std::uint32_t>(particleVertexStaging.size()));
        return commandCount;
    }

    /// Foundation WP3: stable probe identity for an opaque mesh item - FNV-1a over the mesh GUID
    /// and the world-matrix bits. The same object in the same place maps to the same probe frame
    /// after frame; a moved one starts fresh and is therefore drawn, never skipped on old data.
    [[nodiscard]] static std::uint64_t OcclusionProbeKey(const RenderItem& item) noexcept {
        std::uint64_t hash = 1469598103934665603ULL;
        const auto mix = [&hash](const std::uint64_t value) noexcept {
            for (std::uint32_t byteIndex = 0U; byteIndex < 8U; ++byteIndex) {
                hash ^= (value >> (byteIndex * 8U)) & 0xFFULL;
                hash *= 1099511628211ULL;
            }
        };
        mix(item.meshHandle.GetGuid().value);
        for (const auto& row : item.worldMatrix.m) {
            for (const float element : row) {
                std::uint32_t bits = 0U;
                std::memcpy(&bits, &element, sizeof(bits));
                mix(bits);
            }
        }
        return hash;
    }

    /// The unit cube spans [-0.5, 0.5]; scaled by the world box's size and inflated a little, so a
    /// face lying exactly on a flat mesh (a floor plane has a zero-thickness box) still sits in
    /// front of it under LessOrEqual instead of tying with it at the edge of depth precision.
    [[nodiscard]] static Math::Matrix4x4 OcclusionProxyMatrix(const Math::Aabb& worldBounds) noexcept {
        const Math::Vector3 size = worldBounds.max - worldBounds.min;
        const float inflate = std::max(0.01F, 0.02F * std::max(size.x, std::max(size.y, size.z)));
        const Math::Vector3 scale{size.x + inflate, size.y + inflate, size.z + inflate};
        return Math::Matrix4x4::ComposeTrs(worldBounds.GetCenter(), Math::Quaternion{}, scale);
    }

    void DestroyOcclusionProbeQueries(OcclusionProbe& probe) {
        for (QueryHandle& query : probe.queries) {
            if (query != kInvalidQueryHandle) {
                static_cast<void>(renderDevice.DestroyQuery(query));
                query = kInvalidQueryHandle;
            }
        }
        probe.issued = {{false, false}};
    }

    void DestroyOcclusionProbes() {
        for (auto& [key, probe] : occlusionProbes) {
            static_cast<void>(key);
            DestroyOcclusionProbeQueries(probe);
        }
        occlusionProbes.clear();
        occlusionProxyDraws.clear();
    }

    /// Foundation WP3: applies last frame's completed brackets to this frame's opaque items and
    /// plans this frame's proxy draws from the same walk. Conservative by construction - see
    /// CullingSettings::gpuOcclusionCullingEnabled for the exact skip rule. Never called for
    /// a reflection-probe capture; that view keeps its own full item list.
    void ApplyOcclusionVerdicts(RenderQueue& queue, const Math::Matrix4x4& viewProjection,
                                   const bool enabled) {
        occlusionProxyDraws.clear();
        lastFrameDiagnostics.occludedItemsSkipped = 0U;
        const bool supported =
            renderDevice.GetCapabilities().occlusionQueries != RenderFeatureSupport::Unsupported;
        lastFrameDiagnostics.occlusionQueriesSupported = supported;
        if (!enabled || !supported || occlusionQueryCreationFailed || occlusionProxyProgram == nullptr ||
            !occlusionProxyProgram->IsValid()) {
            if (!occlusionProbes.empty()) {
                DestroyOcclusionProbes();
            }
            return;
        }
        ++occlusionFrame;
        const std::uint32_t writeSlot = static_cast<std::uint32_t>(occlusionFrame & 1U);
        const std::uint32_t readSlot = writeSlot ^ 1U;
        auto& kept = occlusionKeptItems;
        kept.clear();
        kept.reserve(queue.opaqueItems.size());
        std::size_t skipped = 0U;
        for (const RenderItem& item : queue.opaqueItems) {
            const Asset::MeshAsset* const mesh = item.meshHandle.TryGet();
            if (occlusionQueryCreationFailed || mesh == nullptr || !IsOrderedFiniteAabb(mesh->localBounds)) {
                kept.push_back(item);
                continue;
            }
            const Math::Aabb worldBounds = mesh->localBounds.Transform(item.worldMatrix);
            if (!IsOrderedFiniteAabb(worldBounds)) {
                kept.push_back(item);
                continue;
            }
            const std::uint64_t key = OcclusionProbeKey(item);
            auto probeIt = occlusionProbes.find(key);
            if (probeIt == occlusionProbes.end()) {
                OcclusionProbe probe;
                bool created = true;
                for (QueryHandle& query : probe.queries) {
                    const RenderOperationResult result =
                        renderDevice.CreateQuery(RenderQueryKind::AnySamplesPassed, query);
                    if (result != RenderOperationResult::Success && result != RenderOperationResult::Recorded) {
                        created = false;
                        break;
                    }
                }
                if (!created) {
                    DestroyOcclusionProbeQueries(probe);
                    occlusionQueryCreationFailed = true;
                    AE_WARNING("Renderer3D: the device refused an occlusion query; GPU occlusion culling is "
                                "off for the rest of this renderer's life");
                    kept.push_back(item);
                    continue;
                }
                probeIt = occlusionProbes.emplace(key, probe).first;
            }
            OcclusionProbe& probe = probeIt->second;
            probe.lastSeenFrame = occlusionFrame;
            bool occluded = false;
            if (probe.issued[readSlot]) {
                RenderQueryResult result{};
                const RenderOperationResult status =
                    renderDevice.GetQueryResult(probe.queries[readSlot], result, false);
                occluded = status == RenderOperationResult::Success && result.value == 0U &&
                           probe.viewProjections[readSlot] == viewProjection;
            }
            occlusionProxyDraws.push_back(OcclusionProxyDraw{key, OcclusionProxyMatrix(worldBounds), writeSlot});
            if (occluded) {
                ++skipped;
            } else {
                kept.push_back(item);
            }
        }
        if (occlusionQueryCreationFailed) {
            DestroyOcclusionProbes();
            kept = queue.opaqueItems;
            skipped = 0U;
        }
        queue.opaqueItems.swap(kept);
        kept.clear();
        // Probes nobody referenced for two frames belong to objects that moved, left the view or
        // were destroyed; their queries go back to the device.
        for (auto it = occlusionProbes.begin(); it != occlusionProbes.end();) {
            if (it->second.lastSeenFrame + 2U < occlusionFrame) {
                DestroyOcclusionProbeQueries(it->second);
                it = occlusionProbes.erase(it);
            } else {
                ++it;
            }
        }
        lastFrameDiagnostics.occludedItemsSkipped = skipped;
    }

    /// Foundation WP3: records this frame's proxy brackets at the end of the main colour pass, after
    /// every opaque writer. Each proxy is one depth-tested, colour-less cube under a
    /// BeginQuery/EndQuery pair; a backend that refuses the bracket leaves the probe
    /// unissued, which reads as "draw it" next frame.
    [[nodiscard]] std::size_t RecordOcclusionProxies(const FrameUniforms& frameUniforms,
                                                        ICommandBuffer& commandBuffer) {
        if (occlusionProxyDraws.empty() || occlusionProxyProgram == nullptr || !occlusionProxyProgram->IsValid()) {
            return 0U;
        }
        const MeshGpuResources& cube = ResolvePrimitiveMeshGpuResources(Scene::PrimitiveMeshKind::Cube);
        if (!IsValidMeshGpuResources(cube)) {
            return 0U;
        }
        std::size_t issued = 0U;
        for (const OcclusionProxyDraw& draw : occlusionProxyDraws) {
            const auto probeIt = occlusionProbes.find(draw.key);
            if (probeIt == occlusionProbes.end()) {
                continue;
            }
            OcclusionProbe& probe = probeIt->second;
            const QueryHandle query = probe.queries[draw.slot];
            occlusionProxyProgram->SetMatrix4x4("uModel", draw.worldMatrix);
            occlusionProxyProgram->SetMatrix4x4("uViewProjection", frameUniforms.viewProjection);
            occlusionProxyProgram->ApplyTo(commandBuffer);
            commandBuffer.BindVertexBuffer(cube.vertexBuffer);
            commandBuffer.BindIndexBuffer(cube.indexBuffer);
            const RenderOperationResult begun = commandBuffer.BeginQuery(query);
            if (begun != RenderOperationResult::Recorded && begun != RenderOperationResult::Success) {
                probe.issued[draw.slot] = false;
                continue;
            }
            commandBuffer.DrawIndexed(cube.indexCount);
            const RenderOperationResult ended = commandBuffer.EndQuery(query);
            probe.issued[draw.slot] =
                ended == RenderOperationResult::Recorded || ended == RenderOperationResult::Success;
            probe.viewProjections[draw.slot] = frameUniforms.viewProjection;
            if (probe.issued[draw.slot]) {
                ++issued;
            }
        }
        return issued;
    }

    /// Draws one frame's primitive list through the lit material path: the same program selection,
    /// the same frame + material uniforms and the same texture bindings an imported mesh uses, over
    /// the primitive's own geometry. A primitive with no material - and every unmaterialed imported
    /// mesh, which shares this list - draws through the built-in default lit material, so "no
    /// material" is the PBR path with neutral inputs rather than a second, simpler shading model.
    /// Groups adjacent primitive items a single instanced draw can carry: same geometry, same
    /// material, and the same per-item uniforms the non-instanced path would set. Order is
    /// preserved exactly, matching BuildRenderBatches, so the front-to-back order the primitive
    /// bucket was sorted into survives.
    void BuildPrimitiveBatches(const std::vector<PrimitiveRenderItem>& items) {
        primitiveBatches.Clear();
        primitiveBatches.instanceMatrices.reserve(items.size());
        for (const PrimitiveRenderItem& item : items) {
            primitiveBatches.instanceMatrices.push_back(item.worldMatrix);
        }
        const auto sameRun = [](const PrimitiveRenderItem& lhs, const PrimitiveRenderItem& rhs) {
            return lhs.kind == rhs.kind && lhs.materialGuid == rhs.materialGuid &&
                   lhs.meshGuid == rhs.meshGuid && lhs.mesh == rhs.mesh && lhs.skinned == rhs.skinned &&
                   lhs.renderLayers == rhs.renderLayers && lhs.opacity == rhs.opacity &&
                   lhs.firstIndex == rhs.firstIndex && lhs.indexCount == rhs.indexCount &&
                   lhs.baseColor.x == rhs.baseColor.x && lhs.baseColor.y == rhs.baseColor.y &&
                   lhs.baseColor.z == rhs.baseColor.z;
        };
        std::size_t runStart = 0U;
        for (std::size_t index = 1U; index <= items.size(); ++index) {
            if (index == items.size() || !sameRun(items[runStart], items[index])) {
                primitiveBatches.batches.push_back(RenderBatch{items[runStart].meshGuid,
                                                                items[runStart].materialGuid, runStart,
                                                                index - runStart});
                runStart = index;
            }
        }
    }

    [[nodiscard]] std::size_t RecordPrimitiveItems(const std::vector<PrimitiveRenderItem>& items,
                                                       const FrameUniforms& frameUniforms,
                                                       ICommandBuffer& commandBuffer,
                                                       std::size_t* const outTrianglesRecorded = nullptr) {
        std::size_t drawCalls = 0U;
        const Shader::ShaderProgram* lastProgram = nullptr;
        const Asset::MaterialAsset* lastMaterial = nullptr;
        const MaterialGpuResources* lastMaterialResources = nullptr;
        bool lastBlendedVariant = false;
        BufferHandle lastVertexBuffer = kInvalidBufferHandle;
        BufferHandle lastIndexBuffer = kInvalidBufferHandle;
        std::uint32_t lastRenderLayers = 0U;
        float lastOpacity = -1.0F;
        Math::Vector3 lastAlbedoColor{-1.0F, -1.0F, -1.0F};
        const auto recordRange = [&](const std::size_t firstItem, const std::size_t itemCount) {
            for (std::size_t rangeIndex = firstItem;
                 rangeIndex < firstItem + itemCount; ++rangeIndex) {
                const PrimitiveRenderItem& item = items[rangeIndex];
                const MeshGpuResources& meshResources =
                    item.skinned != nullptr ? *item.skinned
                    : item.mesh != nullptr  ? ResolveMeshGpuResources(item.meshGuid, item.mesh)
                                            : ResolvePrimitiveMeshGpuResources(item.kind);
                if (!IsValidMeshGpuResources(meshResources)) {
                    continue;
                }

                const bool usesDefaultMaterial = item.materialGuid == Asset::kInvalidAssetGuid;
                const Asset::MaterialAsset* material = &kDefaultLitMaterial;
                const MaterialGpuResources* materialResources = &defaultLitMaterialResources;
                if (!usesDefaultMaterial) {
                    // Start unresolved: a material still loading on a worker returns nullptr from
                    // TryGet, and leaving the default resources in place here used to let that
                    // nullptr reach ApplyFrameAndMaterialUniforms and crash the frame.
                    material = nullptr;
                    materialResources = nullptr;
                    const auto materialIt = primitiveMaterialHandles.find(item.materialGuid);
                    if (materialIt != primitiveMaterialHandles.end()) {
                        material = materialIt->second.TryGet();
                        if (material != nullptr) {
                            materialResources = ResolveMaterialGpuResources(materialIt->second);
                        }
                    }
                    if (material == nullptr || materialResources == nullptr) {
                        if (item.mesh != nullptr) {
                            material = &kDefaultLitMaterial;
                            materialResources = &defaultLitMaterialResources;
                        } else {
                            continue;
                        }
                    }
                }

                // Only an imported mesh (every skinned mesh is one) is held on screen by the fallbacks
                // below. A built-in primitive keeps the strict rule: it is drawn when its own program is
                // linked and not before.
                const bool isImportedMesh = item.mesh != nullptr;
                bool blendedVariant = item.opacity < 1.0F;
                Shader::ShaderProgram* program = MeshColorProgram(*materialResources, blendedVariant);
                // A program that finished compiling and did not link will never be usable: a built-in primitive
                // falls back too, or it would simply not be drawn (the strict rule is about a program still
                // compiling, not one that failed).
                const bool programFailed = materialResources->program != nullptr && materialResources->program->IsReady() &&
                                           !materialResources->program->IsValid();
                if (program == nullptr && (isImportedMesh || programFailed) && materialResources != &defaultLitMaterialResources) {
                    // The material's own program is not usable - still compiling on a worker, a texture
                    // binding / metallic-roughness / normal-map variant that did not link, or a program that
                    // failed. Dropping the draw here made an imported mesh show for a frame on the default
                    // material and then vanish the moment its material finished loading; draw it with the
                    // default lit program instead, so a mesh never disappears because its material resolved.
                    material = &kDefaultLitMaterial;
                    materialResources = &defaultLitMaterialResources;
                    program = MeshColorProgram(*materialResources, blendedVariant);
                }
                if (program == nullptr && (isImportedMesh || programFailed) && blendedVariant) {
                    // Even the default lit blended variant is not linked yet: an opaque draw of the mesh is
                    // better than none, and the blended one takes over as soon as it is ready.
                    blendedVariant = false;
                    program = MeshColorProgram(*materialResources, blendedVariant);
                }
                if (program == nullptr) {
                    continue; // Still compiling or invalid: never bind a stale pipeline.
                }

                const Math::Matrix3x3 normalMatrix = ComputeNormalMatrix(item.worldMatrix);
                const bool overrideAlbedo = usesDefaultMaterial || materialResources == &defaultLitMaterialResources;
                const Math::Vector3 effectiveAlbedo =
                    overrideAlbedo ? item.baseColor : Math::ToVector3(material->albedoColor);
                const bool stateChanged = program != lastProgram || material != lastMaterial ||
                                          materialResources != lastMaterialResources ||
                                          blendedVariant != lastBlendedVariant;
                if (stateChanged) {
                    program->SetMatrix4x4("uModel", item.worldMatrix);
                    // Normal matrix = transpose(inverse(model)); see ComputeNormalMatrix, shared with
                    // the lit mesh path so the two cannot disagree under non-uniform scale.
                    program->SetMatrix3x3("uNormalMatrix", normalMatrix);
                    ApplyFrameAndMaterialUniforms(*program, *material, frameUniforms, blendedVariant);
            ApplyGraphParameters(*program, *materialResources);
                    // Base Color is the DEFAULT material's albedo, so it only replaces that material's own
                    // (white) albedo. An assigned material owns the surface outright - tinting it here would
                    // mean a primitive could never show the material an author picked.
                    if (overrideAlbedo) {
                        program->SetVector3("uAlbedoColor", item.baseColor);
                    }
                    program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                    program->SetFloat("uSurfaceOpacity", item.opacity);
                    program->ApplyTo(commandBuffer);
                    BindMaterialTextures(*materialResources, frameUniforms, commandBuffer);
                    lastProgram = program;
                    lastMaterial = material;
                    lastMaterialResources = materialResources;
                    lastBlendedVariant = blendedVariant;
                    lastRenderLayers = item.renderLayers;
                    lastOpacity = item.opacity;
                    lastAlbedoColor = effectiveAlbedo;
                } else if (commandBuffer.RetainsUniformStatePerPipeline()) {
                    program->SetMatrix4x4("uModel", item.worldMatrix);
                    program->SetMatrix3x3("uNormalMatrix", normalMatrix);
                    if (overrideAlbedo && (effectiveAlbedo.x != lastAlbedoColor.x ||
                                           effectiveAlbedo.y != lastAlbedoColor.y ||
                                           effectiveAlbedo.z != lastAlbedoColor.z)) {
                        program->SetVector3("uAlbedoColor", effectiveAlbedo);
                        lastAlbedoColor = effectiveAlbedo;
                    }
                    if (item.renderLayers != lastRenderLayers) {
                        program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                        lastRenderLayers = item.renderLayers;
                    }
                    if (item.opacity != lastOpacity) {
                        program->SetFloat("uSurfaceOpacity", item.opacity);
                        lastOpacity = item.opacity;
                    }
                    program->ApplyTo(commandBuffer);
                } else {
                    commandBuffer.SetUniformMatrix4x4("uModel", item.worldMatrix);
                    commandBuffer.SetUniformMatrix4x4("uNormalMatrix", Math::ToMatrix4x4(normalMatrix));
                    if (overrideAlbedo && (effectiveAlbedo.x != lastAlbedoColor.x ||
                                           effectiveAlbedo.y != lastAlbedoColor.y ||
                                           effectiveAlbedo.z != lastAlbedoColor.z)) {
                        commandBuffer.SetUniformVector3("uAlbedoColor", effectiveAlbedo);
                        lastAlbedoColor = effectiveAlbedo;
                    }
                    if (item.renderLayers != lastRenderLayers) {
                        commandBuffer.SetUniformInt("uMeshRenderLayers", static_cast<std::int32_t>(item.renderLayers));
                        lastRenderLayers = item.renderLayers;
                    }
                    if (item.opacity != lastOpacity) {
                        commandBuffer.SetUniformFloat("uSurfaceOpacity", item.opacity);
                        lastOpacity = item.opacity;
                    }
                }
                if (meshResources.vertexBuffer != lastVertexBuffer) {
                    commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                    lastVertexBuffer = meshResources.vertexBuffer;
                }
                if (meshResources.indexBuffer != lastIndexBuffer) {
                    commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                    lastIndexBuffer = meshResources.indexBuffer;
                }
                const std::uint32_t count = item.indexCount == 0U ? meshResources.indexCount : item.indexCount;
                const std::uint32_t first = item.indexCount == 0U ? 0U : item.firstIndex;
                commandBuffer.DrawIndexed(count, 1U, first);
                ++drawCalls;
                if (outTrianglesRecorded != nullptr) {
                    *outTrianglesRecorded += count / 3U;
                }
            }
        };

        BuildPrimitiveBatches(items);
        bool anyBatchableInstanced = false;
        for (const RenderBatch& batch : primitiveBatches.batches) {
            if (batch.itemCount < 2U) {
                continue;
            }
            const PrimitiveRenderItem& rep = items[batch.firstItem];
            if (rep.materialGuid == Asset::kInvalidAssetGuid) {
                if (defaultLitMaterialResources.supportsInstancing) {
                    anyBatchableInstanced = true;
                    break;
                }
            } else {
                const auto matIt = primitiveMaterialHandles.find(rep.materialGuid);
                if (matIt != primitiveMaterialHandles.end() && matIt->second.TryGet() != nullptr) {
                    const MaterialGpuResources* const matRes = ResolveMaterialGpuResources(matIt->second);
                    if (matRes != nullptr && matRes->supportsInstancing) {
                        anyBatchableInstanced = true;
                        break;
                    }
                }
            }
        }
        InstancePassBuffers* const passBuffers =
            (anyBatchableInstanced && primitiveBatches.instanceMatrices.size() <= activeMaxInstancesPerFrame)
                ? AcquireInstancePassBuffers(primitiveBatches.instanceMatrices.size(), true)
                : nullptr;
        const bool instancingUsable =
            passBuffers != nullptr &&
            UploadInstanceTransforms(*passBuffers, primitiveBatches.instanceMatrices);
        for (const RenderBatch& batch : primitiveBatches.batches) {
            if (batch.itemCount < 2U || !instancingUsable) {
                recordRange(batch.firstItem, batch.itemCount);
                continue;
            }
            const PrimitiveRenderItem& representative = items[batch.firstItem];
            const MeshGpuResources& meshResources =
                representative.skinned != nullptr ? *representative.skinned
                : representative.mesh != nullptr
                    ? ResolveMeshGpuResources(representative.meshGuid, representative.mesh)
                    : ResolvePrimitiveMeshGpuResources(representative.kind);
            if (!IsValidMeshGpuResources(meshResources)) {
                recordRange(batch.firstItem, batch.itemCount);
                continue;
            }
            const bool usesDefaultMaterial = representative.materialGuid == Asset::kInvalidAssetGuid;
            const Asset::MaterialAsset* material = &kDefaultLitMaterial;
            const MaterialGpuResources* materialResources = &defaultLitMaterialResources;
            if (!usesDefaultMaterial) {
                material = nullptr;
                materialResources = nullptr;
                const auto materialIt = primitiveMaterialHandles.find(representative.materialGuid);
                if (materialIt != primitiveMaterialHandles.end()) {
                    material = materialIt->second.TryGet();
                    if (material != nullptr) {
                        materialResources = ResolveMaterialGpuResources(materialIt->second);
                    }
                }
            }
            const bool blendedVariant = representative.opacity < 1.0F;
            Shader::ShaderProgram* program =
                material != nullptr && materialResources != nullptr
                    ? MeshColorProgram(*materialResources, blendedVariant)
                    : nullptr;
            if (program == nullptr || !materialResources->supportsInstancing) {
                recordRange(batch.firstItem, batch.itemCount);
                continue;
            }
            const BufferHandle baseBuffer =
                AcquireInstanceBaseBuffer(static_cast<std::int32_t>(batch.firstItem));
            if (baseBuffer == kInvalidBufferHandle) {
                recordRange(batch.firstItem, batch.itemCount);
                continue;
            }
            const bool overrideAlbedo =
                usesDefaultMaterial || materialResources == &defaultLitMaterialResources;
            ApplyFrameAndMaterialUniforms(*program, *material, frameUniforms, blendedVariant);
            ApplyGraphParameters(*program, *materialResources);
            if (overrideAlbedo) {
                program->SetVector3("uAlbedoColor", representative.baseColor);
            }
            program->SetInt("uMeshRenderLayers", static_cast<std::int32_t>(representative.renderLayers));
            program->SetFloat("uSurfaceOpacity", representative.opacity);
            program->ApplyTo(commandBuffer);
            BindMaterialTextures(*materialResources, frameUniforms, commandBuffer);
            commandBuffer.BindStorageBuffer(passBuffers->transformBuffer, kInstanceTransformSlot);
            commandBuffer.BindStorageBuffer(passBuffers->normalTransformBuffer, kInstanceNormalTransformSlot);
            commandBuffer.BindStorageBuffer(baseBuffer, kInstanceBaseSlot);
            commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
            commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
            const std::uint32_t count =
                representative.indexCount == 0U ? meshResources.indexCount : representative.indexCount;
            const std::uint32_t first =
                representative.indexCount == 0U ? 0U : representative.firstIndex;
            commandBuffer.DrawIndexed(count, static_cast<std::uint32_t>(batch.itemCount), first);
            ++drawCalls;
            if (outTrianglesRecorded != nullptr) {
                *outTrianglesRecorded += static_cast<std::size_t>(count / 3U) * batch.itemCount;
            }
            // The per-item path caches what it last bound; an instanced draw replaced that state
            // behind its back, so the next range re-applies everything.
            lastProgram = nullptr;
            lastMaterial = nullptr;
            lastMaterialResources = nullptr;
            lastBlendedVariant = false;
            lastVertexBuffer = kInvalidBufferHandle;
            lastIndexBuffer = kInvalidBufferHandle;
            lastRenderLayers = 0U;
            lastOpacity = -1.0F;
            lastAlbedoColor = Math::Vector3{-1.0F, -1.0F, -1.0F};
        }
        return drawCalls;
    }

    /// True when the active backend uses top-down clip coordinates (`ndc.y = -1` at row 0).
    [[nodiscard]] bool ClipSpaceYDown() const noexcept {
        return renderDevice.GetBackendName().find("Vulkan") != std::string_view::npos;
    }

    /// Acquires a per-call UI vertex buffer so multiple UI passes/chunks in the same frame do not
    /// overwrite earlier UpdateBuffer contents before deferred Vulkan replay.
    [[nodiscard]] BufferHandle AcquireUiVertexBuffer() {
        const std::size_t slotIndex = nextUiVertexBufferIndex++;
        if (slotIndex == 0U) {
            return uiVertexBuffer;
        }
        const std::size_t poolIndex = slotIndex - 1U;
        if (poolIndex >= uiVertexBuffers.size()) {
            uiVertexBuffers.resize(poolIndex + 1U, kInvalidBufferHandle);
        }
        if (uiVertexBuffers[poolIndex] == kInvalidBufferHandle) {
            uiVertexBuffers[poolIndex] = renderDevice.CreateBuffer(
                BufferDesc{sizeof(UIVertex) * kMaximumUIQuads * kUIVerticesPerQuad, BufferUsage::Vertex,
                           BufferMemory::Auto, BufferUpdateFrequency::Dynamic});
        }
        return uiVertexBuffers[poolIndex];
    }

    /// Records consecutive UI quads as texture-bound batches. Solid quads sample the white
    /// fallback, images use their resolved asset textures, and glyphs sample the font atlas. Only
    /// adjacent quads sharing a texture are combined, preserving the UIDrawBatch paint order
    /// even when differently-sorted canvases interleave text and images. A not-yet-ready image or
    /// unavailable font atlas is omitted for this frame and retried on the next one.
    [[nodiscard]] std::size_t RecordUIOverlayItems(const UI::UIDrawBatch& batch,
                                                       const Math::Matrix4x4& projection,
                                                       ICommandBuffer& commandBuffer) {
        if (!uiOverlayProgram->IsValid() || batch.quads.empty() || uiVertexBuffer == kInvalidBufferHandle) {
            return 0U;
        }
        const std::size_t maxVertices = kMaximumUIQuads * kUIVerticesPerQuad;
        const auto appendQuad = [this](const UI::UIQuad& quad) {
            const float x0 = quad.rect.position.x;
            const float y0 = quad.rect.position.y;
            const float x1 = quad.rect.position.x + quad.rect.size.x;
            const float y1 = quad.rect.position.y + quad.rect.size.y;
            const auto makeVertex = [&quad](const float x, const float y, const float u, const float v) {
                return UIVertex{x, y, u, v, quad.color.x, quad.color.y, quad.color.z, quad.alpha};
            };
            uiVertexStaging.push_back(makeVertex(x0, y0, quad.u0, quad.v0));
            uiVertexStaging.push_back(makeVertex(x1, y0, quad.u1, quad.v0));
            uiVertexStaging.push_back(makeVertex(x1, y1, quad.u1, quad.v1));
            uiVertexStaging.push_back(makeVertex(x0, y0, quad.u0, quad.v0));
            uiVertexStaging.push_back(makeVertex(x1, y1, quad.u1, quad.v1));
            uiVertexStaging.push_back(makeVertex(x0, y1, quad.u0, quad.v1));
        };

        struct UIVertexRange final {
            TextureHandle texture = kInvalidTextureHandle;
            std::uint32_t firstVertex = 0U;
            std::uint32_t vertexCount = 0U;
        };
        std::vector<UIVertexRange> ranges;
        uiVertexStaging.clear();
        std::size_t drawCalls = 0U;

        const auto flushChunk = [this, &projection, &commandBuffer, &ranges, &drawCalls]() {
            if (uiVertexStaging.empty() || ranges.empty()) {
                uiVertexStaging.clear();
                ranges.clear();
                return;
            }
            const BufferHandle chunkBuffer = AcquireUiVertexBuffer();
            if (chunkBuffer == kInvalidBufferHandle ||
                !renderDevice.UpdateBuffer(chunkBuffer, std::as_bytes(std::span(uiVertexStaging)))) {
                uiVertexStaging.clear();
                ranges.clear();
                return;
            }
            uiOverlayProgram->SetMatrix4x4("uProjection", projection);
            uiOverlayProgram->SetInt("uSourceTexture", 0);
            uiOverlayProgram->ApplyTo(commandBuffer);
            if (clampLinearSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(clampLinearSampler, 0U);
            }
            commandBuffer.BindVertexBuffer(chunkBuffer);
            for (const UIVertexRange& range : ranges) {
                commandBuffer.BindTexture(range.texture, 0U);
                commandBuffer.DrawRange(range.vertexCount, 1U, range.firstVertex);
                ++drawCalls;
            }
            uiVertexStaging.clear();
            ranges.clear();
        };

        for (const UI::UIQuad& quad : batch.quads) {
            TextureHandle texture = kInvalidTextureHandle;
            switch (quad.kind) {
            case UI::UIDrawItemKind::SolidColor:
                texture = fallbackWhiteTexture;
                break;
            case UI::UIDrawItemKind::Image: {
                const std::optional<TextureHandle> resolved =
                    ResolveTextureGpuHandle(quad.imageAssetGuid, fallbackWhiteTexture);
                if (!resolved.has_value()) {
                    continue; // The async load remains live; the image appears once its texture is ready.
                }
                texture = *resolved;
                break;
            }
            case UI::UIDrawItemKind::Glyph:
                if (uiFontAtlasTexture == kInvalidTextureHandle) {
                    continue;
                }
                texture = uiFontAtlasTexture;
                break;
            case UI::UIDrawItemKind::View3D: {
                const auto capture = uiViewCaptures.find(quad.viewKey);
                if (capture == uiViewCaptures.end() || !capture->second.ready) {
                    continue; // drawn from the next frame, once its stage has been captured
                }
                texture = capture->second.color;
                break;
            }
            }
            if (uiVertexStaging.size() + kUIVerticesPerQuad > maxVertices) {
                flushChunk();
            }
            const auto firstVertex = static_cast<std::uint32_t>(uiVertexStaging.size());
            appendQuad(quad);
            if (!ranges.empty() && ranges.back().texture == texture &&
                ranges.back().firstVertex + ranges.back().vertexCount == firstVertex) {
                ranges.back().vertexCount += static_cast<std::uint32_t>(kUIVerticesPerQuad);
            } else {
                ranges.push_back(
                    UIVertexRange{texture, firstVertex, static_cast<std::uint32_t>(kUIVerticesPerQuad)});
            }
        }

        flushChunk();
        return drawCalls;
    }

};

} // namespace AE::Render
