// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "renderer_3d_impl.h"

namespace AE::Render {


Renderer3D::Renderer3D(IRenderDevice& renderDevice, IRenderSystem& renderSystem,
                              IMeshRenderer& meshRenderer, ICameraSystem& cameraSystem,
                              ILightSystem& lightSystem, Shader::IShaderManager& shaderManager,
                              Asset::IAssetManager& assetManager, Asset::IAssetDatabase& assetDatabase,
                              Events::IEventSystem& eventSystem, std::uint32_t targetWidth,
                              std::uint32_t targetHeight, Math::Vector3 ambientColor,
                              std::uint32_t shadowMapResolution, float shadowMapHalfExtent,
                              float shadowMapNearPlane, float shadowMapFarPlane, float shadowFrustumPadding,
                              float shadowCascadeSplitLambda, float shadowCascadeBlendRatio,
                              std::uint32_t shadowPcfKernelRadius)
    : m_impl(std::make_unique<Impl>(renderDevice, renderSystem, meshRenderer, cameraSystem, lightSystem,
                                        shaderManager, assetManager, assetDatabase, eventSystem, targetWidth,
                                        targetHeight, ambientColor, shadowMapResolution, shadowMapHalfExtent,
                                        shadowMapNearPlane, shadowMapFarPlane, shadowFrustumPadding,
                                        shadowCascadeSplitLambda, shadowCascadeBlendRatio, shadowPcfKernelRadius)) {
    // The scene is rendered to the offscreen color target first; desktop keeps HDR RGBA16F while
    // Android uses the GLES3-safe RGBA8 target, and the final fullscreen graph pass tone-maps it
    // to the default framebuffer's LDR presentation surface.
    // Created through the same cache path a later resize uses, rather than allocated directly:
    // the destructor frees size-dependent targets as CACHE ENTRIES, so a set created outside the
    // cache would simply leak. One owner for these textures, not two.
    m_impl->rendererProfileResolution = ResolveEffectiveRendererProfile(
        Platform::DefaultRendererProfileForHost(), renderDevice.GetCapabilities());
    if (std::optional<Impl::SizedTargetSet> initialSet =
            m_impl->CreateTargetSet(targetWidth, targetHeight);
        initialSet.has_value()) {
        const auto inserted =
            m_impl->targetSetCache.emplace(std::pair{targetWidth, targetHeight}, *initialSet);
        m_impl->ActivateTargetSet(inserted.first->second, targetWidth, targetHeight);
    } else {
        AE_ERROR("Renderer3D: main render target creation failed; frame rendering will be skipped");
    }
    m_impl->fallbackWhiteTexture = renderDevice.CreateTexture(
        TextureDesc{1, 1, TextureFormat::RGBA8Unorm, 1}, std::as_bytes(std::span(kWhitePixel)));
    // Tier 2.3: the probe sampler's cube fallback (six white faces, level-major).
    std::array<std::uint8_t, 24U> whiteCubePixels{};
    whiteCubePixels.fill(0xFF);
    TextureDesc whiteCubeDesc{1, 1, TextureFormat::RGBA8Unorm, 1};
    whiteCubeDesc.type = TextureType::Cubemap;
    whiteCubeDesc.arrayLayers = 6U;
    m_impl->fallbackWhiteCubeTexture = renderDevice.CreateTexture(
        whiteCubeDesc, std::as_bytes(std::span(whiteCubePixels)));
    m_impl->fallbackNormalTexture = renderDevice.CreateTexture(
        TextureDesc{1, 1, TextureFormat::RGBA8Unorm, 1}, std::as_bytes(std::span(kFlatNormalPixel)));
    for (TextureHandle& shadowMapTarget : m_impl->shadowMapTargets) {
        shadowMapTarget = renderDevice.CreateTexture(
            TextureDesc{shadowMapResolution, shadowMapResolution, TextureFormat::Depth32Float, 1});
    }

    // Tier 2.2: the shadow/depth point sampler — point/point, no mips, clamp-to-edge.
    // Creation failure is non-fatal (invalid handle ⇒ binds skipped).
    SamplerDesc shadowSamplerDesc;
    shadowSamplerDesc.magFilter = SamplerFilter::Point;
    shadowSamplerDesc.minFilter = SamplerFilter::Point;
    shadowSamplerDesc.mipMode = SamplerMipMode::None;
    m_impl->shadowPointSampler = renderDevice.CreateSampler(shadowSamplerDesc);

    m_impl->RebuildMaterialRepeatSampler();

    SamplerDesc clampLinearDesc;
    clampLinearDesc.magFilter = SamplerFilter::Linear;
    clampLinearDesc.minFilter = SamplerFilter::Linear;
    clampLinearDesc.mipMode = SamplerMipMode::None;
    clampLinearDesc.wrapU = SamplerWrap::ClampToEdge;
    clampLinearDesc.wrapV = SamplerWrap::ClampToEdge;
    clampLinearDesc.wrapW = SamplerWrap::ClampToEdge;
    clampLinearDesc.maxAnisotropy = 1.0F;
    m_impl->clampLinearSampler = renderDevice.CreateSampler(clampLinearDesc);

    SamplerDesc envEquirectDesc;
    envEquirectDesc.magFilter = SamplerFilter::Linear;
    envEquirectDesc.minFilter = SamplerFilter::Linear;
    envEquirectDesc.mipMode = SamplerMipMode::None;
    envEquirectDesc.wrapU = SamplerWrap::Repeat;
    envEquirectDesc.wrapV = SamplerWrap::ClampToEdge;
    envEquirectDesc.wrapW = SamplerWrap::ClampToEdge;
    envEquirectDesc.maxAnisotropy = 1.0F;
    m_impl->environmentEquirectSampler = renderDevice.CreateSampler(envEquirectDesc);

    SamplerDesc reflectionProbeSamplerDesc;
    reflectionProbeSamplerDesc.magFilter = SamplerFilter::Linear;
    reflectionProbeSamplerDesc.minFilter = SamplerFilter::Linear;
    reflectionProbeSamplerDesc.mipMode = SamplerMipMode::Linear;
    reflectionProbeSamplerDesc.wrapU = SamplerWrap::ClampToEdge;
    reflectionProbeSamplerDesc.wrapV = SamplerWrap::ClampToEdge;
    reflectionProbeSamplerDesc.wrapW = SamplerWrap::ClampToEdge;
    reflectionProbeSamplerDesc.maxAnisotropy = 1.0F;
    m_impl->reflectionProbeSampler = renderDevice.CreateSampler(reflectionProbeSamplerDesc);

    const std::vector<std::uint8_t> brdfLutPixels = BuildBrdfLutRgba8(64U);
    TextureDesc brdfLutDesc{64U, 64U, TextureFormat::RGBA8Unorm, 1U};
    brdfLutDesc.colorSpace = TextureColorSpace::Linear;
    m_impl->brdfLutTexture = renderDevice.CreateTexture(
        brdfLutDesc,
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(brdfLutPixels.data()),
                                   brdfLutPixels.size()));

    const RenderDeviceCapabilities initialCaps = renderDevice.GetCapabilities();
    if (initialCaps.storageBuffers != RenderFeatureSupport::Unsupported &&
        initialCaps.halfFloatColorTargets != RenderFeatureSupport::Unsupported) {
        TextureDesc froxelFogDesc{384U, 9U, TextureFormat::RGBA16Float, 1U};
        froxelFogDesc.colorSpace = TextureColorSpace::Linear;
        m_impl->froxelFogTexture = renderDevice.CreateTexture(froxelFogDesc);
    }

    Shader::ShaderProgramDesc shadowProgramDesc;
    shadowProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kShadowDepthVirtualPath);
    shadowProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kShadowDepthSource);
    shadowProgramDesc.vertexLayout = MeshVertexLayout();
    shadowProgramDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
    shadowProgramDesc.depthTestEnabled = true;
    shadowProgramDesc.depthWriteEnabled = true;
    // Tier 2.1: the shadow-depth pipeline opts OUT of hardware depth bias with explicit zeros
    // rather than the defaults, so a future default change can't silently bias shadow maps.
    // (The instanced twin below inherits these via the copy.)
    shadowProgramDesc.depthBiasEnabled = false;
    shadowProgramDesc.depthBiasConstantFactor = 0.0F;
    shadowProgramDesc.depthBiasSlopeFactor = 0.0F;
    shadowProgramDesc.debugName = "ShadowDepth";
    m_impl->shadowProgram = shaderManager.CreateProgram(shadowProgramDesc);

    // The instanced twin of the shadow program requires SSBO transforms (std430), so gate on real
    // storage-buffer capability rather than compile-time OS macros.
    if (renderDevice.GetCapabilities().storageBuffers != RenderFeatureSupport::Unsupported) {
        Shader::ShaderProgramDesc instancedShadowProgramDesc = shadowProgramDesc;
        instancedShadowProgramDesc.extraDefines.emplace_back("AE_INSTANCED", "1");
        instancedShadowProgramDesc.debugName = "ShadowDepthInstanced";
        m_impl->instancedShadowProgram = shaderManager.CreateProgram(instancedShadowProgramDesc);
    }

    Shader::ShaderProgramDesc toneMappingProgramDesc;
    toneMappingProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kFullscreenQuadVirtualPath);
    toneMappingProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kFullscreenQuadSource);
    toneMappingProgramDesc.depthTestEnabled = false;
    toneMappingProgramDesc.depthWriteEnabled = false;
    toneMappingProgramDesc.debugName = "ToneMapping";
    m_impl->toneMappingProgram = shaderManager.CreateProgram(toneMappingProgramDesc);
    {
        // Same source and virtual path, one define: the fog block (god rays, volume march,
        // analytic height fog) is the largest dead-code region in the hottest fullscreen shader.
        Shader::ShaderProgramDesc leanDesc = toneMappingProgramDesc;
        leanDesc.debugName = "ToneMappingLean";
        leanDesc.extraDefines.emplace_back("AE_TM_LEAN", "1");
        m_impl->toneMappingLeanProgram = shaderManager.CreateProgram(leanDesc);
        if (const char* const leanOverride = std::getenv("AE_TONE_MAPPING_LEAN")) {
            m_impl->toneMappingLeanAllowed = std::string_view{leanOverride} != "0";
        }
    }

    Shader::ShaderProgramDesc proceduralSkyProgramDesc;
    proceduralSkyProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kProceduralSkyVirtualPath);
    proceduralSkyProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kProceduralSkySource);
    // The sky is a full-screen triangle at the far plane drawn inside the main colour pass, so the
    // depth test is what keeps it off covered pixels. It must not write depth: it is a background.
    proceduralSkyProgramDesc.depthTestEnabled = true;
    proceduralSkyProgramDesc.depthWriteEnabled = false;
    proceduralSkyProgramDesc.depthCompare = DepthCompare::LessOrEqual;
    proceduralSkyProgramDesc.debugName = "ProceduralSky";
    m_impl->proceduralSkyProgram = shaderManager.CreateProgram(proceduralSkyProgramDesc);

    Shader::ShaderProgramDesc bloomBrightPassProgramDesc;
    bloomBrightPassProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kBloomBrightPassVirtualPath);
    bloomBrightPassProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kBloomBrightPassSource);
    bloomBrightPassProgramDesc.depthTestEnabled = false;
    bloomBrightPassProgramDesc.depthWriteEnabled = false;
    bloomBrightPassProgramDesc.debugName = "BloomBrightPass";
    m_impl->bloomBrightPassProgram = shaderManager.CreateProgram(bloomBrightPassProgramDesc);

    Shader::ShaderProgramDesc bloomDownsampleProgramDesc;
    bloomDownsampleProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kBloomDownsampleVirtualPath);
    bloomDownsampleProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kBloomDownsampleSource);
    bloomDownsampleProgramDesc.depthTestEnabled = false;
    bloomDownsampleProgramDesc.depthWriteEnabled = false;
    bloomDownsampleProgramDesc.debugName = "BloomDownsample";
    m_impl->bloomDownsampleProgram = shaderManager.CreateProgram(bloomDownsampleProgramDesc);

    Shader::ShaderProgramDesc bloomBlurProgramDesc;
    bloomBlurProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kBloomBlurVirtualPath);
    bloomBlurProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kBloomBlurSource);
    bloomBlurProgramDesc.depthTestEnabled = false;
    bloomBlurProgramDesc.depthWriteEnabled = false;
    bloomBlurProgramDesc.debugName = "BloomBlur";
    m_impl->bloomBlurProgram = shaderManager.CreateProgram(bloomBlurProgramDesc);

    Shader::ShaderProgramDesc ssaoProgramDesc;
    ssaoProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kSsaoVirtualPath);
    ssaoProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kSsaoSource);
    ssaoProgramDesc.depthTestEnabled = false;
    ssaoProgramDesc.depthWriteEnabled = false;
    ssaoProgramDesc.debugName = "SSAO";
    m_impl->ssaoProgram = shaderManager.CreateProgram(ssaoProgramDesc);

    Shader::ShaderProgramDesc ssaoBlurProgramDesc;
    ssaoBlurProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kFullscreenCopyVirtualPath);
    ssaoBlurProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kFullscreenCopySource);
    ssaoBlurProgramDesc.depthTestEnabled = false;
    ssaoBlurProgramDesc.depthWriteEnabled = false;
    ssaoBlurProgramDesc.blendMode = PipelineBlendMode::Opaque;
    ssaoBlurProgramDesc.debugName = "SSAOBlur";
    m_impl->ssaoBlurProgram = shaderManager.CreateProgram(ssaoBlurProgramDesc);

    Shader::ShaderProgramDesc contactShadowProgramDesc;
    contactShadowProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kContactShadowVirtualPath);
    contactShadowProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kContactShadowSource);
    contactShadowProgramDesc.depthTestEnabled = false;
    contactShadowProgramDesc.depthWriteEnabled = false;
    contactShadowProgramDesc.debugName = "ContactShadow";
    m_impl->contactShadowProgram = shaderManager.CreateProgram(contactShadowProgramDesc);

    Shader::ShaderProgramDesc ssrProgramDesc;
    ssrProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kSsrVirtualPath);
    ssrProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kSsrSource);
    ssrProgramDesc.depthTestEnabled = false;
    ssrProgramDesc.depthWriteEnabled = false;
    ssrProgramDesc.debugName = "SSR";
    m_impl->ssrProgram = shaderManager.CreateProgram(ssrProgramDesc);

    Shader::ShaderProgramDesc gBufferMotionDesc;
    gBufferMotionDesc.virtualFilePath = std::string(Shader::BuiltIn::kGBufferMotionVirtualPath);
    gBufferMotionDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kGBufferMotionSource);
    gBufferMotionDesc.depthTestEnabled = false;
    gBufferMotionDesc.depthWriteEnabled = false;
    gBufferMotionDesc.debugName = "GBufferMotionVectors";
    m_impl->gBufferMotionProgram = shaderManager.CreateProgram(gBufferMotionDesc);

    Shader::ShaderProgramDesc waterDesc;
    waterDesc.virtualFilePath = std::string(Shader::BuiltIn::kWaterVirtualPath);
    waterDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kWaterSource);
    waterDesc.vertexLayout = MeshVertexLayout();
    waterDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
    waterDesc.depthTestEnabled = true;
    waterDesc.depthWriteEnabled = false;
    waterDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    waterDesc.cullMode = CullMode::None;
    waterDesc.debugName = "WaterSurface";
    m_impl->waterProgram = shaderManager.CreateProgram(waterDesc);

    if (initialCaps.storageBuffers != RenderFeatureSupport::Unsupported) {
        m_impl->meshSkinCompute =
            std::make_unique<MeshSkinCompute>(m_impl->renderDevice, m_impl->computeSystem);
        if (!m_impl->meshSkinCompute->Initialize()) {
            m_impl->meshSkinCompute.reset();
        }
    }

    if (initialCaps.storageBuffers != RenderFeatureSupport::Unsupported &&
        initialCaps.halfFloatColorTargets != RenderFeatureSupport::Unsupported) {
        const bool isVulkan = renderDevice.GetBackendName().starts_with("Vulkan");
        const auto resolveComputeSource = [isVulkan](const std::string_view fileName,
                                                     const std::string_view glslSource) -> std::string {
            if (isVulkan) {
                if (const std::optional<std::string_view> spirv =
                        Shader::BuiltIn::LookupBuiltInComputeSpirv(fileName);
                    spirv.has_value()) {
                    return std::string(*spirv);
                }
                return {};
            }
            return std::string(glslSource);
        };
        ComputeProgramDesc ssrComputeDesc;
        ssrComputeDesc.sourceCode =
            resolveComputeSource("ssr_compute.glsl", Shader::BuiltIn::kSsrComputeSource);
        ssrComputeDesc.debugName = "SsrCompute";
        if (!ssrComputeDesc.sourceCode.empty()) {
            m_impl->ssrComputeProgram = m_impl->computeSystem.CreateProgram(ssrComputeDesc);
        }

        ComputeProgramDesc froxelFogDesc;
        froxelFogDesc.sourceCode =
            resolveComputeSource("froxel_fog.glsl", Shader::BuiltIn::kFroxelFogSource);
        froxelFogDesc.debugName = "FroxelVolumetricFog";
        if (!froxelFogDesc.sourceCode.empty()) {
            m_impl->froxelFogComputeProgram = m_impl->computeSystem.CreateProgram(froxelFogDesc);
        }
    }

    Shader::ShaderProgramDesc taaProgramDesc;
    taaProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kTaaResolveVirtualPath);
    taaProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kTaaResolveSource);
    taaProgramDesc.depthTestEnabled = false;
    taaProgramDesc.depthWriteEnabled = false;
    taaProgramDesc.debugName = "TAAResolve";
    m_impl->taaResolveProgram = shaderManager.CreateProgram(taaProgramDesc);

    Shader::ShaderProgramDesc wboitCompositeDesc;
    wboitCompositeDesc.virtualFilePath = std::string(Shader::BuiltIn::kWboitCompositeVirtualPath);
    wboitCompositeDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kWboitCompositeSource);
    wboitCompositeDesc.depthTestEnabled = false;
    wboitCompositeDesc.depthWriteEnabled = false;
    wboitCompositeDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    wboitCompositeDesc.debugName = "WBOITComposite";
    m_impl->wboitCompositeProgram = shaderManager.CreateProgram(wboitCompositeDesc);

    if (m_impl->rendererProfileResolution.effective == Platform::RendererProfile::ForwardPlus &&
        renderDevice.GetCapabilities().halfFloatColorTargets != RenderFeatureSupport::Unsupported) {
        Shader::ShaderProgramDesc wboitLitDesc;
        wboitLitDesc.virtualFilePath = std::string(Shader::BuiltIn::kLitShadowed3DVirtualPath);
        wboitLitDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kLitShadowed3DSource);
        wboitLitDesc.vertexLayout = MeshVertexLayout();
        wboitLitDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
        wboitLitDesc.depthTestEnabled = true;
        wboitLitDesc.depthWriteEnabled = false;
        wboitLitDesc.blendMode = PipelineBlendMode::Additive;
        wboitLitDesc.cullMode = CullMode::None;
        wboitLitDesc.extraDefines.emplace_back("AE_WBOIT", "1");
        wboitLitDesc.debugName = "LitWBOIT";
        m_impl->wboitLitProgram = shaderManager.CreateProgram(wboitLitDesc);
    }

    Shader::ShaderProgramDesc particleProgramDesc;
    particleProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kParticleVirtualPath);
    particleProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kParticleSource);
    particleProgramDesc.vertexLayout = {
        VertexAttribute{"POSITION", VertexAttributeFormat::Float3, offsetof(ParticleVertex, position)},
        VertexAttribute{"COLOR", VertexAttributeFormat::Float4, offsetof(ParticleVertex, red)},
    };
    particleProgramDesc.vertexStride = static_cast<std::uint32_t>(sizeof(ParticleVertex));
    particleProgramDesc.depthTestEnabled = true;
    particleProgramDesc.depthWriteEnabled = false;
    particleProgramDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    particleProgramDesc.debugName = "Particle";
    m_impl->particleProgram = shaderManager.CreateProgram(particleProgramDesc);
    m_impl->particleVertexStaging.reserve(kMaximumParticleGpuDrawCommands * kParticleVerticesPerCommand);
    m_impl->particleVertexBuffer = renderDevice.CreateBuffer(
        BufferDesc{sizeof(ParticleVertex) * kMaximumParticleGpuDrawCommands * kParticleVerticesPerCommand,
                      BufferUsage::Vertex, BufferMemory::Auto, BufferUpdateFrequency::Dynamic});

    Shader::ShaderProgramDesc decalProgramDesc;
    decalProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kDecalVirtualPath);
    decalProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kDecalSource);
    decalProgramDesc.vertexLayout = MeshVertexLayout();
    decalProgramDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
    decalProgramDesc.depthTestEnabled = true;
    // Paint, not geometry: a decal is blended into the surface it landed on, so it must not stop the
    // surface behind it from being drawn - and it must not write depth either, or the next decal in
    // the same frame would be depth-rejected by one that is merely in front of it.
    decalProgramDesc.depthWriteEnabled = false;
    decalProgramDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    decalProgramDesc.debugName = "Decal";
    m_impl->decalProgram = shaderManager.CreateProgram(decalProgramDesc);

    // The built-in lit material: `kLitShadowed3DSource` split into its two stages by the defines
    // the source itself branches on. Profile variants (`AE_COMPATIBILITY`, `AE_MOBILE_PROFILE`,
    // or full Forward+) are built lazily per effective RendererProfile.
    Shader::ShaderProgramStagesDesc defaultLitDesc;
    defaultLitDesc.vertexSource.stage = ShaderStage::Vertex;
    defaultLitDesc.vertexSource.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kLitShadowed3DSource);
    defaultLitDesc.vertexSource.extraDefines = {{"VERTEX_SHADER", "1"}};
    defaultLitDesc.vertexSource.debugName = "BuiltInLit vertex";
    defaultLitDesc.fragmentSource.stage = ShaderStage::Fragment;
    defaultLitDesc.fragmentSource.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kLitShadowed3DSource);
    defaultLitDesc.fragmentSource.extraDefines = {{"FRAGMENT_SHADER", "1"}};
    defaultLitDesc.fragmentSource.debugName = "BuiltInLit fragment";
    defaultLitDesc.vertexLayout = MeshVertexLayout();
    defaultLitDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
    defaultLitDesc.depthTestEnabled = true;
    defaultLitDesc.depthWriteEnabled = true;
    defaultLitDesc.cullMode = CullMode::Back;
    defaultLitDesc.debugName = "BuiltInLit default material";
    m_impl->defaultLitStagesDesc = defaultLitDesc;
    m_impl->EnsureDefaultLitProgramsForProfile(m_impl->rendererProfileResolution.effective);
    m_impl->defaultLitMaterialResources.supportsInstancing = false;
    m_impl->defaultLitMaterialResources.albedoTexture = m_impl->fallbackWhiteTexture;
    m_impl->defaultLitMaterialResources.normalTexture = m_impl->fallbackNormalTexture;
    m_impl->defaultLitMaterialResources.aoTexture = m_impl->fallbackWhiteTexture;
    m_impl->defaultLitMaterialResources.metallicRoughnessTexture = m_impl->fallbackWhiteTexture;
    m_impl->defaultLitMaterialResources.emissiveTexture = m_impl->fallbackWhiteTexture;

    // WP3 occlusion proxy: the mesh vertex layout (only aPosition is read, like shadow_depth),
    // depth-tested but never written, and an additive zero colour so nothing visible changes.
    Shader::ShaderProgramDesc occlusionProxyDesc;
    occlusionProxyDesc.virtualFilePath = std::string(Shader::BuiltIn::kOcclusionProxyVirtualPath);
    occlusionProxyDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kOcclusionProxySource);
    occlusionProxyDesc.vertexLayout = MeshVertexLayout();
    occlusionProxyDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
    occlusionProxyDesc.depthTestEnabled = true;
    occlusionProxyDesc.depthWriteEnabled = false;
    occlusionProxyDesc.depthCompare = DepthCompare::LessOrEqual;
    occlusionProxyDesc.blendMode = PipelineBlendMode::Additive;
    occlusionProxyDesc.debugName = "OcclusionProxy";
    m_impl->occlusionProxyProgram = shaderManager.CreateProgram(occlusionProxyDesc);

    Shader::ShaderProgramDesc uiOverlayProgramDesc;
    uiOverlayProgramDesc.virtualFilePath = std::string(Shader::BuiltIn::kUIOverlayVirtualPath);
    uiOverlayProgramDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kUIOverlaySource);
    uiOverlayProgramDesc.vertexLayout = {
        VertexAttribute{"POSITION", VertexAttributeFormat::Float2, offsetof(UIVertex, x)},
        VertexAttribute{"TEXCOORD", VertexAttributeFormat::Float2, offsetof(UIVertex, u)},
        VertexAttribute{"COLOR", VertexAttributeFormat::Float4, offsetof(UIVertex, red)},
    };
    uiOverlayProgramDesc.vertexStride = static_cast<std::uint32_t>(sizeof(UIVertex));
    uiOverlayProgramDesc.depthTestEnabled = false;
    uiOverlayProgramDesc.depthWriteEnabled = false;
    uiOverlayProgramDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    uiOverlayProgramDesc.debugName = "UIOverlay";
    m_impl->uiOverlayProgram = shaderManager.CreateProgram(uiOverlayProgramDesc);
    m_impl->uiVertexStaging.reserve(kMaximumUIQuads * kUIVerticesPerQuad);
    m_impl->uiVertexBuffer = renderDevice.CreateBuffer(
        BufferDesc{sizeof(UIVertex) * kMaximumUIQuads * kUIVerticesPerQuad, BufferUsage::Vertex,
                   BufferMemory::Auto, BufferUpdateFrequency::Dynamic});

    m_impl->vfxSpriteRenderer.Initialize(renderDevice, shaderManager);

    Impl* const implPtr = m_impl.get();
    static_cast<void>(m_impl->indirectCull.Initialize());
    m_impl->reloadSubscription = eventSystem.Subscribe<Asset::AssetReloadedEvent>(
        [implPtr](const Asset::AssetReloadedEvent& event) { implPtr->OnAssetReloaded(event); });
    m_impl->loadCompletedSubscription = eventSystem.Subscribe<Asset::AssetLoadCompletedEvent>(
        [implPtr](const Asset::AssetLoadCompletedEvent& event) { implPtr->OnAssetLoadCompleted(event); });
}

Renderer3D::~Renderer3D() {
    m_impl->eventSystem.Unsubscribe(m_impl->reloadSubscription);
    m_impl->eventSystem.Unsubscribe(m_impl->loadCompletedSubscription);
    m_impl->vfxSpriteRenderer.Destroy(m_impl->renderDevice);
    m_impl->vfxMaterialHandles.clear();
    m_impl->vfxReferencedTextureGuids.clear();
    m_impl->DestroyOcclusionProbes();
    m_impl->DestroyGpuTimestampRing();
    for (const auto& [guid, meshResources] : m_impl->meshCache) {
        DestroyBufferIfValid(m_impl->renderDevice, meshResources.vertexBuffer);
        DestroyBufferIfValid(m_impl->renderDevice, meshResources.indexBuffer);
    }
    for (const auto& [entity, skinned] : m_impl->skinnedMeshCache) {
        DestroyBufferIfValid(m_impl->renderDevice, skinned.resources.vertexBuffer);
    }
    for (const auto& [kind, meshResources] : m_impl->primitiveMeshCache) {
        DestroyBufferIfValid(m_impl->renderDevice, meshResources.vertexBuffer);
        DestroyBufferIfValid(m_impl->renderDevice, meshResources.indexBuffer);
    }
    for (const auto& [key, decalResources] : m_impl->decalBuffers) {
        static_cast<void>(key);
        DestroyBufferIfValid(m_impl->renderDevice, decalResources.vertexBuffer);
        DestroyBufferIfValid(m_impl->renderDevice, decalResources.indexBuffer);
    }
    // MaterialGpuResources holds shared ShaderProgram references only. Releasing the cache
    // lets ShaderManager-owned program deleters retire their pipelines exactly once.
    m_impl->materialCache.clear();
    for (const auto& [guid, textureHandle] : m_impl->textureCache) {
        DestroyTextureIfValid(m_impl->renderDevice, textureHandle);
    }
    for (const Impl::InstancePassBuffers& slot : m_impl->instancePassBuffers) {
        DestroyBufferIfValid(m_impl->renderDevice, slot.transformBuffer);
        DestroyBufferIfValid(m_impl->renderDevice, slot.normalTransformBuffer);
    }
    m_impl->instancePassBuffers.clear();
    for (const BufferHandle baseBuffer : m_impl->instanceBaseBuffers) {
        DestroyBufferIfValid(m_impl->renderDevice, baseBuffer);
    }
    m_impl->instanceBaseBuffers.clear();
    m_impl->instanceBaseCachedValues.clear();
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->clusteredLightBuffer);
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->clusteredCellBuffer);
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->clusteredIndexBuffer);
    // The cache owns every size-dependent target, INCLUDING the active one - colorTarget and its
    // siblings are mirrors of a cached set's handles, not separate allocations. Destroying both
    // would be a double free, so the mirrors are only cleared, and are destroyed exactly once here
    // as cache entries.
    for (const auto& [cachedSize, cachedSet] : m_impl->targetSetCache) {
        static_cast<void>(cachedSize);
        m_impl->DestroyTargetSet(cachedSet);
    }
    m_impl->targetSetCache.clear();
    m_impl->colorTarget = kInvalidTextureHandle;
    m_impl->depthTarget = kInvalidTextureHandle;
    m_impl->bloomMipTargets = {};
    m_impl->bloomMipTargetCount = 0U;
    m_impl->ssaoTarget = kInvalidTextureHandle;
    m_impl->ssaoBlurTarget = kInvalidTextureHandle;
    m_impl->contactShadowTarget = kInvalidTextureHandle;
    m_impl->ssrTarget = kInvalidTextureHandle;
    for (auto& [entity, cache] : m_impl->reflectionProbeCaptures) {
        static_cast<void>(entity);
        m_impl->DestroyReflectionProbeGpuCache(cache);
    }
    m_impl->reflectionProbeCaptures.clear();
    for (const auto& [resolution, captureDepth] : m_impl->reflectionProbeCaptureDepths) {
        static_cast<void>(resolution);
        DestroyTextureIfValid(m_impl->renderDevice, captureDepth);
    }
    m_impl->reflectionProbeCaptureDepths.clear();
    for (auto& [viewKey, capture] : m_impl->uiViewCaptures) {
        static_cast<void>(viewKey);
        m_impl->DestroyUIViewCapture(capture);
    }
    m_impl->uiViewCaptures.clear();
    for (auto& [captureKey, capture] : m_impl->sceneCaptures) {
        static_cast<void>(captureKey);
        m_impl->DestroyUIViewCapture(capture);
    }
    m_impl->sceneCaptures.clear();
    m_impl->sceneCaptureBySlot.clear();
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->fallbackWhiteTexture);
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->fallbackWhiteCubeTexture);
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->fallbackNormalTexture);
    for (const TextureHandle shadowMapTarget : m_impl->shadowMapTargets) {
        DestroyTextureIfValid(m_impl->renderDevice, shadowMapTarget);
    }
    DestroySamplerIfValid(m_impl->renderDevice, m_impl->shadowPointSampler);
    DestroySamplerIfValid(m_impl->renderDevice, m_impl->materialRepeatSampler);
    DestroySamplerIfValid(m_impl->renderDevice, m_impl->clampLinearSampler);
    DestroySamplerIfValid(m_impl->renderDevice, m_impl->environmentEquirectSampler);
    DestroySamplerIfValid(m_impl->renderDevice, m_impl->reflectionProbeSampler);
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->brdfLutTexture);
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->froxelFogTexture);
    if (m_impl->ssrComputeProgram != kInvalidPipelineHandle) {
        m_impl->computeSystem.DestroyProgram(m_impl->ssrComputeProgram);
        m_impl->ssrComputeProgram = kInvalidPipelineHandle;
    }
    if (m_impl->froxelFogComputeProgram != kInvalidPipelineHandle) {
        m_impl->computeSystem.DestroyProgram(m_impl->froxelFogComputeProgram);
        m_impl->froxelFogComputeProgram = kInvalidPipelineHandle;
    }
    m_impl->meshSkinCompute.reset();
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->waterGridVertexBuffer);
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->waterGridIndexBuffer);
    for (const auto& [terrainKey, terrainEntry] : m_impl->terrainCache) {
        static_cast<void>(terrainKey);
        DestroyBufferIfValid(m_impl->renderDevice, terrainEntry.vertexBuffer);
        DestroyBufferIfValid(m_impl->renderDevice, terrainEntry.indexBuffer);
    }
    m_impl->terrainCache.clear();
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->particleVertexBuffer);
    DestroyBufferIfValid(m_impl->renderDevice, m_impl->uiVertexBuffer);
    for (const BufferHandle extraUiBuffer : m_impl->uiVertexBuffers) {
        DestroyBufferIfValid(m_impl->renderDevice, extraUiBuffer);
    }
    m_impl->uiVertexBuffers.clear();
    DestroyTextureIfValid(m_impl->renderDevice, m_impl->uiFontAtlasTexture);
    m_impl->DestroyStudioFloorResources();
}

bool Renderer3D::ResizeTargets(const std::uint32_t width, const std::uint32_t height) {
    return m_impl->ResizeTargets(width, height);
}

void Renderer3D::CaptureDueReflectionProbes(Scene::IEntityManager& entityManager,
                                                 const Scene::Entity cameraEntity) {
    m_impl->EvictDeadReflectionProbeCaptures(entityManager);
    struct Due final {
        Scene::Entity entity;
        Scene::ReflectionProbe3DFrame frame;
        std::uint32_t generation = 0;
    };
    std::vector<Due> due;
    entityManager.ForEach<Scene::WorldTransformComponent, Scene::ReflectionProbe3DComponent>(
        [this, &due](const Scene::Entity entity, const Scene::WorldTransformComponent& world,
                     const Scene::ReflectionProbe3DComponent& probe) {
            if (world.dirty || !probe.enabled || !probe.capturedOnce ||
                !Scene::IsReflectionProbe3DObjectComponentValid(probe)) {
                return;
            }
            Scene::ReflectionProbe3DFrame frame{};
            if (!Scene::TryMakeReflectionProbe3DFrame(probe, world.worldPosition, world.worldRotation, frame)) {
                return;
            }
            frame.entity = entity;
            const auto cacheIt = m_impl->reflectionProbeCaptures.find(entity);
            if (cacheIt != m_impl->reflectionProbeCaptures.end() && cacheIt->second.ready &&
                cacheIt->second.captureGeneration == probe.captureGeneration &&
                cacheIt->second.captureResolution == frame.captureResolution) {
                return;
            }
            due.push_back(Due{entity, frame, probe.captureGeneration});
        });
    if (due.empty()) {
        return;
    }
    const std::uint32_t savedWidth = m_impl->targetWidth;
    const std::uint32_t savedHeight = m_impl->targetHeight;
    m_impl->probeCaptureViewActive = true;
    std::size_t captured = 0U;
    for (Due& candidate : due) {
        if (captured >= Scene::kMaximumReflectionProbeCapturesPerTick) {
            break;
        }
        const std::uint32_t resolution = candidate.frame.captureResolution;
        if (!m_impl->ResizeTargets(resolution, resolution)) {
            continue;
        }
        const TextureHandle captureDepth = m_impl->EnsureReflectionProbeCaptureDepth(resolution);
        if (captureDepth == kInvalidTextureHandle) {
            continue;
        }
        Impl::ReflectionProbeGpuCache& cache = m_impl->reflectionProbeCaptures[candidate.entity];
        if (!m_impl->EnsureReflectionProbeCube(cache, resolution)) {
            m_impl->reflectionProbeCaptures.erase(candidate.entity);
            continue;
        }
        const float maxHalf = std::fmax(candidate.frame.halfExtents.x,
                                        std::fmax(candidate.frame.halfExtents.y, candidate.frame.halfExtents.z));
        m_impl->probeCaptureVisibilityLayers = candidate.frame.visibilityLayers;
        m_impl->probeCapturePosition = candidate.frame.worldPosition;
        m_impl->probeCaptureNear = 0.05F;
        m_impl->probeCaptureFar = std::fmax(50.0F, maxHalf * 8.0F);
        if (!(m_impl->probeCaptureFar > m_impl->probeCaptureNear)) {
            continue;
        }
        bool facesOk = true;
        for (std::size_t faceIndex = 0; faceIndex < Scene::kReflectionProbeCubemapFaceCount; ++faceIndex) {
            Math::Quaternion rotation{};
            if (!Scene::TryMakeCubemapFaceCameraRotation(static_cast<Scene::CubemapFace>(faceIndex),
                                                            rotation)) {
                facesOk = false;
                break;
            }
            m_impl->probeCaptureRotation = rotation;
            RenderFrameToTarget(entityManager, cameraEntity, cache.cube, captureDepth, resolution,
                                   resolution, static_cast<std::uint32_t>(faceIndex));
        }
        if (facesOk) {
            if (cache.mipLevels > 1U) {
                static_cast<void>(m_impl->renderDevice.FlushPendingWork());
                static_cast<void>(m_impl->renderDevice.GenerateMipmaps(cache.cube));
            }
            cache.captureGeneration = candidate.generation;
            cache.ready = true;
            ++captured;
        } else {
            m_impl->DestroyReflectionProbeGpuCache(cache);
            m_impl->reflectionProbeCaptures.erase(candidate.entity);
        }
    }
    m_impl->probeCaptureViewActive = false;
    m_impl->probeCaptureVisibilityLayers = 0xFFFFFFFFU;
    static_cast<void>(m_impl->ResizeTargets(savedWidth, savedHeight));
}

void Renderer3D::CaptureUIViews(Scene::IEntityManager& entityManager, const Scene::Entity cameraEntity) {
    if (m_impl->uiRuntimeForFrame == nullptr || !entityManager.IsAlive(cameraEntity) ||
        !entityManager.HasComponent<Scene::CameraComponent>(cameraEntity) ||
        !entityManager.HasComponent<Scene::WorldTransformComponent>(cameraEntity)) {
        return;
    }
    // Only the 3D Views the UI drew last: a hidden menu costs nothing.
    std::vector<std::pair<std::uint64_t, Math::Vector2>> shown;
    for (const UI::UIQuad& quad : m_impl->uiRuntimeForFrame->GetDrawBatch().quads) {
        if (quad.kind == UI::UIDrawItemKind::View3D) {
            shown.emplace_back(quad.viewKey, quad.rect.size);
        }
    }
    for (auto it = m_impl->uiViewCaptures.begin(); it != m_impl->uiViewCaptures.end();) {
        const bool stillShown = std::any_of(shown.begin(), shown.end(), [&it](const auto& view) { return view.first == it->first; });
        if (!stillShown) {
            m_impl->DestroyUIViewCapture(it->second);
            it = m_impl->uiViewCaptures.erase(it);
        } else {
            ++it;
        }
    }
    if (shown.empty()) {
        return;
    }
    const std::uint32_t savedWidth = m_impl->targetWidth;
    const std::uint32_t savedHeight = m_impl->targetHeight;
    const std::optional<ViewportRect> savedRegion = m_impl->destinationViewportOverride;
    m_impl->destinationViewportOverride.reset();
    m_impl->probeCaptureViewActive = true;
    m_impl->captureTransparentBackground = true;
    m_impl->uiViewCaptureActive = true;
    for (const auto& [key, size] : shown) {
        const Scene::Entity widget{static_cast<std::uint32_t>(key & 0xFFFFFFFFU), static_cast<std::uint32_t>(key >> 32U)};
        if (!entityManager.IsAlive(widget) || !entityManager.HasComponent<Scene::UIView3DComponent>(widget)) {
            continue;
        }
        const Scene::UIView3DComponent& view = entityManager.GetComponent<Scene::UIView3DComponent>(widget);
        // The picture is the widget's Stage seen through its StageCamera; no Stage, no picture.
        if (!view.stageCameraValid) {
            continue;
        }
        const std::uint32_t width = static_cast<std::uint32_t>(std::clamp(std::lround(size.x), 16L, 2048L));
        const std::uint32_t height = static_cast<std::uint32_t>(std::clamp(std::lround(size.y), 16L, 2048L));
        Impl::UIViewCapture& capture = m_impl->uiViewCaptures[key];
        if (capture.width != width || capture.height != height) {
            m_impl->DestroyUIViewCapture(capture);
            capture = Impl::UIViewCapture{};
            capture.color = m_impl->renderDevice.CreateTexture(TextureDesc{width, height, TextureFormat::RGBA8Unorm, 1});
            capture.depth = m_impl->renderDevice.CreateTexture(TextureDesc{width, height, TextureFormat::Depth32Float, 1});
            capture.width = width;
            capture.height = height;
        }
        if (capture.color == kInvalidTextureHandle || capture.depth == kInvalidTextureHandle ||
            !m_impl->ResizeTargets(width, height)) {
            continue;
        }
        // Through the Stage's StageCamera, as the Stage tab frames it.
        m_impl->probeCapturePosition = view.stageCameraPosition;
        m_impl->probeCaptureRotation = view.stageCameraRotation;
        m_impl->probeCaptureFovY = std::clamp(view.stageCameraFieldOfViewDegrees, 5.0F, 150.0F) * (Math::kPi / 180.0F);
        m_impl->captureTransparentBackground = view.transparentBackground;
        m_impl->probeCaptureNear = 0.05F;
        m_impl->probeCaptureFar = 200.0F;
        m_impl->probeCaptureVisibilityLayers = 0xFFFFFFFFU;
        RenderFrameToTarget(entityManager, cameraEntity, capture.color, capture.depth, width, height, 0U);
        capture.ready = true;
    }
    m_impl->probeCaptureViewActive = false;
    m_impl->captureTransparentBackground = false;
    m_impl->uiViewCaptureActive = false;
    m_impl->probeCaptureFovY = Math::kPi * 0.5F;
    m_impl->destinationViewportOverride = savedRegion;
    static_cast<void>(m_impl->ResizeTargets(savedWidth, savedHeight));
}

void Renderer3D::CaptureSceneCaptures(Scene::IEntityManager& entityManager, const Scene::Entity cameraEntity) {
    // Every picture is listed again as it is drawn this frame.
    m_impl->sceneCaptureBySlot.clear();
    struct Wanted final {
        Scene::Entity entity;
        Scene::SceneCaptureComponent capture;
    };
    std::vector<Wanted> wanted;
    entityManager.ForEach<Scene::SceneCaptureComponent>([&](const Scene::Entity entity, const Scene::SceneCaptureComponent& capture) {
        if (capture.enabled && Scene::IsSceneCaptureComponentValid(capture) && entityManager.HasComponent<Scene::CameraComponent>(entity) &&
            entityManager.HasComponent<Scene::WorldTransformComponent>(entity) && entity != cameraEntity) {
            wanted.push_back(Wanted{entity, capture});
        }
    });
    for (auto it = m_impl->sceneCaptures.begin(); it != m_impl->sceneCaptures.end();) {
        const bool stillWanted = std::any_of(wanted.begin(), wanted.end(), [&it](const Wanted& w) {
            return ((static_cast<std::uint64_t>(w.entity.generation) << 32U) | w.entity.index) == it->first;
        });
        if (!stillWanted) {
            m_impl->DestroyUIViewCapture(it->second);
            it = m_impl->sceneCaptures.erase(it);
        } else {
            ++it;
        }
    }
    if (wanted.empty() || !entityManager.IsAlive(cameraEntity) || !entityManager.HasComponent<Scene::CameraComponent>(cameraEntity) ||
        !entityManager.HasComponent<Scene::WorldTransformComponent>(cameraEntity)) {
        return;
    }
    const std::uint32_t savedWidth = m_impl->targetWidth;
    const std::uint32_t savedHeight = m_impl->targetHeight;
    const std::optional<ViewportRect> savedRegion = m_impl->destinationViewportOverride;
    m_impl->destinationViewportOverride.reset();
    m_impl->probeCaptureViewActive = true;
    m_impl->uiViewCaptureActive = true;
    for (const Wanted& item : wanted) {
        const std::uint64_t key = (static_cast<std::uint64_t>(item.entity.generation) << 32U) | item.entity.index;
        Impl::UIViewCapture& picture = m_impl->sceneCaptures[key];
        if (picture.width != item.capture.width || picture.height != item.capture.height) {
            m_impl->DestroyUIViewCapture(picture);
            picture = Impl::UIViewCapture{};
            picture.color = m_impl->renderDevice.CreateTexture(TextureDesc{item.capture.width, item.capture.height, TextureFormat::RGBA8Unorm, 1});
            picture.depth = m_impl->renderDevice.CreateTexture(TextureDesc{item.capture.width, item.capture.height, TextureFormat::Depth32Float, 1});
            picture.width = item.capture.width;
            picture.height = item.capture.height;
        }
        if (picture.color == kInvalidTextureHandle || picture.depth == kInvalidTextureHandle ||
            !m_impl->ResizeTargets(item.capture.width, item.capture.height)) {
            continue;
        }
        const Scene::CameraComponent& lens = entityManager.GetComponent<Scene::CameraComponent>(item.entity);
        const Scene::WorldTransformComponent& pose = entityManager.GetComponent<Scene::WorldTransformComponent>(item.entity);
        m_impl->probeCapturePosition = pose.worldPosition;
        m_impl->probeCaptureRotation = pose.worldRotation;
        m_impl->probeCaptureFovY = std::clamp(lens.fieldOfViewDegrees, 5.0F, 150.0F) * (Math::kPi / 180.0F);
        m_impl->probeCaptureNear = std::max(0.01F, lens.nearPlane);
        m_impl->probeCaptureFar = std::max(m_impl->probeCaptureNear + 0.1F, lens.farPlane);
        m_impl->probeCaptureVisibilityLayers = 0xFFFFFFFFU;
        m_impl->captureTransparentBackground = item.capture.transparentBackground;
        RenderFrameToTarget(entityManager, cameraEntity, picture.color, picture.depth, item.capture.width, item.capture.height, 0U);
        picture.ready = true;
        // From now on this picture can be read by the surfaces drawn after it.
        m_impl->sceneCaptureBySlot[item.capture.slotName] = picture.color;
    }
    m_impl->probeCaptureViewActive = false;
    m_impl->captureTransparentBackground = false;
    m_impl->uiViewCaptureActive = false;
    m_impl->probeCaptureFovY = Math::kPi * 0.5F;
    m_impl->probeCaptureVisibilityLayers = 0xFFFFFFFFU;
    m_impl->destinationViewportOverride = savedRegion;
    static_cast<void>(m_impl->ResizeTargets(savedWidth, savedHeight));
}


void Renderer3D::RenderFrameWithParticleRuntime(Scene::IEntityManager& entityManager,
                                                         Scene::Entity cameraEntity,
                                                         const Scene::ParticleRuntime& particleRuntime) {
    const Scene::ParticleRuntime* const previousRuntime = m_impl->particleRuntimeForFrame;
    m_impl->particleRuntimeForFrame = &particleRuntime;
    struct RuntimeFrameScope final {
        const Scene::ParticleRuntime*& slot;
        const Scene::ParticleRuntime* previous;
        ~RuntimeFrameScope() { slot = previous; }
    } scope{m_impl->particleRuntimeForFrame, previousRuntime};
    RenderFrame(entityManager, cameraEntity);
}

void Renderer3D::RenderFrameToRegion(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity,
                                            const ViewportRect& region,
                                            const Scene::ParticleRuntime* const particleRuntime) {
    const std::optional<ViewportRect> previousOverride = m_impl->destinationViewportOverride;
    m_impl->destinationViewportOverride = region;
    struct RegionScope final {
        std::optional<ViewportRect>& slot;
        std::optional<ViewportRect> previous;
        ~RegionScope() { slot = previous; }
    } regionScope{m_impl->destinationViewportOverride, previousOverride};

    const Scene::ParticleRuntime* const previousRuntime = m_impl->particleRuntimeForFrame;
    m_impl->particleRuntimeForFrame = particleRuntime;
    struct RuntimeFrameScope final {
        const Scene::ParticleRuntime*& slot;
        const Scene::ParticleRuntime* previous;
        ~RuntimeFrameScope() { slot = previous; }
    } runtimeScope{m_impl->particleRuntimeForFrame, previousRuntime};

    RenderFrame(entityManager, cameraEntity);
}

void Renderer3D::RenderFrameToTarget(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity,
                                            const TextureHandle colorTarget, const TextureHandle depthTarget,
                                            const std::uint32_t width, const std::uint32_t height,
                                            const std::uint32_t colorLayer,
                                            const std::uint32_t depthLayer) {
    const std::optional<std::pair<TextureHandle, TextureHandle>> previousOverride =
        m_impl->destinationTextureOverride;
    m_impl->destinationTextureOverride = std::make_pair(colorTarget, depthTarget);
    struct TargetScope final {
        std::optional<std::pair<TextureHandle, TextureHandle>>& slot;
        std::optional<std::pair<TextureHandle, TextureHandle>> previous;
        ~TargetScope() { slot = previous; }
    } targetScope{m_impl->destinationTextureOverride, previousOverride};

    const std::optional<std::pair<std::uint32_t, std::uint32_t>> previousSizeOverride =
        m_impl->destinationTextureSizeOverride;
    m_impl->destinationTextureSizeOverride =
        (width > 0U && height > 0U) ? std::make_optional(std::make_pair(width, height)) : std::nullopt;
    struct TargetSizeScope final {
        std::optional<std::pair<std::uint32_t, std::uint32_t>>& slot;
        std::optional<std::pair<std::uint32_t, std::uint32_t>> previous;
        ~TargetSizeScope() { slot = previous; }
    } targetSizeScope{m_impl->destinationTextureSizeOverride, previousSizeOverride};

    const std::uint32_t previousColorLayer = m_impl->destinationColorLayerOverride;
    const std::uint32_t previousDepthLayer = m_impl->destinationDepthLayerOverride;
    m_impl->destinationColorLayerOverride = colorLayer;
    m_impl->destinationDepthLayerOverride = depthLayer;
    struct TargetLayerScope final {
        std::uint32_t& colorSlot;
        std::uint32_t& depthSlot;
        std::uint32_t previousColor;
        std::uint32_t previousDepth;
        ~TargetLayerScope() {
            colorSlot = previousColor;
            depthSlot = previousDepth;
        }
    } targetLayerScope{m_impl->destinationColorLayerOverride, m_impl->destinationDepthLayerOverride,
                       previousColorLayer, previousDepthLayer};

    RenderFrame(entityManager, cameraEntity);
}

void Renderer3D::SetPostProcessSettings(const PostProcessSettings& settings) {
    m_impl->postProcessSettings = settings;
    m_impl->postProcessSettings.ssaoRadius =
        std::isfinite(settings.ssaoRadius) ? std::clamp(settings.ssaoRadius, 0.01F, 10.0F) : 0.5F;
    m_impl->postProcessSettings.ssaoIntensity =
        std::isfinite(settings.ssaoIntensity) ? std::clamp(settings.ssaoIntensity, 0.0F, 4.0F) : 1.0F;
    m_impl->postProcessSettings.ssaoPower =
        std::isfinite(settings.ssaoPower) ? std::clamp(settings.ssaoPower, 0.1F, 4.0F) : 1.0F;
    m_impl->postProcessSettings.ssaoQuality = std::min(settings.ssaoQuality, 2U);
    m_impl->postProcessSettings.fastApproximateAAQuality =
        std::min(settings.fastApproximateAAQuality, 2U);
    m_impl->postProcessSettings.toneMappingMethod =
        std::min(settings.toneMappingMethod, 2U);
    m_impl->postProcessSettings.sharpeningAmount =
        std::isfinite(settings.sharpeningAmount) ? std::clamp(settings.sharpeningAmount, 0.0F, 1.0F) : 0.0F;
}

PostProcessSettings Renderer3D::GetPostProcessSettings() const noexcept {
    return m_impl->postProcessSettings;
}

void Renderer3D::SetPreviewEnvironment(const std::optional<Scene::WorldEnvironmentFrame>& frame) {
    // `hasEnvironment` is deliberately forced here rather than trusted from the caller: the whole
    // point of the preview is that it stands in for the environment the scene does not have, and a
    // frame that kept the flag false would silently do nothing (the procedural sky pass and the
    // sky ambient both gate on it). The copy is per-frame data only - nothing is written back into
    // the entity manager.
    if (!frame.has_value()) {
        m_impl->previewEnvironment.reset();
        return;
    }
    Scene::WorldEnvironmentFrame preview = *frame;
    preview.hasEnvironment = true;
    m_impl->previewEnvironment = preview;
}

void Renderer3D::SetShadowBiasDefaults(const float depthBias, const float normalBias) noexcept {
    m_impl->shadowBiasDefault = std::isfinite(depthBias) ? std::clamp(depthBias, 0.0F, 10.0F) : 0.1F;
    m_impl->shadowNormalBiasDefault =
        std::isfinite(normalBias) ? std::clamp(normalBias, 0.0F, 10.0F) : 1.0F;
}

void Renderer3D::SetShadowAtlasTileResolution(const std::uint32_t resolution) noexcept {
    // Floored at the atlas manager's minimum tile and capped at the atlas itself: a request outside
    // that range is not a quality choice, it is an unrepresentable layout, and silently rounding it
    // is better than failing every atlas shadow at frame time.
    m_impl->shadowAtlasTileResolution =
        resolution == 0U ? kShadowAtlasMinTileResolution
                         : std::clamp(resolution, kShadowAtlasMinTileResolution, kShadowAtlasResolution);
}

void Renderer3D::SetMaterialSamplerSettings(const bool repeatEnabled, const float maxAnisotropy) noexcept {
    SetMaterialSamplerWrap(repeatEnabled ? SamplerWrap::Repeat : SamplerWrap::ClampToEdge, maxAnisotropy);
}

void Renderer3D::SetMaterialSamplerWrap(const SamplerWrap wrapMode, const float maxAnisotropy) noexcept {
    const float sanitizedAnisotropy =
        std::isfinite(maxAnisotropy) ? std::clamp(maxAnisotropy, 1.0F, 16.0F) : 1.0F;
    if (m_impl->materialTextureWrap == wrapMode &&
        std::abs(m_impl->materialMaxAnisotropy - sanitizedAnisotropy) <= 1.0e-3F &&
        m_impl->materialRepeatSampler != kInvalidSamplerHandle) {
        return;
    }
    m_impl->materialTextureWrap = wrapMode;
    m_impl->materialMaxAnisotropy = sanitizedAnisotropy;
    m_impl->RebuildMaterialRepeatSampler();
}

void Renderer3D::SetCullingSettings(const CullingSettings& settings) noexcept {
    m_impl->cullingSettings = settings;
}

void Renderer3D::SetShadingMode(const std::int32_t shadingMode) noexcept {
    m_impl->shadingMode = std::clamp(shadingMode, 0, 4);
}

void Renderer3D::SetMeshUploadBudget(const std::size_t meshesPerFrame) noexcept {
    m_impl->meshUploadBudget = meshesPerFrame;
}

void Renderer3D::SetScalabilityMode(const std::int32_t scalabilityMode) noexcept {
    const std::int32_t clampedLevel = std::clamp(scalabilityMode, 0, 3);
    m_impl->scalabilityMode = clampedLevel;
    if (clampedLevel == 0) {
        m_impl->postProcessSettings.ssaoQuality = 0U;
        m_impl->postProcessSettings.ssaoBlurEnabled = false;
        m_impl->postProcessSettings.bloomEnabled = false;
        m_impl->postProcessSettings.contactShadowsEnabled = false;
        m_impl->postProcessSettings.ssrEnabled = false;
        m_impl->shadowPcfKernelRadius = 0;
        m_impl->activeMaxInstancesPerFrame = 16'384U;
        m_impl->activeMaxParticleGpuDrawCommands = 4'096U;
        m_impl->activeMaxLightsPerFrame = 4U;
        m_impl->activeMaxClusteredLights = 16U;
        m_impl->postProcessSettings.temporalAAEnabled = false;
        m_impl->postProcessSettings.orderIndependentTransparencyEnabled = false;
        m_impl->postProcessSettings.froxelFogEnabled = false;
        m_impl->postProcessSettings.computeSsrEnabled = false;
        m_impl->postProcessSettings.gBufferEnabled = false;
    } else if (clampedLevel == 1) {
        m_impl->postProcessSettings.ssaoQuality = 1U;
        m_impl->postProcessSettings.ssaoBlurEnabled = true;
        m_impl->postProcessSettings.bloomEnabled = true;
        m_impl->postProcessSettings.contactShadowsEnabled = false;
        m_impl->postProcessSettings.ssrEnabled = false;
        m_impl->shadowPcfKernelRadius = 1;
        m_impl->activeMaxInstancesPerFrame = 65'536U;
        m_impl->activeMaxParticleGpuDrawCommands = 16'384U;
        m_impl->activeMaxLightsPerFrame = 8U;
        m_impl->activeMaxClusteredLights = 64U;
    } else if (clampedLevel == 2) {
        m_impl->postProcessSettings.ssaoQuality = 2U;
        m_impl->postProcessSettings.ssaoBlurEnabled = true;
        m_impl->postProcessSettings.bloomEnabled = true;
        m_impl->shadowPcfKernelRadius = 2;
        m_impl->activeMaxInstancesPerFrame = 131'072U;
        m_impl->activeMaxParticleGpuDrawCommands = kMaximumParticleGpuDrawCommands;
        m_impl->activeMaxLightsPerFrame = 12U;
        m_impl->activeMaxClusteredLights = 128U;
    } else {
        m_impl->postProcessSettings.ssaoQuality = 2U;
        m_impl->postProcessSettings.ssaoBlurEnabled = true;
        m_impl->postProcessSettings.bloomEnabled = true;
        m_impl->postProcessSettings.ssrMaxSteps =
            std::max(m_impl->postProcessSettings.ssrMaxSteps, 64U);
        m_impl->postProcessSettings.contactShadowStepCount =
            std::max(m_impl->postProcessSettings.contactShadowStepCount, 12U);
        m_impl->shadowPcfKernelRadius = 2;
        m_impl->activeMaxInstancesPerFrame = kMaximumInstancesPerFrame;
        m_impl->activeMaxLightsPerFrame = kMaxLights;
        m_impl->activeMaxClusteredLights = kMaxClusteredLights;
        m_impl->activeMaxParticleGpuDrawCommands = kMaximumParticleGpuDrawCommands;
    }
}

void Renderer3D::SetRendererProfile(const Platform::RendererProfile profile) noexcept {
    const RenderDeviceCapabilities caps = m_impl->renderDevice.GetCapabilities();
    const RendererProfileResolution resolved = ResolveEffectiveRendererProfile(profile, caps);
    const Platform::RendererProfile previousEffective = m_impl->rendererProfileResolution.effective;
    const TextureFormat previousColorFormat =
        SceneColorTargetFormat(m_impl->renderDevice, previousEffective);
    m_impl->rendererProfileResolution = resolved;
    if (resolved.fallbackApplied) {
        AE_WARNING("Renderer3D: requested {} renderer fell back to {} ({})",
                    Platform::GetRendererProfileDisplayName(resolved.requested),
                    Platform::GetRendererProfileDisplayName(resolved.effective),
                    resolved.fallbackReason);
    }

    if (resolved.effective == Platform::RendererProfile::Compatibility) {
        m_impl->scalabilityMode = 0;
        m_impl->shadowPcfKernelRadius = 0;
        m_impl->EnsureShadowMapResolution(512U);
        m_impl->activeMaxLightsPerFrame = 4U;
        m_impl->activeMaxClusteredLights = 16U;
        m_impl->activeMaxInstancesPerFrame = 16'384U;
        m_impl->activeMaxParticleGpuDrawCommands = 4'096U;
        m_impl->postProcessSettings.ssaoEnabled = false;
        m_impl->postProcessSettings.ssaoQuality = 0U;
        m_impl->postProcessSettings.ssaoBlurEnabled = false;
        m_impl->postProcessSettings.bloomEnabled = false;
        m_impl->postProcessSettings.contactShadowsEnabled = false;
        m_impl->postProcessSettings.ssrEnabled = false;
        m_impl->postProcessSettings.temporalAAEnabled = false;
        m_impl->postProcessSettings.orderIndependentTransparencyEnabled = false;
        m_impl->postProcessSettings.clusteredLightingEnabled = false;
        m_impl->postProcessSettings.froxelFogEnabled = false;
        m_impl->postProcessSettings.computeSsrEnabled = false;
        m_impl->postProcessSettings.gBufferEnabled = false;
    } else if (resolved.effective == Platform::RendererProfile::Mobile) {
        m_impl->scalabilityMode = 1;
        m_impl->shadowPcfKernelRadius = 1;
        m_impl->EnsureShadowMapResolution(1024U);
        m_impl->activeMaxLightsPerFrame = 8U;
        m_impl->activeMaxClusteredLights = 64U;
        m_impl->activeMaxInstancesPerFrame = 65'536U;
        m_impl->activeMaxParticleGpuDrawCommands = 16'384U;
        m_impl->postProcessSettings.ssaoEnabled = false;
        m_impl->postProcessSettings.ssaoQuality = 0U;
        m_impl->postProcessSettings.ssaoBlurEnabled = false;
        m_impl->postProcessSettings.bloomEnabled = false;
        m_impl->postProcessSettings.contactShadowsEnabled = false;
        m_impl->postProcessSettings.ssrEnabled = false;
        m_impl->postProcessSettings.temporalAAEnabled = false;
        m_impl->postProcessSettings.orderIndependentTransparencyEnabled = false;
        m_impl->postProcessSettings.clusteredLightingEnabled = false;
        m_impl->postProcessSettings.froxelFogEnabled = false;
        m_impl->postProcessSettings.computeSsrEnabled = false;
        m_impl->postProcessSettings.gBufferEnabled = false;
    } else {
        m_impl->scalabilityMode = 2;
        m_impl->shadowPcfKernelRadius = 2;
        m_impl->EnsureShadowMapResolution(2048U);
        m_impl->activeMaxLightsPerFrame = kMaxLights;
        m_impl->activeMaxClusteredLights = kMaxClusteredLights;
        m_impl->activeMaxInstancesPerFrame = kMaximumInstancesPerFrame;
        m_impl->activeMaxParticleGpuDrawCommands = kMaximumParticleGpuDrawCommands;
        m_impl->postProcessSettings.ssaoEnabled = true;
        m_impl->postProcessSettings.ssaoQuality = 1U;
        m_impl->postProcessSettings.ssaoBlurEnabled = true;
        m_impl->postProcessSettings.bloomEnabled = true;
        m_impl->postProcessSettings.froxelFogEnabled = true;
        m_impl->postProcessSettings.computeSsrEnabled = true;
        m_impl->postProcessSettings.gBufferEnabled = true;
        m_impl->postProcessSettings.clusteredLightingEnabled =
            caps.storageBuffers != RenderFeatureSupport::Unsupported;
        if (m_impl->wboitLitProgram == nullptr &&
            caps.halfFloatColorTargets != RenderFeatureSupport::Unsupported) {
            Shader::ShaderProgramDesc wboitLitDesc;
            wboitLitDesc.virtualFilePath = std::string(Shader::BuiltIn::kLitShadowed3DVirtualPath);
            wboitLitDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kLitShadowed3DSource);
            wboitLitDesc.vertexLayout = MeshVertexLayout();
            wboitLitDesc.vertexStride = static_cast<std::uint32_t>(sizeof(Asset::MeshVertex));
            wboitLitDesc.depthTestEnabled = true;
            wboitLitDesc.depthWriteEnabled = false;
            wboitLitDesc.blendMode = PipelineBlendMode::Additive;
            wboitLitDesc.cullMode = CullMode::None;
            wboitLitDesc.extraDefines.emplace_back("AE_WBOIT", "1");
            wboitLitDesc.debugName = "LitWBOIT";
            m_impl->wboitLitProgram = m_impl->shaderManager.CreateProgram(wboitLitDesc);
        }
    }

    if (previousEffective != resolved.effective) {
        m_impl->EnsureDefaultLitProgramsForProfile(resolved.effective);
        m_impl->materialCache.clear();
    }
    if (SceneColorTargetFormat(m_impl->renderDevice, resolved.effective) != previousColorFormat) {
        m_impl->RecreateTargetSetsForProfileFormatChange();
    }
}

RendererProfileResolution Renderer3D::GetRendererProfileResolution() const noexcept {
    return m_impl->rendererProfileResolution;
}

void Renderer3D::SetSceneClearColor(const std::array<float, 4U>& color) noexcept {
    for (const float channel : color) {
        if (!std::isfinite(channel) || channel < 0.0F || channel > 1.0F) {
            return;
        }
    }
    m_impl->sceneClearColor = color;
}

void Renderer3D::SetUIRuntime(const UI::UIRuntime* const uiRuntime) noexcept {
    m_impl->uiRuntimeForFrame = uiRuntime;
}

void Renderer3D::SetVfxDrawList(const VfxDrawList* const vfxDrawList) noexcept {
    m_impl->vfxDrawListForFrame = vfxDrawList;
}

void Renderer3D::SetStudioFloor(const std::optional<StudioFloorSettings>& settings) noexcept {
    m_impl->studioFloorSettings = settings;
}

void Renderer3D::SetPhysicsInterpolationAlpha(const float alpha) noexcept {
    // Stored on the visibility set because that is where it is consumed - the build applies the
    // blend once, rather than each of the frame's four culls redoing it and risking the shadow
    // cascades disagreeing with the main view about where an object is.
    //
    // Clamped rather than rejected: a timer that overshoots after a long frame should keep
    // drawing, and a non-finite value would otherwise reach a matrix compose.
    const float sanitized = std::isfinite(alpha) ? (alpha < 0.0F ? 0.0F : (alpha > 1.0F ? 1.0F : alpha)) : 0.0F;
    m_impl->visibilitySet.physicsInterpolationAlpha = sanitized;
}

SceneDepthExport Renderer3D::GetLastSceneDepth() const noexcept {
    return m_impl->lastSceneDepth;
}

Renderer3DFrameDiagnostics Renderer3D::GetLastFrameDiagnostics() const noexcept {
    Renderer3DFrameDiagnostics diagnostics = m_impl->lastFrameDiagnostics;
    // Read off the material cache rather than incremented at every insert/erase site: the cache is
    // the one place that knows, for every resolved material, whether its program came from the
    // graph or from the plain-lit fallback - and why, so "the graph does nothing" is answerable.
    std::size_t usingGraph = 0U;
    std::size_t fallbacks = 0U;
    std::size_t compileFailures = 0U;
    for (const auto& entry : m_impl->materialCache) {
        if (entry.second.shaderGraphGuid != Asset::kInvalidAssetGuid) {
            ++usingGraph;
        } else if (entry.second.assignedGraphGuid != Asset::kInvalidAssetGuid) {
            ++fallbacks;
            if (entry.second.graphCompileFailed) {
                ++compileFailures;
            }
        }
    }
    diagnostics.materialsUsingGraph = usingGraph;
    diagnostics.materialGraphFallbacks = fallbacks;
    diagnostics.materialGraphCompileFailures = compileFailures;
    return diagnostics;
}

} // namespace AE::Render
