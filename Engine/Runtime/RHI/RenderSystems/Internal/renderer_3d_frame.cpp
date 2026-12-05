// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "renderer_3d_impl.h"

namespace AE::Render {

void Renderer3D::RenderFrame(Scene::IEntityManager& entityManager, Scene::Entity cameraEntity) {
    Core::ScopedDiagnosticSpan renderFrameSpan(
        !m_impl->probeCaptureViewActive ? Core::ProfilerCapture::GetGlobalCapture() : nullptr,
        Core::DiagnosticCategory::Render, "Renderer3D::RenderFrame", 0U,
        m_impl->gpuTimingFrame + 1U);
    if (!m_impl->probeCaptureViewActive) {
        const std::uint64_t presentEpoch = m_impl->renderDevice.GetPresentEpoch();
        if (presentEpoch != m_impl->lastPoolResetPresentEpoch) {
            m_impl->lastPoolResetPresentEpoch = presentEpoch;
            m_impl->nextInstancePassBufferIndex = 0U;
            m_impl->nextInstanceBaseBufferIndex = 0U;
            m_impl->nextUiVertexBufferIndex = 0U;
        }
        CaptureUIViews(entityManager, cameraEntity);
        CaptureSceneCaptures(entityManager, cameraEntity);
    }
    const bool capturingProbe = m_impl->probeCaptureViewActive;
    if (!capturingProbe) {
        m_impl->lastFrameDiagnostics = Renderer3DFrameDiagnostics{};
        m_impl->deferredMeshesThisFrame.clear();
        // Reset here, not beside the main pass: the shadow cascades are recorded BEFORE it, so a reset
        // at the main pass would discard the count this counter exists to report.
        m_impl->shadowInstancedDrawCallsThisFrame = 0U;
        m_impl->indirectInstancedDrawCallsThisFrame = 0U;
        m_impl->nextIndirectCullIndex = 0U;
        m_impl->lastFrameDiagnostics.renderTargetWidth = m_impl->targetWidth;
        m_impl->lastFrameDiagnostics.renderTargetHeight = m_impl->targetHeight;
    }
    if (m_impl->colorTarget == kInvalidTextureHandle || m_impl->depthTarget == kInvalidTextureHandle) {
        return;
    }
    const Scene::CameraComponent& camera =
        entityManager.GetComponent<Scene::CameraComponent>(cameraEntity);
    const bool cameraValid = Scene::IsCameraComponentValid(camera);
    AE_ASSERT(cameraValid);
    if (!cameraValid) {
        AE_ERROR("Renderer3D: RenderFrame received invalid camera parameters");
        return;
    }
    const Scene::WorldTransformComponent& cameraWorldTransform =
        entityManager.GetComponent<Scene::WorldTransformComponent>(cameraEntity);
    Math::Quaternion normalizedCameraRotation;
    const bool cameraTransformValid =
        Math::IsFinite(cameraWorldTransform.worldPosition) &&
        Math::TryNormalize(cameraWorldTransform.worldRotation, normalizedCameraRotation);
    AE_ASSERT(cameraTransformValid);
    if (!cameraTransformValid) {
        AE_ERROR("Renderer3D: RenderFrame received an invalid camera world transform");
        return;
    }
    if (m_impl->targetWidth == 0U || m_impl->targetHeight == 0U) {
        AE_ERROR("Renderer3D: RenderFrame cannot render to a zero-sized target");
        return;
    }
    if (!capturingProbe) {
        CaptureDueReflectionProbes(entityManager, cameraEntity);
        m_impl->lastFrameDiagnostics = Renderer3DFrameDiagnostics{};
        m_impl->deferredMeshesThisFrame.clear();
        m_impl->shadowInstancedDrawCallsThisFrame = 0U;
        m_impl->indirectInstancedDrawCallsThisFrame = 0U;
        m_impl->nextIndirectCullIndex = 0U;
        m_impl->lastFrameDiagnostics.renderTargetWidth = m_impl->targetWidth;
        m_impl->lastFrameDiagnostics.renderTargetHeight = m_impl->targetHeight;
    } else {
        m_impl->ClearBoundReflectionProbe();
    }
    const float aspectRatio = static_cast<float>(m_impl->targetWidth) / static_cast<float>(m_impl->targetHeight);
    const bool aspectRatioValid = std::isfinite(aspectRatio) && aspectRatio > 0.0F;
    AE_ASSERT(aspectRatioValid);
    if (!aspectRatioValid) {
        AE_ERROR("Renderer3D: RenderFrame computed an invalid target aspect ratio");
        return;
    }
    m_impl->environmentFrame = Scene::ResolveWorldEnvironmentFrame(entityManager, m_impl->ambientColor);
    // The sky's clock. Advanced here, after the environment is resolved, rather than in the sky
    // pass: a frame that skips the sky - a probe capture, a frame with no environment - must not
    // stop time for the next one that draws it, and a sky told not to animate must not advance.
    // The timestamp is recorded either way, so freezing and resuming does not accumulate the
    // elapsed time into one jump.
    {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (m_impl->skyClockLast.time_since_epoch().count() != 0 && m_impl->environmentFrame.skyAnimated) {
            const float elapsed = std::chrono::duration<float>(now - m_impl->skyClockLast).count();
            // Clamped: a breakpoint, a stall or a window drag must not teleport the clouds across
            // the sky on the frame the program resumes.
            m_impl->skyTimeSeconds += std::clamp(elapsed, 0.0F, 0.1F);
        }
        m_impl->skyClockLast = now;
        // The graph clock is its own: a Time node in a material graph keeps counting whether or not
        // the sky animates, and it is what `uGraphTime` receives.
        if (m_impl->graphClockLast.time_since_epoch().count() != 0) {
            const float elapsed = std::chrono::duration<float>(now - m_impl->graphClockLast).count();
            m_impl->graphTimeSeconds += std::clamp(elapsed, 0.0F, 0.1F);
        }
        m_impl->graphClockLast = now;
    }
    // Editor preview environment, applied strictly in the gap a real WorldEnvironment would fill.
    // The check is on the RESOLVED frame rather than on the injected value so a scene that gains a
    // WorldEnvironment mid-frame immediately takes priority, with no editor bookkeeping to reset.
    const bool usingPreviewEnvironment =
        !m_impl->environmentFrame.hasEnvironment && m_impl->previewEnvironment.has_value();
    if (usingPreviewEnvironment) {
        m_impl->environmentFrame = *m_impl->previewEnvironment;
    }
    const bool isOrthographic =
        !capturingProbe && camera.projection == Scene::CameraProjectionMode::Orthographic;
    const float orthoHalfHeight = isOrthographic ? camera.orthographicSize : 0.0F;
    const Asset::AssetGuid previousSkyTextureGuid = m_impl->skyTextureGuid;
    m_impl->skyTextureGuid = Asset::kInvalidAssetGuid;
    m_impl->skyTextureHandle = kInvalidTextureHandle;
    m_impl->skyTextureEnabled = false;
    if (!m_impl->environmentFrame.skyAssetPath.empty()) {
        m_impl->skyTextureGuid = m_impl->assetDatabase.Register(m_impl->environmentFrame.skyAssetPath);
        const std::optional<TextureHandle> resolvedSkyTexture =
            m_impl->ResolveTextureGpuHandle(m_impl->skyTextureGuid, kInvalidTextureHandle);
        if (resolvedSkyTexture.has_value() && *resolvedSkyTexture != kInvalidTextureHandle) {
            m_impl->skyTextureHandle = *resolvedSkyTexture;
            m_impl->skyTextureEnabled = true;
        }
    }
    const Asset::AssetGuid previousLutTextureGuid = m_impl->lutTextureGuid;
    m_impl->lutTextureGuid = Asset::kInvalidAssetGuid;
    m_impl->lutTextureHandle = kInvalidTextureHandle;
    m_impl->lutTextureEnabled = false;
    if (m_impl->environmentFrame.lutEnabled && !m_impl->environmentFrame.lutAssetPath.empty()) {
        m_impl->lutTextureGuid = m_impl->assetDatabase.Register(m_impl->environmentFrame.lutAssetPath);
        const std::optional<TextureHandle> resolvedLutTexture =
            m_impl->ResolveTextureGpuHandle(m_impl->lutTextureGuid, kInvalidTextureHandle);
        if (resolvedLutTexture.has_value() && *resolvedLutTexture != kInvalidTextureHandle) {
            m_impl->lutTextureHandle = *resolvedLutTexture;
            m_impl->lutTextureEnabled = true;
        }
    }
    if (previousSkyTextureGuid != m_impl->skyTextureGuid || previousLutTextureGuid != m_impl->lutTextureGuid) {
        m_impl->EvictUnreferencedTextureCacheEntries();
    }
    Math::Matrix4x4 viewProjection{};
    const bool clipSpaceYDown =
        m_impl->renderDevice.GetBackendName().find("Vulkan") != std::string_view::npos;
    Math::Vector3 viewPosition{};
    Math::Quaternion viewRotation = normalizedCameraRotation;
    if (capturingProbe) {
        if (!Math::TryNormalize(m_impl->probeCaptureRotation, viewRotation)) {
            AE_ERROR("Renderer3D: probe capture rotation is invalid");
            return;
        }
        viewPosition = m_impl->probeCapturePosition;
        m_impl->humanEyeEnabled = false;
        m_impl->humanEyeCenterScale = 1.0F;
        m_impl->environmentCameraNear = m_impl->probeCaptureNear;
        m_impl->environmentCameraFar = m_impl->probeCaptureFar;
        viewProjection = Math::Matrix4x4::Perspective(m_impl->probeCaptureFovY, aspectRatio, m_impl->probeCaptureNear,
                                                            m_impl->probeCaptureFar) *
                         Math::Matrix4x4::ViewFromPositionAndRotation(viewPosition, viewRotation);
        if (clipSpaceYDown) {
            viewProjection = FlipProjectionClipY(viewProjection);
        }
        m_impl->skyTanHalfFov = std::tan(m_impl->probeCaptureFovY * 0.5F);
    } else {
        const float physicalExposureScale = Scene::ComputePhysicalCameraExposure(camera);
        m_impl->environmentFrame.exposure *= physicalExposureScale;
        m_impl->lastFrameDiagnostics.physicalExposureScale = physicalExposureScale;
        m_impl->humanEyeEnabled = camera.projection == Scene::CameraProjectionMode::HumanEye;
        m_impl->humanEyeCenterScale =
            m_impl->humanEyeEnabled ? Scene::HumanEyeCenterScale(aspectRatio) : 1.0F;
        m_impl->environmentCameraNear = camera.nearPlane;
        m_impl->environmentCameraFar = camera.farPlane;
        viewProjection = m_impl->cameraSystem.ComputeViewProjection(entityManager, cameraEntity, aspectRatio);
        if (clipSpaceYDown) {
            viewProjection = FlipProjectionClipY(viewProjection);
        }
        viewPosition = m_impl->cameraSystem.GetWorldPosition(entityManager, cameraEntity);
        m_impl->lastSceneDepth = SceneDepthExport{};
        if (Math::TryInverse(viewProjection, m_impl->lastSceneDepth.inverseViewProjection)) {
            m_impl->lastSceneDepth.valid = m_impl->depthTarget != kInvalidTextureHandle;
            m_impl->lastSceneDepth.depthTexture = m_impl->depthTarget;
            m_impl->lastSceneDepth.width = m_impl->targetWidth;
            m_impl->lastSceneDepth.height = m_impl->targetHeight;
        }
        const float skyFovY = camera.projection == Scene::CameraProjectionMode::Orthographic
                                  ? 60.0F
                                  : Scene::VerticalFieldOfViewDegrees(camera, aspectRatio);
        m_impl->skyTanHalfFov = std::tan(skyFovY * (Math::kPi / 360.0F));
    }
    const bool motionBlurHistoryReady =
        !capturingProbe && m_impl->motionBlurHistoryValid &&
        m_impl->previousMotionBlurCameraEntity == cameraEntity &&
        std::fabs(m_impl->previousMotionBlurAspect - aspectRatio) <= 1.0e-4F;
    const Math::Matrix4x4 previousMotionBlurViewProjection =
        motionBlurHistoryReady ? m_impl->previousMotionBlurViewProjection : viewProjection;
    m_impl->humanEyeTexelX = 1.0F / static_cast<float>(m_impl->targetWidth);
    m_impl->humanEyeTexelY = 1.0F / static_cast<float>(m_impl->targetHeight);
    m_impl->environmentAspect = aspectRatio;
    m_impl->skyCameraRight = Math::RotateVector(viewRotation, Math::Vector3{1.0F, 0.0F, 0.0F});
    m_impl->skyCameraUp = Math::RotateVector(viewRotation, Math::Vector3{0.0F, 1.0F, 0.0F});
    m_impl->skyCameraForward = Math::RotateVector(viewRotation, Math::Vector3{0.0F, 0.0F, -1.0F});
    m_impl->lastFrameDiagnostics.primitiveProgramReady =
        m_impl->defaultLitMaterialResources.program != nullptr &&
        m_impl->defaultLitMaterialResources.program->IsValid();
    m_impl->lastFrameDiagnostics.particleProgramReady = m_impl->particleProgram->IsValid();
    m_impl->lastFrameDiagnostics.toneMappingProgramReady = m_impl->toneMappingProgram->IsValid();

    const Math::Frustum frustum = m_impl->cameraSystem.ExtractFrustum(viewProjection);
    // SSAO reconstructs view-space position from depth using only the projection step (see
    // ssao.glsl's doc comment) - a singular projection (never expected in practice for a valid
    // perspective camera) just means SSAO is skipped this frame, not a fatal error.
    Math::Matrix4x4 projection =
        capturingProbe
            ? Math::Matrix4x4::Perspective(m_impl->probeCaptureFovY, aspectRatio, m_impl->probeCaptureNear,
                                                 m_impl->probeCaptureFar)
            : m_impl->cameraSystem.ComputeProjectionMatrix(entityManager, cameraEntity, aspectRatio);
    if (clipSpaceYDown) {
        projection = FlipProjectionClipY(projection);
    }
    Math::Matrix4x4 inverseProjection{};
    const bool projectionInvertible = Math::TryInverse(projection, inverseProjection);
    // Selected by contribution at the camera, not by whichever four the ECS happened to visit
    // first. The old order was not merely arbitrary - it could change when an unrelated entity was
    // created or destroyed, so a light could vanish from the player's face for no visible reason.
    const LightList lights =
        m_impl->lightSystem.ExtractActiveLightsForView(entityManager, viewPosition);
    m_impl->environmentCameraPosition = viewPosition;
    m_impl->sunEnergy = 0.0F;
    m_impl->sunVolumetricFogEnergy = 0.0F;
    m_impl->sunDirection = Math::Normalize(Math::Vector3{0.35F, 0.80F, 0.48F});
    m_impl->sunColor = Math::Vector3{1.0F, 1.0F, 1.0F};
    m_impl->sunDiscAngularDiameterDegrees = 0.0F;
    m_impl->sunDiscIntensity = 0.0F;
    m_impl->sunDiscLimbDarkening = 0.0F;
    const LightData* fallbackInternalDirectional = nullptr;
    for (const LightData& light : lights) {
        if (light.type != Scene::LightType::Directional || light.intensity <= 0.0F) {
            continue;
        }
        const Math::Vector3 incoming = Math::Vector3{-light.direction.x, -light.direction.y, -light.direction.z};
        if (!Math::IsFinite(incoming) || Math::LengthSquared(incoming) < 1.0e-8F) {
            continue;
        }
        if (light.isEditorInternal) {
            if (fallbackInternalDirectional == nullptr) {
                fallbackInternalDirectional = &light;
            }
            continue;
        }
        m_impl->sunDirection = Math::Normalize(incoming);
        m_impl->sunColor = Math::ToVector3(light.color);
        m_impl->sunEnergy = light.intensity;
        m_impl->sunDiscAngularDiameterDegrees = light.discAngularDiameterDegrees;
        m_impl->sunDiscIntensity = light.discIntensity;
        m_impl->sunDiscLimbDarkening = light.discLimbDarkening;
        m_impl->sunVolumetricFogEnergy = light.volumetricFogEnergy;
        fallbackInternalDirectional = nullptr;
        break;
    }
    if (fallbackInternalDirectional != nullptr) {
        const Math::Vector3 incoming = Math::Vector3{-fallbackInternalDirectional->direction.x,
                                                          -fallbackInternalDirectional->direction.y,
                                                          -fallbackInternalDirectional->direction.z};
        const bool previewSunDisc = fallbackInternalDirectional->castsShadows;
        m_impl->sunDirection = Math::Normalize(incoming);
        m_impl->sunColor = Math::ToVector3(fallbackInternalDirectional->color);
        m_impl->sunEnergy = fallbackInternalDirectional->intensity;
        m_impl->sunDiscAngularDiameterDegrees = previewSunDisc ? 3.8F : 0.0F;
        m_impl->sunDiscIntensity = previewSunDisc ? 1.0F : 0.0F;
        m_impl->sunDiscLimbDarkening = 0.0F;
        m_impl->sunVolumetricFogEnergy = fallbackInternalDirectional->volumetricFogEnergy;
    }
    if (!(usingPreviewEnvironment && fallbackInternalDirectional != nullptr)) {
        Scene::ApplySunToWorldEnvironmentFrame(m_impl->environmentFrame, m_impl->sunDirection, m_impl->sunColor,
                                                  m_impl->sunEnergy);
    }
    m_impl->fogVolumeCount =
        Scene::CollectFogVolume3DFrames(entityManager, viewPosition, m_impl->fogVolumes);
    if (!capturingProbe) {
        m_impl->BindReflectionProbeForView(entityManager, viewPosition);
    }
    const Math::Vector3 ambientColor = m_impl->environmentFrame.ambientColor;

    // Built ONCE for the whole frame, then culled against each of the four frusta below. Before
    // this, the full extraction walk ran per frustum - three shadow cascades plus the main view -
    // re-resolving the same asset handles and recomputing the same world matrices and bounds four
    // times over to reach four different plane tests. Only the plane test ever differed.
    // Distances for LodGroup3D are measured from here. Set before the build because the build is
    // where the level is resolved and the far entities are dropped.
    m_impl->visibilitySet.cameraWorldPosition = viewPosition;
    // The debug freeze belongs to the colour view only. A reflection-probe capture renders one cube
    // face through this same path, and freezing it would submit the entire scene six times over for
    // a capture whose frustum is the point of the exercise.
    const bool frustumCullingFrozen = !capturingProbe && !m_impl->cullingSettings.frustumCullingEnabled;
    m_impl->lastFrameDiagnostics.frustumCullingFrozen = frustumCullingFrozen;
    // Set before the build, like shadowPass and viewLayerMask: this flag is per-cull state on a set
    // that survives across frames, and every cull below states its own value explicitly.
    m_impl->visibilitySet.viewLayerMask =
        capturingProbe ? m_impl->probeCaptureVisibilityLayers : 0xFFFFFFFFU;
    m_impl->visibilitySet.frustumTestsDisabled = frustumCullingFrozen;
    const LightData* const earlyShadowCaster = FindShadowCaster(lights);
    m_impl->meshRenderer.SynchronizeSpatialAcceleration(entityManager, m_impl->assetManager,
                                                           m_impl->assetDatabase);
    if (!frustumCullingFrozen && earlyShadowCaster == nullptr) {
        m_impl->meshRenderer.SetActiveCullFrustum(frustum);
    } else {
        m_impl->meshRenderer.ClearActiveCullFrustum();
    }
    m_impl->meshRenderer.BuildVisibilitySet(entityManager, m_impl->assetManager, m_impl->assetDatabase,
                                               m_impl->visibilitySet);
    m_impl->meshRenderer.ClearActiveCullFrustum();
    m_impl->lastFrameDiagnostics.placementCacheHits = m_impl->visibilitySet.placementCacheHits;
    m_impl->lastFrameDiagnostics.placementCacheMisses = m_impl->visibilitySet.placementCacheMisses;
    m_impl->lastFrameDiagnostics.visibilityClusters = m_impl->visibilitySet.clusters.size();
    m_impl->lastFrameDiagnostics.distanceCulledEntities = m_impl->visibilitySet.distanceCulledEntities;

    m_impl->ExtractPrimitiveItems(entityManager, frustum, viewPosition, frustumCullingFrozen,
                                     m_impl->primitiveItems);
    m_impl->ExtractUnmaterialedMeshItems(entityManager, frustum, viewPosition, frustumCullingFrozen,
                                            m_impl->primitiveItems);

    // Foliage / MultiMeshInstance3D extraction with active wind zone sway.
    Scene::FoliageWindZone3DComponent activeWind{};
    activeWind.enabled = false;
    entityManager.ForEach<Scene::FoliageWindZone3DComponent>(
        [&](const Scene::Entity, const Scene::FoliageWindZone3DComponent& zone) {
            if (zone.enabled && !activeWind.enabled) {
                activeWind = zone;
            }
        });
    entityManager.ForEach<Scene::WorldTransformComponent, Scene::MultiMeshInstance3DComponent>(
        [&](const Scene::Entity entity, const Scene::WorldTransformComponent& wt,
            const Scene::MultiMeshInstance3DComponent& mm) {
            if (!mm.enabled || wt.dirty || mm.meshAssetGuid == Asset::kInvalidAssetGuid || mm.instances.empty() ||
                IsHiddenInHierarchy(entityManager, entity)) {
                return;
            }
            auto handleIt = m_impl->unmaterialedMeshHandles.find(mm.meshAssetGuid);
            if (handleIt == m_impl->unmaterialedMeshHandles.end()) {
                handleIt = m_impl->unmaterialedMeshHandles
                               .emplace(mm.meshAssetGuid, m_impl->assetManager.Load<Asset::MeshAsset>(
                                                              mm.meshAssetGuid, m_impl->assetDatabase))
                               .first;
            }
            const Asset::MeshAsset* const mesh = handleIt->second.TryGet();
            if (mesh == nullptr || mesh->indices.empty()) {
                return;
            }
            Asset::AssetGuid resolvedMaterialGuid = mm.materialAssetGuid;
            if (resolvedMaterialGuid != Asset::kInvalidAssetGuid) {
                if (m_impl->assetDatabase.Resolve(resolvedMaterialGuid).empty()) {
                    resolvedMaterialGuid = Asset::kInvalidAssetGuid;
                } else if (m_impl->primitiveMaterialHandles.find(resolvedMaterialGuid) ==
                           m_impl->primitiveMaterialHandles.end()) {
                    m_impl->primitiveMaterialHandles.emplace(
                        resolvedMaterialGuid,
                        m_impl->assetManager.Load<Asset::MaterialAsset>(resolvedMaterialGuid,
                                                                              m_impl->assetDatabase));
                }
            }
            Math::Quaternion parentRot{};
            if (!Math::TryNormalize(wt.worldRotation, parentRot)) {
                return;
            }
            const Math::Matrix4x4 parentWorld =
                Math::Matrix4x4::ComposeTrs(wt.worldPosition, parentRot, wt.worldScale);
            const std::size_t maxCount =
                mm.visibleInstanceCount >= 0
                    ? std::min<std::size_t>(static_cast<std::size_t>(mm.visibleInstanceCount), mm.instances.size())
                    : mm.instances.size();
            const std::size_t drawLimit = std::min(maxCount, m_impl->activeMaxInstancesPerFrame);
            for (std::size_t i = 0U; i < drawLimit; ++i) {
                const Scene::MultiMeshInstanceTransform3D& inst = mm.instances[i];
                Math::Quaternion instRot{};
                if (!Math::TryNormalize(inst.rotation, instRot)) {
                    instRot = Math::Quaternion{};
                }
                Math::Vector3 pos = inst.position;
                if (activeWind.enabled) {
                    pos = pos + Scene::EvaluateFoliageWindDisplacement(
                                    wt.worldPosition + pos, 1.0F, m_impl->skyTimeSeconds, activeWind);
                }
                const Math::Matrix4x4 instWorld =
                    parentWorld * Math::Matrix4x4::ComposeTrs(pos, instRot, inst.scale);
                const Math::Aabb bounds = mesh->localBounds.Transform(instWorld);
                if (!frustumCullingFrozen && !frustum.Intersects(bounds)) {
                    continue;
                }
                PrimitiveRenderItem item{};
                item.worldMatrix = instWorld;
                item.baseColor = Math::Vector3{inst.customColor.r, inst.customColor.g, inst.customColor.b};
                item.materialGuid = resolvedMaterialGuid;
                item.meshGuid = mm.meshAssetGuid;
                item.mesh = mesh;
                m_impl->primitiveItems.push_back(item);
            }
        });
    if (m_impl->primitiveItems.size() > 1U) {
        std::sort(m_impl->primitiveItems.begin(), m_impl->primitiveItems.end(),
                  [](const PrimitiveRenderItem& a, const PrimitiveRenderItem& b) noexcept {
                      const bool aBlend = a.opacity < 1.0F;
                      const bool bBlend = b.opacity < 1.0F;
                      if (aBlend != bBlend) {
                          return !aBlend;
                      }
                      // Solid draws go front-to-back so the depth test rejects a hidden fragment
                      // before it is shaded - the same order RenderQueue::Sort gives the mesh layer.
                      // Grouping these by material instead left the built-in lit program's early-z
                      // with nothing to reject. Blended draws keep the material grouping: their
                      // result depends on the order they composite in, not on distance alone.
                      if (!aBlend) {
                          const bool aFinite = std::isfinite(a.sortDepth);
                          const bool bFinite = std::isfinite(b.sortDepth);
                          if (aFinite != bFinite) {
                              return aFinite;
                          }
                          if (aFinite && a.sortDepth != b.sortDepth) {
                              return a.sortDepth < b.sortDepth;
                          }
                      }
                      if (a.materialGuid != b.materialGuid) {
                          return a.materialGuid.value < b.materialGuid.value;
                      }
                      if (a.meshGuid != b.meshGuid) {
                          return a.meshGuid.value < b.meshGuid.value;
                      }
                      return static_cast<int>(a.kind) < static_cast<int>(b.kind);
                  });
    }
    m_impl->lastFrameDiagnostics.primitiveItemsExtracted = m_impl->primitiveItems.size();
    m_impl->lastFrameDiagnostics.skinnedMeshesDrawn = m_impl->skinnedMeshesThisFrame;

    const LightData* const shadowCaster = FindShadowCaster(lights);
    bool shadowsReady = !capturingProbe && shadowCaster != nullptr && m_impl->shadowProgram->IsValid() &&
                        AreShadowMapTargetsValid(m_impl->shadowMapTargets);
    ShadowCascadeMatrices lightSpaceMatrices{};
    ShadowCascadeSplits cascadeSplits{};
    std::int32_t cascadeCount = 0;
    const Platform::RendererProfile effectiveProfile = m_impl->rendererProfileResolution.effective;
    const std::size_t activeCascadeCount =
        effectiveProfile == Platform::RendererProfile::Compatibility
            ? 1U
            : (effectiveProfile == Platform::RendererProfile::Mobile
                   ? std::min<std::size_t>(2U, kShadowCascadeCount)
                   : kShadowCascadeCount);
    if (shadowsReady) {
        // The caster may keep its shadow closer than the camera sees (a sharper shadow where it
        // matters) and choose how its cascades share that distance.
        const float minShadowFar = std::min(camera.nearPlane * 2.0F, camera.farPlane);
        const float requestedShadowFar = isOrthographic && shadowCaster->shadowMaxDistance > 0.0F
                                             ? std::max(shadowCaster->shadowMaxDistance, camera.orthographicSize * 8.0F)
                                             : shadowCaster->shadowMaxDistance;
        const float shadowFar = requestedShadowFar > 0.0F
                                    ? std::clamp(requestedShadowFar, minShadowFar, camera.farPlane)
                                    : camera.farPlane;
        const float splitLambda = isOrthographic
                                      ? 0.0F
                                      : (shadowCaster->shadowSplitBlend >= 0.0F ? shadowCaster->shadowSplitBlend
                                                                                 : m_impl->shadowCascadeSplitLambda);
        cascadeSplits = ComputeCascadeSplits(camera.nearPlane, shadowFar, splitLambda);
        const bool cascadeSplitsValid = AreCascadeSplitsValid(cascadeSplits, camera.nearPlane, shadowFar);
        if (!cascadeSplitsValid) {
            AE_ERROR("Renderer3D: shadow cascade split math produced invalid output; skipping shadow cascades");
            shadowsReady = false;
        } else {
            if (activeCascadeCount < kShadowCascadeCount) {
                if (activeCascadeCount == 1U) {
                    cascadeSplits[0] = std::min(shadowFar, std::max(camera.nearPlane * 2.0F, 45.0F));
                } else {
                    cascadeSplits[0] = std::min(shadowFar * 0.25F, std::max(camera.nearPlane * 2.0F, 18.0F));
                    cascadeSplits[1] = shadowFar;
                }
            }
            const Math::Matrix4x4 lightView =
                Math::Matrix4x4::ViewFromPositionAndRotation(shadowCaster->position, shadowCaster->rotation);
            const CameraFrustumCorners cameraCorners =
                m_impl->cameraSystem.ComputeFrustumCorners(entityManager, cameraEntity, aspectRatio);
            const bool shadowViewInputsValid = IsFiniteMatrix(lightView) &&
                                               std::all_of(cameraCorners.cbegin(), cameraCorners.cend(),
                                                           [](const Math::Vector3& corner) {
                                                               return Math::IsFinite(corner);
                                                           });
            if (!shadowViewInputsValid) {
                AE_ERROR("Renderer3D: shadow view inputs are non-finite; skipping shadow cascades");
                shadowsReady = false;
            }
            float cascadeNearPlane = camera.nearPlane;
            for (std::size_t cascadeIndex = 0;
                 cascadeIndex < activeCascadeCount && shadowsReady; ++cascadeIndex) {
            const float cascadeFarPlane = cascadeSplits[cascadeIndex];
            const float nearRatio = (cascadeNearPlane - camera.nearPlane) / (camera.farPlane - camera.nearPlane);
            const float farRatio = (cascadeFarPlane - camera.nearPlane) / (camera.farPlane - camera.nearPlane);
            const CameraFrustumCorners cascadeCorners =
                ComputeCascadeFrustumCorners(cameraCorners, nearRatio, farRatio);
            const Math::Aabb fittedBounds = ComputeLightSpaceCameraBounds(cascadeCorners, lightView);
            Math::Aabb stabilizedBounds = StabilizeLightSpaceShadowBounds(
                fittedBounds, m_impl->shadowFrustumPadding, m_impl->shadowMapResolution);
            // A caster that stands outside THIS cascade's slice - nearer the sun, or in a farther
            // cascade - can still throw its shadow into this slice (a box far from the camera
            // shadowing the floor close to it). The fitted box only spans the slice itself, so
            // that caster was clipped by the near plane and culled, and the receiver showed no
            // shadow at all. Pull the near plane toward the light so those casters are drawn.
            constexpr float kShadowCasterReachMeters = 60.0F;
            stabilizedBounds.max.z += kShadowCasterReachMeters;
            const Math::Matrix4x4 lightProjection = Math::Matrix4x4::Orthographic(
                stabilizedBounds.min.x, stabilizedBounds.max.x, stabilizedBounds.min.y, stabilizedBounds.max.y,
                -stabilizedBounds.max.z, -stabilizedBounds.min.z);
            lightSpaceMatrices[cascadeIndex] = lightProjection * lightView;
            const bool cascadeBoundsValid = IsOrderedFiniteAabb(fittedBounds) &&
                                             IsOrderedFiniteAabb(stabilizedBounds) &&
                                             IsFiniteMatrix(lightProjection) &&
                                             IsFiniteMatrix(lightSpaceMatrices[cascadeIndex]);
            if (!cascadeBoundsValid) {
                AE_ERROR("Renderer3D: shadow cascade bounds produced non-finite output; skipping cascades");
                shadowsReady = false;
                break;
            }
            const Math::Frustum lightFrustum =
                m_impl->cameraSystem.ExtractFrustum(lightSpaceMatrices[cascadeIndex]);
            m_impl->visibilitySet.shadowPass = true;
            // Explicitly unfrozen: a cascade culls against its own light frustum, and freezing the
            // colour view is not a reason to draw every caster in the scene into all three maps.
            m_impl->visibilitySet.frustumTestsDisabled = false;
            m_impl->meshRenderer.CullVisibilitySetInto(m_impl->visibilitySet, lightFrustum,
                                                          m_impl->shadowQueues[cascadeIndex]);
            // Mesh order, not depth order: this cascade renders depth only, and the shadow
            // batcher merges adjacent same-mesh items. See SortForDepthOnlyPass.
            m_impl->shadowQueues[cascadeIndex].SortForDepthOnlyPass();
            m_impl->CollectShadowPrimitiveDraws(entityManager, lightFrustum,
                                                   m_impl->shadowPrimitiveQueues[cascadeIndex]);
                cascadeNearPlane = cascadeFarPlane;
            }
            if (shadowsReady) {
                cascadeCount = static_cast<std::int32_t>(activeCascadeCount);
            } else {
                cascadeSplits = ShadowCascadeSplits{};
                lightSpaceMatrices = ShadowCascadeMatrices{};
            }
        }
    }

    float shadowDistanceFadeRange = 0.0F;
    float shadowBias = m_impl->shadowBiasDefault * 0.025F;
    float shadowNormalBias = m_impl->shadowNormalBiasDefault;
    float shadowOpacity = 1.0F;
    std::int32_t shadowPcfKernelRadius = m_impl->shadowPcfKernelRadius;
    if (shadowCaster != nullptr) {
        if (std::isfinite(shadowCaster->shadowDistanceFadeRange) &&
            shadowCaster->shadowDistanceFadeRange >= 0.0F) {
            shadowDistanceFadeRange = shadowCaster->shadowDistanceFadeRange;
        }
        if (std::isfinite(shadowCaster->shadowBias) && shadowCaster->shadowBias >= 0.0F) {
            shadowBias = shadowCaster->shadowBias;
        }
        if (std::isfinite(shadowCaster->shadowNormalBias) && shadowCaster->shadowNormalBias >= 0.0F) {
            shadowNormalBias = shadowCaster->shadowNormalBias;
        }
        shadowOpacity = shadowCaster->shadowOpacity;
        if (shadowCaster->shadowBlur >= 0.0F && std::isfinite(shadowCaster->shadowBlur)) {
            shadowPcfKernelRadius =
                static_cast<std::int32_t>(std::clamp(std::lround(shadowCaster->shadowBlur), 0L, 2L));
        }
        if (effectiveProfile != Platform::RendererProfile::ForwardPlus) {
            shadowPcfKernelRadius = std::min(shadowPcfKernelRadius, m_impl->shadowPcfKernelRadius);
        }
    }

    // ---- Atlas shadows (spot + point) ----------------------------------------------------------
    // Planned AFTER the directional block because these lights inherit the frame's resolved bias and
    // opacity, and BEFORE the frame uniforms because the plan is what fills them. The atlas itself is
    // created on demand: 64 MiB of Depth32F is not a cost an empty scene or Compatibility profile pays.
    LightShadowPlan shadowPlan{};
    std::array<std::size_t, kMaxShadowTiles> activeShadowTiles{};
    std::size_t activeShadowTileCount = 0U;
    m_impl->spotShadowCandidatesThisFrame = 0U;
    m_impl->pointShadowCandidatesThisFrame = 0U;
    if (!capturingProbe && effectiveProfile != Platform::RendererProfile::Compatibility &&
        m_impl->shadowProgram != nullptr && m_impl->shadowProgram->IsValid()) {
        for (std::size_t lightIndex = 0; lightIndex < lights.Size(); ++lightIndex) {
            const LightData& light = lights[lightIndex];
            if (IsSpotLightShadowCandidate(light, frustum)) {
                ++m_impl->spotShadowCandidatesThisFrame;
            } else if (IsPointLightShadowCandidate(light, frustum)) {
                ++m_impl->pointShadowCandidatesThisFrame;
            }
        }
        if (m_impl->spotShadowCandidatesThisFrame > 0U ||
            m_impl->pointShadowCandidatesThisFrame > 0U) {
            if (!m_impl->shadowAtlas.has_value()) {
                m_impl->shadowAtlas.emplace(m_impl->renderDevice);
                if (m_impl->shadowAtlas->GetAtlasTexture() == kInvalidTextureHandle) {
                    AE_WARNING("Renderer3D: could not create the {}x{} shadow atlas; atlas "
                                "shadows disabled for this device",
                                kShadowAtlasResolution, kShadowAtlasResolution);
                }
            }
            if (m_impl->shadowAtlas->GetAtlasTexture() != kInvalidTextureHandle) {
                shadowPlan = BuildLightShadowPlan(lights, frustum, *m_impl->shadowAtlas,
                                                     m_impl->shadowAtlasTileResolution);
                // Cull each tile's casters now, and drop tiles that culled nothing: an empty tile
                // still holds the frame clear's 1.0, which the shader reads as "fully lit", so the
                // pass would cost a draw-less render pass and change nothing.
                for (std::size_t planSlot = 0; planSlot < shadowPlan.count; ++planSlot) {
                    const LightShadowAssignment& assignment = shadowPlan.assignments[planSlot];
                    const Math::Frustum lightFrustum =
                        m_impl->cameraSystem.ExtractFrustum(assignment.lightViewProjection);
                    m_impl->visibilitySet.shadowPass = true;
                    m_impl->visibilitySet.frustumTestsDisabled = false;
                    m_impl->meshRenderer.CullVisibilitySetInto(m_impl->visibilitySet, lightFrustum,
                                                                  m_impl->shadowAtlasQueues[planSlot]);
                    m_impl->shadowAtlasQueues[planSlot].SortForDepthOnlyPass();
                    m_impl->CollectShadowPrimitiveDraws(entityManager, lightFrustum,
                                                           m_impl->shadowAtlasPrimitiveQueues[planSlot]);
                    if (m_impl->shadowAtlasQueues[planSlot].opaqueItems.empty() &&
                        m_impl->shadowAtlasPrimitiveQueues[planSlot].empty()) {
                        continue;
                    }
                    activeShadowTiles[activeShadowTileCount++] = planSlot;
                }
            }
        }
    }
    m_impl->lastFrameDiagnostics.spotShadowCandidates = m_impl->spotShadowCandidatesThisFrame;
    m_impl->lastFrameDiagnostics.pointShadowCandidates = m_impl->pointShadowCandidatesThisFrame;
    m_impl->lastFrameDiagnostics.shadowAtlasTileResolution =
        activeShadowTileCount > 0U ? shadowPlan.tileResolution : 0U;

    // Tiles that survived the caster cull, split by light type for the diagnostics.
    std::size_t activeSpotShadowTileCount = 0U;
    std::size_t activePointShadowTileCount = 0U;
    for (std::size_t activeIndex = 0; activeIndex < activeShadowTileCount; ++activeIndex) {
        const LightShadowAssignment& assignment = shadowPlan.assignments[activeShadowTiles[activeIndex]];
        if (assignment.isPoint) {
            ++activePointShadowTileCount;
        } else {
            ++activeSpotShadowTileCount;
        }
    }
    m_impl->lastFrameDiagnostics.spotShadowTilesActive = activeSpotShadowTileCount;
    m_impl->lastFrameDiagnostics.pointShadowTilesActive = activePointShadowTileCount;

    const bool taaActive =
        !capturingProbe && m_impl->postProcessSettings.temporalAAEnabled &&
        m_impl->taaResolveProgram != nullptr && m_impl->taaResolveProgram->IsValid() &&
        m_impl->EnsureTaaTargets();
    const Math::Matrix4x4 renderViewMatrix =
        Math::Matrix4x4::ViewFromPositionAndRotation(viewPosition, viewRotation);
    const Math::Matrix4x4 effectiveViewProjection =
        taaActive ? (ApplyTaaProjectionJitter(projection, m_impl->taaFrameIndex,
                                                 m_impl->targetWidth, m_impl->targetHeight) *
                     renderViewMatrix)
                  : viewProjection;

    FrameUniforms frameUniforms{
        effectiveViewProjection,
        viewPosition,
        lights,
        ambientColor,
        m_impl->environmentFrame.skyAmbient,
        m_impl->environmentFrame.groundAmbient,
        m_impl->environmentFrame.ambientSource,
        m_impl->skyTextureHandle,
        m_impl->environmentFrame.ambientSource == Scene::WorldEnvironmentAmbientSource::EnvironmentMap &&
            m_impl->skyTextureEnabled,
        lightSpaceMatrices,
        cascadeSplits,
        cascadeCount,
        m_impl->shadowCascadeBlendRatio,
        shadowDistanceFadeRange,
        shadowBias,
        shadowNormalBias,
        shadowOpacity,
        shadowPcfKernelRadius};

    frameUniforms.skyReflectionsLinked = m_impl->environmentFrame.skyReflectionsLinked;
    frameUniforms.graphTimeSeconds = m_impl->graphTimeSeconds;
    frameUniforms.skyReflectionSky = m_impl->environmentFrame.reflectionSky;
    frameUniforms.skyReflectionHorizon = m_impl->environmentFrame.reflectionHorizon;
    frameUniforms.skyReflectionGround = m_impl->environmentFrame.reflectionGround;
    frameUniforms.isOrthographic = isOrthographic;
    frameUniforms.activeLightCap = m_impl->activeMaxLightsPerFrame;
    frameUniforms.cameraForward = m_impl->skyCameraForward;
    frameUniforms.clusterNear = m_impl->environmentCameraNear;
    frameUniforms.clusterFar = m_impl->environmentCameraFar;
    frameUniforms.viewportWidth = static_cast<float>(std::max<std::uint32_t>(m_impl->targetWidth, 1U));
    frameUniforms.viewportHeight = static_cast<float>(std::max<std::uint32_t>(m_impl->targetHeight, 1U));
    const Math::Color sceneGiIrradiance =
        Scene::EvaluateIndirectGI3DIrradianceAtPoint(entityManager, viewPosition);
    frameUniforms.giIndirectIrradiance =
        Math::Vector3{sceneGiIrradiance.r, sceneGiIrradiance.g, sceneGiIrradiance.b};
    frameUniforms.reflectionProbeMaxMip = m_impl->reflectionProbeMaxMip;
    if (!capturingProbe) {
        m_impl->lastFrameDiagnostics.brdfLutReady =
            (m_impl->brdfLutTexture != kInvalidTextureHandle);
        m_impl->lastFrameDiagnostics.pmremProbeMipLevels =
            m_impl->reflectionProbeMaxMip > 0.0F
                ? static_cast<std::uint32_t>(m_impl->reflectionProbeMaxMip) + 1U
                : (m_impl->reflectionProbeEnabled != 0 ? 1U : 0U);
        std::size_t areaLightCount = 0U;
        for (std::size_t lightIndex = 0U; lightIndex < lights.Size(); ++lightIndex) {
            const LightData& light = lights[lightIndex];
            if (light.type == Scene::LightType::AreaRect ||
                light.type == Scene::LightType::AreaTube) {
                ++areaLightCount;
            }
        }
        m_impl->lastFrameDiagnostics.areaLightsUploaded = areaLightCount;
    }
    {
        SphericalHarmonicsL2 sceneSh{};
        const Math::Vector3 giBounce = frameUniforms.giIndirectIrradiance;
        const Math::Vector3 skyColor = m_impl->environmentFrame.skyColor + giBounce;
        const Math::Vector3 horizonColor = m_impl->environmentFrame.horizonColor + giBounce;
        const Math::Vector3 groundColor = m_impl->environmentFrame.groundColor + giBounce;
        AccumulateShL2Sample(sceneSh, Math::Vector3{0.0F, 1.0F, 0.0F}, skyColor * 0.45F, 1.25F);
        AccumulateShL2Sample(sceneSh, Math::Vector3{0.0F, -1.0F, 0.0F}, groundColor * 0.45F, 1.25F);
        AccumulateShL2Sample(sceneSh, Math::Vector3{1.0F, 0.1F, 0.0F}, horizonColor * 0.45F, 0.85F);
        AccumulateShL2Sample(sceneSh, Math::Vector3{-1.0F, 0.1F, 0.0F}, horizonColor * 0.45F, 0.85F);
        AccumulateShL2Sample(sceneSh, Math::Vector3{0.0F, 0.1F, 1.0F}, horizonColor * 0.45F, 0.85F);
        AccumulateShL2Sample(sceneSh, Math::Vector3{0.0F, 0.1F, -1.0F}, horizonColor * 0.45F, 0.85F);
        if (m_impl->sunEnergy > 0.0F && Math::IsFinite(m_impl->sunDirection) &&
            Math::LengthSquared(m_impl->sunDirection) > 1.0e-8F) {
            AccumulateShL2Sample(sceneSh, Math::Normalize(m_impl->sunDirection),
                                 m_impl->sunColor * (m_impl->sunEnergy * 0.35F), 0.75F);
        }
        frameUniforms.giShL2 = sceneSh.coefficients;
        frameUniforms.giShEnabled = !sceneSh.IsZero();
        if (!capturingProbe) {
            m_impl->lastFrameDiagnostics.giShL2Uploaded = frameUniforms.giShEnabled;
        }
    }

    // Forward+ clustered lighting: runs whenever explicitly enabled or when the scene has more
    // active lights than the 16-slot uniform path can hold.
    if (!capturingProbe && m_impl->postProcessSettings.clusteredLightingEnabled &&
        m_impl->EnsureClusteredLightBuffers()) {
        const std::vector<LightData> clusteredLights = ExtractClusteredLightsForView(
            entityManager, viewPosition, m_impl->activeMaxClusteredLights);
        if (!clusteredLights.empty()) {
            BuildLightClusterGrid(clusteredLights, &shadowPlan, renderViewMatrix, projection,
                                     m_impl->environmentCameraNear, m_impl->environmentCameraFar,
                                     m_impl->clusteredLightGrid);
            const auto& grid = m_impl->clusteredLightGrid;
            const std::span<const std::byte> lightBytes{
                reinterpret_cast<const std::byte*>(grid.lights.data()),
                grid.lights.size() * sizeof(ClusteredGpuLight)};
            const std::span<const std::byte> cellBytes{
                reinterpret_cast<const std::byte*>(grid.cells.data()),
                grid.cells.size() * sizeof(LightClusterCell)};
            const std::uint32_t dummyIndex = 0U;
            const std::span<const std::byte> indexBytes =
                grid.lightIndices.empty()
                    ? std::span<const std::byte>{reinterpret_cast<const std::byte*>(&dummyIndex), sizeof(dummyIndex)}
                    : std::span<const std::byte>{reinterpret_cast<const std::byte*>(grid.lightIndices.data()),
                                                 grid.lightIndices.size() * sizeof(std::uint32_t)};
            if (m_impl->renderDevice.UpdateBuffer(m_impl->clusteredLightBuffer, lightBytes) &&
                m_impl->renderDevice.UpdateBuffer(m_impl->clusteredCellBuffer, cellBytes) &&
                m_impl->renderDevice.UpdateBuffer(m_impl->clusteredIndexBuffer, indexBytes)) {
                frameUniforms.clusteredLightingEnabled = true;
                m_impl->lastFrameDiagnostics.clusteredLightingPassActive = true;
                m_impl->lastFrameDiagnostics.clusteredLightsSubmitted = grid.lights.size();
            }
        }
    }

    // Indexed by uLights[] slot, which is exactly how the shader indexes its own arrays - a tile
    // for light 3 must land in slot 3 even when two other lights between them have none.
    for (std::size_t activeIndex = 0; activeIndex < activeShadowTileCount; ++activeIndex) {
        const LightShadowAssignment& assignment =
            shadowPlan.assignments[activeShadowTiles[activeIndex]];
        const std::size_t slot = assignment.shadowSlot;
        frameUniforms.lightShadowSlots[assignment.lightIndex] = static_cast<std::int32_t>(slot) + 1;
        frameUniforms.lightShadowEnabled[slot] = 1;
        // (near, far) for the shader's world-space bias conversion. See ShadowLinearDepth /
        // ShadowDepthSlope - the CPU and GPU halves of one formula, pinned together by
        // light_shadow_planner_ae_tests.cpp.
        frameUniforms.lightShadowDepthRanges[slot] =
            Math::Vector2{assignment.nearPlane, assignment.farPlane};
        if (assignment.isPoint) {
            frameUniforms.lightShadowCubeRects[slot * kPointShadowFaceCount +
                                               assignment.faceIndex] = assignment.tile.normalizedRect;
            frameUniforms.pointShadowTilesActive = true;
        } else {
            frameUniforms.lightShadowMatrices[slot] = assignment.lightViewProjection;
            frameUniforms.lightShadowTileRects[slot] = assignment.tile.normalizedRect;
        }
    }
    if (activeShadowTileCount > 0U && m_impl->shadowAtlas.has_value()) {
        frameUniforms.shadowAtlasTexture = m_impl->shadowAtlas->GetAtlasTexture();
    }

    RenderQueue& queue = m_impl->frameQueue;
    // Counted before the cull rather than inside it: CullVisibilitySetInto runs four times a
    // frame against four different frusta, and a rejection ratio averaged across a main view and
    // three much wider cascades describes none of them. This is the main view's alone.
    // Counted only when the cull will actually honour a rejection: a frozen view submits every
    // cluster, so counting the ones its frustum misses would report rejections that never happened.
    if (!frustumCullingFrozen) {
        for (const MeshVisibilitySet::CandidateCluster& cluster : m_impl->visibilitySet.clusters) {
            if (!frustum.Intersects(cluster.bounds)) {
                ++m_impl->lastFrameDiagnostics.visibilityClustersRejected;
            }
        }
    }
    m_impl->visibilitySet.shadowPass = false;
    m_impl->visibilitySet.frustumTestsDisabled = frustumCullingFrozen;
    m_impl->meshRenderer.CullVisibilitySetInto(m_impl->visibilitySet, frustum, queue);

    if (!capturingProbe && !m_impl->textureResidency.empty()) {
        std::vector<Asset::AssetGuid> residencyGuids;
        std::vector<TextureResidencyRequest> residencyRequests;
        residencyGuids.reserve(m_impl->textureResidency.size());
        residencyRequests.reserve(m_impl->textureResidency.size());
        for (const auto& [texGuid, entry] : m_impl->textureResidency) {
            if (!m_impl->textureCache.contains(texGuid)) {
                continue;
            }
            residencyGuids.push_back(texGuid);
            TextureResidencyRequest req{};
            req.width = entry.width;
            req.height = entry.height;
            req.mipLevels = entry.mipLevels;
            req.currentResidentMip = entry.residentMip;
            req.screenSizePixels = static_cast<float>(std::max(m_impl->targetWidth, m_impl->targetHeight));
            req.importance = 1.0F;
            residencyRequests.push_back(req);
        }
        if (!residencyRequests.empty()) {
            const std::vector<std::uint32_t> plannedMips =
                PlanTextureResidency(residencyRequests, TextureResidencyConfig{});
            for (std::size_t idx = 0U; idx < plannedMips.size(); ++idx) {
                auto& entry = m_impl->textureResidency[residencyGuids[idx]];
                if (plannedMips[idx] != entry.residentMip) {
                    entry.residentMip = plannedMips[idx];
                    ++m_impl->lastFrameDiagnostics.residencyMipUpdates;
                }
            }
        }
    }

    // The decal pass, run against the same frame data the mesh pass just built: the receiving
    // surfaces are already resolved, placed and bounds-transformed, so this asks where each decal's
    // volume lands rather than walking the scene a second time to find out what it landed on.
    if (!capturingProbe) {
        m_impl->decalRenderer.BuildDrawList(entityManager, m_impl->assetManager, m_impl->assetDatabase,
                                                m_impl->visibilitySet, viewPosition, frustum,
                                                kMainViewReceiverLayerMask, m_impl->decalDraws);
        BuildDecalDrawPlan(m_impl->decalDraws, m_impl->decalPlan);
        // A decal buffer the plan did not touch this frame belongs to a decal that is gone, hidden or
        // no longer painting - the same lifetime rule the skinned-mesh cache applies to its own.
        for (auto it = m_impl->decalBuffers.begin(); it != m_impl->decalBuffers.end();) {
            if (it->second.frame != m_impl->decalFrame) {
                DestroyBufferIfValid(m_impl->renderDevice, it->second.vertexBuffer);
                DestroyBufferIfValid(m_impl->renderDevice, it->second.indexBuffer);
                it = m_impl->decalBuffers.erase(it);
            } else {
                ++it;
            }
        }
        ++m_impl->decalFrame;
        m_impl->lastFrameDiagnostics.decalsConsidered = m_impl->decalDraws.decalsConsidered;
        m_impl->lastFrameDiagnostics.decalDrawsExtracted = m_impl->decalDraws.draws.size();
        m_impl->lastFrameDiagnostics.decalPatchesExtracted = m_impl->decalDraws.GetPatchCount();
        m_impl->lastFrameDiagnostics.decalTrianglesExtracted = m_impl->decalDraws.GetTriangleCount();
        m_impl->lastFrameDiagnostics.decalsWithoutReceivers = m_impl->decalDraws.decalsWithoutReceivers;
        m_impl->lastFrameDiagnostics.decalDrawsDropped = m_impl->decalPlan.drawsTruncated +
                                                         m_impl->decalPlan.drawsWithoutMaterial +
                                                         m_impl->decalPlan.drawsWithoutGeometry +
                                                         m_impl->decalPlan.drawsWithoutInverse +
                                                         m_impl->decalPlan.drawsWithoutPaint;
    }
    if (m_impl->particleRuntimeForFrame != nullptr && !capturingProbe) {
        ParticleRenderSnapshot particleSnapshot =
            ParticleRenderBridge::Extract(*m_impl->particleRuntimeForFrame);
        const std::size_t extracted = particleSnapshot.items.size();
        std::vector<Scene::Occluder3DSnapshot> occluders;
        Scene::CollectOccluder3DSnapshots(entityManager, occluders);
        std::erase_if(particleSnapshot.items, [&entityManager, &occluders, &viewPosition](
                                                  const ParticleRenderItem& item) {
            return Scene::IsWorldPartition3DDrawHidden(entityManager, item.entity) ||
                   Scene::IsVisibilityRegion3DDrawHidden(entityManager, item.entity) ||
                   Scene::IsOccluder3DPointDrawHidden(occluders, viewPosition, item.position);
        });
        if (particleSnapshot.items.size() != extracted && !particleSnapshot.truncated) {
            particleSnapshot.sourceParticleCount = particleSnapshot.items.size();
        }
        queue.AppendParticleSnapshot(particleSnapshot);
        m_impl->lastFrameDiagnostics.particleItemsExtracted = particleSnapshot.items.size();
        m_impl->lastFrameDiagnostics.particleItemsTruncated = particleSnapshot.truncated;
    }
    queue.Sort();
    // WP3: last frame's completed occlusion brackets decide which opaque items this frame skips;
    // this frame's proxies are planned from the same walk and recorded at the end of MainColor.
    // A reflection-probe capture is left alone: it is a different view with its own full list.
    if (!capturingProbe) {
        m_impl->ApplyOcclusionVerdicts(queue, frameUniforms.viewProjection,
                                          m_impl->cullingSettings.gpuOcclusionCullingEnabled);
    } else {
        m_impl->occlusionProxyDraws.clear();
    }
    ParticleDrawRecorder::RecordInto(queue, m_impl->activeMaxParticleGpuDrawCommands,
                                            m_impl->particleDrawRecording);
    m_impl->lastFrameDiagnostics.particleDrawCommandsRecorded = m_impl->particleDrawRecording.commands.size();
    m_impl->lastFrameDiagnostics.particleDrawCommandsSubmissionTruncated =
        m_impl->particleDrawRecording.truncated;
    m_impl->lastFrameDiagnostics.meshItemsExtracted = queue.opaqueItems.size() + queue.transparentItems.size();
    m_impl->lastFrameDiagnostics.invalidAssetReferences = queue.invalidAssetReferences;
    m_impl->lastFrameDiagnostics.pendingAssetLoads = queue.pendingAssetLoads;
    m_impl->lastFrameDiagnostics.failedAssetLoads = queue.failedAssetLoads;

    if (m_impl->vfxDrawListForFrame != nullptr && !capturingProbe) {
        const bool vfxZeroToOneDepth = m_impl->renderDevice.UsesZeroToOneDepthBuffer();
        m_impl->vfxFrameContext = VfxSpriteFrameContext{
            viewProjection,
            inverseProjection,
            viewPosition,
            m_impl->skyCameraRight,
            m_impl->skyCameraUp,
            m_impl->skyCameraForward,
            m_impl->depthTarget,
            m_impl->targetWidth,
            m_impl->targetHeight,
            vfxZeroToOneDepth ? 1.0F : 2.0F,
            vfxZeroToOneDepth ? 0.0F : -1.0F,
        };
        m_impl->lastFrameDiagnostics.vfxBatchesExtracted =
            m_impl->vfxDrawListForFrame->stats.batchesExtracted;
        m_impl->lastFrameDiagnostics.vfxInstancesExtracted =
            m_impl->vfxDrawListForFrame->stats.instancesExtracted;
        m_impl->lastFrameDiagnostics.vfxInstancesTruncated =
            m_impl->vfxDrawListForFrame->stats.instancesTruncated;
        m_impl->vfxSpriteRenderer.PrepareFrameBatches(
            m_impl->renderDevice, *m_impl->vfxDrawListForFrame, m_impl->vfxFrameContext);
    } else if (!capturingProbe) {
        m_impl->vfxFrameContext = VfxSpriteFrameContext{};
        m_impl->vfxSpriteRenderer.PrepareFrameBatches(
            m_impl->renderDevice, VfxDrawList{}, m_impl->vfxFrameContext);
    }

    RenderGraph& renderGraph = m_impl->renderGraph;
    renderGraph.Clear();
    // +6 resources beyond the shadow cascades at the compatibility one-level setting: color, depth,
    // SSAO, and three bloom targets. Every additional bloom scale adds three resources and four
    // passes (downsample, two blur directions, additive composite). UI and optional sky resources
    // can raise these hints; RenderGraph grows safely if they do.
    const std::size_t additionalBloomLevels =
        static_cast<std::size_t>(kMaximumBloomMipCount - kDefaultBloomMipCount);
    renderGraph.Reserve(kShadowCascadeCount + 6U + additionalBloomLevels * 3U,
                           kShadowCascadeCount + 8U + additionalBloomLevels * 4U);
    std::array<RenderGraphResourceHandle, kShadowCascadeCount> shadowResources{};
    if (shadowsReady) {
        for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
            shadowResources[cascadeIndex] = renderGraph.ImportTexture(
                m_impl->shadowMapTargets[cascadeIndex], GetRendererUniformNames().shadowPasses[cascadeIndex]);
        }
    }
    const RenderGraphResourceHandle colorResource = renderGraph.ImportTexture(m_impl->colorTarget, "MainColor");
    const RenderGraphResourceHandle depthResource = renderGraph.ImportTexture(m_impl->depthTarget, "MainDepth");

    if (shadowsReady) {
        for (std::size_t cascadeIndex = 0; cascadeIndex < activeCascadeCount; ++cascadeIndex) {
            const std::string_view passName = GetRendererUniformNames().shadowPasses[cascadeIndex];
            const std::array<RenderGraphResourceUse, 1U> shadowPassResources{
                RenderGraphResourceUse{shadowResources[cascadeIndex], RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                passName, shadowPassResources,
                [this, &lightSpaceMatrices, shadowCaster, cascadeIndex](ICommandBuffer& commandBuffer) {
                    const ShadowPassCounters cascadeCounters{
                        &m_impl->lastFrameDiagnostics.shadowBatchesRecorded,
                        &m_impl->lastFrameDiagnostics.shadowBatchedItems,
                        &m_impl->lastFrameDiagnostics.shadowInstancedDrawCallsRecorded};
                    static_cast<void>(m_impl->RecordShadowPass(
                        m_impl->shadowQueues[cascadeIndex].opaqueItems,
                        m_impl->shadowPrimitiveQueues[cascadeIndex],
                        lightSpaceMatrices[cascadeIndex],
                        m_impl->shadowMapTargets[cascadeIndex], shadowCaster != nullptr,
                        m_impl->shadowBatches[cascadeIndex], commandBuffer, cascadeCounters));
                });
        }
    }

    // Atlas passes. The clear is a SEPARATE, full-attachment pass on purpose: Vulkan attachment
    // clears ignore the scissor, so a per-tile Clear would wipe every tile rendered before it.
    // Clearing once and loading per tile is the only shape that is correct on both backends.
    RenderGraphResourceHandle shadowAtlasResource{};
    if (activeShadowTileCount > 0U && m_impl->shadowAtlas.has_value()) {
        shadowAtlasResource = renderGraph.ImportTexture(
            m_impl->shadowAtlas->GetAtlasTexture(), "SpotShadowAtlas");
        RenderGraphPassDesc atlasClearDesc;
        atlasClearDesc.debugName = "SpotShadowAtlasClear";
        atlasClearDesc.resources = {{shadowAtlasResource, RenderGraphResourceAccess::Write}};
        atlasClearDesc.recordCallback = [this](ICommandBuffer& commandBuffer) {
            RenderPassDesc passDesc;
            passDesc.colorAttachment = kInvalidTextureHandle;
            passDesc.depthAttachment = m_impl->shadowAtlas->GetAtlasTexture();
            passDesc.depthLoadOp = LoadOp::Clear;
            passDesc.clearDepth = 1.0F;
            commandBuffer.BeginRenderPass(passDesc);
            commandBuffer.EndRenderPass();
            ++m_impl->lastFrameDiagnostics.shadowAtlasPassesRecorded;
        };
        RenderGraphPassHandle previousAtlasPass = renderGraph.AddPass(std::move(atlasClearDesc));
        for (std::size_t activeIndex = 0; activeIndex < activeShadowTileCount; ++activeIndex) {
            const std::size_t planSlot = activeShadowTiles[activeIndex];
            RenderGraphPassDesc atlasPassDesc;
            atlasPassDesc.debugName = "AtlasShadow" + std::to_string(activeIndex);
            atlasPassDesc.resources = {{shadowAtlasResource, RenderGraphResourceAccess::Write}};
            // Explicit WAW ordering between sibling writers. The graph orders a reader after its
            // writers on its own, but two passes that write the same tile share no read edge, and
            // their relative order is what decides which tile ends up where.
            atlasPassDesc.after = {previousAtlasPass};
            atlasPassDesc.recordCallback =
                [this, &shadowPlan, planSlot](ICommandBuffer& commandBuffer) {
                    const LightShadowAssignment& assignment = shadowPlan.assignments[planSlot];
                    const ShadowPassCounters atlasCounters{
                        &m_impl->lastFrameDiagnostics.shadowAtlasBatchesRecorded,
                        &m_impl->lastFrameDiagnostics.shadowAtlasBatchedItems,
                        &m_impl->lastFrameDiagnostics.shadowAtlasInstancedDrawCallsRecorded};
                    m_impl->lastFrameDiagnostics.shadowAtlasDrawCallsRecorded +=
                        m_impl->RecordShadowPass(
                            m_impl->shadowAtlasQueues[planSlot].opaqueItems,
                            m_impl->shadowAtlasPrimitiveQueues[planSlot],
                            assignment.lightViewProjection,
                            m_impl->shadowAtlas->GetAtlasTexture(), true,
                            m_impl->shadowAtlasBatches[planSlot], commandBuffer, atlasCounters,
                            assignment.tile.pixelRect, LoadOp::Load);
                    ++m_impl->lastFrameDiagnostics.shadowAtlasPassesRecorded;
                };
            previousAtlasPass = renderGraph.AddPass(std::move(atlasPassDesc));
        }
    }

    std::array<RenderGraphResourceUse, kShadowCascadeCount + 3U> mainResources{};
    mainResources[0] = RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Write};
    mainResources[1] = RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Write};
    std::size_t mainResourceCount = 2U;
    if (shadowsReady) {
        for (const RenderGraphResourceHandle shadowResource : shadowResources) {
            mainResources[mainResourceCount++] =
                RenderGraphResourceUse{shadowResource, RenderGraphResourceAccess::Read};
        }
    }
    if (shadowAtlasResource.IsValid()) {
        // Declared Read so the graph orders every atlas writer before the colour pass; the shader
        // samples it through uShadowAtlasTexture.
        mainResources[mainResourceCount++] =
            RenderGraphResourceUse{shadowAtlasResource, RenderGraphResourceAccess::Read};
    }
    const bool wboitActive =
        !capturingProbe && m_impl->postProcessSettings.orderIndependentTransparencyEnabled &&
        !queue.transparentItems.empty() &&
        m_impl->wboitLitProgram != nullptr && m_impl->wboitLitProgram->IsValid() &&
        m_impl->wboitCompositeProgram != nullptr && m_impl->wboitCompositeProgram->IsValid() &&
        m_impl->EnsureWboitTargets();

    const bool sunDiscActive = m_impl->sunEnergy > 0.0F &&
                               m_impl->sunDiscAngularDiameterDegrees > 0.0F &&
                               m_impl->sunDiscIntensity > 0.0F;
    const bool skyActive = !m_impl->captureTransparentBackground &&
                           (m_impl->environmentFrame.hasEnvironment || sunDiscActive) &&
                           m_impl->proceduralSkyProgram && m_impl->proceduralSkyProgram->IsValid();

    // The floor writes the same colour and depth attachments the main pass already has, so it is
    // recorded there instead of opening a second pass that would store and reload both.
    const bool floorActive = !capturingProbe &&
                             m_impl->studioFloorSettings.has_value() &&
                             m_impl->studioFloorSettings->enabled &&
                             m_impl->EnsureStudioFloorResources();
    const StudioFloorSettings floorSettings =
        m_impl->studioFloorSettings.value_or(StudioFloorSettings{});

    renderGraph.AddPass(
        "MainColor", std::span<const RenderGraphResourceUse>{mainResources.data(), mainResourceCount},
        [this, &entityManager, &frustum, &queue, &frameUniforms, wboitActive, skyActive, shadowsReady,
             &lightSpaceMatrices, &cascadeSplits, shadowOpacity, shadowBias, floorActive, floorSettings,
             viewProjection, viewPosition, lights](ICommandBuffer& commandBuffer) {
            RenderPassDesc passDesc;
            passDesc.colorAttachment = m_impl->colorTarget;
            passDesc.depthAttachment = m_impl->depthTarget;
            passDesc.colorLoadOp = LoadOp::Clear;
            passDesc.clearColor = {m_impl->sceneClearColor[0], m_impl->sceneClearColor[1],
                                   m_impl->sceneClearColor[2], 0.0F};
            if (m_impl->environmentFrame.hasEnvironment) {
                const Math::Vector3& horizon = m_impl->environmentFrame.horizonColor;
                passDesc.clearColor = {horizon.x, horizon.y, horizon.z, 0.0F};
            }
            m_impl->lastFrameDiagnostics.mainPassRecorded = true;
            m_impl->nextIndirectCullIndex = 0U;
            BuildRenderBatches(queue.opaqueItems, m_impl->opaqueBatches);
            m_impl->PrepareIndirectCullsForBatches(queue.opaqueItems, m_impl->opaqueBatches,
                                                   frameUniforms, m_impl->opaquePreparedIndirectCulls,
                                                   &commandBuffer);
            if (!wboitActive) {
                BuildRenderBatches(queue.transparentItems, m_impl->transparentBatches);
                m_impl->PrepareIndirectCullsForBatches(
                    queue.transparentItems, m_impl->transparentBatches, frameUniforms,
                    m_impl->transparentPreparedIndirectCulls, &commandBuffer);
            } else {
                m_impl->transparentPreparedIndirectCulls.clear();
            }
            commandBuffer.BeginRenderPass(passDesc);
            m_impl->BeginFrameUniformScope();
            m_impl->instancedDrawCallsThisFrame = 0U;
            m_impl->instancedObjectsThisFrame = 0U;
            m_impl->indirectInstancedDrawCallsThisFrame = 0U;
            m_impl->lastFrameDiagnostics.meshDrawCallsRecorded += m_impl->RecordItemsInstanced(
                queue.opaqueItems, m_impl->opaqueBatches, m_impl->opaquePreparedIndirectCulls,
                frameUniforms, commandBuffer,
                &m_impl->lastFrameDiagnostics.meshTrianglesRecorded);
            if (!wboitActive) {
                m_impl->lastFrameDiagnostics.meshDrawCallsRecorded += m_impl->RecordItemsInstanced(
                    queue.transparentItems, m_impl->transparentBatches,
                    m_impl->transparentPreparedIndirectCulls, frameUniforms, commandBuffer,
                    &m_impl->lastFrameDiagnostics.meshTrianglesRecorded);
            }
            m_impl->lastFrameDiagnostics.instancedDrawCallsRecorded = m_impl->instancedDrawCallsThisFrame;
            m_impl->lastFrameDiagnostics.instancedObjectsRecorded = m_impl->instancedObjectsThisFrame;
            m_impl->lastFrameDiagnostics.indirectInstancedDrawCallsRecorded =
                m_impl->indirectInstancedDrawCallsThisFrame;
            m_impl->lastFrameDiagnostics.shadowInstancedDrawCallsRecorded =
                m_impl->shadowInstancedDrawCallsThisFrame;
            m_impl->lastFrameDiagnostics.decalDrawCallsRecorded =
                m_impl->probeCaptureViewActive
                    ? 0U
                    : m_impl->RecordDecalItems(m_impl->decalPlan, frameUniforms, commandBuffer);
            m_impl->lastFrameDiagnostics.particleDrawCommandsSubmitted =
                m_impl->probeCaptureViewActive
                    ? 0U
                    : m_impl->RecordParticleItems(m_impl->particleDrawRecording, frameUniforms, commandBuffer);
            m_impl->lastFrameDiagnostics.particleDrawCallsRecorded =
                m_impl->lastFrameDiagnostics.particleDrawCommandsSubmitted > 0U ? 1U : 0U;
            m_impl->lastFrameDiagnostics.primitiveDrawCallsRecorded +=
                m_impl->RecordPrimitiveItems(m_impl->primitiveItems, frameUniforms, commandBuffer,
                                             &m_impl->lastFrameDiagnostics.primitiveTrianglesRecorded);
            if (!m_impl->probeCaptureViewActive &&
                m_impl->vfxSpriteRenderer.HasOpaqueBatches() &&
                m_impl->vfxSpriteRenderer.AreOpaqueProgramsReady()) {
                m_impl->lastFrameDiagnostics.vfxPassRecorded = true;
                m_impl->lastFrameDiagnostics.vfxDrawCallsRecorded +=
                    m_impl->vfxSpriteRenderer.RecordOpaqueBatches(
                        commandBuffer, m_impl->vfxFrameContext,
                        [this](const std::string_view texPath, const std::string_view matPath) {
                            return m_impl->ResolveVfxBatchAppearance(texPath, matPath);
                        },
                        &m_impl->lastFrameDiagnostics.vfxInstancesDrawn,
                        &m_impl->lastFrameDiagnostics.vfxGpuIndirectDrawCallsRecorded);
            }
            // WP3: the occlusion proxies go last, after every opaque writer of this pass, so a
            // zero-sample bracket means "behind everything that was drawn this frame".
            m_impl->lastFrameDiagnostics.occlusionQueriesIssued =
                m_impl->probeCaptureViewActive ? 0U : m_impl->RecordOcclusionProxies(frameUniforms, commandBuffer);
            if (m_impl->renderDevice.GetBackendName() == "OpenGL") {
                m_impl->lastFrameDiagnostics.glDrawCallsIssued =
                    m_impl->lastFrameDiagnostics.meshDrawCallsRecorded +
                    m_impl->lastFrameDiagnostics.primitiveDrawCallsRecorded +
                    m_impl->lastFrameDiagnostics.particleDrawCallsRecorded +
                    m_impl->lastFrameDiagnostics.decalDrawCallsRecorded +
                    m_impl->lastFrameDiagnostics.vfxDrawCallsRecorded +
                    m_impl->lastFrameDiagnostics.occlusionQueriesIssued;
            }
            // Sky is drawn inside this pass rather than as its own: the depth attachment is
            // already here, so the hardware rejects covered pixels instead of the shader
            // fetching the depth texture, and the colour target is never stored and reloaded.
            if (skyActive) {
                m_impl->proceduralSkyProgram->SetVector3("uCameraRight", m_impl->skyCameraRight);
                m_impl->proceduralSkyProgram->SetVector3("uCameraUp", m_impl->skyCameraUp);
                m_impl->proceduralSkyProgram->SetVector3("uCameraForward", m_impl->skyCameraForward);
                m_impl->proceduralSkyProgram->SetFloat("uTanHalfFov", m_impl->skyTanHalfFov);
                m_impl->proceduralSkyProgram->SetFloat("uAspect", m_impl->environmentAspect);
                if (m_impl->ClipSpaceYDown()) {
                    m_impl->proceduralSkyProgram->SetInt("uFlipClipY", 1);
                }
                m_impl->proceduralSkyProgram->SetInt(
                    "uHasEnvironment", m_impl->environmentFrame.hasEnvironment ? 1 : 0);
                m_impl->proceduralSkyProgram->SetVector3("uSkyColor", m_impl->environmentFrame.skyColor);
                m_impl->proceduralSkyProgram->SetVector3("uHorizonColor", m_impl->environmentFrame.horizonColor);
                m_impl->proceduralSkyProgram->SetVector3(
                    "uGroundColor", m_impl->environmentFrame.hasEnvironment
                                        ? m_impl->environmentFrame.groundColor
                                        : Math::Vector3{m_impl->sceneClearColor[0], m_impl->sceneClearColor[1],
                                                           m_impl->sceneClearColor[2]});
                m_impl->proceduralSkyProgram->SetFloat("uSkyCurve", m_impl->environmentFrame.skyCurve);
                m_impl->proceduralSkyProgram->SetFloat("uGroundCurve", m_impl->environmentFrame.groundCurve);
                m_impl->proceduralSkyProgram->SetVector3("uSunDirection", m_impl->sunDirection);
                m_impl->proceduralSkyProgram->SetVector3("uSunColor", m_impl->sunColor);
                m_impl->proceduralSkyProgram->SetFloat("uSunEnergy", m_impl->sunEnergy);
                m_impl->proceduralSkyProgram->SetFloat("uSunAngularDiameter",
                                                          m_impl->sunDiscAngularDiameterDegrees);
                m_impl->proceduralSkyProgram->SetFloat("uSunDiscIntensity", m_impl->sunDiscIntensity);
                m_impl->proceduralSkyProgram->SetFloat("uSunLimbDarkening", m_impl->sunDiscLimbDarkening);
                m_impl->proceduralSkyProgram->SetInt("uAtmosphericSky",
                                                         m_impl->environmentFrame.atmosphericSky ? 1 : 0);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereRayleigh",
                                                           m_impl->environmentFrame.atmosphereRayleigh);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereMie",
                                                           m_impl->environmentFrame.atmosphereMie);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereOzone",
                                                           m_impl->environmentFrame.atmosphereOzone);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereMieAnisotropy",
                                                           m_impl->environmentFrame.atmosphereMieAnisotropy);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereMultiScatter",
                                                           m_impl->environmentFrame.atmosphereMultiScatter);
                m_impl->proceduralSkyProgram->SetFloat("uAtmosphereIntensity",
                                                           m_impl->environmentFrame.atmosphereIntensity);
                m_impl->proceduralSkyProgram->SetInt(
                    "uAtmosphereSteps", static_cast<std::int32_t>(m_impl->environmentFrame.atmosphereSamples));
                m_impl->proceduralSkyProgram->SetVector3("uCameraPosition", m_impl->environmentCameraPosition);
                m_impl->proceduralSkyProgram->SetFloat("uSkyTime", m_impl->skyTimeSeconds);
                m_impl->proceduralSkyProgram->SetFloat("uStarDensity", m_impl->environmentFrame.starDensity);
                m_impl->proceduralSkyProgram->SetFloat("uStarBrightness", m_impl->environmentFrame.starBrightness);
                m_impl->proceduralSkyProgram->SetFloat("uStarSeed", m_impl->environmentFrame.starSeed);
                m_impl->proceduralSkyProgram->SetFloat("uMilkyWayStrength",
                                                          m_impl->environmentFrame.milkyWayStrength);
                m_impl->proceduralSkyProgram->SetInt("uCloudsEnabled",
                                                        m_impl->environmentFrame.cloudsEnabled ? 1 : 0);
                m_impl->proceduralSkyProgram->SetFloat("uCloudCoverage", m_impl->environmentFrame.cloudCoverage);
                m_impl->proceduralSkyProgram->SetFloat("uCloudDensity", m_impl->environmentFrame.cloudDensity);
                m_impl->proceduralSkyProgram->SetFloat("uCloudAltitude", m_impl->environmentFrame.cloudAltitude);
                m_impl->proceduralSkyProgram->SetVector2("uCloudWind", m_impl->environmentFrame.cloudWind);
                m_impl->proceduralSkyProgram->SetFloat("uCloudSoftness", m_impl->environmentFrame.cloudSoftness);
                m_impl->proceduralSkyProgram->SetFloat("uCloudSilverLining",
                                                          m_impl->environmentFrame.cloudSilverLining);
                m_impl->proceduralSkyProgram->SetFloat("uSkyLuminance", m_impl->environmentFrame.skyLuminance);
                m_impl->proceduralSkyProgram->SetInt("uSkyTexture", static_cast<std::int32_t>(kSkyTextureSlot));
                m_impl->proceduralSkyProgram->SetInt("uSkyTextureEnabled", m_impl->skyTextureEnabled ? 1 : 0);
                // Shadows belong on real floor/terrain geometry, never projected onto empty sky void.
                m_impl->proceduralSkyProgram->SetInt("uSkyGroundShadowEnabled", 0);
                if (shadowsReady) {
                    m_impl->proceduralSkyProgram->SetInt("uSkyGroundShadowMap0",
                                                            static_cast<std::int32_t>(kShadowCascadeFirstTextureSlot));
                    m_impl->proceduralSkyProgram->SetInt("uSkyGroundShadowMap1",
                                                            static_cast<std::int32_t>(kShadowCascadeFirstTextureSlot + 1U));
                    m_impl->proceduralSkyProgram->SetInt("uSkyGroundShadowMap2",
                                                            static_cast<std::int32_t>(kShadowCascadeFirstTextureSlot + 2U));
                    m_impl->proceduralSkyProgram->SetMatrix4x4("uSkyGroundLightMatrix0", lightSpaceMatrices[0]);
                    m_impl->proceduralSkyProgram->SetMatrix4x4("uSkyGroundLightMatrix1", lightSpaceMatrices[1]);
                    m_impl->proceduralSkyProgram->SetMatrix4x4("uSkyGroundLightMatrix2", lightSpaceMatrices[2]);
                    m_impl->proceduralSkyProgram->SetVector3(
                        "uSkyGroundCascadeSplits",
                        Math::Vector3{cascadeSplits[0], cascadeSplits[1], cascadeSplits[2]});
                    m_impl->proceduralSkyProgram->SetFloat("uSkyGroundShadowOpacity", shadowOpacity);
                    m_impl->proceduralSkyProgram->SetFloat("uSkyGroundShadowBias", shadowBias);
                    if (m_impl->renderDevice.UsesZeroToOneDepthBuffer()) {
                        m_impl->proceduralSkyProgram->SetFloat("uDepthNdcScale", 1.0F);
                    }
                }
                m_impl->proceduralSkyProgram->ApplyTo(commandBuffer);
                if (m_impl->skyTextureEnabled) {
                    commandBuffer.BindTexture(m_impl->skyTextureHandle, kSkyTextureSlot);
                    if (m_impl->environmentEquirectSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->environmentEquirectSampler, kSkyTextureSlot);
                    }
                }
                if (shadowsReady) {
                    for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
                        const std::uint32_t slot =
                            kShadowCascadeFirstTextureSlot + static_cast<std::uint32_t>(cascadeIndex);
                        commandBuffer.BindTexture(m_impl->shadowMapTargets[cascadeIndex], slot);
                        if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                            commandBuffer.BindSampler(m_impl->shadowPointSampler, slot);
                        }
                    }
                }
                commandBuffer.Draw(3);
            }
            if (floorActive) {
                m_impl->studioFloorProgram->SetMatrix4x4("uViewProjection", viewProjection);
                m_impl->studioFloorProgram->SetFloat("uFloorY", floorSettings.heightY);
                m_impl->studioFloorProgram->SetVector3("uViewPosition", viewPosition);
                m_impl->studioFloorProgram->SetVector3("uPivotPosition", floorSettings.pivotPosition);
                m_impl->studioFloorProgram->SetFloat("uTileScale", floorSettings.tileScale);
                m_impl->studioFloorProgram->SetFloat("uFadeStartRadius", floorSettings.fadeStartRadiusMeters);
                m_impl->studioFloorProgram->SetFloat("uFadeEndRadius", floorSettings.fadeEndRadiusMeters);
                m_impl->studioFloorProgram->SetVector3("uBaseTint", floorSettings.baseTint);
                m_impl->studioFloorProgram->SetFloat("uRoughnessScale", floorSettings.roughnessScale);
                m_impl->studioFloorProgram->SetFloat("uSpecularStrength", floorSettings.specularStrength);
                m_impl->studioFloorProgram->SetVector3("uSkyTopColor", m_impl->environmentFrame.skyColor);
                m_impl->studioFloorProgram->SetVector3("uSkyHorizonColor", m_impl->environmentFrame.horizonColor);
                m_impl->studioFloorProgram->SetVector3("uSkyGroundColor", m_impl->environmentFrame.groundColor);
                m_impl->studioFloorProgram->SetFloat("uAmbientEnergy", 0.55F);
                m_impl->studioFloorProgram->SetInt("uAlbedoMap", 0);
                m_impl->studioFloorProgram->SetInt("uNormalMap", 1);
                m_impl->studioFloorProgram->SetInt("uOrmMap", 2);

                std::array<Math::Vector3, 4U> lightPositions{};
                std::array<Math::Vector3, 4U> lightColors{};
                std::array<float, 4U> lightRanges{{16.0F, 16.0F, 16.0F, 16.0F}};
                std::int32_t lightCount = 0;
                for (const LightData& light : lights) {
                    if (light.type == Scene::LightType::Directional || light.intensity <= 0.0F) {
                        continue;
                    }
                    if (lightCount >= 4) {
                        break;
                    }
                    const std::size_t idx = static_cast<std::size_t>(lightCount++);
                    lightPositions[idx] = light.position;
                    lightColors[idx] = Math::ToVector3(light.color) * light.intensity;
                    lightRanges[idx] = std::max(light.range, 1.0F);
                }
                if (lightCount == 0) {
                    // Built-in 3-point studio light rig centered around the studio floor pivot.
                    const Math::Vector3 p = floorSettings.pivotPosition;
                    lightCount = 3;
                    lightPositions[0U] = Math::Vector3{p.x + 3.5F, floorSettings.heightY + 5.2F, p.z + 3.8F};
                    lightColors[0U] = Math::Vector3{1.0F, 0.96F, 0.90F} * 2.2F;
                    lightRanges[0U] = 22.0F;
                    lightPositions[1U] = Math::Vector3{p.x - 4.0F, floorSettings.heightY + 3.8F, p.z - 3.5F};
                    lightColors[1U] = Math::Vector3{0.58F, 0.72F, 1.0F} * 1.45F;
                    lightRanges[1U] = 20.0F;
                    lightPositions[2U] = Math::Vector3{p.x - 2.8F, floorSettings.heightY + 2.6F, p.z + 4.2F};
                    lightColors[2U] = Math::Vector3{0.78F, 0.84F, 0.96F} * 0.95F;
                    lightRanges[2U] = 18.0F;
                }
                m_impl->studioFloorProgram->SetInt("uLightCount", lightCount);
                for (std::size_t i = 0U; i < 4U; ++i) {
                    const std::string idxStr = std::to_string(i);
                    m_impl->studioFloorProgram->SetVector3("uLightPositions[" + idxStr + "]", lightPositions[i]);
                    m_impl->studioFloorProgram->SetVector3("uLightColors[" + idxStr + "]", lightColors[i]);
                    m_impl->studioFloorProgram->SetFloat("uLightRanges[" + idxStr + "]", lightRanges[i]);
                }

                m_impl->studioFloorProgram->ApplyTo(commandBuffer);
                commandBuffer.BindTexture(m_impl->studioFloorAlbedoTexture, 0U);
                commandBuffer.BindTexture(m_impl->studioFloorNormalTexture, 1U);
                commandBuffer.BindTexture(m_impl->studioFloorOrmTexture, 2U);
                if (m_impl->materialRepeatSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->materialRepeatSampler, 0U);
                    commandBuffer.BindSampler(m_impl->materialRepeatSampler, 1U);
                    commandBuffer.BindSampler(m_impl->materialRepeatSampler, 2U);
                }
                commandBuffer.BindVertexBuffer(m_impl->studioFloorVertexBuffer, 0U);
                commandBuffer.BindIndexBuffer(m_impl->studioFloorIndexBuffer);
                commandBuffer.DrawIndexed(6U, 1U, 0U);
                if (m_impl->renderDevice.GetBackendName() == "OpenGL") {
                    ++m_impl->lastFrameDiagnostics.glDrawCallsIssued;
                }
            }
            if (!m_impl->probeCaptureViewActive) {
                const Asset::MaterialAsset& terrainMaterial = kDefaultLitMaterial;
                const MaterialGpuResources& terrainMatRes = m_impl->defaultLitMaterialResources;
                Shader::ShaderProgram* const terrainProg =
                    MeshColorProgram(terrainMatRes, false);
                if (terrainProg != nullptr) {
                    entityManager.ForEach<Scene::Terrain3DComponent, Scene::WorldTransformComponent>(
                        [&](const Scene::Entity entity, const Scene::Terrain3DComponent& terrain,
                            const Scene::WorldTransformComponent& world) {
                            if (IsHiddenInHierarchy(entityManager, entity) ||
                                !Scene::IsTerrain3DComponentValid(terrain) ||
                                !Scene::IsWorldTransformComponentValid(world)) {
                                return;
                            }
                            const Math::Matrix4x4 modelMatrix = Math::Matrix4x4::ComposeTrs(
                                world.worldPosition, world.worldRotation, world.worldScale);
                            if (!IsFiniteMatrix(modelMatrix)) {
                                return;
                            }
                            const Math::Aabb localBounds = Scene::Terrain3D::LocalBounds(terrain);
                            const Math::Aabb worldBounds = localBounds.Transform(modelMatrix);
                            if (!frustum.Intersects(worldBounds)) {
                                return;
                            }
                            std::uint64_t geoHash = 1469598103934665603ULL;
                            const auto mixHash = [&geoHash](const std::uint64_t v) noexcept {
                                geoHash ^= v;
                                geoHash *= 1099511628211ULL;
                            };
                            mixHash(terrain.resolution);
                            mixHash(static_cast<std::uint64_t>(terrain.heightData.size()));
                            mixHash(static_cast<std::uint64_t>(std::lround(terrain.size.x * 100.0F)));
                            mixHash(static_cast<std::uint64_t>(std::lround(terrain.size.y * 100.0F)));
                            mixHash(static_cast<std::uint64_t>(std::lround(terrain.heightScale * 100.0F)));
                            mixHash(terrain.editRevision);
                            if (!terrain.heightData.empty()) {
                                const std::size_t step = std::max<std::size_t>(1U, terrain.heightData.size() / 16U);
                                for (std::size_t hIdx = 0U; hIdx < terrain.heightData.size(); hIdx += step) {
                                    mixHash(static_cast<std::uint64_t>(std::lround(terrain.heightData[hIdx] * 10000.0F)));
                                }
                            }
                            const std::uint64_t key = static_cast<std::uint64_t>(entity.index);
                            auto& cached = m_impl->terrainCache[key];
                            cached.lastSeenFrame = m_impl->gpuTimingFrame;
                            if (cached.vertexBuffer == kInvalidBufferHandle ||
                                cached.indexBuffer == kInvalidBufferHandle ||
                                cached.geometryHash != geoHash) {
                                Math::Matrix4x4 invWorld{};
                                Math::Vector3 localCam = viewPosition;
                                Math::Frustum localFrustum = frustum;
                                if (Math::TryInverse(modelMatrix, invWorld)) {
                                    localCam = Math::TransformPoint(invWorld, viewPosition);
                                    localFrustum = Math::Frustum::FromViewProjection(
                                        frameUniforms.viewProjection * modelMatrix);
                                }
                                Asset::MeshAsset cdlodMesh{};
                                if (!Scene::Terrain3D::GenerateCdlodMesh(
                                        terrain, localCam, localFrustum, cdlodMesh, 9U, 4U) ||
                                    cdlodMesh.vertices.empty() || cdlodMesh.indices.empty()) {
                                    if (!Scene::Terrain3D::GenerateMesh(terrain, 0U, cdlodMesh) ||
                                        cdlodMesh.vertices.empty() || cdlodMesh.indices.empty()) {
                                        return;
                                    }
                                }
                                DestroyBufferIfValid(m_impl->renderDevice, cached.vertexBuffer);
                                DestroyBufferIfValid(m_impl->renderDevice, cached.indexBuffer);
                                const std::span<const std::byte> vBytes =
                                    std::as_bytes(std::span<const Asset::MeshVertex>(cdlodMesh.vertices));
                                const std::span<const std::byte> iBytes =
                                    std::as_bytes(std::span<const std::uint32_t>(cdlodMesh.indices));
                                cached.vertexBuffer = m_impl->renderDevice.CreateBuffer(
                                    BufferDesc{vBytes.size(), BufferUsage::Vertex}, vBytes);
                                cached.indexBuffer = m_impl->renderDevice.CreateBuffer(
                                    BufferDesc{iBytes.size(), BufferUsage::Index}, iBytes);
                                cached.indexCount = static_cast<std::uint32_t>(cdlodMesh.indices.size());
                                cached.geometryHash = geoHash;
                                cached.localBounds = cdlodMesh.localBounds;
                            }
                            if (cached.vertexBuffer == kInvalidBufferHandle ||
                                cached.indexBuffer == kInvalidBufferHandle ||
                                cached.indexCount == 0U) {
                                return;
                            }
                            terrainProg->SetMatrix4x4("uModel", modelMatrix);
                            terrainProg->SetMatrix3x3("uNormalMatrix",
                                                      Impl::ComputeNormalMatrix(modelMatrix));
                            m_impl->ApplyFrameAndMaterialUniforms(
                                *terrainProg, terrainMaterial, frameUniforms, false);
                            terrainProg->SetVector3("uAlbedoColor", Math::Vector3{0.42F, 0.56F, 0.34F});
                            terrainProg->SetInt("uMeshRenderLayers", 1);
                            terrainProg->SetFloat("uSurfaceOpacity", 1.0F);
                            terrainProg->ApplyTo(commandBuffer);
                            m_impl->BindMaterialTextures(terrainMatRes, frameUniforms, commandBuffer);
                            commandBuffer.BindVertexBuffer(cached.vertexBuffer, 0U);
                            commandBuffer.BindIndexBuffer(cached.indexBuffer);
                            commandBuffer.DrawIndexed(cached.indexCount, 1U, 0U);
                            ++m_impl->lastFrameDiagnostics.terrainDrawCallsRecorded;
                            if (m_impl->renderDevice.GetBackendName() == "OpenGL") {
                                ++m_impl->lastFrameDiagnostics.glDrawCallsIssued;
                            }
                        });
                }
            }
            commandBuffer.EndRenderPass();
        });

    struct WaterDrawEntry final {
        Math::Matrix4x4 model{};
        Scene::Water3DComponent water{};
    };
    std::vector<WaterDrawEntry> waterDraws;
    if (!capturingProbe && m_impl->waterProgram != nullptr && m_impl->waterProgram->IsValid()) {
        entityManager.ForEach<Scene::Water3DComponent, Scene::WorldTransformComponent>(
            [&](const Scene::Entity entity, const Scene::Water3DComponent& water,
                const Scene::WorldTransformComponent& world) {
                if (IsHiddenInHierarchy(entityManager, entity) ||
                    !Scene::IsWater3DComponentValid(water) ||
                    !Scene::IsWorldTransformComponentValid(world)) {
                    return;
                }
                const Math::Matrix4x4 modelMatrix = Math::Matrix4x4::ComposeTrs(
                    world.worldPosition, world.worldRotation, world.worldScale);
                if (!IsFiniteMatrix(modelMatrix)) {
                    return;
                }
                const Math::Aabb worldBounds =
                    Scene::Water3D::LocalBounds(water).Transform(modelMatrix);
                if (!frustumCullingFrozen && !frustum.Intersects(worldBounds)) {
                    return;
                }
                waterDraws.push_back(WaterDrawEntry{modelMatrix, water});
            });
    }
    if (!waterDraws.empty() && m_impl->EnsureWaterGridMesh() &&
        m_impl->EnsureWaterBackdropTarget()) {
        const RenderGraphResourceHandle waterBackdropResource =
            renderGraph.ImportTexture(m_impl->waterBackdropTarget, "WaterBackdrop");
        const bool canCopyColor =
            m_impl->taaResolveProgram != nullptr && m_impl->taaResolveProgram->IsValid();
        if (canCopyColor) {
            const std::array<RenderGraphResourceUse, 2U> copyResources{
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{waterBackdropResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "WaterBackdropCopy", copyResources,
                [this](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->waterBackdropTarget;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::Clear;
                    passDesc.clearColor = {0.0F, 0.0F, 0.0F, 1.0F};
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->taaResolveProgram->SetInt("uCurrentColorTexture", 0);
                    m_impl->taaResolveProgram->SetInt("uHistoryColorTexture", 1);
                    m_impl->taaResolveProgram->SetInt("uDepthTexture", 2);
                    m_impl->taaResolveProgram->SetInt("uHistoryValid", 0);
                    m_impl->taaResolveProgram->SetFloat("uHistoryWeight", 0.0F);
                    m_impl->taaResolveProgram->SetVector2(
                        "uTexelSize",
                        Math::Vector2{1.0F / static_cast<float>(std::max(m_impl->targetWidth, 1U)),
                                      1.0F / static_cast<float>(std::max(m_impl->targetHeight, 1U))});
                    m_impl->taaResolveProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->colorTarget, 0U);
                    commandBuffer.BindTexture(m_impl->colorTarget, 1U);
                    commandBuffer.BindTexture(m_impl->depthTarget, 2U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 1U);
                    }
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 2U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        }
        const std::array<RenderGraphResourceUse, 3U> waterResources{
            RenderGraphResourceUse{waterBackdropResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Write}};
        const float waterDepthNdcScale =
            m_impl->renderDevice.UsesZeroToOneDepthBuffer() ? 1.0F : 2.0F;
        const float waterDepthNdcBias =
            m_impl->renderDevice.UsesZeroToOneDepthBuffer() ? 0.0F : -1.0F;
        renderGraph.AddPass(
            "WaterSurface", waterResources,
            [this, waterDraws = std::move(waterDraws), effectiveViewProjection, viewPosition,
             isOrthographic, canCopyColor, waterDepthNdcScale, waterDepthNdcBias](
                ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->colorTarget;
                passDesc.depthAttachment = m_impl->depthTarget;
                passDesc.colorLoadOp = LoadOp::Load;
                passDesc.depthLoadOp = LoadOp::Load;
                commandBuffer.BeginRenderPass(passDesc);
                const TextureHandle backdropTex =
                    canCopyColor ? m_impl->waterBackdropTarget : m_impl->fallbackWhiteTexture;
                for (const WaterDrawEntry& entry : waterDraws) {
                    const Math::Matrix3x3 n3 = Impl::ComputeNormalMatrix(entry.model);
                    Math::Matrix4x4 normalMat4 = Math::Matrix4x4::Identity();
                    for (std::size_t r = 0U; r < 3U; ++r) {
                        for (std::size_t c = 0U; c < 3U; ++c) {
                            normalMat4.m[r][c] = n3.m[r][c];
                        }
                    }
                    m_impl->waterProgram->SetMatrix4x4("uModel", entry.model);
                    m_impl->waterProgram->SetMatrix4x4("uNormalMatrix", normalMat4);
                    m_impl->waterProgram->SetMatrix4x4("uViewProjection", effectiveViewProjection);
                    m_impl->waterProgram->SetFloat("uWaterTime", m_impl->skyTimeSeconds);
                    m_impl->waterProgram->SetFloat("uWaveAmplitude", entry.water.waveAmplitude);
                    m_impl->waterProgram->SetFloat("uWaveFrequency", entry.water.waveFrequency);
                    m_impl->waterProgram->SetFloat("uWaveSpeed", entry.water.waveSpeed);
                    m_impl->waterProgram->SetVector3("uViewPosition", viewPosition);
                    m_impl->waterProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                    m_impl->waterProgram->SetVector3("uCameraForward", m_impl->skyCameraForward);
                    m_impl->waterProgram->SetVector3("uSunDirection", m_impl->sunDirection);
                    m_impl->waterProgram->SetVector3("uSunColor", m_impl->sunColor);
                    m_impl->waterProgram->SetFloat("uSunEnergy", m_impl->sunEnergy);
                    m_impl->waterProgram->SetVector3("uDeepColor", entry.water.deepColor);
                    m_impl->waterProgram->SetVector3("uShallowColor", entry.water.shallowColor);
                    m_impl->waterProgram->SetVector3("uFoamColor", entry.water.foamColor);
                    m_impl->waterProgram->SetFloat("uClarity", entry.water.clarity);
                    m_impl->waterProgram->SetFloat("uRefractionStrength",
                                                   entry.water.refractionStrength);
                    m_impl->waterProgram->SetFloat("uFoamDepth", entry.water.foamDepth);
                    m_impl->waterProgram->SetFloat("uCameraNear", m_impl->environmentCameraNear);
                    m_impl->waterProgram->SetFloat("uCameraFar", m_impl->environmentCameraFar);
                    m_impl->waterProgram->SetInt("uSceneColorTexture", 0);
                    m_impl->waterProgram->SetInt("uSceneDepthTexture", 1);
                    m_impl->waterProgram->SetFloat("uDepthNdcScale", waterDepthNdcScale);
                    m_impl->waterProgram->SetFloat("uDepthNdcBias", waterDepthNdcBias);
                    m_impl->waterProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(backdropTex, 0U);
                    commandBuffer.BindTexture(m_impl->depthTarget, 1U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
                    }
                    commandBuffer.BindVertexBuffer(m_impl->waterGridVertexBuffer, 0U);
                    commandBuffer.BindIndexBuffer(m_impl->waterGridIndexBuffer);
                    commandBuffer.DrawIndexed(m_impl->waterGridIndexCount, 1U, 0U);
                    ++m_impl->lastFrameDiagnostics.waterDrawCallsRecorded;
                    if (m_impl->renderDevice.GetBackendName() == "OpenGL") {
                        ++m_impl->lastFrameDiagnostics.glDrawCallsIssued;
                    }
                }
                commandBuffer.EndRenderPass();
            });
    }

    if (wboitActive) {
        if (auto* const wboitSet = m_impl->ActiveTargetSetMutable(); wboitSet != nullptr) {
            const RenderGraphResourceHandle accumResource =
                renderGraph.ImportTexture(wboitSet->wboitAccumTarget, "WBOITAccum");
            const RenderGraphResourceHandle revealResource =
                renderGraph.ImportTexture(wboitSet->wboitRevealTarget, "WBOITReveal");
            const std::array<RenderGraphResourceUse, 3U> wboitAccumUses{
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{accumResource, RenderGraphResourceAccess::Write},
                RenderGraphResourceUse{revealResource, RenderGraphResourceAccess::Write}};
            const TextureHandle accumTex = wboitSet->wboitAccumTarget;
            const TextureHandle revealTex = wboitSet->wboitRevealTarget;
            renderGraph.AddPass(
                "WBOITAccum", wboitAccumUses,
                [this, &queue, &frameUniforms, accumTex, revealTex](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = accumTex;
                    passDesc.depthAttachment = m_impl->depthTarget;
                    passDesc.colorLoadOp = LoadOp::Clear;
                    passDesc.clearColor = {0.0F, 0.0F, 0.0F, 0.0F};
                    passDesc.depthLoadOp = LoadOp::Load;
                    passDesc.extraColorAttachments[0].target = revealTex;
                    passDesc.extraColorAttachments[0].loadOp = LoadOp::Clear;
                    passDesc.extraColorAttachments[0].clearColor = {0.0F, 0.0F, 0.0F, 0.0F};
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->BeginFrameUniformScope();
                    for (const RenderItem& item : queue.transparentItems) {
                        const MaterialGpuResources* const materialResources =
                            m_impl->ResolveMaterialGpuResources(item.materialHandle);
                        const Asset::MaterialAsset* const material = item.materialHandle.TryGet();
                        if (materialResources == nullptr || material == nullptr) {
                            continue;
                        }
                        const MeshGpuResources& meshResources = m_impl->ResolveMeshGpuResources(item);
                        if (!IsValidMeshGpuResources(meshResources)) {
                            continue;
                        }
                        m_impl->wboitLitProgram->SetMatrix4x4("uModel", item.worldMatrix);
                        m_impl->wboitLitProgram->SetMatrix3x3("uNormalMatrix", Impl::ComputeNormalMatrix(item.worldMatrix));
                        m_impl->ApplyFrameAndMaterialUniforms(*m_impl->wboitLitProgram, *material, frameUniforms, true);
                        m_impl->wboitLitProgram->SetInt("uMeshRenderLayers",
                                                           static_cast<std::int32_t>(item.renderLayers));
                        m_impl->wboitLitProgram->SetFloat("uSurfaceOpacity", item.opacity);
                        m_impl->wboitLitProgram->ApplyTo(commandBuffer);
                        m_impl->BindMaterialTextures(*materialResources, frameUniforms, commandBuffer);
                        commandBuffer.BindVertexBuffer(meshResources.vertexBuffer);
                        commandBuffer.BindIndexBuffer(meshResources.indexBuffer);
                        commandBuffer.DrawIndexed(ResolveItemIndexCount(item, meshResources), 1U,
                                                     ResolveItemFirstIndex(item));
                        ++m_impl->lastFrameDiagnostics.meshDrawCallsRecorded;
                    }
                    commandBuffer.EndRenderPass();
                    m_impl->lastFrameDiagnostics.wboitPassRecorded = true;
                });

            const std::array<RenderGraphResourceUse, 3U> wboitCompUses{
                RenderGraphResourceUse{accumResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{revealResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "WBOITComposite", wboitCompUses,
                [this, accumTex, revealTex](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->colorTarget;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::Load;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->wboitCompositeProgram->SetInt("uWboitAccumTexture", 0);
                    m_impl->wboitCompositeProgram->SetInt("uWboitRevealTexture", 1);
                    m_impl->wboitCompositeProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(accumTex, 0U);
                    commandBuffer.BindTexture(revealTex, 1U);
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 0U);
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        }
    }




    if (!capturingProbe &&
        m_impl->vfxSpriteRenderer.HasTranslucentBatches() &&
        m_impl->vfxSpriteRenderer.AreTranslucentProgramsReady()) {
        const std::array<RenderGraphResourceUse, 2U> vfxPassResources{
            RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "VfxParticles", vfxPassResources,
            [this](ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->colorTarget;
                passDesc.depthAttachment = kInvalidTextureHandle;
                passDesc.colorLoadOp = LoadOp::Load;
                commandBuffer.BeginRenderPass(passDesc);
                m_impl->lastFrameDiagnostics.vfxPassRecorded = true;
                const std::size_t translucentDraws =
                    m_impl->vfxSpriteRenderer.RecordTranslucentBatches(
                        commandBuffer, m_impl->vfxFrameContext,
                        [this](const std::string_view texPath, const std::string_view matPath) {
                            return m_impl->ResolveVfxBatchAppearance(texPath, matPath);
                        },
                        &m_impl->lastFrameDiagnostics.vfxInstancesDrawn,
                        &m_impl->lastFrameDiagnostics.vfxRibbonDrawCallsRecorded,
                        &m_impl->lastFrameDiagnostics.vfxGpuIndirectDrawCallsRecorded);
                m_impl->lastFrameDiagnostics.vfxDrawCallsRecorded += translucentDraws;
                if (m_impl->renderDevice.GetBackendName() == "OpenGL") {
                    m_impl->lastFrameDiagnostics.glDrawCallsIssued += translucentDraws;
                }
                commandBuffer.EndRenderPass();
            });
    }

    const bool usesZeroToOneDepth = m_impl->renderDevice.UsesZeroToOneDepthBuffer();
    const float depthNdcScale = usesZeroToOneDepth ? 1.0F : 2.0F;
    const float depthNdcBias = usesZeroToOneDepth ? 0.0F : -1.0F;
    const float p00 = projection.m[0][0];
    const float p11 = projection.m[1][1];
    const float p22 = projection.m[2][2];
    const float p23 = projection.m[2][3];
    const bool fastDepthReconstruct =
        !isOrthographic && std::isfinite(p00) && std::isfinite(p11) && std::isfinite(p22) && std::isfinite(p23) &&
        std::fabs(p00) > 1.0e-6F && std::fabs(p11) > 1.0e-6F &&
        std::fabs(projection.m[0][2]) < 1.0e-5F && std::fabs(projection.m[1][2]) < 1.0e-5F &&
        std::fabs(projection.m[3][2] + 1.0F) < 1.0e-5F && std::fabs(projection.m[3][3]) < 1.0e-5F;
    const float projA = fastDepthReconstruct ? -p22 : 1.0F;
    const float projB = fastDepthReconstruct ? p23 : 0.0F;
    const float invProjX = fastDepthReconstruct ? (1.0F / p00) : 1.0F;
    const float invProjY = fastDepthReconstruct ? (1.0F / p11) : 1.0F;

    const auto& baseBloomTargets = m_impl->bloomMipTargets[0U];
    const bool bloomTargetsValid = m_impl->bloomMipTargetCount > 0U &&
                                   baseBloomTargets.bright != kInvalidTextureHandle &&
                                   baseBloomTargets.blurA != kInvalidTextureHandle &&
                                   baseBloomTargets.blurB != kInvalidTextureHandle;
    const bool hasPostOverride = m_impl->environmentFrame.hasPostProcessingOverride;
    const bool environmentAllowsPost = !hasPostOverride || m_impl->environmentFrame.postProcessingEnabled;
    const bool environmentBloom = !hasPostOverride || m_impl->environmentFrame.bloomEnabled;
    const bool environmentSsao = !hasPostOverride || m_impl->environmentFrame.ssaoEnabled;
    const bool ssaoActive = !capturingProbe && environmentAllowsPost && environmentSsao &&
                            m_impl->postProcessSettings.ssaoEnabled &&
                            m_impl->ssaoTarget != kInvalidTextureHandle && projectionInvertible &&
                            m_impl->ssaoProgram != nullptr && m_impl->ssaoProgram->IsValid();
    const bool ssaoBlurActive = ssaoActive && m_impl->postProcessSettings.ssaoBlurEnabled &&
                                m_impl->ssaoBlurTarget != kInvalidTextureHandle &&
                                m_impl->ssaoBlurProgram != nullptr && m_impl->ssaoBlurProgram->IsValid();
    const bool bloomBaseProgramsReady = m_impl->bloomBrightPassProgram && m_impl->bloomBrightPassProgram->IsValid() &&
                                        m_impl->bloomBlurProgram && m_impl->bloomBlurProgram->IsValid();
    const bool bloomRequested = !capturingProbe && environmentAllowsPost && environmentBloom &&
                                m_impl->postProcessSettings.bloomEnabled;
    std::uint32_t bloomMipCountUsed = 0U;
    if (bloomRequested && bloomTargetsValid && bloomBaseProgramsReady) {
        const std::uint32_t requestedBloomMipCount = hasPostOverride
                                                         ? m_impl->environmentFrame.bloomMipCount
                                                         : kDefaultBloomMipCount;
        const bool canBuildBloomPyramid =
            requestedBloomMipCount == kDefaultBloomMipCount ||
            (m_impl->bloomDownsampleProgram && m_impl->bloomDownsampleProgram->IsValid());
        // The first-scale bright-pass remains available while the optional pyramid shader is
        // still compiling or has failed; avoid allocating its extra targets until it can run.
        bloomMipCountUsed = m_impl->EnsureBloomMipTargets(
            canBuildBloomPyramid ? requestedBloomMipCount : kDefaultBloomMipCount);
    }
    const bool bloomActive = bloomRequested && bloomTargetsValid && bloomBaseProgramsReady && bloomMipCountUsed > 0U;

    Math::Matrix4x4 inverseCurrentViewProjection{};
    const bool currentViewProjectionInvertible =
        Math::TryInverse(effectiveViewProjection, inverseCurrentViewProjection);
    const bool gBufferMotionActive =
        !capturingProbe && m_impl->postProcessSettings.gBufferEnabled &&
        currentViewProjectionInvertible && projectionInvertible &&
        m_impl->gBufferMotionProgram != nullptr && m_impl->gBufferMotionProgram->IsValid() &&
        m_impl->EnsureGBufferAndMotionTargets();
    RenderGraphResourceHandle gBufferNormalResource{};
    RenderGraphResourceHandle velocityResource{};
    if (gBufferMotionActive) {
        m_impl->lastFrameDiagnostics.gBufferPassRecorded = true;
        m_impl->lastFrameDiagnostics.motionVectorsPassRecorded = true;
        gBufferNormalResource =
            renderGraph.ImportTexture(m_impl->gBufferNormalTarget, "GBufferNormalRoughness");
        velocityResource = renderGraph.ImportTexture(m_impl->velocityTarget, "Velocity");
        const std::array<RenderGraphResourceUse, 3U> gBufferPassResources{
            RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{gBufferNormalResource, RenderGraphResourceAccess::Write},
            RenderGraphResourceUse{velocityResource, RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "GBufferMotionVectors", gBufferPassResources,
            [this, inverseCurrentViewProjection, previousMotionBlurViewProjection, inverseProjection,
             motionBlurHistoryReady, isOrthographic, depthNdcScale, depthNdcBias, projA, projB,
             invProjX, invProjY, fastDepthReconstruct](ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->gBufferNormalTarget;
                passDesc.depthAttachment = kInvalidTextureHandle;
                passDesc.colorLoadOp = LoadOp::Clear;
                passDesc.clearColor = {0.5F, 0.5F, 1.0F, 0.0F};
                passDesc.extraColorAttachments[0].target = m_impl->velocityTarget;
                passDesc.extraColorAttachments[0].loadOp = LoadOp::Clear;
                passDesc.extraColorAttachments[0].clearColor = {0.0F, 0.0F, 0.0F, 0.0F};
                commandBuffer.BeginRenderPass(passDesc);
                m_impl->gBufferMotionProgram->SetInt("uDepthTexture", 0);
                m_impl->gBufferMotionProgram->SetMatrix4x4("uInverseViewProjection",
                                                            inverseCurrentViewProjection);
                m_impl->gBufferMotionProgram->SetMatrix4x4("uPreviousViewProjection",
                                                            previousMotionBlurViewProjection);
                m_impl->gBufferMotionProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                m_impl->gBufferMotionProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                m_impl->gBufferMotionProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                m_impl->gBufferMotionProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                m_impl->gBufferMotionProgram->SetFloat("uProjA", projA);
                m_impl->gBufferMotionProgram->SetFloat("uProjB", projB);
                m_impl->gBufferMotionProgram->SetFloat("uInvProjX", invProjX);
                m_impl->gBufferMotionProgram->SetFloat("uInvProjY", invProjY);
                m_impl->gBufferMotionProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                m_impl->gBufferMotionProgram->SetInt("uHistoryValid", motionBlurHistoryReady ? 1 : 0);
                m_impl->gBufferMotionProgram->SetFloat("uCameraFar", m_impl->environmentCameraFar);
                m_impl->gBufferMotionProgram->ApplyTo(commandBuffer);
                commandBuffer.BindTexture(m_impl->depthTarget, 0U);
                if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->shadowPointSampler, 0U);
                }
                commandBuffer.Draw(3);
                commandBuffer.EndRenderPass();
            });
    }

    RenderGraphResourceHandle ssaoResource{};
    if (ssaoActive) {
        m_impl->lastFrameDiagnostics.ssaoPassRecorded = true;
        ssaoResource = renderGraph.ImportTexture(m_impl->ssaoTarget, "SSAO");
        const std::array<RenderGraphResourceUse, 2U> ssaoPassResources{
            RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{ssaoResource, RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "SSAO", ssaoPassResources,
            [this, &projection, &inverseProjection, isOrthographic, hasPostOverride,
             depthNdcScale, depthNdcBias, projA, projB, invProjX, invProjY, fastDepthReconstruct](
                ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->ssaoTarget;
                passDesc.depthAttachment = kInvalidTextureHandle;
                passDesc.colorLoadOp = LoadOp::DontCare;
                commandBuffer.BeginRenderPass(passDesc);
                m_impl->ssaoProgram->SetInt("uDepthTexture", 0);
                m_impl->ssaoProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                m_impl->ssaoProgram->SetMatrix4x4("uProjection", projection);
                m_impl->ssaoProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                m_impl->ssaoProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                m_impl->ssaoProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                m_impl->ssaoProgram->SetFloat("uProjA", projA);
                m_impl->ssaoProgram->SetFloat("uProjB", projB);
                m_impl->ssaoProgram->SetFloat("uInvProjX", invProjX);
                m_impl->ssaoProgram->SetFloat("uInvProjY", invProjY);
                m_impl->ssaoProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                const float ssaoRadius = hasPostOverride
                                             ? m_impl->environmentFrame.ssaoRadius
                                             : m_impl->postProcessSettings.ssaoRadius;
                const float ssaoIntensity = hasPostOverride
                                                ? m_impl->environmentFrame.ssaoIntensity
                                                : m_impl->postProcessSettings.ssaoIntensity;
                const std::uint32_t quality = std::min(m_impl->postProcessSettings.ssaoQuality, 2U);
                m_impl->ssaoProgram->SetFloat("uRadius", ssaoRadius);
                m_impl->ssaoProgram->SetFloat("uBias", kSsaoBias);
                m_impl->ssaoProgram->SetFloat("uIntensity", ssaoIntensity);
                m_impl->ssaoProgram->SetFloat("uPower", m_impl->postProcessSettings.ssaoPower);
                m_impl->ssaoProgram->SetInt("uSampleCount", kSsaoSamplesPerQuality[quality]);
                m_impl->ssaoProgram->ApplyTo(commandBuffer);
                commandBuffer.BindTexture(m_impl->depthTarget, 0U);
                if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->shadowPointSampler, 0U);
                }
                commandBuffer.Draw(3);
                commandBuffer.EndRenderPass();
            });

        if (ssaoBlurActive) {
            const RenderGraphResourceHandle ssaoBlurResource =
                renderGraph.ImportTexture(m_impl->ssaoBlurTarget, "SSAOBlur");
            const std::array<RenderGraphResourceUse, 3U> ssaoBlurHResources{
                RenderGraphResourceUse{ssaoResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{ssaoBlurResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "SSAOBlurH", ssaoBlurHResources,
                [this, &inverseProjection, isOrthographic, depthNdcScale, depthNdcBias,
                 projA, projB, fastDepthReconstruct](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->ssaoBlurTarget;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->ssaoBlurProgram->SetInt("uSourceTexture", 0);
                    m_impl->ssaoBlurProgram->SetInt("uDepthTexture", 1);
                    m_impl->ssaoBlurProgram->SetInt("uSsaoBlurEnabled", 1);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralAxisX", 1.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralAxisY", 0.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralDepthSharpness", 12.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                    m_impl->ssaoBlurProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                    m_impl->ssaoBlurProgram->SetFloat("uProjA", projA);
                    m_impl->ssaoBlurProgram->SetFloat("uProjB", projB);
                    m_impl->ssaoBlurProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                    m_impl->ssaoBlurProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                    m_impl->ssaoBlurProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                    m_impl->ssaoBlurProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->ssaoTarget, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.BindTexture(m_impl->depthTarget, 1U);
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });

            const std::array<RenderGraphResourceUse, 3U> ssaoBlurVResources{
                RenderGraphResourceUse{ssaoBlurResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{ssaoResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "SSAOBlurV", ssaoBlurVResources,
                [this, &inverseProjection, isOrthographic, depthNdcScale, depthNdcBias,
                 projA, projB, fastDepthReconstruct](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->ssaoTarget;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->ssaoBlurProgram->SetInt("uSourceTexture", 0);
                    m_impl->ssaoBlurProgram->SetInt("uDepthTexture", 1);
                    m_impl->ssaoBlurProgram->SetInt("uSsaoBlurEnabled", 1);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralAxisX", 0.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralAxisY", 1.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uBilateralDepthSharpness", 12.0F);
                    m_impl->ssaoBlurProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                    m_impl->ssaoBlurProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                    m_impl->ssaoBlurProgram->SetFloat("uProjA", projA);
                    m_impl->ssaoBlurProgram->SetFloat("uProjB", projB);
                    m_impl->ssaoBlurProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                    m_impl->ssaoBlurProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                    m_impl->ssaoBlurProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                    m_impl->ssaoBlurProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->ssaoBlurTarget, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.BindTexture(m_impl->depthTarget, 1U);
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        }
    }

    // Contact shadows reuse the same depth buffer SSAO reads - it is already resolved and sampleable
    // by the time post-processing runs - and need only the sun direction in view space. Deriving it
    // from the camera basis the sky pass already uses keeps one definition of "which way the camera
    // faces" rather than a second matrix that could disagree with it.
    const ContactShadowSettings contactShadowSettings =
        SanitizeContactShadowSettings(ContactShadowSettings{
            m_impl->postProcessSettings.contactShadowsEnabled,
            m_impl->postProcessSettings.contactShadowLengthMeters,
            m_impl->postProcessSettings.contactShadowThicknessMeters,
            m_impl->postProcessSettings.contactShadowStrength,
            m_impl->postProcessSettings.contactShadowStepCount});
    const Math::Vector3 sunDirectionInView{
        Math::Dot(m_impl->sunDirection, m_impl->skyCameraRight),
        Math::Dot(m_impl->sunDirection, m_impl->skyCameraUp),
        -Math::Dot(m_impl->sunDirection, m_impl->skyCameraForward)};
    const float sunDirectionInViewLengthSquared = Math::LengthSquared(sunDirectionInView);
    struct ContactShadowFrame final {
        ContactShadowSettings settings;
        Math::Vector3 lightDirectionView;
    };
    const ContactShadowFrame settingsInView{
        contactShadowSettings,
        sunDirectionInViewLengthSquared > 1.0e-8F ? Math::Normalize(sunDirectionInView)
                                                  : Math::Vector3{0.0F, 0.0F, 0.0F}};
    const bool contactShadowActive = !capturingProbe && environmentAllowsPost &&
                                     contactShadowSettings.enabled &&
                                     m_impl->contactShadowTarget != kInvalidTextureHandle && projectionInvertible &&
                                     sunDirectionInViewLengthSquared > 1.0e-8F &&
                                     m_impl->contactShadowProgram != nullptr &&
                                     m_impl->contactShadowProgram->IsValid();

    RenderGraphResourceHandle contactShadowResource{};
    if (contactShadowActive) {
        m_impl->lastFrameDiagnostics.contactShadowPassRecorded = true;
        contactShadowResource =
            renderGraph.ImportTexture(m_impl->contactShadowTarget, "ContactShadow");
        const std::array<RenderGraphResourceUse, 2U> contactShadowPassResources{
            RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{contactShadowResource, RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "ContactShadows", contactShadowPassResources,
            [this, &projection, &inverseProjection, settingsInView, isOrthographic,
             depthNdcScale, depthNdcBias, projA, projB, invProjX, invProjY, fastDepthReconstruct](
                ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->contactShadowTarget;
                passDesc.depthAttachment = kInvalidTextureHandle;
                passDesc.colorLoadOp = LoadOp::DontCare;
                commandBuffer.BeginRenderPass(passDesc);
                m_impl->contactShadowProgram->SetInt("uDepthTexture", 0);
                m_impl->contactShadowProgram->SetMatrix4x4("uProjection", projection);
                m_impl->contactShadowProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                m_impl->contactShadowProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                m_impl->contactShadowProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                m_impl->contactShadowProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                m_impl->contactShadowProgram->SetFloat("uProjA", projA);
                m_impl->contactShadowProgram->SetFloat("uProjB", projB);
                m_impl->contactShadowProgram->SetFloat("uInvProjX", invProjX);
                m_impl->contactShadowProgram->SetFloat("uInvProjY", invProjY);
                m_impl->contactShadowProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                m_impl->contactShadowProgram->SetVector3("uLightDirectionView", settingsInView.lightDirectionView);
                m_impl->contactShadowProgram->SetFloat("uLengthMeters", settingsInView.settings.lengthMeters);
                m_impl->contactShadowProgram->SetFloat("uThicknessMeters", settingsInView.settings.thicknessMeters);
                m_impl->contactShadowProgram->SetFloat("uStrength", settingsInView.settings.strength);
                m_impl->contactShadowProgram->SetInt("uStepCount",
                                                        static_cast<std::int32_t>(settingsInView.settings.stepCount));
                m_impl->contactShadowProgram->SetFloat("uDepthBiasMeters", kContactShadowDepthBiasMeters);
                m_impl->contactShadowProgram->ApplyTo(commandBuffer);
                commandBuffer.BindTexture(m_impl->depthTarget, 0U);
                if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->shadowPointSampler, 0U);
                }
                commandBuffer.Draw(3);
                commandBuffer.EndRenderPass();
            });
    }

    const RenderDeviceCapabilities frameCaps = m_impl->renderDevice.GetCapabilities();
    const bool computeImagePassSupported =
        frameCaps.storageBuffers != RenderFeatureSupport::Unsupported &&
        frameCaps.memoryBarriers != RenderFeatureSupport::Unsupported &&
        frameCaps.halfFloatColorTargets != RenderFeatureSupport::Unsupported;
    const bool ssrComputeReady =
        computeImagePassSupported && m_impl->postProcessSettings.computeSsrEnabled &&
        gBufferMotionActive && gBufferNormalResource.IsValid() &&
        m_impl->ssrComputeProgram != kInvalidPipelineHandle &&
        m_impl->computeSystem.IsProgramLive(m_impl->ssrComputeProgram) &&
        SceneColorTargetFormat(m_impl->renderDevice, effectiveProfile) == TextureFormat::RGBA16Float;
    const bool ssrFragmentReady =
        m_impl->ssrProgram != nullptr && m_impl->ssrProgram->IsValid();
    const bool ssrActive = !capturingProbe && environmentAllowsPost &&
                           m_impl->postProcessSettings.ssrEnabled &&
                           m_impl->ssrTarget != kInvalidTextureHandle && projectionInvertible &&
                           (ssrComputeReady || ssrFragmentReady);
    RenderGraphResourceHandle ssrResource{};
    if (ssrActive) {
        m_impl->lastFrameDiagnostics.ssrPassRecorded = true;
        ssrResource =
            renderGraph.ImportTexture(m_impl->ssrTarget, "ScreenSpaceReflections");
        if (ssrComputeReady) {
            const std::array<RenderGraphResourceUse, 4U> ssrPassResources{
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{gBufferNormalResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{ssrResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "ScreenSpaceReflections", ssrPassResources,
                [this, projection, inverseProjection, isOrthographic,
                 depthNdcScale, depthNdcBias, projA, projB, invProjX, invProjY, fastDepthReconstruct](
                    ICommandBuffer& commandBuffer) {
                    TextureDesc ssrDesc{};
                    if (m_impl->renderDevice.GetTextureDesc(m_impl->ssrTarget, ssrDesc) !=
                            RenderOperationResult::Success ||
                        ssrDesc.width == 0U || ssrDesc.height == 0U) {
                        return;
                    }
                    ComputeDispatchDesc dispatch;
                    dispatch.program = m_impl->ssrComputeProgram;
                    dispatch.groupCountX = (ssrDesc.width + 7U) / 8U;
                    dispatch.groupCountY = (ssrDesc.height + 7U) / 8U;
                    dispatch.groupCountZ = 1U;
                    dispatch.textures.push_back(ComputeTextureBinding{
                        m_impl->colorTarget, 0U, m_impl->clampLinearSampler});
                    dispatch.textures.push_back(ComputeTextureBinding{
                        m_impl->depthTarget, 1U, m_impl->shadowPointSampler});
                    dispatch.textures.push_back(ComputeTextureBinding{
                        m_impl->gBufferNormalTarget, 2U, m_impl->clampLinearSampler});
                    dispatch.textures.push_back(ComputeTextureBinding{m_impl->ssrTarget, 3U});
                    dispatch.uniforms.push_back(
                        MakeComputeUniformMatrix4x4("uProjection", projection));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformMatrix4x4("uInverseProjection", inverseProjection));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformInt("uOrthographic", isOrthographic ? 1 : 0));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uDepthNdcScale", depthNdcScale));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uDepthNdcBias", depthNdcBias));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat("uProjA", projA));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat("uProjB", projB));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat("uInvProjX", invProjX));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat("uInvProjY", invProjY));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uCameraNear", m_impl->environmentCameraNear));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uCameraFar", m_impl->environmentCameraFar));
                    dispatch.uniforms.push_back(MakeComputeUniformInt(
                        "uMaxSteps", static_cast<std::int32_t>(m_impl->postProcessSettings.ssrMaxSteps)));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat(
                        "uDepthTolerance", m_impl->postProcessSettings.ssrDepthTolerance));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uFadeIn", m_impl->postProcessSettings.ssrFadeIn));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat("uFadeOut", m_impl->postProcessSettings.ssrFadeOut));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformInt("uDestWidth", static_cast<std::int32_t>(ssrDesc.width)));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformInt("uDestHeight", static_cast<std::int32_t>(ssrDesc.height)));
                    if (m_impl->computeSystem.EnqueueDispatch(dispatch) &&
                        m_impl->computeSystem.ExecuteQueuedDispatches(commandBuffer) > 0U) {
                        m_impl->lastFrameDiagnostics.computeSsrUsed = true;
                    }
                });
        } else {
            const std::array<RenderGraphResourceUse, 3U> ssrPassResources{
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{ssrResource, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "ScreenSpaceReflections", ssrPassResources,
                [this, projection, inverseProjection, isOrthographic,
                 depthNdcScale, depthNdcBias, projA, projB, invProjX, invProjY, fastDepthReconstruct](
                    ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->ssrTarget;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::Clear;
                    passDesc.clearColor = {0.0F, 0.0F, 0.0F, 0.0F};
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->ssrProgram->SetInt("uColorTexture", 0);
                    m_impl->ssrProgram->SetInt("uDepthTexture", 1);
                    m_impl->ssrProgram->SetMatrix4x4("uProjection", projection);
                    m_impl->ssrProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
                    m_impl->ssrProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
                    m_impl->ssrProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                    m_impl->ssrProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                    m_impl->ssrProgram->SetFloat("uProjA", projA);
                    m_impl->ssrProgram->SetFloat("uProjB", projB);
                    m_impl->ssrProgram->SetFloat("uInvProjX", invProjX);
                    m_impl->ssrProgram->SetFloat("uInvProjY", invProjY);
                    m_impl->ssrProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
                    m_impl->ssrProgram->SetVector3("uCameraPosition", m_impl->environmentCameraPosition);
                    m_impl->ssrProgram->SetFloat("uCameraNear", m_impl->environmentCameraNear);
                    m_impl->ssrProgram->SetFloat("uCameraFar", m_impl->environmentCameraFar);
                    m_impl->ssrProgram->SetInt("uMaxSteps", static_cast<std::int32_t>(m_impl->postProcessSettings.ssrMaxSteps));
                    m_impl->ssrProgram->SetFloat("uDepthTolerance", m_impl->postProcessSettings.ssrDepthTolerance);
                    m_impl->ssrProgram->SetFloat("uFadeIn", m_impl->postProcessSettings.ssrFadeIn);
                    m_impl->ssrProgram->SetFloat("uFadeOut", m_impl->postProcessSettings.ssrFadeOut);
                    m_impl->ssrProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->colorTarget, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.BindTexture(m_impl->depthTarget, 1U);
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        }
    }

    RenderGraphResourceHandle finalBloomResource{};
    if (bloomActive) {
        m_impl->lastFrameDiagnostics.bloomPassRecorded = true;
        m_impl->lastFrameDiagnostics.bloomMipCountUsed = bloomMipCountUsed;
        std::array<RenderGraphResourceHandle, kMaximumBloomMipCount> bloomBrightResources{};
        std::array<RenderGraphResourceHandle, kMaximumBloomMipCount> bloomBlurAResources{};
        std::array<RenderGraphResourceHandle, kMaximumBloomMipCount> bloomBlurBResources{};
        for (std::uint32_t mipIndex = 0U; mipIndex < bloomMipCountUsed; ++mipIndex) {
            const std::string suffix = std::to_string(mipIndex);
            bloomBrightResources[mipIndex] = renderGraph.ImportTexture(
                m_impl->bloomMipTargets[mipIndex].bright, std::string{"BloomBright"} + suffix);
            bloomBlurAResources[mipIndex] = renderGraph.ImportTexture(
                m_impl->bloomMipTargets[mipIndex].blurA, std::string{"BloomBlurA"} + suffix);
            bloomBlurBResources[mipIndex] = renderGraph.ImportTexture(
                m_impl->bloomMipTargets[mipIndex].blurB, std::string{"BloomBlurB"} + suffix);
        }

        const float bloomThreshold = hasPostOverride
                                         ? m_impl->environmentFrame.bloomThreshold
                                         : kBloomThreshold;
        const float configuredBloomIntensity = hasPostOverride
                                                   ? m_impl->environmentFrame.bloomIntensity
                                                   : 1.0F;
        const float bloomSoftKnee = hasPostOverride
                                        ? m_impl->environmentFrame.bloomSoftKnee
                                        : kBloomSoftKnee;
        const float bloomExposure = m_impl->environmentFrame.exposure > 0.0F
                                        ? m_impl->environmentFrame.exposure
                                        : 1.0F;
        const std::array<RenderGraphResourceUse, 2U> brightPassResources{
            RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read},
            RenderGraphResourceUse{bloomBrightResources[0U], RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "BloomBrightPass", brightPassResources,
            [this, bloomThreshold, configuredBloomIntensity, bloomSoftKnee, bloomExposure](
                ICommandBuffer& commandBuffer) {
                RenderPassDesc passDesc;
                passDesc.colorAttachment = m_impl->bloomMipTargets[0U].bright;
                passDesc.depthAttachment = kInvalidTextureHandle;
                passDesc.colorLoadOp = LoadOp::DontCare;
                commandBuffer.BeginRenderPass(passDesc);
                m_impl->bloomBrightPassProgram->SetInt("uSourceTexture", 0);
                m_impl->bloomBrightPassProgram->SetFloat("uBloomThreshold", bloomThreshold);
                m_impl->bloomBrightPassProgram->SetFloat("uBloomIntensity", configuredBloomIntensity);
                m_impl->bloomBrightPassProgram->SetFloat("uBloomSoftKnee", bloomSoftKnee);
                m_impl->bloomBrightPassProgram->SetFloat("uExposure", bloomExposure);
                m_impl->bloomBrightPassProgram->ApplyTo(commandBuffer);
                commandBuffer.BindTexture(m_impl->colorTarget, 0U);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                }
                commandBuffer.Draw(3);
                commandBuffer.EndRenderPass();
            });

        std::array<std::pair<std::uint32_t, std::uint32_t>, kMaximumBloomMipCount> mipSizes{};
        mipSizes[0U] = {HalfExtent(m_impl->targetWidth), HalfExtent(m_impl->targetHeight)};
        for (std::uint32_t mipIndex = 1U; mipIndex < bloomMipCountUsed; ++mipIndex) {
            mipSizes[mipIndex] = {HalfExtent(mipSizes[mipIndex - 1U].first),
                                  HalfExtent(mipSizes[mipIndex - 1U].second)};
            const std::array<RenderGraphResourceUse, 2U> downsampleResources{
                RenderGraphResourceUse{bloomBrightResources[mipIndex - 1U], RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{bloomBrightResources[mipIndex], RenderGraphResourceAccess::Write}};
            const std::string downsampleName = "BloomDownsample" + std::to_string(mipIndex);
            renderGraph.AddPass(
                downsampleName, downsampleResources,
                [this, mipIndex](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->bloomMipTargets[mipIndex].bright;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->bloomDownsampleProgram->SetInt("uSourceTexture", 0);
                    m_impl->bloomDownsampleProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->bloomMipTargets[mipIndex - 1U].bright, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        }

        if (bloomMipCountUsed == 1U) {
            const float texelSizeX = 1.0F / static_cast<float>(mipSizes[0U].first);
            const float texelSizeY = 1.0F / static_cast<float>(mipSizes[0U].second);
            const std::array<RenderGraphResourceUse, 2U> blurHResources{
                RenderGraphResourceUse{bloomBrightResources[0U], RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{bloomBlurAResources[0U], RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "BloomBlurH", blurHResources,
                [this, texelSizeX, texelSizeY](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->bloomMipTargets[0U].blurA;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->bloomBlurProgram->SetInt("uSourceTexture", 0);
                    m_impl->bloomBlurProgram->SetInt("uUpsampleMode", 0);
                    m_impl->bloomBlurProgram->SetFloat("uBlurDirectionX", 1.0F);
                    m_impl->bloomBlurProgram->SetFloat("uBlurDirectionY", 0.0F);
                    m_impl->bloomBlurProgram->SetFloat("uTexelSizeX", texelSizeX);
                    m_impl->bloomBlurProgram->SetFloat("uTexelSizeY", texelSizeY);
                    m_impl->bloomBlurProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->bloomMipTargets[0U].bright, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });

            const std::array<RenderGraphResourceUse, 2U> blurVResources{
                RenderGraphResourceUse{bloomBlurAResources[0U], RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{bloomBlurBResources[0U], RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "BloomBlurV", blurVResources,
                [this, texelSizeX, texelSizeY](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = m_impl->bloomMipTargets[0U].blurB;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->bloomBlurProgram->SetInt("uSourceTexture", 0);
                    m_impl->bloomBlurProgram->SetInt("uUpsampleMode", 0);
                    m_impl->bloomBlurProgram->SetFloat("uBlurDirectionX", 0.0F);
                    m_impl->bloomBlurProgram->SetFloat("uBlurDirectionY", 1.0F);
                    m_impl->bloomBlurProgram->SetFloat("uTexelSizeX", texelSizeX);
                    m_impl->bloomBlurProgram->SetFloat("uTexelSizeY", texelSizeY);
                    m_impl->bloomBlurProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->bloomMipTargets[0U].blurA, 0U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                });
        } else {
            // Progressive 3x3 tent upsample from coarsest mip down to mip 0 into blurB[0].
            for (std::uint32_t step = bloomMipCountUsed - 1U; step > 0U; --step) {
                const std::uint32_t fineMip = step - 1U;
                const bool firstStep = (step == bloomMipCountUsed - 1U);
                const RenderGraphResourceHandle coarseResource =
                    firstStep ? bloomBrightResources[step] : bloomBlurBResources[step];
                const TextureHandle coarseTexture =
                    firstStep ? m_impl->bloomMipTargets[step].bright : m_impl->bloomMipTargets[step].blurB;
                const TextureHandle fineTexture = m_impl->bloomMipTargets[fineMip].bright;
                const TextureHandle dstTexture = m_impl->bloomMipTargets[fineMip].blurB;
                const float coarseTexelX = 1.0F / static_cast<float>(mipSizes[step].first);
                const float coarseTexelY = 1.0F / static_cast<float>(mipSizes[step].second);
                const std::array<RenderGraphResourceUse, 3U> upsampleResources{
                    RenderGraphResourceUse{coarseResource, RenderGraphResourceAccess::Read},
                    RenderGraphResourceUse{bloomBrightResources[fineMip], RenderGraphResourceAccess::Read},
                    RenderGraphResourceUse{bloomBlurBResources[fineMip], RenderGraphResourceAccess::Write}};
                const std::string upsampleName = "BloomUpsample" + std::to_string(fineMip);
                renderGraph.AddPass(
                    upsampleName, upsampleResources,
                    [this, coarseTexture, fineTexture, dstTexture, coarseTexelX, coarseTexelY](
                        ICommandBuffer& commandBuffer) {
                        RenderPassDesc passDesc;
                        passDesc.colorAttachment = dstTexture;
                        passDesc.depthAttachment = kInvalidTextureHandle;
                        passDesc.colorLoadOp = LoadOp::DontCare;
                        commandBuffer.BeginRenderPass(passDesc);
                        m_impl->bloomBlurProgram->SetInt("uSourceTexture", 0);
                        m_impl->bloomBlurProgram->SetInt("uHigherMipTexture", 1);
                        m_impl->bloomBlurProgram->SetInt("uUpsampleMode", 1);
                        m_impl->bloomBlurProgram->SetFloat("uUpsampleScatter", 0.65F);
                        m_impl->bloomBlurProgram->SetFloat("uTexelSizeX", coarseTexelX);
                        m_impl->bloomBlurProgram->SetFloat("uTexelSizeY", coarseTexelY);
                        m_impl->bloomBlurProgram->ApplyTo(commandBuffer);
                        commandBuffer.BindTexture(coarseTexture, 0U);
                        if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                            commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                        }
                        commandBuffer.BindTexture(fineTexture, 1U);
                        if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                            commandBuffer.BindSampler(m_impl->clampLinearSampler, 1U);
                        }
                        commandBuffer.Draw(3);
                        commandBuffer.EndRenderPass();
                    });
            }
        }
        finalBloomResource = bloomBlurBResources[0U];
    }

    RenderGraphResourceHandle toneMappingColorResource = colorResource;
    TextureHandle toneMappingColorTexture = m_impl->colorTarget;
    if (taaActive) {
        if (auto* const taaSet = m_impl->ActiveTargetSetMutable(); taaSet != nullptr) {
            const std::uint32_t writeIdx = taaSet->taaHistoryWriteIndex & 1U;
            const std::uint32_t readIdx = 1U - writeIdx;
            const TextureHandle historyReadTex = taaSet->taaHistoryTargets[readIdx];
            const TextureHandle historyWriteTex = taaSet->taaHistoryTargets[writeIdx];
            const bool historyReady = taaSet->taaHistoryValid && motionBlurHistoryReady;
            Math::Matrix4x4 inverseCurrentVp{};
            const bool vpInvertible = Math::TryInverse(effectiveViewProjection, inverseCurrentVp);
            const RenderGraphResourceHandle taaHistoryReadRes =
                renderGraph.ImportTexture(historyReadTex, "TAAHistoryRead");
            const RenderGraphResourceHandle taaHistoryWriteRes =
                renderGraph.ImportTexture(historyWriteTex, "TAAHistoryWrite");
            const std::array<RenderGraphResourceUse, 4U> taaUses{
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{taaHistoryReadRes, RenderGraphResourceAccess::Read},
                RenderGraphResourceUse{taaHistoryWriteRes, RenderGraphResourceAccess::Write}};
            renderGraph.AddPass(
                "TAAResolve", taaUses,
                [this, historyReadTex, historyWriteTex, historyReady, vpInvertible, inverseCurrentVp,
                 previousMotionBlurViewProjection, depthNdcScale, depthNdcBias](ICommandBuffer& commandBuffer) {
                    RenderPassDesc passDesc;
                    passDesc.colorAttachment = historyWriteTex;
                    passDesc.depthAttachment = kInvalidTextureHandle;
                    passDesc.colorLoadOp = LoadOp::DontCare;
                    commandBuffer.BeginRenderPass(passDesc);
                    m_impl->taaResolveProgram->SetInt("uCurrentColorTexture", 0);
                    m_impl->taaResolveProgram->SetInt("uHistoryColorTexture", 1);
                    m_impl->taaResolveProgram->SetInt("uDepthTexture", 2);
                    m_impl->taaResolveProgram->SetMatrix4x4("uInverseViewProjection", inverseCurrentVp);
                    m_impl->taaResolveProgram->SetMatrix4x4("uPreviousViewProjection",
                                                               previousMotionBlurViewProjection);
                    m_impl->taaResolveProgram->SetFloat("uDepthNdcScale", depthNdcScale);
                    m_impl->taaResolveProgram->SetFloat("uDepthNdcBias", depthNdcBias);
                    m_impl->taaResolveProgram->SetFloat(
                        "uHistoryWeight",
                        std::clamp(m_impl->postProcessSettings.taaHistoryWeight, 0.0F, 0.96F));
                    m_impl->taaResolveProgram->SetInt("uHistoryValid", (historyReady && vpInvertible) ? 1 : 0);
                    m_impl->taaResolveProgram->SetVector2(
                        "uTexelSize",
                        Math::Vector2{1.0F / static_cast<float>(std::max<std::uint32_t>(m_impl->targetWidth, 1U)),
                                         1.0F / static_cast<float>(std::max<std::uint32_t>(m_impl->targetHeight, 1U))});
                    m_impl->taaResolveProgram->ApplyTo(commandBuffer);
                    commandBuffer.BindTexture(m_impl->colorTarget, 0U);
                    commandBuffer.BindTexture(historyReadTex, 1U);
                    commandBuffer.BindTexture(m_impl->depthTarget, 2U);
                    if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 0U);
                        commandBuffer.BindSampler(m_impl->clampLinearSampler, 1U);
                    }
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, 2U);
                    }
                    commandBuffer.Draw(3);
                    commandBuffer.EndRenderPass();
                    m_impl->lastFrameDiagnostics.temporalAAPassApplied = true;
                });
            toneMappingColorResource = taaHistoryWriteRes;
            toneMappingColorTexture = historyWriteTex;
            taaSet->taaHistoryValid = true;
            taaSet->taaHistoryWriteIndex = 1U - writeIdx;
            ++m_impl->taaFrameIndex;
        }
    }

    const bool froxelFogActive =
        !capturingProbe && computeImagePassSupported &&
        m_impl->postProcessSettings.froxelFogEnabled &&
        (m_impl->environmentFrame.fogEnabled || m_impl->fogVolumeCount > 0U) &&
        m_impl->froxelFogTexture != kInvalidTextureHandle &&
        m_impl->froxelFogComputeProgram != kInvalidPipelineHandle &&
        m_impl->computeSystem.IsProgramLive(m_impl->froxelFogComputeProgram);
    RenderGraphResourceHandle froxelFogResource{};
    if (froxelFogActive) {
        m_impl->lastFrameDiagnostics.froxelFogPassRecorded = true;
        froxelFogResource =
            renderGraph.ImportTexture(m_impl->froxelFogTexture, "FroxelVolumetricFog");
        const std::array<RenderGraphResourceUse, 1U> froxelPassResources{
            RenderGraphResourceUse{froxelFogResource, RenderGraphResourceAccess::Write}};
        renderGraph.AddPass(
            "FroxelVolumetricFog", froxelPassResources,
            [this, isOrthographic, orthoHalfHeight](ICommandBuffer& commandBuffer) {
                ComputeDispatchDesc dispatch;
                dispatch.program = m_impl->froxelFogComputeProgram;
                dispatch.groupCountX = 2U;
                dispatch.groupCountY = 2U;
                dispatch.groupCountZ = 1U;
                dispatch.textures.push_back(ComputeTextureBinding{m_impl->froxelFogTexture, 0U});
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uCameraPosition", m_impl->environmentCameraPosition));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uCameraRight", m_impl->skyCameraRight));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uCameraUp", m_impl->skyCameraUp));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uCameraForward", m_impl->skyCameraForward));
                dispatch.uniforms.push_back(MakeComputeUniformFloat("uTanHalfFov", m_impl->skyTanHalfFov));
                dispatch.uniforms.push_back(MakeComputeUniformFloat("uAspect", m_impl->environmentAspect));
                dispatch.uniforms.push_back(
                    MakeComputeUniformInt("uOrthographic", isOrthographic ? 1 : 0));
                dispatch.uniforms.push_back(MakeComputeUniformFloat("uOrthoHalfHeight", orthoHalfHeight));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uCameraNear", m_impl->environmentCameraNear));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uCameraFar", m_impl->environmentCameraFar));
                dispatch.uniforms.push_back(
                    MakeComputeUniformInt("uFlipClipY", m_impl->ClipSpaceYDown() ? 1 : 0));
                dispatch.uniforms.push_back(
                    MakeComputeUniformInt("uFogEnabled", m_impl->environmentFrame.fogEnabled ? 1 : 0));
                dispatch.uniforms.push_back(MakeComputeUniformInt(
                    "uFogMode", static_cast<std::int32_t>(m_impl->environmentFrame.fogMode)));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uFogDensity", m_impl->environmentFrame.fogDensity));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uFogStart", m_impl->environmentFrame.fogStart));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uFogEnd", m_impl->environmentFrame.fogEnd));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uFogHeight", m_impl->environmentFrame.fogHeight));
                dispatch.uniforms.push_back(MakeComputeUniformFloat(
                    "uFogHeightFalloff", m_impl->environmentFrame.fogHeightFalloff));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uFogColor", m_impl->environmentFrame.fogColor));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uFogSunScatter", m_impl->environmentFrame.fogSunScatter));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uSunDirection", m_impl->sunDirection));
                dispatch.uniforms.push_back(
                    MakeComputeUniformVector3("uSunColor", m_impl->sunColor));
                dispatch.uniforms.push_back(
                    MakeComputeUniformFloat("uSunEnergy", m_impl->sunEnergy));
                dispatch.uniforms.push_back(MakeComputeUniformFloat(
                    "uLightVolumetricFogEnergy", m_impl->sunVolumetricFogEnergy));

                const std::size_t activeFogVolumes =
                    std::min(m_impl->fogVolumeCount, Scene::kMaximumFogVolumesPerFrame);
                dispatch.uniforms.push_back(MakeComputeUniformInt(
                    "uFogVolumeCount", static_cast<std::int32_t>(activeFogVolumes)));
                const auto& fogNames = GetRendererUniformNames().fogVolumes;
                for (std::size_t volumeIndex = 0U; volumeIndex < activeFogVolumes; ++volumeIndex) {
                    const Scene::FogVolume3DFrame& volume = m_impl->fogVolumes[volumeIndex];
                    const FogVolumeUniformNames& names = fogNames[volumeIndex];
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.position, volume.worldPosition));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.axisX, volume.axisX));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.axisY, volume.axisY));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.axisZ, volume.axisZ));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.scale, volume.worldScale));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.size, volume.size));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat(names.density, volume.density));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.albedo, volume.albedo));
                    dispatch.uniforms.push_back(MakeComputeUniformVector3(names.emission, volume.emission));
                    dispatch.uniforms.push_back(MakeComputeUniformFloat(names.edgeFade, volume.edgeFade));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformFloat(names.heightFalloff, volume.heightFalloff));
                    dispatch.uniforms.push_back(
                        MakeComputeUniformInt(names.shape, static_cast<std::int32_t>(volume.shape)));
                }
                if (m_impl->computeSystem.EnqueueDispatch(dispatch)) {
                    static_cast<void>(m_impl->computeSystem.ExecuteQueuedDispatches(commandBuffer));
                }
            });
    }

    // The default framebuffer is an external presentation surface, not a TextureHandle; the
    // scene color, depth, shadow cascades, and active post-process targets are declared explicitly
    // as Read dependencies while this unified pass writes that external output.
    std::array<RenderGraphResourceUse, 10U> toneMappingResources{};
    std::size_t toneMappingResourceCount = 0U;
    toneMappingResources[toneMappingResourceCount++] =
        RenderGraphResourceUse{toneMappingColorResource, RenderGraphResourceAccess::Read};
    toneMappingResources[toneMappingResourceCount++] =
        RenderGraphResourceUse{depthResource, RenderGraphResourceAccess::Read};
    if (shadowsReady) {
        for (const RenderGraphResourceHandle shadowResource : shadowResources) {
            toneMappingResources[toneMappingResourceCount++] =
                RenderGraphResourceUse{shadowResource, RenderGraphResourceAccess::Read};
        }
    }
    if (ssaoActive && ssaoResource.IsValid()) {
        toneMappingResources[toneMappingResourceCount++] =
            RenderGraphResourceUse{ssaoResource, RenderGraphResourceAccess::Read};
    }
    if (contactShadowActive && contactShadowResource.IsValid()) {
        toneMappingResources[toneMappingResourceCount++] =
            RenderGraphResourceUse{contactShadowResource, RenderGraphResourceAccess::Read};
    }
    if (ssrActive && ssrResource.IsValid()) {
        toneMappingResources[toneMappingResourceCount++] =
            RenderGraphResourceUse{ssrResource, RenderGraphResourceAccess::Read};
    }
    if (bloomActive && finalBloomResource.IsValid()) {
        toneMappingResources[toneMappingResourceCount++] =
            RenderGraphResourceUse{finalBloomResource, RenderGraphResourceAccess::Read};
    }
    if (froxelFogActive && froxelFogResource.IsValid()) {
        toneMappingResources[toneMappingResourceCount++] =
            RenderGraphResourceUse{froxelFogResource, RenderGraphResourceAccess::Read};
    }

    // An unlinked program records no work: do not declare a phantom read (and barrier) while
    // shader compilation is pending. The callback retains its defensive readiness check.
    if (m_impl->toneMappingProgram->IsValid()) renderGraph.AddPass(
        "ToneMapping",
        std::span<const RenderGraphResourceUse>{toneMappingResources.data(), toneMappingResourceCount},
        [this, toneMappingColorTexture, inverseProjection, previousMotionBlurViewProjection, motionBlurHistoryReady,
         shadowsReady, isOrthographic, orthoHalfHeight, sunDiscActive, capturingProbe, hasPostOverride,
         ssaoActive, contactShadowActive, ssrActive, bloomActive, froxelFogActive,
         depthNdcScale, depthNdcBias, projA, projB, invProjX, invProjY, fastDepthReconstruct,
         &lightSpaceMatrices, &cascadeSplits](
            ICommandBuffer& commandBuffer) {
            if (!m_impl->toneMappingProgram->IsValid()) {
                return;
            }
            // Fog is the only block the lean variant compiles out, so a fog-free frame gets the
            // same math with far fewer registers; an unusable lean program falls back to full.
            const bool leanToneMapping =
                m_impl->toneMappingLeanProgram != nullptr && m_impl->toneMappingLeanProgram->IsValid() &&
                m_impl->toneMappingLeanAllowed && !m_impl->environmentFrame.fogEnabled &&
                m_impl->fogVolumeCount == 0U;
            const auto& toneMappingProgram =
                leanToneMapping ? m_impl->toneMappingLeanProgram : m_impl->toneMappingProgram;
            m_impl->lastFrameDiagnostics.toneMappingPassRecorded = true;
            const bool fastApproximateAAEnabled =
                m_impl->postProcessSettings.fastApproximateAAEnabled && !m_impl->probeCaptureViewActive;
            m_impl->lastFrameDiagnostics.fastApproximateAAPassApplied = fastApproximateAAEnabled;
            RenderPassDesc passDesc;
            passDesc.colorAttachment = m_impl->destinationTextureOverride.has_value()
                                           ? m_impl->destinationTextureOverride->first
                                           : kInvalidTextureHandle;
            passDesc.depthAttachment = m_impl->destinationTextureOverride.has_value()
                                           ? m_impl->destinationTextureOverride->second
                                           : kInvalidTextureHandle;
            // Tier 2.3: the override target's rendered layers (explicit zeros when unset, so a
            // full-frame call keeps targeting layer 0 even if this desc object is ever reused).
            passDesc.colorLayer = m_impl->destinationTextureOverride.has_value()
                                      ? m_impl->destinationColorLayerOverride
                                      : 0U;
            passDesc.depthLayer = m_impl->destinationTextureOverride.has_value()
                                      ? m_impl->destinationDepthLayerOverride
                                      : 0U;
            // A caller-supplied destination texture is generally not the size of the presentation
            // surface, and a render pass that names no viewport inherits the surface's. Without
            // this the fullscreen tone-mapping triangle would be rasterised at surface size while
            // only the texture-sized corner of it was captured, cropping the frame rather than
            // filling the texture. destinationViewportOverride (RenderFrameToRegion's explicit
            // sub-region) still wins when set, since that caller is asking for a crop on purpose.
            passDesc.viewportOverride = m_impl->destinationViewportOverride;
            if (!passDesc.viewportOverride.has_value() && m_impl->destinationTextureOverride.has_value() &&
                m_impl->destinationTextureSizeOverride.has_value()) {
                passDesc.viewportOverride =
                    ViewportRect{Math::Vector2i{0, 0},
                                    Math::Vector2i{static_cast<std::int32_t>(m_impl->destinationTextureSizeOverride->first),
                                                      static_cast<std::int32_t>(m_impl->destinationTextureSizeOverride->second)}};
            }
            commandBuffer.BeginRenderPass(passDesc);
            toneMappingProgram->SetInt("uSourceTexture", 0);
            toneMappingProgram->SetInt("uNearestUpscaling",
                                                 m_impl->postProcessSettings.nearestUpscalingEnabled ? 1 : 0);
            const std::int32_t toneMappingMethod =
                !m_impl->postProcessSettings.acesToneMappingEnabled
                    ? 0
                    : static_cast<std::int32_t>(std::min(m_impl->postProcessSettings.toneMappingMethod, 2U));
            toneMappingProgram->SetInt("uToneMappingMethod", toneMappingMethod);
            toneMappingProgram->SetFloat("uSharpeningAmount",
                                                   m_impl->postProcessSettings.sharpeningAmount);
            toneMappingProgram->SetInt("uDitheringEnabled",
                                                 m_impl->postProcessSettings.ditheringEnabled ? 1 : 0);
            toneMappingProgram->SetInt("uFastApproximateAA", fastApproximateAAEnabled ? 1 : 0);
            toneMappingProgram->SetInt(
                "uScreenSpaceAAQuality", static_cast<std::int32_t>(m_impl->postProcessSettings.fastApproximateAAQuality));
            toneMappingProgram->SetFloat("uFxaaTexelX", m_impl->humanEyeTexelX);
            toneMappingProgram->SetFloat("uFxaaTexelY", m_impl->humanEyeTexelY);
            toneMappingProgram->SetInt("uSceneDepthTexture", 1);
            // A 3D View with a sky behind it is opaque; a probe or a see-through view keeps coverage.
            toneMappingProgram->SetInt("uWriteCoverageAlpha",
                                                   m_impl->destinationTextureOverride.has_value() &&
                                                           !(m_impl->uiViewCaptureActive && !m_impl->captureTransparentBackground)
                                                       ? 1
                                                       : 0);
            const bool encodeSrgbOutput =
                (!capturingProbe || m_impl->uiViewCaptureActive) &&
                (m_impl->destinationTextureOverride.has_value() ||
                 !m_impl->renderDevice.IsPresentationSurfaceSrgb());
            toneMappingProgram->SetInt("uEncodeSrgbOutput", encodeSrgbOutput ? 1 : 0);
            toneMappingProgram->SetInt("uSsaoCompositeEnabled", ssaoActive ? 1 : 0);
            toneMappingProgram->SetInt("uContactShadowCompositeEnabled", contactShadowActive ? 1 : 0);
            toneMappingProgram->SetInt("uSsrCompositeEnabled", ssrActive ? 1 : 0);
            toneMappingProgram->SetInt("uBloomCompositeEnabled", bloomActive ? 1 : 0);
            toneMappingProgram->SetInt("uHasColorGrading",
                                                 hasPostOverride && m_impl->environmentFrame.postProcessingEnabled ? 1 : 0);
            toneMappingProgram->SetInt("uHasLutTexture", m_impl->lutTextureEnabled ? 1 : 0);
            toneMappingProgram->SetInt("uLutTexture",
                                                 static_cast<std::int32_t>(kToneMappingLutTextureSlot));
            toneMappingProgram->SetInt("uSsaoTexture",
                                                 static_cast<std::int32_t>(kToneMappingSsaoTextureSlot));
            toneMappingProgram->SetInt("uContactShadowTexture",
                                                 static_cast<std::int32_t>(kToneMappingContactShadowTextureSlot));
            toneMappingProgram->SetInt("uSsrTexture",
                                                 static_cast<std::int32_t>(kToneMappingSsrTextureSlot));
            toneMappingProgram->SetInt("uBloomTexture",
                                                 static_cast<std::int32_t>(kToneMappingBloomTextureSlot));
            if (!leanToneMapping) {
                toneMappingProgram->SetInt("uFroxelFogEnabled", froxelFogActive ? 1 : 0);
                toneMappingProgram->SetInt(
                    "uFroxelFogTexture",
                    static_cast<std::int32_t>(kToneMappingFroxelFogTextureSlot));
            }
            toneMappingProgram->SetFloat("uDepthNdcScale", depthNdcScale);
            toneMappingProgram->SetFloat("uDepthNdcBias", depthNdcBias);
            toneMappingProgram->SetFloat("uProjA", projA);
            toneMappingProgram->SetFloat("uProjB", projB);
            toneMappingProgram->SetFloat("uInvProjX", invProjX);
            toneMappingProgram->SetFloat("uInvProjY", invProjY);
            toneMappingProgram->SetInt("uFastReconstruct", fastDepthReconstruct ? 1 : 0);
            if (m_impl->ClipSpaceYDown()) {
                toneMappingProgram->SetInt("uFlipClipY", 1);
            }
            toneMappingProgram->SetInt("uHumanEye", m_impl->humanEyeEnabled ? 1 : 0);
            toneMappingProgram->SetFloat("uHumanEyeCenterScale", m_impl->humanEyeCenterScale);
            toneMappingProgram->SetFloat("uHumanEyeTexelX", m_impl->humanEyeTexelX);
            toneMappingProgram->SetFloat("uHumanEyeTexelY", m_impl->humanEyeTexelY);
            toneMappingProgram->SetFloat("uExposure", m_impl->environmentFrame.exposure);
            if (!leanToneMapping)
                toneMappingProgram->SetInt("uFogEnabled", m_impl->environmentFrame.fogEnabled ? 1 : 0);
            if (!leanToneMapping)
                toneMappingProgram->SetInt("uFogMode",
                                                   static_cast<std::int32_t>(m_impl->environmentFrame.fogMode));
            if (!leanToneMapping)
                toneMappingProgram->SetVector3("uFogColor", m_impl->environmentFrame.fogColor);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogDensity", m_impl->environmentFrame.fogDensity);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogStart", m_impl->environmentFrame.fogStart);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogEnd", m_impl->environmentFrame.fogEnd);
            toneMappingProgram->SetMatrix4x4("uInverseProjection", inverseProjection);
            toneMappingProgram->SetFloat("uCameraNear", m_impl->environmentCameraNear);
            toneMappingProgram->SetFloat("uCameraFar", m_impl->environmentCameraFar);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogSkyAffect", m_impl->environmentFrame.fogSkyAffect);
            toneMappingProgram->SetInt(
                "uSkyCovers", m_impl->environmentFrame.hasEnvironment && !m_impl->captureTransparentBackground ? 1 : 0);
            toneMappingProgram->SetInt("uOrthographic", isOrthographic ? 1 : 0);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uOrthoHalfHeight", orthoHalfHeight);
            toneMappingProgram->SetFloat("uBrightness", m_impl->environmentFrame.brightness);
            toneMappingProgram->SetFloat("uContrast", m_impl->environmentFrame.contrast);
            toneMappingProgram->SetFloat("uSaturation", m_impl->environmentFrame.saturation);
            toneMappingProgram->SetVector3("uColorFilter", m_impl->environmentFrame.colorFilter);
            const float vignetteIntensity = m_impl->environmentFrame.postProcessingEnabled
                                                ? m_impl->environmentFrame.vignetteIntensity
                                                : 0.0F;
            toneMappingProgram->SetFloat("uVignetteIntensity", vignetteIntensity);
            toneMappingProgram->SetFloat("uVignetteRadius", m_impl->environmentFrame.vignetteRadius);
            const float chromaticAberrationIntensity = m_impl->environmentFrame.postProcessingEnabled
                                                           ? m_impl->environmentFrame.chromaticAberrationIntensity
                                                           : 0.0F;
            toneMappingProgram->SetFloat("uChromaticAberrationIntensity",
                                                    chromaticAberrationIntensity);
            const float filmGrainIntensity = m_impl->environmentFrame.postProcessingEnabled
                                                 ? m_impl->environmentFrame.filmGrainIntensity
                                                 : 0.0F;
            toneMappingProgram->SetFloat("uFilmGrainIntensity", filmGrainIntensity);
            toneMappingProgram->SetInt(
                "uFilmGrainFrame", static_cast<std::int32_t>(m_impl->renderSystem.GetFrameIndex() % 4096U));
            const float lensDistortionIntensity = m_impl->environmentFrame.postProcessingEnabled
                                                      ? m_impl->environmentFrame.lensDistortionIntensity
                                                      : 0.0F;
            toneMappingProgram->SetFloat("uLensDistortionIntensity", lensDistortionIntensity);
            const bool depthOfFieldEnabled = m_impl->environmentFrame.postProcessingEnabled &&
                                             m_impl->environmentFrame.depthOfFieldEnabled;
            toneMappingProgram->SetInt("uDepthOfFieldEnabled", depthOfFieldEnabled ? 1 : 0);
            toneMappingProgram->SetInt(
                "uDepthOfFieldFocusMode",
                static_cast<std::int32_t>(m_impl->environmentFrame.depthOfFieldFocusMode));
            toneMappingProgram->SetInt(
                "uDepthOfFieldBokehShape",
                static_cast<std::int32_t>(m_impl->environmentFrame.depthOfFieldBokehShape));
            toneMappingProgram->SetFloat("uDepthOfFieldFocusDistance",
                                                    m_impl->environmentFrame.depthOfFieldFocusDistance);
            toneMappingProgram->SetFloat("uDepthOfFieldAperture",
                                                    m_impl->environmentFrame.depthOfFieldAperture);
            toneMappingProgram->SetInt(
                "uDepthOfFieldQuality",
                static_cast<std::int32_t>(std::min(m_impl->environmentFrame.depthOfFieldQuality, 2U)));
            const bool motionBlurEnabled = m_impl->environmentFrame.postProcessingEnabled &&
                                           m_impl->environmentFrame.motionBlurEnabled && motionBlurHistoryReady;
            toneMappingProgram->SetInt("uMotionBlurEnabled", motionBlurEnabled ? 1 : 0);
            toneMappingProgram->SetFloat(
                "uMotionBlurStrength", motionBlurEnabled ? m_impl->environmentFrame.motionBlurStrength : 0.0F);
            toneMappingProgram->SetInt(
                "uMotionBlurSampleCount",
                static_cast<std::int32_t>(std::clamp(m_impl->environmentFrame.motionBlurSampleCount, 4U, 12U)));
            toneMappingProgram->SetMatrix4x4("uPreviousViewProjection", previousMotionBlurViewProjection);
            toneMappingProgram->SetVector3("uCameraPosition", m_impl->environmentCameraPosition);
            toneMappingProgram->SetVector3("uCameraRight", m_impl->skyCameraRight);
            toneMappingProgram->SetVector3("uCameraUp", m_impl->skyCameraUp);
            toneMappingProgram->SetVector3("uCameraForward", m_impl->skyCameraForward);
            toneMappingProgram->SetFloat("uTanHalfFov", m_impl->skyTanHalfFov);
            toneMappingProgram->SetFloat("uAspect", m_impl->environmentAspect);
            toneMappingProgram->SetVector3("uSunDirection", m_impl->sunDirection);
            if (!leanToneMapping)
                toneMappingProgram->SetVector3("uSunColor", m_impl->sunColor);
            toneMappingProgram->SetFloat("uSunEnergy", m_impl->sunEnergy);
            toneMappingProgram->SetFloat(
                "uSunAngularDiameter", sunDiscActive ? m_impl->sunDiscAngularDiameterDegrees : 0.0F);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogHeight", m_impl->environmentFrame.fogHeight);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogHeightFalloff", m_impl->environmentFrame.fogHeightFalloff);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uFogSunScatter", m_impl->environmentFrame.fogSunScatter);
            if (!leanToneMapping)
                toneMappingProgram->SetFloat("uLightVolumetricFogEnergy", m_impl->sunVolumetricFogEnergy);
            if (!leanToneMapping)
                toneMappingProgram->SetInt("uFogVolumeCount",
                                                   static_cast<std::int32_t>(m_impl->fogVolumeCount));
            const auto& fogNames = GetRendererUniformNames().fogVolumes;
            const std::size_t activeFogVolumes =
                std::min(m_impl->fogVolumeCount, Scene::kMaximumFogVolumesPerFrame);
            if (!leanToneMapping) {
                for (std::size_t volumeIndex = 0; volumeIndex < activeFogVolumes; ++volumeIndex) {
                    const Scene::FogVolume3DFrame& volume = m_impl->fogVolumes[volumeIndex];
                    const FogVolumeUniformNames& names = fogNames[volumeIndex];
                    toneMappingProgram->SetVector3(names.position, volume.worldPosition);
                    toneMappingProgram->SetVector3(names.axisX, volume.axisX);
                    toneMappingProgram->SetVector3(names.axisY, volume.axisY);
                    toneMappingProgram->SetVector3(names.axisZ, volume.axisZ);
                    toneMappingProgram->SetVector3(names.scale, volume.worldScale);
                    toneMappingProgram->SetVector3(names.size, volume.size);
                    toneMappingProgram->SetVector3(names.albedo, volume.albedo);
                    toneMappingProgram->SetVector3(names.emission, volume.emission);
                    toneMappingProgram->SetFloat(names.density, volume.density);
                    toneMappingProgram->SetFloat(names.heightFalloff, volume.heightFalloff);
                    toneMappingProgram->SetFloat(names.edgeFade, volume.edgeFade);
                    toneMappingProgram->SetInt(names.shape, static_cast<std::int32_t>(volume.shape));
            }
            }
            const bool volumetricShadowsActive = shadowsReady && m_impl->sunVolumetricFogEnergy > 0.0F;
            if (!leanToneMapping)
                toneMappingProgram->SetInt("uVolumetricShadowsEnabled", volumetricShadowsActive ? 1 : 0);
            const auto& uniformNames = GetRendererUniformNames();
            if (!leanToneMapping) {
                for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
                    toneMappingProgram->SetMatrix4x4(
                        uniformNames.lightSpaceMatrices[cascadeIndex],
                        lightSpaceMatrices[cascadeIndex]);
                    toneMappingProgram->SetFloat(
                        uniformNames.shadowCascadeSplits[cascadeIndex],
                        cascadeSplits[cascadeIndex]);
                    toneMappingProgram->SetInt(
                        uniformNames.shadowMapTextures[cascadeIndex],
                        static_cast<std::int32_t>(kShadowCascadeFirstTextureSlot + cascadeIndex));
            }
            }
            if (volumetricShadowsActive) {
                m_impl->lastFrameDiagnostics.volumetricFogPassRecorded = true;
            }
            toneMappingProgram->SetInt("uLutEnabled", m_impl->environmentFrame.lutEnabled ? 1 : 0);
            toneMappingProgram->SetFloat("uLutContribution", m_impl->environmentFrame.lutContribution);
            toneMappingProgram->ApplyTo(commandBuffer);
            commandBuffer.BindTexture(toneMappingColorTexture, 0U);
            const SamplerHandle colorSampler = m_impl->postProcessSettings.nearestUpscalingEnabled
                                                      ? m_impl->shadowPointSampler
                                                      : m_impl->clampLinearSampler;
            if (colorSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(colorSampler, 0U);
            }
            commandBuffer.BindTexture(m_impl->depthTarget, 1U);
            if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                commandBuffer.BindSampler(m_impl->shadowPointSampler, 1U);
            }
            if (shadowsReady) {
                for (std::size_t cascadeIndex = 0; cascadeIndex < kShadowCascadeCount; ++cascadeIndex) {
                    const std::uint32_t slot =
                        kShadowCascadeFirstTextureSlot + static_cast<std::uint32_t>(cascadeIndex);
                    commandBuffer.BindTexture(m_impl->shadowMapTargets[cascadeIndex], slot);
                    if (m_impl->shadowPointSampler != kInvalidSamplerHandle) {
                        commandBuffer.BindSampler(m_impl->shadowPointSampler, slot);
                    }
                }
            }
            if (m_impl->lutTextureEnabled && m_impl->lutTextureHandle != kInvalidTextureHandle) {
                commandBuffer.BindTexture(m_impl->lutTextureHandle, kToneMappingLutTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingLutTextureSlot);
                }
            }
            if (ssaoActive) {
                commandBuffer.BindTexture(m_impl->ssaoTarget, kToneMappingSsaoTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingSsaoTextureSlot);
                }
            }
            if (contactShadowActive) {
                commandBuffer.BindTexture(m_impl->contactShadowTarget, kToneMappingContactShadowTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingContactShadowTextureSlot);
                }
            }
            if (ssrActive) {
                commandBuffer.BindTexture(m_impl->ssrTarget, kToneMappingSsrTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingSsrTextureSlot);
                }
            }
            if (bloomActive) {
                commandBuffer.BindTexture(m_impl->bloomMipTargets[0U].blurB, kToneMappingBloomTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingBloomTextureSlot);
                }
            }
            if (froxelFogActive) {
                commandBuffer.BindTexture(m_impl->froxelFogTexture, kToneMappingFroxelFogTextureSlot);
                if (m_impl->clampLinearSampler != kInvalidSamplerHandle) {
                    commandBuffer.BindSampler(m_impl->clampLinearSampler, kToneMappingFroxelFogTextureSlot);
                }
            }
            commandBuffer.Draw(3);
            commandBuffer.EndRenderPass();
        });

    std::size_t worldCanvasesCount = 0U;
    entityManager.ForEach<Scene::CanvasComponent, Scene::WorldTransformComponent>(
        [&worldCanvasesCount](Scene::Entity, const Scene::CanvasComponent& canvas,
                              const Scene::WorldTransformComponent&) {
            if (canvas.visible && canvas.renderMode == Scene::CanvasRenderMode::WorldSpace) {
                ++worldCanvasesCount;
            }
        });
    m_impl->lastFrameDiagnostics.worldSpaceCanvasesRendered = worldCanvasesCount;

    // UI overlay renders whenever the frame's destination size is known - the plain presentation
    // surface (targetWidth/targetHeight), an explicit sub-region (destinationViewportOverride), or
    // (Phase U3b) a RenderFrameToTarget() caller-supplied texture whose size it passed directly
    // (destinationTextureSizeOverride) - TextureHandle itself has no queryable size on
    // IRenderDevice, which is why that call must supply it explicitly.
    if (m_impl->uiRuntimeForFrame != nullptr && !capturingProbe) {
        const std::uint32_t uiWidth = m_impl->destinationTextureSizeOverride.has_value()
                                           ? m_impl->destinationTextureSizeOverride->first
                                       : m_impl->destinationViewportOverride.has_value()
                                           ? static_cast<std::uint32_t>(
                                                 m_impl->destinationViewportOverride->size.x)
                                           : m_impl->targetWidth;
        const std::uint32_t uiHeight = m_impl->destinationTextureSizeOverride.has_value()
                                            ? m_impl->destinationTextureSizeOverride->second
                                        : m_impl->destinationViewportOverride.has_value()
                                            ? static_cast<std::uint32_t>(
                                                  m_impl->destinationViewportOverride->size.y)
                                            : m_impl->targetHeight;
        if (uiWidth > 0U && uiHeight > 0U) {
            const std::array<RenderGraphResourceUse, 1U> uiOverlayResources{
                RenderGraphResourceUse{colorResource, RenderGraphResourceAccess::Read}};
            renderGraph.AddPass(
                "UIOverlay", uiOverlayResources,
                [this, &entityManager, uiWidth, uiHeight, worldCanvasesCount, &viewProjection, viewPosition](ICommandBuffer& commandBuffer) {
                    const UI::UIFontAtlas& fontAtlas = m_impl->uiRuntimeForFrame->GetFontAtlas();
                    if (m_impl->uiFontAtlasTexture == kInvalidTextureHandle && fontAtlas.IsValid()) {
                        m_impl->uiFontAtlasTexture = m_impl->renderDevice.CreateTexture(
                            TextureDesc{static_cast<std::uint32_t>(UI::UIFontAtlas::kAtlasWidth),
                                           static_cast<std::uint32_t>(UI::UIFontAtlas::kAtlasHeight),
                                           TextureFormat::RGBA8Unorm, 1},
                            std::as_bytes(std::span(fontAtlas.GetBitmap())));
                    }

                    RenderPassDesc passDesc;
                    // Mirrors the ToneMapping pass's own destinationTextureOverride handling just
                    // above: when RenderFrameToTarget() is the caller, ToneMapping already wrote
                    // into that caller-owned texture pair rather than the presentation surface, so
                    // this pass must draw into the same place - kInvalidTextureHandle here would
                    // otherwise bind FBO 0 (the real window) and silently misdirect the UI overlay.
                    passDesc.colorAttachment = m_impl->destinationTextureOverride.has_value()
                                                    ? m_impl->destinationTextureOverride->first
                                                    : kInvalidTextureHandle;
                    passDesc.depthAttachment = m_impl->destinationTextureOverride.has_value()
                                                    ? m_impl->destinationTextureOverride->second
                                                    : kInvalidTextureHandle;
                    // Tier 2.3: same layers as ToneMapping above — this pass overdraws that pass's
                    // target, so a probe face's UI (when enabled) lands on the face's own layer.
                    passDesc.colorLayer = m_impl->destinationTextureOverride.has_value()
                                                  ? m_impl->destinationColorLayerOverride
                                                  : 0U;
                    passDesc.depthLayer = m_impl->destinationTextureOverride.has_value()
                                                  ? m_impl->destinationDepthLayerOverride
                                                  : 0U;
                    passDesc.colorLoadOp = LoadOp::Load;
                    // Must preserve MainColor's real depth values (RenderPassDesc's own default
                    // is Clear->1.0) - this pass now writes its own 0.0 depth for visible UI pixels
                    // (see uiOverlayProgramDesc's own comment), and clearing first would wipe every
                    // 3D mesh's real depth back to "nothing drawn here" for any host compositing
                    // against this depth buffer, exactly as colorLoadOp = Load already preserves the
                    // color buffer's own prior content.
                    passDesc.depthLoadOp = LoadOp::Load;
                    passDesc.viewportOverride = m_impl->destinationViewportOverride;
                    commandBuffer.BeginRenderPass(passDesc);

                    if (worldCanvasesCount > 0U) {
                        entityManager.ForEach<Scene::CanvasComponent, Scene::WorldTransformComponent>(
                            [this, &commandBuffer, &viewProjection, viewPosition](
                                Scene::Entity, const Scene::CanvasComponent& canvas,
                                const Scene::WorldTransformComponent& world) {
                                if (!canvas.visible || canvas.renderMode != Scene::CanvasRenderMode::WorldSpace) {
                                    return;
                                }
                                const Math::Matrix4x4 worldMatrix = canvas.billboard
                                    ? Scene::ComputeWorldSpaceCanvasBillboardTransform(
                                          canvas, world.worldPosition, viewPosition, world.worldScale)
                                    : Scene::ComputeWorldSpaceCanvasTransform(
                                          canvas, world.worldPosition, world.worldRotation, world.worldScale);
                                const Math::Matrix4x4 canvasViewProj = viewProjection * worldMatrix;
                                static_cast<void>(m_impl->RecordUIOverlayItems(
                                    m_impl->uiRuntimeForFrame->GetDrawBatch(), canvasViewProj, commandBuffer));
                            });
                    }

                    Math::Matrix4x4 uiProjection = Math::Matrix4x4::Orthographic(
                        0.0F, static_cast<float>(uiWidth), static_cast<float>(uiHeight), 0.0F, -1.0F, 1.0F);
                    if (m_impl->ClipSpaceYDown()) {
                        uiProjection = FlipProjectionClipY(uiProjection);
                    }
                    static_cast<void>(m_impl->RecordUIOverlayItems(m_impl->uiRuntimeForFrame->GetDrawBatch(),
                                                                       uiProjection, commandBuffer));
                    commandBuffer.EndRenderPass();
                });
        }
    }

    const bool gpuTimestampsEnabled =
        !capturingProbe && m_impl->renderDevice.IsUsable() && !m_impl->gpuTimestampCreationFailed &&
        m_impl->renderDevice.GetCapabilities().timestampQueries != RenderFeatureSupport::Unsupported;
    Impl::GpuFrameTimingSlot* activeWriteSlot = nullptr;
    if (gpuTimestampsEnabled) {
        const std::size_t harvestIdx =
            static_cast<std::size_t>((m_impl->gpuTimingFrame + 1U) % Impl::kGpuTimestampRingFrames);
        Impl::GpuFrameTimingSlot& harvestSlot = m_impl->gpuTimingSlots[harvestIdx];
        if (harvestSlot.frameActive) {
            RenderQueryResult beginRes{};
            RenderQueryResult endRes{};
            if (m_impl->renderDevice.GetQueryResult(harvestSlot.frameBeginQuery, beginRes, false) ==
                    RenderOperationResult::Success &&
                m_impl->renderDevice.GetQueryResult(harvestSlot.frameEndQuery, endRes, false) ==
                    RenderOperationResult::Success &&
                endRes.value >= beginRes.value) {
                m_impl->lastResolvedGpuFrameMs =
                    static_cast<float>(endRes.value - beginRes.value) / 1.0e6F;
                std::uint32_t resolvedPasses = 0U;
                Core::ProfilerCapture* const capture = Core::ProfilerCapture::GetGlobalCapture();
                for (const Impl::GpuPassTimingSlot& pass : harvestSlot.passes) {
                    if (!pass.active) {
                        continue;
                    }
                    RenderQueryResult passBegin{};
                    RenderQueryResult passEnd{};
                    if (m_impl->renderDevice.GetQueryResult(pass.beginQuery, passBegin, false) ==
                            RenderOperationResult::Success &&
                        m_impl->renderDevice.GetQueryResult(pass.endQuery, passEnd, false) ==
                            RenderOperationResult::Success &&
                        passEnd.value >= passBegin.value &&
                        passBegin.value >= beginRes.value) {
                        ++resolvedPasses;
                        if (capture != nullptr && capture->IsActive()) {
                            capture->EmitSpanFast(
                                Core::DiagnosticCategory::Gpu, pass.name,
                                harvestSlot.cpuFrameAnchorNs + (passBegin.value - beginRes.value),
                                harvestSlot.cpuFrameAnchorNs + (passEnd.value - beginRes.value), 0U,
                                harvestSlot.frameNumber);
                        }
                    }
                }
                m_impl->lastResolvedGpuPassCount = resolvedPasses;
            }
            harvestSlot.frameActive = false;
            for (Impl::GpuPassTimingSlot& pass : harvestSlot.passes) {
                pass.active = false;
            }
        }

        const std::size_t writeIdx =
            static_cast<std::size_t>(m_impl->gpuTimingFrame % Impl::kGpuTimestampRingFrames);
        Impl::GpuFrameTimingSlot& writeSlot = m_impl->gpuTimingSlots[writeIdx];
        writeSlot.frameActive = false;
        for (Impl::GpuPassTimingSlot& pass : writeSlot.passes) {
            pass.active = false;
        }
        if (writeSlot.frameBeginQuery == kInvalidQueryHandle) {
            if (m_impl->renderDevice.CreateQuery(RenderQueryKind::Timestamp,
                                                 writeSlot.frameBeginQuery) !=
                RenderOperationResult::Success) {
                m_impl->gpuTimestampCreationFailed = true;
            }
        }
        if (!m_impl->gpuTimestampCreationFailed && writeSlot.frameEndQuery == kInvalidQueryHandle) {
            if (m_impl->renderDevice.CreateQuery(RenderQueryKind::Timestamp,
                                                 writeSlot.frameEndQuery) !=
                RenderOperationResult::Success) {
                m_impl->gpuTimestampCreationFailed = true;
            }
        }
        if (!m_impl->gpuTimestampCreationFailed &&
            writeSlot.frameBeginQuery != kInvalidQueryHandle &&
            writeSlot.frameEndQuery != kInvalidQueryHandle) {
            activeWriteSlot = &writeSlot;
            writeSlot.cpuFrameAnchorNs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            writeSlot.frameNumber = m_impl->gpuTimingFrame + 1U;
        }
    }

    m_impl->renderSystem.BeginFrame();
    ICommandBuffer& commandBuffer = m_impl->renderSystem.GetFrameCommandBuffer();
    if (activeWriteSlot != nullptr) {
        const RenderOperationResult stamped =
            commandBuffer.WriteTimestamp(activeWriteSlot->frameBeginQuery);
        activeWriteSlot->frameActive =
            (stamped == RenderOperationResult::Success ||
             stamped == RenderOperationResult::Recorded);
    }

    RenderGraphOptions graphOptions;
    graphOptions.emitBarriers = commandBuffer.GetMemoryBarrierSupport() != RenderFeatureSupport::Unsupported;
    Core::ProfilerCapture* const activeCapture = Core::ProfilerCapture::GetGlobalCapture();
    if (!capturingProbe && activeCapture != nullptr && activeCapture->IsActive()) {
        const std::uint64_t captureFrame = m_impl->gpuTimingFrame + 1U;
        graphOptions.onPassBegin = [this, activeWriteSlot](ICommandBuffer& commands,
                                                           const std::size_t passOrderIndex,
                                                           const std::string_view debugName) {
            if (passOrderIndex >= Impl::kMaximumTimedGpuPasses) {
                return;
            }
            const std::uint64_t nowNs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            m_impl->activePassCpuBeginNs[passOrderIndex] = nowNs;
            if (activeWriteSlot != nullptr && activeWriteSlot->frameActive &&
                !m_impl->gpuTimestampCreationFailed) {
                if (activeWriteSlot->passes.size() <= passOrderIndex) {
                    activeWriteSlot->passes.resize(passOrderIndex + 1U);
                }
                Impl::GpuPassTimingSlot& slot = activeWriteSlot->passes[passOrderIndex];
                slot.name.assign(debugName);
                slot.active = false;
                if (slot.beginQuery == kInvalidQueryHandle &&
                    m_impl->renderDevice.CreateQuery(RenderQueryKind::Timestamp, slot.beginQuery) !=
                        RenderOperationResult::Success) {
                    m_impl->gpuTimestampCreationFailed = true;
                    return;
                }
                if (slot.endQuery == kInvalidQueryHandle &&
                    m_impl->renderDevice.CreateQuery(RenderQueryKind::Timestamp, slot.endQuery) !=
                        RenderOperationResult::Success) {
                    m_impl->gpuTimestampCreationFailed = true;
                    return;
                }
                const RenderOperationResult stamped = commands.WriteTimestamp(slot.beginQuery);
                slot.active = (stamped == RenderOperationResult::Success ||
                               stamped == RenderOperationResult::Recorded);
            }
        };
        graphOptions.onPassEnd = [this, activeCapture, activeWriteSlot, captureFrame](
                                     ICommandBuffer& commands, const std::size_t passOrderIndex,
                                     const std::string_view debugName) {
            if (passOrderIndex >= Impl::kMaximumTimedGpuPasses) {
                return;
            }
            const std::uint64_t endNs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            const std::uint64_t beginNs = m_impl->activePassCpuBeginNs[passOrderIndex];
            activeCapture->EmitSpanFast(Core::DiagnosticCategory::Render, debugName, beginNs,
                                        endNs >= beginNs ? endNs : beginNs, 0U, captureFrame);
            if (activeWriteSlot != nullptr && activeWriteSlot->frameActive &&
                passOrderIndex < activeWriteSlot->passes.size() &&
                activeWriteSlot->passes[passOrderIndex].active) {
                const RenderOperationResult stamped =
                    commands.WriteTimestamp(activeWriteSlot->passes[passOrderIndex].endQuery);
                if (stamped != RenderOperationResult::Success &&
                    stamped != RenderOperationResult::Recorded) {
                    activeWriteSlot->passes[passOrderIndex].active = false;
                }
            }
        };
    }

    const bool graphExecuted = renderGraph.Execute(commandBuffer, graphOptions).IsCompleted();
    AE_ASSERT(graphExecuted && "Renderer3D must build a valid render graph");
    if (activeWriteSlot != nullptr && activeWriteSlot->frameActive) {
        const RenderOperationResult stamped =
            commandBuffer.WriteTimestamp(activeWriteSlot->frameEndQuery);
        if (stamped != RenderOperationResult::Success &&
            stamped != RenderOperationResult::Recorded) {
            activeWriteSlot->frameActive = false;
        }
    }
    m_impl->renderSystem.EndFrame();
    if (!capturingProbe) {
        ++m_impl->gpuTimingFrame;
        m_impl->lastFrameDiagnostics.lastGpuFrameMs = m_impl->lastResolvedGpuFrameMs;
        m_impl->lastFrameDiagnostics.gpuTimedPassesCount = m_impl->lastResolvedGpuPassCount;
    }
    if (!capturingProbe && graphExecuted) {
        constexpr std::uint32_t kHiZWidth = 64U;
        constexpr std::uint32_t kHiZHeight = 36U;
        std::vector<float> hiZDepth(static_cast<std::size_t>(kHiZWidth) * kHiZHeight, 1.0F);
        bool anyOccluderRasterized = false;
        std::vector<Scene::Occluder3DSnapshot> hiZOccluders;
        Scene::CollectOccluder3DSnapshots(entityManager, hiZOccluders);
        for (const Scene::Occluder3DSnapshot& occ : hiZOccluders) {
            if (!occ.config.enabled) {
                continue;
            }
            const Math::Aabb worldBox{occ.worldPosition - occ.config.halfExtents,
                                      occ.worldPosition + occ.config.halfExtents};
            const std::array<Math::Vector3, 8U> corners{{
                {worldBox.min.x, worldBox.min.y, worldBox.min.z},
                {worldBox.max.x, worldBox.min.y, worldBox.min.z},
                {worldBox.min.x, worldBox.max.y, worldBox.min.z},
                {worldBox.max.x, worldBox.max.y, worldBox.min.z},
                {worldBox.min.x, worldBox.min.y, worldBox.max.z},
                {worldBox.max.x, worldBox.min.y, worldBox.max.z},
                {worldBox.min.x, worldBox.max.y, worldBox.max.z},
                {worldBox.max.x, worldBox.max.y, worldBox.max.z},
            }};
            float minU = 1.0F;
            float maxU = 0.0F;
            float minV = 1.0F;
            float maxV = 0.0F;
            float farthestFrontDepth = 0.0F;
            bool crossesNear = false;
            for (const Math::Vector3& c : corners) {
                const float cx = effectiveViewProjection.m[0][0] * c.x + effectiveViewProjection.m[0][1] * c.y +
                                 effectiveViewProjection.m[0][2] * c.z + effectiveViewProjection.m[0][3];
                const float cy = effectiveViewProjection.m[1][0] * c.x + effectiveViewProjection.m[1][1] * c.y +
                                 effectiveViewProjection.m[1][2] * c.z + effectiveViewProjection.m[1][3];
                const float cz = effectiveViewProjection.m[2][0] * c.x + effectiveViewProjection.m[2][1] * c.y +
                                 effectiveViewProjection.m[2][2] * c.z + effectiveViewProjection.m[2][3];
                const float cw = effectiveViewProjection.m[3][0] * c.x + effectiveViewProjection.m[3][1] * c.y +
                                 effectiveViewProjection.m[3][2] * c.z + effectiveViewProjection.m[3][3];
                if (cw <= 1.0e-5F) {
                    crossesNear = true;
                    break;
                }
                const float invW = 1.0F / cw;
                minU = std::min(minU, cx * invW * 0.5F + 0.5F);
                maxU = std::max(maxU, cx * invW * 0.5F + 0.5F);
                minV = std::min(minV, cy * invW * 0.5F + 0.5F);
                maxV = std::max(maxV, cy * invW * 0.5F + 0.5F);
                farthestFrontDepth = std::max(farthestFrontDepth, std::clamp(cz * invW, 0.0F, 1.0F));
            }
            if (crossesNear || maxU <= 0.0F || minU >= 1.0F || maxV <= 0.0F || minV >= 1.0F) {
                continue;
            }
            const std::uint32_t x0 = static_cast<std::uint32_t>(
                std::clamp(minU, 0.0F, 1.0F) * static_cast<float>(kHiZWidth - 1U));
            const std::uint32_t x1 = static_cast<std::uint32_t>(
                std::clamp(maxU, 0.0F, 1.0F) * static_cast<float>(kHiZWidth - 1U));
            const std::uint32_t y0 = static_cast<std::uint32_t>(
                std::clamp(minV, 0.0F, 1.0F) * static_cast<float>(kHiZHeight - 1U));
            const std::uint32_t y1 = static_cast<std::uint32_t>(
                std::clamp(maxV, 0.0F, 1.0F) * static_cast<float>(kHiZHeight - 1U));
            for (std::uint32_t py = y0; py <= y1; ++py) {
                for (std::uint32_t px = x0; px <= x1; ++px) {
                    float& dst = hiZDepth[static_cast<std::size_t>(py) * kHiZWidth + px];
                    dst = std::min(dst, farthestFrontDepth);
                }
            }
            anyOccluderRasterized = true;
        }
        if (anyOccluderRasterized &&
            m_impl->hiZPyramid.BuildFromDepthBuffer(hiZDepth, kHiZWidth, kHiZHeight)) {
            m_impl->previousHiZViewProjection = effectiveViewProjection;
            m_impl->hiZHistoryValid = true;
        } else {
            m_impl->hiZPyramid.Clear();
            m_impl->hiZHistoryValid = false;
        }

        m_impl->previousMotionBlurViewProjection = viewProjection;
        m_impl->previousMotionBlurCameraEntity = cameraEntity;
        m_impl->previousMotionBlurAspect = aspectRatio;
        m_impl->motionBlurHistoryValid = true;
    }
}

} // namespace AE::Render
