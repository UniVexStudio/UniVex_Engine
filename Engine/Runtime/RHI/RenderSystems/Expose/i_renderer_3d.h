// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "application_window_settings.h"
#include "device_operations.h"
#include "matrix4x4.h"
#include "vector3.h"
#include "render_resource_descs.h"
#include "entity.h"
#include "i_entity_manager.h"
#include "world_environment_3d.h"
#include "particle_runtime.h"
#include "ui_runtime.h"
#include "vfx_draw_list.h"

namespace AE::Render {

/// Runtime resolution of a project's requested RendererProfile against real GPU capabilities.
struct RendererProfileResolution final {
    Platform::RendererProfile requested = Platform::DefaultRendererProfileForHost();
    Platform::RendererProfile effective = Platform::DefaultRendererProfileForHost();
    bool fallbackApplied = false;
    std::string_view fallbackReason;
};

/// Resolves `requested` against `capabilities`, stepping down Forward+ -> Mobile -> Compatibility
/// only when the active GPU/backend lacks required hardware features.
[[nodiscard]] constexpr RendererProfileResolution ResolveEffectiveRendererProfile(
    const Platform::RendererProfile requested,
    const RenderDeviceCapabilities& capabilities) noexcept {
    const bool supportsHdr16F =
        capabilities.halfFloatColorTargets != RenderFeatureSupport::Unsupported;
    const bool supportsSsbo =
        capabilities.storageBuffers != RenderFeatureSupport::Unsupported;
    if (requested == Platform::RendererProfile::ForwardPlus) {
        if (supportsSsbo && supportsHdr16F) {
            return {requested, Platform::RendererProfile::ForwardPlus, false, {}};
        }
        if (supportsHdr16F) {
            return {requested, Platform::RendererProfile::Mobile, true,
                    "GPU/backend lacks SSBO support; using Mobile"};
        }
        return {requested, Platform::RendererProfile::Compatibility, true,
                "GPU/backend lacks SSBO and HDR16F support; using Compatibility"};
    }
    if (requested == Platform::RendererProfile::Mobile) {
        if (supportsHdr16F) {
            return {requested, Platform::RendererProfile::Mobile, false, {}};
        }
        return {requested, Platform::RendererProfile::Compatibility, true,
                "GPU/backend lacks HDR16F support; using Compatibility"};
    }
    return {requested, Platform::RendererProfile::Compatibility, false, {}};
}

/// Post-process controls. The final tone-mapping pass supports bilinear or nearest-neighbour
/// spatial reconstruction and ACES or linear-clamp tone mapping; fast approximate AA is opt-in and
/// runs in that same shader. The final pass also supports edge-clamped unsharp masking. Bloom and
/// SSAO default to enabled; SSAO uses radius 0.5, intensity/power 1, and 12 kernel samples, matching
/// the renderer's existing behavior. Active WorldEnvironment components retain their enable/radius/
/// intensity overrides. SSAO quality is clamped to 0..2 (4/8/12 samples), power to [0.1, 4], and
/// the optional blur is applied during AO compositing. Fast-approximate-AA quality is clamped to
/// 0..2 (low/medium/high), selecting 3/5/7 edge-direction taps in addition to a fixed four-neighbour
/// contrast test; sharpening strength is clamped to [0, 1]. Dithering adds deterministic sub-LSB
/// screen-space noise before final output quantization.

struct PostProcessSettings final {
    bool bloomEnabled = true;
    bool ssaoEnabled = true;
    float ssaoRadius = 0.5F;
    float ssaoIntensity = 1.0F;
    float ssaoPower = 1.0F;
    /// 0 = Low (4 samples), 1 = Medium (8), 2 = High (12).
    std::uint32_t ssaoQuality = 2U;
    bool ssaoBlurEnabled = true;

    /// Screen-space contact shadows (see contact_shadows_ae.h). Off by default: the pass refines an
    /// existing shadow map with a depth-buffer march, so a project opts in once it has shadows worth
    /// refining, and the cost stays out of every frame that has not asked for it.
    bool contactShadowsEnabled = false;
    /// How far along the light direction the ray marches, in metres.
    float contactShadowLengthMeters = 0.2F;
    /// How far behind the ray a depth sample may sit and still count as touching geometry, in metres.
    float contactShadowThicknessMeters = 0.1F;
    /// Fraction of the light the pass may remove at full occlusion, 0..1.
    float contactShadowStrength = 0.8F;
    /// Ray samples per pixel; clamped to [1, 16] by SanitizeContactShadowSettings().
    std::uint32_t contactShadowStepCount = 8U;

    /// Screen-Space Reflections (SSR).
    bool ssrEnabled = false;
    std::uint32_t ssrMaxSteps = 32U;
    float ssrDepthTolerance = 0.2F;
    float ssrFadeIn = 0.1F;
    float ssrFadeOut = 0.8F;

    bool fastApproximateAAEnabled = false;
    std::uint32_t fastApproximateAAQuality = 1U;
    /// Temporal Anti-Aliasing (Halton jitter + YCoCg variance-clamped HDR history reprojection).
    bool temporalAAEnabled = false;
    float taaHistoryWeight = 0.90F;
    /// Weighted Blended Order-Independent Transparency (MRT accum + log-revealage composite).
    bool orderIndependentTransparencyEnabled = false;
    /// Forward+ 16x9x24 clustered lighting SSBO path (up to 256 dynamic lights on desktop GPUs).
    bool clusteredLightingEnabled = false;
    bool nearestUpscalingEnabled = false;
    bool acesToneMappingEnabled = true;
    /// 0 = Linear clamp, 1 = ACES filmic, 2 = Soft filmic (default). Setting
    /// `acesToneMappingEnabled = false` forces mode 0 for backwards compatibility.
    std::uint32_t toneMappingMethod = 2U;
    float sharpeningAmount = 0.0F;
    bool ditheringEnabled = true;
    bool froxelFogEnabled = true;
    bool computeSsrEnabled = true;
    bool gBufferEnabled = true;
};

/// Culling controls for the main colour view.
///
/// `frustumCullingEnabled` false is the spec's "debug freeze": the renderer stops rejecting
/// anything by frustum, so every placed mesh, primitive, surface instance and decal in the scene is
/// submitted for the frame regardless of where the camera looks. It is a debugging aid, not a
/// quality option - a frozen frame draws the whole scene.
///
/// Deliberately narrow in what it turns off. Visibility flags, world partitioning, visibility
/// regions, LodGroup3D draw distances, SurfaceInstance3D ranges, render layers and Occluder3D
/// occlusion are separate authoring/culling systems with their own controls and counters, and they
/// keep running: a debug freeze that also ignored an author's "hidden" flag would hide the very
/// mistake it exists to diagnose. Shadow cascades also keep culling against their own light frusta,
/// since freezing those multiplies shadow draw work without changing what the camera sees.
struct CullingSettings final {
    bool frustumCullingEnabled = true;
    /// Foundation WP3: GPU occlusion culling of the main colour view's opaque mesh items. When on,
    /// and the device reports occlusion queries (RenderDeviceCapabilities::occlusionQueries !=
    /// Unsupported), the main pass ends with one depth-tested, colour-less proxy box per opaque
    /// item under an ICommandBuffer query bracket. An item is skipped on a LATER frame only when
    /// its most recent bracket completed with zero samples, the camera's view-projection is
    /// unchanged since that bracket, and the item's world matrix is unchanged (its probe key is
    /// derived from both the mesh and the matrix). Anything else - a not-ready result, a moved
    /// camera, a moved object, a device without queries - draws the item. Default off: the stage
    /// costs a query bracket per item and only pays back in occlusion-heavy scenes.
    bool gpuOcclusionCullingEnabled = false;
};

/// Opt-in dark studio floor plane rendered inside the HDR scene pass (before VfxParticles,
/// SSAO, Bloom, and ToneMapping) for dedicated studio preview viewports.
struct StudioFloorSettings final {
    bool enabled = false;
    float heightY = 0.0F;
    float halfExtentMeters = 45.0F;
    float tileScale = 0.45F;
    float fadeStartRadiusMeters = 9.0F;
    float fadeEndRadiusMeters = 34.0F;
    Math::Vector3 pivotPosition{0.0F, 0.0F, 0.0F};
    Math::Vector3 baseTint{1.0F, 1.0F, 1.0F};
    float roughnessScale = 1.0F;
    float specularStrength = 0.58F;
};

/// A copied, frame-local account of observable Renderer3D work. Each field names evidence that
/// the renderer actually has: extraction and recorded-pass/draw counts are CPU-side facts;
/// `glDrawCallsIssued` means a draw call was dispatched through the immediate OpenGL backend, not
/// that the driver completed it or that a compositor displayed pixels. Presentation and pixel
/// verification belong to EngineCore and dedicated real-GL integration tests respectively.
/// Thread-safety: returned by value; RenderFrame() and this accessor remain main-thread only.
struct Renderer3DFrameDiagnostics final {
    std::uint32_t renderTargetWidth = 0U;
    std::uint32_t renderTargetHeight = 0U;
    std::size_t meshItemsExtracted = 0U;
    std::size_t invalidAssetReferences = 0U;
    std::size_t pendingAssetLoads = 0U;
    std::size_t failedAssetLoads = 0U;
    std::size_t textureFallbacks = 0U;
    std::size_t primitiveCandidates = 0U;

    /// Primitive placement cache outcomes for the frame. Reported for the same reason the mesh
    /// path reports its own: a cache with no visibility into its hit rate is a cache nobody can
    /// tell is broken - a subtle key bug that misses every frame costs a comparison on top of the
    /// original work and otherwise looks identical from the outside.
    std::size_t primitivePlacementCacheHits = 0U;
    std::size_t primitivePlacementCacheMisses = 0U;
    std::size_t primitiveItemsExtracted = 0U;
    /// Primitives skipped this frame because their assigned material was still loading
    /// (`pending`) or had failed to load (`failed`). Separate from the mesh queue's
    /// pendingAssetLoads/failedAssetLoads: those describe MeshRenderer's walk, and a scene can
    /// have a healthy mesh path and a broken primitive material at the same time.
    std::size_t primitiveMaterialPending = 0U;
    std::size_t primitiveMaterialFailed = 0U;
    /// Resolved materials whose cached program came from a compiled graph, and those that were
    /// assigned a graph but draw with the plain lit program instead (compileFailures being the
    /// subset the graph compiler rejected). A graph that "does nothing" is one of these numbers;
    /// without them the fallback is silent.
    std::size_t materialsUsingGraph = 0U;
    std::size_t materialGraphFallbacks = 0U;
    std::size_t materialGraphCompileFailures = 0U;
    /// This frame's projected decals: how many decals were considered, how many produced a draw,
    /// and what those draws cost in polygons. Counted here rather than left to the pass's own
    /// struct because a decal that paints nothing has several entirely different causes - it
    /// expired, its layers matched no receiver, its volume reached no surface, its material has not
    /// loaded - and a single "decals drawn" number cannot tell them apart.
    std::size_t decalsConsidered = 0U;
    std::size_t decalDrawsExtracted = 0U;
    std::size_t decalPatchesExtracted = 0U;
    std::size_t decalTrianglesExtracted = 0U;
    std::size_t decalsWithoutReceivers = 0U;
    /// Decal draw calls the main pass actually recorded, and the draws the plan refused. The two
    /// together answer the question the extraction counters above cannot: a decal whose geometry was
    /// extracted and whose draw never reached the GPU (its material was collected between the two,
    /// the frame's decal budget ran out, the volume had no invertible world-to-unit map) shows up
    /// here and nowhere else.
    std::size_t decalDrawCallsRecorded = 0U;
    std::size_t decalDrawsDropped = 0U;
    /// Skinned meshes posed by a skeleton and drawn from their own vertex buffer this frame.
    std::size_t skinnedMeshesDrawn = 0U;
    /// Meshes sent to the GPU this frame, and those left for a later frame by the upload budget
    /// (SetMeshUploadBudget): a scene that is still coming in shows here, mesh by mesh.
    std::size_t meshUploads = 0U;
    std::size_t meshUploadsDeferred = 0U;
    /// The first meshes sent this frame (unused slots stay invalid), so a host can say what it is drawing.
    std::array<Asset::AssetGuid, 4U> uploadedMeshes{};
    std::size_t meshDrawCallsRecorded = 0U;
    /// How many of `meshDrawCallsRecorded` were instanced draws, and how many objects those draws
    /// covered. Both name what instancing ACTUALLY did this frame, not what it was offered: a
    /// scene whose materials predate the instancing contract reports zero, which is the honest
    /// answer and the one that makes "is instancing on?" answerable from a diagnostic rather than
    /// from reading the material assets.
    std::size_t instancedDrawCallsRecorded = 0U;
    std::size_t instancedObjectsRecorded = 0U;
    /// Indirect instanced draws recorded this frame via GPU compute culling (FrustumCullIndirect)
    /// and ICommandBuffer::DrawIndexedIndirect.
    std::size_t indirectInstancedDrawCallsRecorded = 0U;
    /// Placement-cache outcome for this frame's extraction walk. Surfaced because a cache whose
    /// hit rate nobody can see is a cache nobody can tell is broken: a key bug that misses every
    /// frame costs an extra comparison on top of the original work and otherwise looks identical
    /// to a working one. In a static scene hits should be everything and misses zero.
    std::size_t placementCacheHits = 0U;
    std::size_t placementCacheMisses = 0U;
    /// Instanced draws recorded across ALL shadow cascades this frame. Separate from the main-pass
    /// counter because the shadow passes run once per cascade, so they - not the main pass - were
    /// where an uninstanced scene spent most of its draw calls.
    std::size_t shadowInstancedDrawCallsRecorded = 0U;

    /// Shadow batches built across ALL cascades this frame, and the items they covered.
    ///
    /// These two together answer "is the shadow pass actually batching?", which nothing else can:
    /// a batch is one draw call, so `shadowBatchesRecorded` well below `shadowBatchedItems` means
    /// the batcher is merging, and the two being equal means every item became its own draw.
    /// Worth watching because the merging depends entirely on the ORDER the cascade queue is
    /// handed - BuildShadowBatches merges only adjacent same-mesh runs - so a change to the
    /// queue's sort silently multiplies draw calls while every image stays identical.
    std::size_t shadowBatchesRecorded = 0U;
    std::size_t shadowBatchedItems = 0U;

    /// Spatial clusters the visibility set built this frame, and how many of them the MAIN view's
    /// frustum rejected outright. A rejected cluster skips a plane test per candidate inside it,
    /// so the ratio is the clustering's whole return: near zero rejected means the clusters are
    /// not tight enough to be worth building, and that is a regression nothing else reports.
    ///
    /// Main view only. The shadow cascades cull the same set against much wider frusta and would
    /// average the number into meaninglessness.
    std::size_t visibilityClusters = 0U;
    std::size_t visibilityClustersRejected = 0U;

    /// True when the main colour view skipped every frustum rejection this frame because
    /// CullingSettings::frustumCullingEnabled was false (the debug freeze). Reported because
    /// the frozen frame's draw counts are otherwise indistinguishable from a scene that simply has
    /// nothing off-screen - and a freeze left on by accident is a performance bug nobody can see.
    /// Shadow cascades keep culling, so this describes the colour view alone.
    bool frustumCullingFrozen = false;

    /// Foundation WP3 occlusion stage evidence. `occlusionQueriesSupported` is the device's answer
    /// (capabilities, not a request); `occlusionQueriesIssued` counts the proxy brackets the main
    /// pass actually recorded this frame; `occludedItemsSkipped` counts opaque mesh items removed
    /// from the colour view by a completed zero-sample verdict. A frame with issued > 0 and
    /// skipped == 0 is the normal first frame (verdicts arrive a frame late) and the permanent
    /// state on NullRenderDevice, which records brackets but never invents a result.
    bool occlusionQueriesSupported = false;
    std::size_t occlusionQueriesIssued = 0U;
    std::size_t occludedItemsSkipped = 0U;

    /// Entities a LodGroup3D dropped for being past the end of its distance chain. Distinct from
    /// a hidden entity: this is "too far to matter", not "the author switched it off", and a scene
    /// that is mostly this wants its draw distances reviewed rather than its visibility flags.
    std::size_t distanceCulledEntities = 0U;
    std::size_t primitiveDrawCallsRecorded = 0U;
    std::size_t particleItemsExtracted = 0U;
    std::size_t particleDrawCommandsRecorded = 0U;
    std::size_t particleDrawCommandsSubmitted = 0U;
    std::size_t particleDrawCallsRecorded = 0U;
    std::size_t glDrawCallsIssued = 0U;
    /// The built-in lit program primitives draw through is linked. The name predates that path:
    /// primitives no longer have a shader of their own, so this is the default-material program.
    bool primitiveProgramReady = false;
    bool particleProgramReady = false;
    bool mainPassRecorded = false;
    bool toneMappingProgramReady = false;
    bool toneMappingPassRecorded = false;
    /// True when the fast approximate edge filter was enabled and dispatched by tone mapping.
    bool fastApproximateAAPassApplied = false;
    /// True when temporal anti-aliasing resolve ran this frame.
    bool temporalAAPassApplied = false;
    /// True when weighted blended order-independent transparency ran this frame.
    bool wboitPassRecorded = false;
    /// True when Forward+ clustered lighting SSBOs were active for the main lit pass.
    bool clusteredLightingPassActive = false;
    std::size_t clusteredLightsSubmitted = 0U;
    bool particleItemsTruncated = false;
    bool particleDrawCommandsSubmissionTruncated = false;
    /// True only when SSAO was enabled (PostProcessSettings), its post-process targets and
    /// programs were valid, and the camera's projection matrix was invertible this frame - not
    /// merely that SSAO was requested.
    bool ssaoPassRecorded = false;
    /// True only when contact shadows were enabled (PostProcessSettings), their target and both
    /// programs were valid, the camera's projection was invertible this frame, and the sun direction
    /// was usable - not merely that the pass was requested.
    bool contactShadowPassRecorded = false;
    /// True only when volumetric lighting / fog sampled active cascaded shadow maps this frame.
    bool volumetricFogPassRecorded = false;
    /// True only when screen-space reflections were enabled, targets valid, and passes recorded.
    bool ssrPassRecorded = false;
    /// Number of WorldSpace UI Canvases rendered into the 3D scene this frame.
    std::size_t worldSpaceCanvasesRendered = 0U;
    /// True only when bloom was enabled by PostProcessSettings and the active WorldEnvironment,
    /// and the required targets/programs were valid this frame - not merely that bloom was requested.
    bool bloomPassRecorded = false;
    /// Number of bloom scales actually blurred and composited this frame, or zero when inactive.
    std::uint32_t bloomMipCountUsed = 0U;

    /// Lights that passed the atlas-shadow eligibility test this frame, split by type because the
    /// two cost quite different amounts: a spot light buys one tile, a point light six.
    std::size_t spotShadowCandidates = 0U;
    std::size_t pointShadowCandidates = 0U;
    /// Tiles that owned an atlas allocation AND culled at least one caster into it. The difference
    /// from the candidate counts is the interesting number: an eligible light whose tiles ended up
    /// empty means the light's reach touches the view frustum but no shadow caster is inside it, and
    /// reporting that separately is what makes "why is there no shadow here?" answerable from a
    /// diagnostic instead of from the scene graph.
    std::size_t spotShadowTilesActive = 0U;
    std::size_t pointShadowTilesActive = 0U;
    /// Edge length of the tile every active shadow used this frame, 0 when none did. Lower than the
    /// configured point/spot resolution means the frame needed more tiles than the atlas could hold
    /// at that size and the planner halved it until they all fit.
    std::uint32_t shadowAtlasTileResolution = 0U;
    /// Atlas passes recorded this frame (the single clear plus one depth pass per active tile) and
    /// the depth draws those passes issued. Separate from `shadowBatchesRecorded` because the
    /// directional cascades and the atlas have completely different cost shapes.
    std::size_t shadowAtlasPassesRecorded = 0U;
    std::size_t shadowAtlasDrawCallsRecorded = 0U;
    /// Batching outcome inside the atlas passes. A tile that culled two objects and drew them in one
    /// instanced batch reports batches=1, items=2; a tile that fell back to the uninstanced path
    /// reports items=2, batches=0 and two draws.
    std::size_t shadowAtlasBatchesRecorded = 0U;
    std::size_t shadowAtlasBatchedItems = 0U;
    std::size_t shadowAtlasInstancedDrawCallsRecorded = 0U;

    /// VFX / Particle Graph sprite pipeline diagnostics for this frame.
    std::size_t vfxBatchesExtracted = 0U;
    std::size_t vfxInstancesExtracted = 0U;
    std::size_t vfxInstancesDrawn = 0U;
    std::size_t vfxInstancesTruncated = 0U;
    std::size_t vfxDrawCallsRecorded = 0U;
    bool vfxPassRecorded = false;
    std::size_t meshTrianglesRecorded = 0U;
    std::size_t primitiveTrianglesRecorded = 0U;
    float lastGpuFrameMs = 0.0F;
    std::uint32_t gpuTimedPassesCount = 0U;
    float physicalExposureScale = 1.0F;
    bool gBufferPassRecorded = false;
    bool motionVectorsPassRecorded = false;
    bool froxelFogPassRecorded = false;
    bool computeSsrUsed = false;
    bool brdfLutReady = false;
    bool giShL2Uploaded = false;
    std::uint32_t pmremProbeMipLevels = 0U;
    std::size_t areaLightsUploaded = 0U;
    std::size_t terrainDrawCallsRecorded = 0U;
    std::size_t waterDrawCallsRecorded = 0U;
    std::size_t hizCulledItems = 0U;
    std::size_t residencyMipUpdates = 0U;
    std::size_t gpuSkinnedMeshes = 0U;
    std::size_t vfxRibbonDrawCallsRecorded = 0U;
    std::size_t vfxGpuIndirectDrawCallsRecorded = 0U;
};

/// IRenderer3D is the engine's final per-frame render orchestrator (the spec's `Renderer3D`,
/// Part 7.2): for a given camera entity, it computes the view-projection, culls and sorts the
/// scene into a RenderQueue (via IMeshRenderer), lazily uploads each encountered mesh's/
/// material's GPU-shaped resources (cached, invalidated on hot reload), records resulting draw
/// calls into an ICommandBuffer, and renders to an internally owned HDR color/depth target.
/// The built-in tone-mapping pass then writes the color target to the backend default framebuffer;
/// EngineCore owns the subsequent overlay callback and explicit Present() request.
/// Thread-safety: not thread-safe. RenderFrame() must be called once per frame from the main
/// engine thread only, after SceneGraph::Update() has run for this frame (it needs current
/// WorldTransformComponent data), matching EngineCore's single-threaded Update -> Render
/// frame-loop contract.
/// The scene depth of the last frame rendered, for an editor that draws its own overlays (grid, gizmos) and
/// needs them hidden behind the scene's geometry. `depthTexture` is the renderer's own depth target (OpenGL
/// convention: window depth 0..1, 1 where nothing was drawn); `inverseViewProjection` turns a pixel's NDC
/// position and depth back into world space. Valid until the next frame is rendered or the targets resize.
struct SceneDepthExport final {
    bool valid = false;
    TextureHandle depthTexture = kInvalidTextureHandle;
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    Math::Matrix4x4 inverseViewProjection{};
};

class IRenderer3D {
public:
    virtual ~IRenderer3D() = default;

    /// Renders the scene as seen by `cameraEntity`: extract -> sort -> record -> submit ->
    /// tone-map to the current backend presentation surface. `cameraEntity` must have both
    /// WorldTransformComponent and CameraComponent (the same contract ICameraSystem
    /// already enforces).
    virtual void RenderFrame(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity) = 0;

    /// Recreates the owned color/depth targets at a validated adaptive resolution. The default is
    /// a safe no-op for lightweight renderers and test doubles that do not own offscreen targets.
    /// Must be called on the main render thread while no frame command buffer is active.
    [[nodiscard]] virtual bool ResizeTargets(std::uint32_t width, std::uint32_t height) {
        static_cast<void>(width);
        static_cast<void>(height);
        return false;
    }

    /// Sets the scene/presentation clear color used when no sky is active. The default is a no-op
    /// so lightweight renderers and test doubles need not retain the value.
    virtual void SetSceneClearColor(const std::array<float, 4U>& color) noexcept {
        static_cast<void>(color);
    }

    /// Renders the scene while extracting a copied particle snapshot from the caller-owned runtime
    /// into the frame queue. The runtime reference is borrowed for this call only; implementations
    /// must not retain it after returning. The distinct name avoids hiding the legacy virtual in test doubles.
    virtual void RenderFrameWithParticleRuntime(Scene::IEntityManager& entityManager,
                                                   Scene::Entity cameraEntity,
                                                   const Scene::ParticleRuntime& particleRuntime) {
        static_cast<void>(particleRuntime);
        RenderFrame(entityManager, cameraEntity);
    }

    /// Renders exactly like RenderFrame(), except the final presentation write targets `region`
    /// (a pixel sub-rect of the presentation surface) instead of its entire area - Phase 3's
    /// ViewportManager split-view support. `particleRuntime`, when non-null, extracts particles
    /// into this frame exactly like RenderFrameWithParticleRuntime() would (an editor viewport
    /// composing both capabilities at once - e.g. rendering a scene's authored particle emitters
    /// into its own on-screen sub-rect - needs both together, not a choice between them). The
    /// default implementation ignores both `region` and `particleRuntime` and falls back to a
    /// full-surface RenderFrame(), matching this interface's existing safe-no-op-default
    /// convention for test doubles/lightweight renderers that don't own a resizable offscreen
    /// target (see ResizeTargets()'s own default above) - such a renderer has no sub-region
    /// concept to honor, so a full render is the closest correct behavior rather than silently
    /// dropping the frame.
    virtual void RenderFrameToRegion(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity,
                                        const ViewportRect& region,
                                        const Scene::ParticleRuntime* particleRuntime = nullptr) {
        static_cast<void>(region);
        static_cast<void>(particleRuntime);
        RenderFrame(entityManager, cameraEntity);
    }

    /// Renders exactly like RenderFrame(), except the final tone-mapped image is written into
    /// `colorTarget`/`depthTarget` (caller-owned offscreen textures) instead of the backend's
    /// presentation surface - an editor viewport (or any other host compositing the result itself,
    /// e.g. as an image in the editor's view) rather than a real on-screen window region (that case is
    /// RenderFrameToRegion() above). Both targets must be valid, matching-size textures created
    /// through this renderer's own IRenderDevice; Present() is never implied by this call.
    /// `width`/`height` name that matching size in pixels - TextureHandle has no queryable size
    /// on IRenderDevice, so the caller (which just created these textures) supplies it directly;
    /// this is also what sizes the "UIOverlay" pass's orthographic projection for this target, so a
    /// zero width/height (the default, for callers that don't need UI overlaid) skips that pass
    /// exactly like the pre-Phase-U3b behavior. The default implementation ignores every parameter
    /// and falls back to a full-frame RenderFrame(), matching this interface's existing
    /// safe-no-op-default convention for test doubles/lightweight renderers with no offscreen-target
    /// concept.
    /// Tier 2.3: colorLayer/depthLayer name the rendered LAYERS of that pair (probe capture
    /// aims cube faces at layers); both default to 0, preserving every existing caller's behavior.
    virtual void RenderFrameToTarget(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity,
                                        TextureHandle colorTarget, TextureHandle depthTarget,
                                        std::uint32_t width = 0U, std::uint32_t height = 0U,
                                        std::uint32_t colorLayer = 0U, std::uint32_t depthLayer = 0U) {
        static_cast<void>(colorTarget);
        static_cast<void>(depthTarget);
        static_cast<void>(width);
        static_cast<void>(height);
        static_cast<void>(colorLayer);
        static_cast<void>(depthLayer);
        static_cast<void>(height);
        RenderFrame(entityManager, cameraEntity);
    }

    /// Updates the Phase 2b post-process quality-tier toggles for later render frames. The default
    /// implementation is intentionally a no-op so non-Renderer3D test doubles need not own
    /// post-process state.
    virtual void SetPostProcessSettings(const PostProcessSettings& settings) {
        static_cast<void>(settings);
    }

    [[nodiscard]] virtual PostProcessSettings GetPostProcessSettings() const noexcept {
        return PostProcessSettings{};
    }

    /// Editor-only preview environment, the counterpart of Scene::PreviewLightingFrame.
    ///
    /// Applied by the concrete renderer only when the scene itself resolves to NO WorldEnvironment,
    /// which is exactly the rule Godot's "Preview Environment" follows: the preview fills the gap
    /// and is displaced the instant the author adds a real one. It is per-frame view state - never
    /// written into the entity manager, never saved into a scene, and never seen by an exported
    /// build - so `std::nullopt` simply restores the authored/fallback path.
    ///
    /// The default implementation is a no-op, so renderer doubles in tests stay unaffected.
    virtual void SetPreviewEnvironment(const std::optional<Scene::WorldEnvironmentFrame>& frame) {
        static_cast<void>(frame);
    }

    /// Sets the authored depth-bias and angle-aware normal-bias defaults used by directional lights whose
    /// per-light values are negative (inherit). Implementations may clamp out-of-range direct API input;
    /// settings-system values are already validated to [0, 10].
    virtual void SetShadowBiasDefaults(float depthBias, float normalBias) noexcept {
        static_cast<void>(depthBias);
        static_cast<void>(normalBias);
    }

    /// Requested atlas tile edge, in pixels, for atlas shadows (EngineConfig::
    /// pointSpotShadowResolution / the "rendering.shadows.pointSpotCubeResolution" key). The
    /// renderer rounds to a power of two and halves it further when the frame needs more tiles than
    /// fit at that size - a point light spends six. Default: no-op, so test doubles that never render
    /// an atlas shadow need not own the state.
    virtual void SetShadowAtlasTileResolution(std::uint32_t resolution) noexcept {
        static_cast<void>(resolution);
    }

    /// Sets the viewport shading mode (0: Lit, 1: Unshaded, 2: Wireframe, 3: Lighting, 4: Normals).
    virtual void SetShadingMode(std::int32_t shadingMode) noexcept {
        static_cast<void>(shadingMode);
    }

    /// How many new meshes a frame may send to the GPU; the rest wait for later frames and are not
    /// drawn until then, so a scene comes in a few meshes at a time instead of all in one frame.
    /// Zero (the default) means no limit.
    virtual void SetMeshUploadBudget(std::size_t meshesPerFrame) noexcept {
        static_cast<void>(meshesPerFrame);
    }

    /// Sets the rendering scalability / quality preset (0: Low, 1: Medium, 2: High/Ultra).
    virtual void SetScalabilityMode(std::int32_t scalabilityMode) noexcept {
        static_cast<void>(scalabilityMode);
    }

    /// Sets the project renderer profile (`Compatibility`, `Mobile`, `Forward+`).
    /// Implementations resolve this against real device capabilities and may step down cleanly.
    virtual void SetRendererProfile(Platform::RendererProfile profile) noexcept {
        static_cast<void>(profile);
    }

    /// Returns the requested vs effective renderer profile and any hardware fallback reason.
    [[nodiscard]] virtual RendererProfileResolution GetRendererProfileResolution() const noexcept {
        return {};
    }

    /// Updates the culling controls used by later frames. The default implementation is a no-op so
    /// non-Renderer3D test doubles need not own culling state; a double that never culls already
    /// behaves the way a disabled setting asks for.
    virtual void SetCullingSettings(const CullingSettings& settings) noexcept {
        static_cast<void>(settings);
    }

    /// Configures material texture wrapping (repeat vs clamp-to-edge) and maximum anisotropic
    /// filtering level used for standard surface textures.
    virtual void SetMaterialSamplerSettings(bool repeatEnabled, float maxAnisotropy) noexcept {
        static_cast<void>(repeatEnabled);
        static_cast<void>(maxAnisotropy);
    }

    /// Configures material texture wrap mode (ClampToEdge, Repeat, or MirroredRepeat) and maximum
    /// anisotropic filtering level used for standard surface textures.
    virtual void SetMaterialSamplerWrap(SamplerWrap wrap, float maxAnisotropy) noexcept {
        SetMaterialSamplerSettings(wrap != SamplerWrap::ClampToEdge, maxAnisotropy);
    }

    /// Points the renderer at UI::UIRuntime's latest draw batch/font atlas, drawn by a
    /// "UIOverlay" pass added right after tone-mapping in every RenderFrame* variant. Pass nullptr
    /// (the default) to draw no UI this frame. The pointer is read fresh each RenderFrame* call,
    /// never copied - the caller must keep it valid at least that long. The default implementation
    /// is a no-op so non-Renderer3D test doubles need not own UI-overlay state.
    virtual void SetUIRuntime(const UI::UIRuntime* uiRuntime) noexcept {
        static_cast<void>(uiRuntime);
    }

    /// Points the renderer at the frame's extracted VFX sprite draw list (`VfxDrawList`),
    /// drawn in `MainColor` (opaque cutout batches) and `VfxParticles` (translucent batches).
    /// Pass `nullptr` (the default) to draw no VFX sprites this frame.
    virtual void SetVfxDrawList(const VfxDrawList* vfxDrawList) noexcept {
        static_cast<void>(vfxDrawList);
    }

    /// Configures or clears the opt-in dark studio PBR floor plane for studio preview viewports.
    virtual void SetStudioFloor(const std::optional<StudioFloorSettings>& settings) noexcept {
        static_cast<void>(settings);
    }

    /// Returns the last frame's copied renderer evidence snapshot. The snapshot intentionally does
    /// not claim a completed GPU frame or visible window pixels; use the real-GL integration tests
    /// for that stronger presentation proof.

    /// How far the frame being drawn sits between the last two fixed physics steps, in [0, 1].
    ///
    /// Set once per frame by whoever owns the fixed-step timer, before rendering. Defaults to
    /// zero, which means "draw the simulated pose" - so a host that never calls this keeps exactly
    /// the behaviour it had, and nothing is required to opt in.
    virtual void SetPhysicsInterpolationAlpha(float alpha) noexcept = 0;
    [[nodiscard]] virtual Renderer3DFrameDiagnostics GetLastFrameDiagnostics() const noexcept = 0;
    /// The scene depth of the last camera frame (see SceneDepthExport). Renderers that keep no depth
    /// target, and test doubles, report none.
    [[nodiscard]] virtual SceneDepthExport GetLastSceneDepth() const noexcept { return {}; }
};

} // namespace AE::Render
