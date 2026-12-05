// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "vulkan_render_device_impl.h"

namespace AE::Render {

RenderOperationResult VulkanRenderDevice::SubmitWithSync(std::unique_ptr<ICommandBuffer> commandBuffer,
                                                                  const SubmitDesc &desc) {
    if (desc.waits.empty() && desc.signals.empty()) {
        Submit(std::move(commandBuffer));
        return RenderOperationResult::Success;
    }
    if (commandBuffer == nullptr)
        return RenderOperationResult::InvalidArgument;
    auto* vulkanCommands = dynamic_cast<VulkanCommandBuffer*>(commandBuffer.get());
    if (vulkanCommands == nullptr) {
        AE_WARNING("VulkanRenderDevice::SubmitWithSync: command buffer was not created by this "
                    "device; ignoring submission");
        return RenderOperationResult::InvalidArgument;
    }
    if (!m_impl->usable)
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    if (!impl.timelineSemaphoresEnabled)
        return RenderOperationResult::Unsupported;
    // Validation against the live semaphore table. The counter read is a snapshot: a signal that
    // is valid now stays valid, because only this queue and host signals (which the same rule
    // guards) can move it.
    std::vector<std::uint32_t> seen;
    const auto unique = [&seen](const std::uint32_t handleValue) {
        if (std::find(seen.begin(), seen.end(), handleValue) != seen.end())
            return false;
        seen.push_back(handleValue);
        return true;
    };
    for (const SemaphoreWait &wait : desc.waits) {
        if (impl.userSemaphores.find(wait.semaphore.value) == impl.userSemaphores.end())
            return RenderOperationResult::InvalidHandle;
        if (!unique(wait.semaphore.value))
            return RenderOperationResult::InvalidArgument;
    }
    for (const SemaphoreSignal &signal : desc.signals) {
        const auto found = impl.userSemaphores.find(signal.semaphore.value);
        if (found == impl.userSemaphores.end())
            return RenderOperationResult::InvalidHandle;
        if (!unique(signal.semaphore.value))
            return RenderOperationResult::InvalidArgument;
        std::uint64_t current = 0U;
        if (impl.vk.vkGetSemaphoreCounterValue(impl.device, found->second, &current) != VK_SUCCESS)
            return RenderOperationResult::SystemError;
        if (!IsSemaphoreSignalValueValid(current, signal.value)) {
            AE_ERROR("VulkanRenderDevice: SubmitWithSync refused a non-increasing signal value");
            return RenderOperationResult::InvalidArgument;
        }
    }
    {
        const std::lock_guard<std::mutex> submissionLock(impl.submissionMutex);
        impl.frameSubmissions.push_back(Impl::Submission{
            vulkanCommands->TakeCommands(), vulkanCommands->TakeRetainedResources(),
            std::vector<SemaphoreWait>(desc.waits.begin(), desc.waits.end()),
            std::vector<SemaphoreSignal>(desc.signals.begin(), desc.signals.end())});
    }
    return RenderOperationResult::Success;
}

/// Replays one submitted recorded command buffer's ops into the frame's already-open swapchain
/// render pass. The M2a model is a single shared native render pass per frame (matching what
/// GlRenderDevice does with the default framebuffer): a submitted pass that targets the
/// "default framebuffer" (invalid color+depth attachments) maps to pass-already-open ops —
/// BeginRenderPass/EndRenderPass become scheduling markers, never native begin/end.
/// Submitted passes that name real texture attachments are skipped with a one-shot warning —
/// offscreen targets land with the texture milestone.
void VulkanRenderDevice::ReplayRecordedCommands(const std::vector<RecordedCommand>& commands) {
    Impl& impl = *m_impl;
    bool passActiveForThisList = false;
    (void)passActiveForThisList; // referenced inside the visit; silence when empty list

    // --- M2b uniform machinery -------------------------------------------------------
    // Per-draw flush: snapshot every reflected UBO shadow into a fresh cursor-aligned
    // region of the frame UBO, bind the pipeline's descriptor set with those dynamic
    // offsets, and push the constant-block shadow. No per-draw descriptor writes, no
    // per-frame descriptor churn — the simple dynamic-UBO pattern. Returns false when
    // the frame UBO is exhausted: the caller SKIPS the draw loudly (never binds stale
    // regions, since the GPU could still read them).
    // GL-global texture-unit state for this submission replay (slot -> texture handle id):
    // BindTexture mirrors glActiveTexture+glBindTexture — program-independent. A pipeline's
    // i-th reflected sampler binding reads slot i at draw time.
    std::map<std::uint32_t, std::uint32_t> currentTextureValues;
    // Tier 2.2: replay-local sampler binds, the per-slot sampling state paired with
    // currentTextureValues (unbound/destroyed slots resolve to 0 = device default).
    std::map<std::uint32_t, std::uint32_t> currentSamplerValues;
    // M2f: replay-local storage-buffer binds, the SSBO analogue of currentTextureValues
    // (GL shader-storage binding-point semantics; validated at the command handler below).
    std::map<std::uint32_t, std::uint32_t> currentStorageValues;
    // WP5d: replay-local uniform-buffer binds (slot -> buffer handle id), mirroring
    // glBindBufferBase(GL_UNIFORM_BUFFER, slot, ...): a pipeline's i-th reflected uniform block
    // reads slot i when a live Uniform buffer is bound, or falls back to the SetUniform* frame
    // ring when unbound/destroyed.
    std::map<std::uint32_t, std::uint32_t> currentUniformBufferValues;

    // M5b: invalidate every cached descriptor set that references `textureValue` — a
    // storage-image GENERAL transition changes the texture's layout permanently and any
    // baked sampled/storage descriptor would contradict it. Invalidated sets park in
    // deferredDescriptorSetFrees instead of being freed here: this frame's already-
    // recorded binds may still reference them (freeing a set bound in a pending command
    // buffer is undefined); the next Present's post-fence point frees them.
    const auto invalidateCachedSetsReferencingTexture = [&impl](const std::uint32_t textureValue) {
        for (auto& [pipelineValue, pipelineRecord] : impl.pipelines) {
            (void)pipelineValue;
            for (auto cacheIt = pipelineRecord.cachedTextureSets.begin();
                 cacheIt != pipelineRecord.cachedTextureSets.end();) {
                const auto mentioned = pipelineRecord.cachedTextureTextures.find(cacheIt->first);
                if (mentioned != pipelineRecord.cachedTextureTextures.end() &&
                    std::find(mentioned->second.begin(), mentioned->second.end(), textureValue) !=
                        mentioned->second.end()) {
                    for (std::uint32_t s = 0U; s < pipelineRecord.descriptorSetLayoutCount; ++s) {
                        if (cacheIt->second[s] != VK_NULL_HANDLE) {
                            impl.frameSlots[impl.currentFrameSlot]
                                .deferredDescriptorSetFrees.push_back(cacheIt->second[s]);
                        }
                    }
                    pipelineRecord.cachedTextureTextures.erase(mentioned);
                    pipelineRecord.cachedStorageBuffers.erase(cacheIt->first);
                    pipelineRecord.cachedUniformBuffers.erase(cacheIt->first);
                    pipelineRecord.cachedTextureSamplers.erase(cacheIt->first);
                    cacheIt = pipelineRecord.cachedTextureSets.erase(cacheIt);
                } else {
                    ++cacheIt;
                }
            }
        }
    };

    // M5b: transition a storage-image-bound texture to GENERAL — its permanent rest state
    // from here on (GENERAL stays legal for later sampling/attachment; CloseCurrentPass-
    // Dynamic restores pinned textures to it). The barrier must be recorded OUTSIDE any
    // rendering instance, so an open pass is closed first and reopened with Load semantics
    // (content preserved) afterwards. Returns false when the transition is impossible
    // (classic arm: its one native pass spans the whole replay) or the reopen failed —
    // callers skip the offending draw/dispatch loudly rather than record an invalid layout.
    const auto ensureStorageImageGeneral =
        [&impl, &passActiveForThisList, &invalidateCachedSetsReferencingTexture](
            const std::uint32_t textureValue) -> bool {
        Impl::TextureRecord& textureRecord = impl.textures.at(textureValue);
        if (textureRecord.pinnedGeneral) {
            return true; // already GENERAL — permanently
        }
        if (!impl.useDynamicRendering) {
            impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedStorageImageTransition,
                "replay: a storage-image slot was used on a device without core 1.3 dynamic "
                "rendering; the classic arm's single native pass spans the whole replay, so "
                "the GENERAL transition — and the draw/dispatch needing it — is skipped");
            return false;
        }
        const bool passWasOpen = impl.framePassState.passOpen;
        const bool wasSwapchain = impl.framePassState.openPassIsSwapchain;
        Impl::TextureRecord* colorRecord = impl.framePassState.openOffscreenColorRecord;
        Impl::TextureRecord* depthRecord = impl.framePassState.openOffscreenDepthRecord;
        // Tier 2.4: snapshot the extras BEFORE the close below clears them — the reopen replays
        // the same attachments with Load/Store (content must survive the interruption).
        Impl::ExtraColorAttachmentArray reopenExtras{};
        const std::uint32_t reopenExtraCount = impl.framePassState.openExtraColorCount;
        for (std::uint32_t i = 0U; i < reopenExtraCount; ++i) {
            reopenExtras[i].record = impl.framePassState.openExtraColorRecords[i];
            reopenExtras[i].layer = impl.framePassState.openExtraColorLayers[i];
            reopenExtras[i].loadOp = LoadOp::Load;
            reopenExtras[i].storeOp = StoreOp::Store;
        }
        if (passWasOpen) {
            impl.CloseCurrentPassDynamic(); // layout barriers are illegal inside an instance
        }
        VkImageMemoryBarrier toGeneral{};
        toGeneral.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toGeneral.srcAccessMask = textureRecord.currentLayout == VK_IMAGE_LAYOUT_UNDEFINED
                                      ? VkAccessFlags{0U}
                                      : VkAccessFlags{VK_ACCESS_SHADER_READ_BIT};
        toGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        toGeneral.oldLayout = textureRecord.currentLayout; // rest layouts: UNDEFINED (fresh,
        toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;     // content discarded) or SHADER_READ
        toGeneral.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.image = textureRecord.image;
        // Tier 2.3: whole image — pinnedGeneral/currentLayout track per-image, so a partial
        // transition would leave the other layers contradicting the tracked layout.
        toGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, textureRecord.desc.mipLevels,
                                       0U, textureRecord.desc.arrayLayers};
        impl.vk.vkCmdPipelineBarrier(impl.commandBuffer,
                                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     0U, 0U, nullptr, 0U, nullptr, 1U, &toGeneral);
        textureRecord.currentLayout = VK_IMAGE_LAYOUT_GENERAL;
        textureRecord.pinnedGeneral = true;
        // Cached sets anywhere that baked this texture's old layout now contradict it.
        invalidateCachedSetsReferencingTexture(textureValue);
        if (passWasOpen) {
            const VkExtent2D reopenExtent =
                colorRecord != nullptr
                    ? VkExtent2D{colorRecord->desc.width, colorRecord->desc.height}
                    : (depthRecord != nullptr
                           ? VkExtent2D{depthRecord->desc.width, depthRecord->desc.height}
                           : VkExtent2D{0U, 0U});
            const bool reopened =
                wasSwapchain
                    ? impl.BeginSwapchainPassDynamic()
                    : ((colorRecord != nullptr || depthRecord != nullptr) &&
                       impl.BeginOffscreenPassDynamic(
                           colorRecord, depthRecord, reopenExtent,
                           {0.0F, 0.0F, 0.0F, 0.0F}, 1.0F, 0U, LoadOp::Load, LoadOp::Load,
                           impl.framePassState.openColorLayer,
                           impl.framePassState.openDepthLayer, StoreOp::Store,
                           StoreOp::Store, reopenExtras, reopenExtraCount));
            if (!reopened) {
                impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedStorageImageTransition,
                    "replay: reopening the rendering instance after a storage-image layout "
                    "transition failed; the offending draw/dispatch is skipped and later "
                    "in-pass commands are ignored until the next Begin marker");
                passActiveForThisList = false;
                return false;
            }
        }
        return true;
    };

    const auto flushStateForActivePipeline =
        [&impl, &currentTextureValues, &currentSamplerValues, &currentStorageValues,
         &currentUniformBufferValues, &ensureStorageImageGeneral]() -> bool {
        const auto found = impl.pipelines.find(impl.activePipelineValue);
        if (found == impl.pipelines.end()) {
            return true; // no pipeline bound by this replay: nothing to flush
        }
        Impl::PipelineRecord& record = found->second;
        const auto ensureGraphicsPipelineBound = [&impl, &record]() -> bool {
            if (record.isCompute) {
                return true;
            }
            const VkPipeline targetPipeline =
                impl.useDynamicRendering
                    ? impl.GetOrCreateGraphicsPipelineVariant(
                          record, impl.framePassState.openRenderingKey)
                    : record.pipeline;
            if (targetPipeline == VK_NULL_HANDLE) {
                return false;
            }
            if (impl.boundGraphicsVkPipeline != targetPipeline) {
                impl.vk.vkCmdBindPipeline(impl.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                          targetPipeline);
                impl.boundGraphicsVkPipeline = targetPipeline;
            }
            return true;
        };
        if (!ensureGraphicsPipelineBound()) {
            return false;
        }
        // M5a fix: storage-only (and sampler-only) pipelines DO carry shader-bound state — the
        // old M2c-era condition skipped their set binding entirely, which a storage-only compute
        // pipeline (the M5a palette writer) would have turned into silent fallback-buffer reads.
        if (record.uniformBlocks.empty() && !record.pushBlock.valid &&
            record.textureSlots.empty() && record.storageSlots.empty() &&
            record.samplerBindings.empty()) {
            return true; // pipeline carries no shader-bound state at all
        }
        static thread_local std::vector<std::uint32_t> dynamicOffsets; // replay thread only
        static thread_local std::vector<const Impl::BufferRecord*> tupleUniformRecords;
        static thread_local std::vector<std::uint32_t> tupleUniformValues;
        dynamicOffsets.clear();
        tupleUniformRecords.clear();
        tupleUniformValues.clear();
        tupleUniformValues.reserve(record.uniformBlocks.size());
        tupleUniformRecords.reserve(record.uniformBlocks.size());
        bool anyUniformBufferBound = false;
        for (std::size_t blockIndex = 0U; blockIndex < record.uniformBlocks.size(); ++blockIndex) {
            const UniformBlockRef& block = record.uniformBlocks[blockIndex];
            std::uint32_t uboValue = 0U;
            const auto boundUbo =
                currentUniformBufferValues.find(static_cast<std::uint32_t>(blockIndex));
            if (boundUbo != currentUniformBufferValues.end()) {
                const auto bufIt = impl.buffers.find(boundUbo->second);
                if (bufIt != impl.buffers.end() && bufIt->second.usage == BufferUsage::Uniform) {
                    uboValue = boundUbo->second;
                }
            }
            tupleUniformValues.push_back(uboValue);
            tupleUniformRecords.push_back(uboValue != 0U ? &impl.buffers.at(uboValue) : nullptr);
            if (uboValue != 0U) {
                anyUniformBufferBound = true;
                dynamicOffsets.push_back(0U);
            } else {
                const std::uint64_t alignment = impl.frameUboAlignment;
                const std::uint64_t aligned =
                    (impl.frameUboCursor + (alignment - 1U)) & ~(alignment - 1U);
                if (aligned + block.size > Impl::kFrameUboCapacity) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUboExhausted,
                        "replay: frame uniform ring (1 MiB) exhausted; the offending draw and later "
                        "uniform-carrying draws this frame are skipped - split draws across frames "
                        "or shrink uniform traffic (cursor resets every frame)");
                    return false;
                }
                std::memcpy(static_cast<std::byte*>(impl.frameUboMapped) +
                                impl.frameUboBaseOffset + aligned,
                            block.shadow.data(), block.size);
                dynamicOffsets.push_back(
                    static_cast<std::uint32_t>(impl.frameUboBaseOffset + aligned));
                impl.frameUboCursor = aligned + block.size;
            }
        }

        // Which descriptor sets does this draw bind? Uniform-only pipelines with no bound UBO:
        // the static sets built at creation. Tuple-bearing pipelines (textures, M2f storage
        // buffers, or WP5d bound uniform buffers): the sets cached for THIS bound-resource tuple
        // (allocated + fully written on first use; never rewritten in place — a recorded bind
        // would otherwise retroactively change earlier draws).
        Impl::PipelineRecord::DescriptorSetArray setsToBind = record.descriptorSets;
        if (!record.textureSlots.empty() || !record.storageSlots.empty() ||
            !record.samplerBindings.empty() || anyUniformBufferBound) {
            static thread_local std::vector<const Impl::TextureRecord*> tupleRecords;
            static thread_local std::vector<std::uint32_t> tupleValues;
            static thread_local std::string tupleKey;
            tupleRecords.clear();
            tupleValues.clear();
            tupleKey.clear();
            std::size_t totalTextureElemCount = 0U;
            for (const TextureSlotRef& slot : record.textureSlots) {
                totalTextureElemCount += std::max(1U, slot.arrayCount);
            }
            const std::size_t tupleSamplerSlotCount =
                std::max(totalTextureElemCount, record.samplerBindings.size());
            tupleKey.reserve((totalTextureElemCount + tupleSamplerSlotCount +
                              record.storageSlots.size() + tupleUniformValues.size()) *
                             8U);
            const auto appendUintToKey = [](std::string& key, const std::uint32_t v) {
                char digits[16]{};
                const auto [ptr, ec] = std::to_chars(digits, digits + sizeof(digits), v);
                if (ec == std::errc{}) {
                    key.append(digits, static_cast<std::size_t>(ptr - digits));
                }
                key.push_back('#');
            };
            static thread_local std::vector<std::uint32_t> tupleUnitForElem;
            tupleUnitForElem.clear();
            tupleUnitForElem.reserve(totalTextureElemCount);
            tupleValues.reserve(totalTextureElemCount);
            tupleRecords.reserve(totalTextureElemCount);
            std::uint32_t defaultUnitBase = 0U;
            for (std::size_t slotIndex = 0; slotIndex < record.textureSlots.size(); ++slotIndex) {
                const TextureSlotRef& texSlot = record.textureSlots[slotIndex];
                const std::uint32_t count = std::max(1U, texSlot.arrayCount);
                const bool storageImageSlot = texSlot.isStorageImage;
                const bool cubemapSlot = !storageImageSlot && texSlot.isCubemap;
                const std::uint32_t sampledFallback =
                    cubemapSlot ? impl.fallbackCubemapValue : impl.fallbackTextureValue;
                for (std::uint32_t elem = 0U; elem < count; ++elem) {
                    std::uint32_t resolvedUnit = defaultUnitBase + elem;
                    if (!record.samplerUnitOverrides.empty() && !texSlot.name.empty()) {
                        const std::string indexedName =
                            texSlot.name + "[" + std::to_string(elem) + "]";
                        if (const auto ovIt = record.samplerUnitOverrides.find(indexedName);
                            ovIt != record.samplerUnitOverrides.end()) {
                            resolvedUnit = ovIt->second;
                        } else if (elem == 0U) {
                            if (const auto baseIt = record.samplerUnitOverrides.find(texSlot.name);
                                baseIt != record.samplerUnitOverrides.end()) {
                                resolvedUnit = baseIt->second;
                            }
                        }
                    }
                    tupleUnitForElem.push_back(resolvedUnit);

                    std::uint32_t value = storageImageSlot ? impl.fallbackStorageImageValue
                                                           : sampledFallback;
                    const auto bound = currentTextureValues.find(resolvedUnit);
                    if (bound != currentTextureValues.end() &&
                        impl.textures.find(bound->second) != impl.textures.end()) {
                        value = bound->second; // destroyed-after-bind resolves to the fallback
                    }
                    Impl::TextureRecord& slotRecord = impl.textures.at(value);
                    const TextureUsage slotUsage = GetEffectiveTextureUsage(slotRecord.desc);
                    if (!storageImageSlot &&
                        ((cubemapSlot && slotRecord.desc.type != TextureType::Cubemap) ||
                         (!cubemapSlot && slotRecord.desc.type == TextureType::Cubemap))) {
                        value = sampledFallback;
                    } else if (storageImageSlot && !HasTextureUsage(slotUsage, TextureUsage::Storage)) {
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedTextureUsageStorage,
                            "BindTexture: a texture created without TextureUsage::Storage was bound "
                            "to a storage-image slot; the 1x1 black storage sink receives the writes instead");
                        value = impl.fallbackStorageImageValue;
                    } else if (!storageImageSlot && !HasTextureUsage(slotUsage, TextureUsage::Sampled)) {
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedTextureUsageSampled,
                            "BindTexture: a texture created without TextureUsage::Sampled was bound "
                            "to a sampler slot; the 1x1 white fallback is sampled instead");
                        value = sampledFallback;
                    } else if (storageImageSlot && IsTextureFormatCompressed(slotRecord.desc.format)) {
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedStorageImageCompressed,
                            "BindTexture: a block-compressed texture was bound to a storage-image "
                            "slot; compressed formats are sampled-only — the 1x1 black storage sink "
                            "receives the writes instead");
                        value = impl.fallbackStorageImageValue;
                    } else if (storageImageSlot && slotRecord.desc.arrayLayers > 1U) {
                        // Tier 2.3: layered storage images are a follow-up (storage views are
                        // single-layer 2D) — writes deterministically go to the black sink.
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedStorageImageLayered,
                            "BindTexture: an array/cubemap texture was bound to a storage-image "
                            "slot; layered storage images are not supported in Tier 2.3, so the 1x1 "
                            "black storage sink receives the writes instead");
                        value = impl.fallbackStorageImageValue;
                    } else if (IsDepthFormat(slotRecord.desc.format) &&
                               (storageImageSlot || !impl.useDynamicRendering)) {
                        if (storageImageSlot) {
                            impl.WarnOnce(
                                VulkanRenderDevice::Impl::kWarnedStorageImageDepth,
                                "BindTexture: a Depth32Float texture was bound to a storage-image "
                                "slot; depth images are never storage-bound by this RHI — the 1x1 "
                                "black storage sink receives the writes instead");
                            value = impl.fallbackStorageImageValue;
                        } else {
                            impl.WarnOnce(
                                VulkanRenderDevice::Impl::kWarnedDepthTextureSampled,
                                "BindTexture: a Depth32Float texture was bound on a device without "
                                "core dynamic rendering; depth-texture sampling needs the M2e dynamic "
                                "arm — the 1x1 white fallback is sampled instead");
                            value = sampledFallback;
                        }
                    } else if (impl.framePassState.passOpen && !impl.framePassState.openPassIsSwapchain &&
                               (&slotRecord == impl.framePassState.openOffscreenDepthRecord ||
                                slotRecord.image == impl.framePassState.openOffscreenColorImage ||
                                impl.IsRecordAnOpenExtraColor(&slotRecord))) {
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedOffscreenFeedback,
                            "BindTexture: texture is attached to the currently-open offscreen "
                            "pass (feedback loop, undefined in GL as well) — the deterministic "
                            "fallback (1x1 white for sampling, black sink for storage writes) is "
                            "used for this draw");
                        value = storageImageSlot ? impl.fallbackStorageImageValue
                                                 : sampledFallback;
                    }
                    tupleValues.push_back(value);
                    tupleRecords.push_back(&impl.textures.at(value));
                    appendUintToKey(tupleKey, value);
                }
                defaultUnitBase += count;
            }
            // Tier 2.2: sampler section of the tuple key ('p'-prefixed like the 's' storage
            // section below).
            static thread_local std::vector<const Impl::SamplerRecord*> tupleSamplerRecords;
            static thread_local std::vector<std::uint32_t> tupleSamplerValues;
            tupleSamplerRecords.clear();
            tupleSamplerValues.clear();
            tupleSamplerValues.reserve(tupleSamplerSlotCount);
            tupleSamplerRecords.reserve(tupleSamplerSlotCount);
            for (std::size_t slotIndex = 0; slotIndex < tupleSamplerSlotCount; ++slotIndex) {
                const std::uint32_t unitKey = slotIndex < tupleUnitForElem.size()
                    ? tupleUnitForElem[slotIndex]
                    : static_cast<std::uint32_t>(slotIndex);
                std::uint32_t samplerValue = 0U;
                const auto samplerBound = currentSamplerValues.find(unitKey);
                if (samplerBound != currentSamplerValues.end() &&
                    impl.samplers.find(samplerBound->second) != impl.samplers.end()) {
                    samplerValue = samplerBound->second;
                }
                tupleSamplerValues.push_back(samplerValue);
                tupleSamplerRecords.push_back(
                    samplerValue != 0U ? &impl.samplers.at(samplerValue) : nullptr);
                tupleKey.push_back('p');
                appendUintToKey(tupleKey, samplerValue);
            }
            // M2f: storage-buffer section of the tuple key ('s'-prefixed so the concatenated
            // key stays unambiguous next to the texture section). 0 is never a live handle
            // (nextHandleValue starts at 1): an unbound — or destroyed-after-bind — slot
            // resolves to the deterministic zero-filled fallback buffer at write time, the
            // buffer analogue of the white-fallback texture (the replay handler already
            // rejected unknown handles and non-Storage usage with a warn-once, so anything
            // still in currentStorageValues is a live Storage buffer).
            static thread_local std::vector<const Impl::BufferRecord*> tupleStorageRecords;
            static thread_local std::vector<std::uint32_t> tupleStorageValues;
            tupleStorageRecords.clear();
            tupleStorageValues.clear();
            tupleStorageValues.reserve(record.storageSlots.size());
            tupleStorageRecords.reserve(record.storageSlots.size());
            for (std::size_t slotIndex = 0; slotIndex < record.storageSlots.size(); ++slotIndex) {
                std::uint32_t value = 0U;
                const auto bound = currentStorageValues.find(static_cast<std::uint32_t>(slotIndex));
                if (bound != currentStorageValues.end() &&
                    impl.buffers.find(bound->second) != impl.buffers.end()) {
                    value = bound->second;
                }
                tupleStorageValues.push_back(value);
                tupleStorageRecords.push_back(value != 0U ? &impl.buffers.at(value) : nullptr);
                tupleKey.push_back('s');
                appendUintToKey(tupleKey, value);
            }
            // WP5d: uniform-buffer section of the tuple key ('u'-prefixed). 0 means "use the
            // SetUniform* frame ring"; a live Uniform buffer handle routes that block's dynamic
            // UBO descriptor to the caller's VkBuffer at offset 0.
            for (const std::uint32_t uboValue : tupleUniformValues) {
                tupleKey.push_back('u');
                appendUintToKey(tupleKey, uboValue);
            }
            const auto cached = record.cachedTextureSets.find(tupleKey);
            if (cached != record.cachedTextureSets.end()) {
                setsToBind = cached->second;
            } else {
                // M5b: first use of this tuple — every storage-image texture must be GENERAL
                // before its descriptor is baked. The transition records outside any rendering
                // instance (the helper closes/reopens an open pass) and invalidates stale
                // cached sets; on failure this flush skips the draw/dispatch loudly. (A cache
                // HIT never needs this: pinning is permanent and happened at the set's own
                // first-write, and any set predating the pin was invalidated then.)
                std::size_t elemCursor = 0U;
                for (std::size_t slotIndex = 0; slotIndex < record.textureSlots.size();
                     ++slotIndex) {
                    const std::uint32_t count = std::max(1U, record.textureSlots[slotIndex].arrayCount);
                    if (record.textureSlots[slotIndex].isStorageImage) {
                        for (std::uint32_t elem = 0U; elem < count; ++elem) {
                            if (!ensureStorageImageGeneral(tupleValues[elemCursor + elem])) {
                                return false;
                            }
                        }
                    }
                    elemCursor += count;
                }
                VkDescriptorSetAllocateInfo allocateInfo{};
                allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                allocateInfo.descriptorPool = impl.descriptorPool;
                allocateInfo.descriptorSetCount = record.descriptorSetLayoutCount;
                allocateInfo.pSetLayouts = record.descriptorSetLayouts.data();
                Impl::PipelineRecord::DescriptorSetArray freshSets{
                    VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
                if (impl.vk.vkAllocateDescriptorSets(impl.device, &allocateInfo,
                                                     freshSets.data()) != VK_SUCCESS ||
                    freshSets[0] == VK_NULL_HANDLE) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedTextureSetExhausted,
                        "replay: descriptor pool exhausted while caching a texture binding set; "
                        "the offending draw is skipped (raise the M2c pool capacities if a real "
                        "workload legitimately exceeds them)");
                    return false;
                }
                std::vector<VkWriteDescriptorSet> writes;
                std::vector<VkDescriptorBufferInfo> bufferInfos(record.uniformBlocks.size());
                std::vector<VkDescriptorImageInfo> imageInfos(totalTextureElemCount);
                std::vector<VkDescriptorImageInfo> samplerInfos(record.samplerBindings.size());
                std::vector<VkDescriptorBufferInfo> storageInfos(record.storageSlots.size());
                writes.reserve(record.uniformBlocks.size() + record.textureSlots.size() +
                               record.samplerBindings.size() + record.storageSlots.size());
                for (std::size_t index = 0; index < record.uniformBlocks.size(); ++index) {
                    VkDescriptorBufferInfo& bufferInfo = bufferInfos[index];
                    bufferInfo = {};
                    if (tupleUniformRecords[index] != nullptr) {
                        bufferInfo.buffer = tupleUniformRecords[index]->buffer;
                        bufferInfo.offset = 0U;
                        bufferInfo.range = tupleUniformRecords[index]->sizeBytes;
                    } else {
                        bufferInfo.buffer = impl.frameUbo;
                        bufferInfo.offset = 0U;
                        bufferInfo.range = record.uniformBlocks[index].size;
                    }
                    VkWriteDescriptorSet write{};
                    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    write.dstSet = freshSets[record.uniformBlocks[index].set];
                    write.dstBinding = record.uniformBlocks[index].binding;
                    write.descriptorCount = 1U;
                    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                    write.pBufferInfo = &bufferInfo;
                    writes.push_back(write);
                }
                std::size_t writeElemOffset = 0U;
                for (std::size_t index = 0; index < record.textureSlots.size(); ++index) {
                    const TextureSlotRef& texSlot = record.textureSlots[index];
                    const std::uint32_t count = std::max(1U, texSlot.arrayCount);
                    const bool storageImageSlot = texSlot.isStorageImage;
                    for (std::uint32_t elem = 0U; elem < count; ++elem) {
                        const std::size_t flatIdx = writeElemOffset + elem;
                        VkDescriptorImageInfo& imageInfo = imageInfos[flatIdx];
                        imageInfo = {};
                        imageInfo.sampler =
                            (storageImageSlot || texSlot.separateSampler)
                                ? VK_NULL_HANDLE
                                : (tupleSamplerRecords[flatIdx] != nullptr
                                       ? tupleSamplerRecords[flatIdx]->sampler
                                       : tupleRecords[flatIdx]->sampler);
                        imageInfo.imageView =
                            (storageImageSlot && tupleRecords[flatIdx]->storageView != VK_NULL_HANDLE)
                                ? tupleRecords[flatIdx]->storageView
                                : tupleRecords[flatIdx]->view;
                        imageInfo.imageLayout = storageImageSlot
                            ? VK_IMAGE_LAYOUT_GENERAL
                            : (tupleRecords[flatIdx]->pinnedGeneral
                                   ? VK_IMAGE_LAYOUT_GENERAL
                                   : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    }
                    VkWriteDescriptorSet write{};
                    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    write.dstSet = freshSets[texSlot.set];
                    write.dstBinding = texSlot.binding;
                    write.descriptorCount = count;
                    write.descriptorType = storageImageSlot
                        ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                        : (texSlot.separateSampler
                               ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                               : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
                    write.pImageInfo = &imageInfos[writeElemOffset];
                    writes.push_back(write);
                    writeElemOffset += count;
                }
                for (std::size_t index = 0; index < record.samplerBindings.size(); ++index) {
                    VkDescriptorImageInfo& samplerInfo = samplerInfos[index];
                    samplerInfo = {};
                    samplerInfo.sampler = tupleSamplerRecords[index] != nullptr
                        ? tupleSamplerRecords[index]->sampler
                        : impl.fixedSampler;
                    samplerInfo.imageView = VK_NULL_HANDLE; // ignored for SAMPLER-type writes
                    samplerInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    VkWriteDescriptorSet write{};
                    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    write.dstSet = freshSets[record.samplerBindings[index].set];
                    write.dstBinding = record.samplerBindings[index].binding;
                    write.descriptorCount = 1U;
                    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                    write.pImageInfo = &samplerInfo;
                    writes.push_back(write);
                }
                for (std::size_t index = 0; index < record.storageSlots.size(); ++index) {
                    VkDescriptorBufferInfo& storageInfo = storageInfos[index];
                    storageInfo = {};
                    storageInfo.buffer = tupleStorageRecords[index] != nullptr
                        ? tupleStorageRecords[index]->buffer
                        : impl.fallbackStorageBuffer;
                    storageInfo.offset = 0U;
                    storageInfo.range = tupleStorageRecords[index] != nullptr
                        ? tupleStorageRecords[index]->sizeBytes
                        : VulkanRenderDevice::Impl::kFallbackStorageBytes;
                    VkWriteDescriptorSet write{};
                    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    write.dstSet = freshSets[record.storageSlots[index].set];
                    write.dstBinding = record.storageSlots[index].binding;
                    write.descriptorCount = 1U;
                    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    write.pBufferInfo = &storageInfo;
                    writes.push_back(write);
                }
                if (!writes.empty()) {
                    impl.vk.vkUpdateDescriptorSets(
                        impl.device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0U,
                        nullptr);
                }
                record.cachedTextureSets.emplace(tupleKey, freshSets);
                record.cachedTextureTextures.emplace(tupleKey, tupleValues);
                record.cachedStorageBuffers.emplace(tupleKey, tupleStorageValues);
                record.cachedUniformBuffers.emplace(tupleKey, tupleUniformValues);
                record.cachedTextureSamplers.emplace(tupleKey, tupleSamplerValues);
                setsToBind = freshSets;
            }
        }
        if (!ensureGraphicsPipelineBound()) {
            return false;
        }
        if (record.descriptorSetLayoutCount > 0U && setsToBind[0] != VK_NULL_HANDLE) {
            // M5a + WP5a: descriptor sets 0..descriptorSetLayoutCount-1 bind against the
            // pipeline's OWN bind point — a compute pipeline's sets are invisible to
            // VK_PIPELINE_BIND_POINT_GRAPHICS and vice versa.
            impl.vk.vkCmdBindDescriptorSets(impl.commandBuffer,
                                            record.isCompute ? VK_PIPELINE_BIND_POINT_COMPUTE
                                                             : VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            record.layout, 0U, record.descriptorSetLayoutCount,
                                            setsToBind.data(),
                                            static_cast<std::uint32_t>(dynamicOffsets.size()),
                                            dynamicOffsets.data());
        }
        if (record.pushBlock.valid) {
            impl.vk.vkCmdPushConstants(impl.commandBuffer, record.layout,
                                       record.pushBlock.stageFlags, record.pushBlock.offset,
                                       record.pushBlock.size, record.pushBlock.shadow.data());
        }
        record.uniformsDirty = false;
        return true;
    };

    // Resolve a named member across the pipeline's UBO blocks and push-constant block, then
    // bounds-and-type-checked-write into the owner shadow. Misses are one-shot warnings, not
    // crashes: the submit-side recording API passes names through opaquely and a typo'd name
    // must degrade to a logged no-op exactly the way unknown GL uniform locations do.
    const auto writeUniform = [&impl](const std::string& name,
                                         const ShaderDataType writtenType,
                                         const void* bytes, const std::size_t byteCount,
                                         const bool acceptIntBoolCross) {
        const auto found = impl.pipelines.find(impl.activePipelineValue);
        if (found == impl.pipelines.end()) {
            impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUniformNoop,
                "SetUniform* replay: no pipeline is bound at this point in the submission; the "
                "uniform write is dropped (bind the pipeline before setting its uniforms)");
            return;
        }
        Impl::PipelineRecord& record = found->second;

        // Parse optional trailing "[index]" for scalar/vector/matrix array uniforms (e.g.
        // "uShadowCascadeSplits[1]"); structs and arrays-of-structs already match exact names
        // via CollectBlockMembersImpl (e.g. "uLights[0].position").
        std::string_view baseName;
        std::uint32_t parsedElemIndex = 0U;
        bool hasBracketIndex = false;
        if (name.size() >= 3U && name.back() == ']') {
            const std::size_t openBracket = name.rfind('[');
            if (openBracket != std::string::npos && openBracket > 0U &&
                openBracket + 1U < name.size() - 1U) {
                const std::string_view idxStr(name.data() + openBracket + 1U,
                                              name.size() - openBracket - 2U);
                std::uint32_t parsed = 0U;
                const auto [ptr, ec] = std::from_chars(idxStr.data(), idxStr.data() + idxStr.size(),
                                                       parsed);
                if (ec == std::errc{} && ptr == idxStr.data() + idxStr.size()) {
                    baseName = std::string_view(name.data(), openBracket);
                    parsedElemIndex = parsed;
                    hasBracketIndex = true;
                }
            }
        }

        bool wroteAny = false;
        bool failedValidation = false;
        const auto applyToMemberList = [&](std::vector<UniformMemberRef>& members,
                                           std::vector<std::byte>& shadow) {
            for (UniformMemberRef& member : members) {
                std::uint32_t targetOffset = 0U;
                std::uint32_t targetSlotSize = 0U;
                if (member.name == name) {
                    targetOffset = member.offset;
                    targetSlotSize = member.size;
                } else if (hasBracketIndex && member.name == baseName &&
                           parsedElemIndex < member.arraySize) {
                    const std::uint32_t stride = member.arrayStride != 0U
                        ? member.arrayStride
                        : (member.size / std::max(member.arraySize, 1U));
                    targetOffset = member.offset + parsedElemIndex * stride;
                    targetSlotSize = stride;
                } else {
                    continue;
                }
                const bool isIntBoolPair =
                    (member.type == ShaderDataType::Int || member.type == ShaderDataType::Bool) &&
                    (writtenType == ShaderDataType::Int || writtenType == ShaderDataType::Bool);
                if (member.type != writtenType && !(acceptIntBoolCross && isIntBoolPair)) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUniformTypeMiss,
                        "SetUniform* replay: value type does not match the reflected member type "
                        "(e.g. float write onto a mat4); write dropped");
                    failedValidation = true;
                    continue;
                }
                if (static_cast<std::uint64_t>(targetOffset) + byteCount > shadow.size() ||
                    byteCount > targetSlotSize) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUniformTypeMiss,
                        "SetUniform* replay: value would overflow its reflected member slot "
                        "(suspicious layout); write dropped");
                    failedValidation = true;
                    continue;
                }
                std::memcpy(shadow.data() + targetOffset, bytes, byteCount);
                record.uniformsDirty = true;
                wroteAny = true;
            }
        };

        for (UniformBlockRef& block : record.uniformBlocks) {
            applyToMemberList(block.members, block.shadow);
        }
        if (record.pushBlock.valid) {
            applyToMemberList(record.pushBlock.members, record.pushBlock.shadow);
        }
        if (!wroteAny && !failedValidation) {
            impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUniformNameMiss,
                "SetUniform* replay: a uniform name does not exist in the bound pipeline's "
                "reflected table (typo, or optimized out by the shader compiler); write dropped");
        }
    };

    // Shared viewport-override application (GL top-origin rect -> Vulkan positive-Y-down);
    // `surfaceHeight` is the CURRENT pass's attachment height (swapchain or offscreen).
    const auto applyViewportOverride = [&impl](const ViewportRect& rect,
                                                  const std::uint32_t surfaceHeight) {
        VkViewport viewport{};
        viewport.x = static_cast<float>(rect.position.x);
        viewport.y = static_cast<float>(static_cast<std::int64_t>(surfaceHeight) -
                                        (static_cast<std::int64_t>(rect.position.y) + static_cast<std::int64_t>(rect.size.y)));
        viewport.width = static_cast<float>(rect.size.x);
        viewport.height = static_cast<float>(rect.size.y);
        viewport.minDepth = 0.0F;
        viewport.maxDepth = 1.0F;
        VkRect2D scissor{};
        scissor.offset = {rect.position.x, static_cast<std::int32_t>(viewport.y)};
        scissor.extent = {static_cast<std::uint32_t>(rect.size.x), static_cast<std::uint32_t>(rect.size.y)};
        impl.vk.vkCmdSetViewport(impl.commandBuffer, 0U, 1U, &viewport);
        impl.vk.vkCmdSetScissor(impl.commandBuffer, 0U, 1U, &scissor);
    };

    // M5a: the outside-pass gate below relaxes while a compute pipeline is bound — the
    // storage-buffer binds and uniform writes feeding a dispatch are recorded OUTSIDE pass
    // markers (Vulkan forbids compute inside a rendering instance) and must survive replay.
    const auto activePipelineIsCompute = [&impl]() {
        const auto found = impl.pipelines.find(impl.activePipelineValue);
        return found != impl.pipelines.end() && found->second.isCompute;
    };

    for (const RecordedCommand& command : commands) {
        std::visit([&](const auto& op) {
            using OpT = std::decay_t<decltype(op)>;
            if constexpr (std::is_same_v<OpT, BeginRenderPassCommand>) {
                if (impl.useDynamicRendering) {
                    // ------------- M2d dynamic-rendering pass scheduler ------------------
                    // Pass markers lazily open the needed rendering instance: the default
                    // pass resumes the frame's swapchain instance, an offscreen pass borrows
                    // the command stream with its own layout transitions. Re-entering the
                    // ALREADY-open kind is a no-op marker (matches GL's coalesced FBO reuse);
                    // switching kinds closes the previous instance first.
                    // Tier 2.4: extras alone make a pass offscreen (they ride the offscreen
                    // branch's validation — a swapchain pass must not silently drop them).
                    bool hasExtraAttachments = false;
                    for (const ColorAttachment& extra : op.desc.extraColorAttachments) {
                        if (extra.target != kInvalidTextureHandle) {
                            hasExtraAttachments = true;
                            break;
                        }
                    }
                    const bool isOffscreen =
                        (op.desc.colorAttachment != kInvalidTextureHandle ||
                         op.desc.depthAttachment != kInvalidTextureHandle ||
                         hasExtraAttachments);
                    if (!isOffscreen) {
                        if (impl.framePassState.passOpen &&
                            !impl.framePassState.openPassIsSwapchain) {
                            impl.CloseCurrentPassDynamic();
                        }
                        if (!impl.framePassState.passOpen) {
                            (void)impl.BeginSwapchainPassDynamic();
                        }
                        // else: coalesced marker — already inside the swapchain instance.
                        passActiveForThisList = impl.framePassState.passOpen;
                        if (passActiveForThisList && op.desc.viewportOverride.has_value()) {
                            applyViewportOverride(*op.desc.viewportOverride,
                                                     impl.swapchainExtent.height);
                        }
                    } else {
                        // Offscreen target: validate the contract, then swap instances.
                        passActiveForThisList = false;
                        if (op.desc.colorAttachment == kInvalidTextureHandle) {
                            if (hasExtraAttachments) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: extra color attachments need location 0 "
                                    "(a pass with extras but no colorAttachment is malformed; "
                                    "submission's draws are skipped)");
                            } else {
                                // WP5e: depth-only offscreen pass (e.g. directional shadow-map
                                // prepass). Color attachment count is 0; extent comes from the
                                // depth texture.
                                const auto foundDepth =
                                    impl.textures.find(op.desc.depthAttachment.value);
                                bool skipDepthOnlyPass = false;
                                if (foundDepth == impl.textures.end()) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                                        "BeginRenderPass: unknown depth texture handle; "
                                        "submission's draws are skipped");
                                    skipDepthOnlyPass = true;
                                } else if (!IsDepthFormat(foundDepth->second.desc.format)) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::
                                            kWarnedOffscreenDepthIncompatible,
                                        "BeginRenderPass: depth-only offscreen pass attachment "
                                        "does not use a depth texture format; submission's draws "
                                        "are skipped");
                                    skipDepthOnlyPass = true;
                                } else if (!HasTextureUsage(
                                               GetEffectiveTextureUsage(foundDepth->second.desc),
                                               TextureUsage::RenderTarget)) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::
                                            kWarnedOffscreenUnsupported,
                                        "BeginRenderPass: the depth attachment was created "
                                        "without TextureUsage::RenderTarget; submission's draws "
                                        "are skipped");
                                    skipDepthOnlyPass = true;
                                } else if (!IsDepthStencilFormat(
                                               foundDepth->second.desc.format) &&
                                           impl.depthFormat != VK_FORMAT_D32_SFLOAT) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::
                                            kWarnedOffscreenDepthIncompatible,
                                        "BeginRenderPass: caller depth textures require a D32 "
                                        "depth device; this device is D24 — submission's draws "
                                        "are skipped");
                                    skipDepthOnlyPass = true;
                                } else if (op.desc.depthLayer >=
                                           foundDepth->second.desc.arrayLayers) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::
                                            kWarnedOffscreenUnsupported,
                                        "BeginRenderPass: depthLayer exceeds the depth "
                                        "attachment's layer count; the submission's draws are "
                                        "skipped");
                                    skipDepthOnlyPass = true;
                                }
                                if (!skipDepthOnlyPass) {
                                    Impl::TextureRecord& depth = foundDepth->second;
                                    if (impl.framePassState.passOpen) {
                                        impl.CloseCurrentPassDynamic();
                                    }
                                    Impl::ExtraColorAttachmentArray noExtras{};
                                    if (impl.BeginOffscreenPassDynamic(
                                            nullptr, &depth,
                                            VkExtent2D{depth.desc.width, depth.desc.height},
                                            op.desc.clearColor, op.desc.clearDepth,
                                            op.desc.clearStencil, op.desc.colorLoadOp,
                                            op.desc.depthLoadOp, op.desc.colorLayer,
                                            op.desc.depthLayer, op.desc.colorStoreOp,
                                            op.desc.depthStoreOp, noExtras, 0U)) {
                                        passActiveForThisList = true;
                                        if (op.desc.viewportOverride.has_value()) {
                                            applyViewportOverride(*op.desc.viewportOverride,
                                                                     depth.desc.height);
                                        }
                                    }
                                }
                            }
                        } else {
                            const auto foundColor =
                                impl.textures.find(op.desc.colorAttachment.value);
                            Impl::TextureRecord* depthRecord = nullptr;
                            bool degradeToScratchDepth = false;
                            bool skipPass = false;
                            if (foundColor == impl.textures.end()) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                                    "BeginRenderPass: unknown color texture handle; "
                                    "submission's draws are skipped");
                                skipPass = true;
                            } else if (IsTextureFormatCompressed(foundColor->second.desc.format)) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: block-compressed textures are sampled-only "
                                    "and cannot be color attachments; submission's draws are skipped");
                                skipPass = true;
                            } else if (IsDepthFormat(foundColor->second.desc.format)) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: depth textures cannot be bound as color "
                                    "attachments; submission's draws are skipped");
                                skipPass = true;
                            } else if (!HasTextureUsage(
                                           GetEffectiveTextureUsage(foundColor->second.desc),
                                           TextureUsage::RenderTarget)) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: the color attachment was created without "
                                    "TextureUsage::RenderTarget; submission's draws are skipped");
                                skipPass = true;
                            } else if (foundColor->second.attachmentView == VK_NULL_HANDLE ||
                                       foundColor->second.attachmentFormat == VK_FORMAT_UNDEFINED) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: this texture format is not color-attachable "
                                    "on the device; submission's draws are skipped");
                                skipPass = true;
                            }
                            if (!skipPass &&
                                op.desc.colorLayer >= foundColor->second.desc.arrayLayers) {
                                impl.WarnOnce(
                                    VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                    "BeginRenderPass: colorLayer exceeds the color attachment's "
                                    "layer count; the submission's draws are skipped");
                                skipPass = true;
                            }
                            if (!skipPass && op.desc.depthAttachment != kInvalidTextureHandle) {
                                const auto foundDepth =
                                    impl.textures.find(op.desc.depthAttachment.value);
                                if (foundDepth == impl.textures.end()) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                                        "BeginRenderPass: unknown depth texture handle; "
                                        "the pass runs depth-tested on a per-extent internal "
                                        "target instead");
                                    degradeToScratchDepth = true;
                                } else if (!IsDepthFormat(foundDepth->second.desc.format)) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedOffscreenDepthIncompatible,
                                        "BeginRenderPass: depth attachment does not use a "
                                        "depth texture format; the pass runs depth-tested on "
                                        "an internal target instead");
                                    degradeToScratchDepth = true;
                                } else if (!HasTextureUsage(
                                               GetEffectiveTextureUsage(foundDepth->second.desc),
                                               TextureUsage::RenderTarget)) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                        "BeginRenderPass: the depth attachment was created without "
                                        "TextureUsage::RenderTarget; submission's draws are skipped");
                                    skipPass = true;
                                } else if (IsDepthStencilFormat(foundDepth->second.desc.format)) {
                                    depthRecord = &foundDepth->second;
                                } else if (impl.depthFormat != VK_FORMAT_D32_SFLOAT) {
                                    // Caller depth textures are D32-only; a D24 device cannot
                                    // attach them. Scratch depth keeps the pass (test results
                                    // are simply unobservable — documented boundary).
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedOffscreenDepthIncompatible,
                                        "BeginRenderPass: caller depth textures require a "
                                        "D32 depth device; this device is D24 — the pass runs "
                                        "depth-tested on an internal target instead");
                                    degradeToScratchDepth = true;
                                } else {
                                    depthRecord = &foundDepth->second;
                                }
                                if (!skipPass && depthRecord != nullptr &&
                                    op.desc.depthLayer >= depthRecord->desc.arrayLayers) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                                        "BeginRenderPass: depthLayer exceeds the depth "
                                        "attachment's layer count; the submission's draws are "
                                        "skipped");
                                    skipPass = true;
                                }
                            }
                            // Tier 2.4: locations 1..3 resolve here — a contiguous prefix under
                            // the same contract as location 0 (known color-format handle,
                            // matching dims, layer in range), pairwise distinct from location 0,
                            // the depth, and each other (one image may not feed two attachments).
                            Impl::ExtraColorAttachmentArray extras{};
                            std::uint32_t extraCount = 0U;
                            if (!skipPass) {
                                bool gapSeen = false;
                                for (const ColorAttachment& slot :
                                     op.desc.extraColorAttachments) {
                                    if (slot.target == kInvalidTextureHandle) {
                                        gapSeen = true;
                                        continue;
                                    }
                                    if (gapSeen) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::
                                                kWarnedOffscreenUnsupported,
                                            "BeginRenderPass: extra color attachments must be "
                                            "a contiguous prefix (a gap is malformed; the "
                                            "submission's draws are skipped)");
                                        skipPass = true;
                                        break;
                                    }
                                    const auto foundExtra =
                                        impl.textures.find(slot.target.value);
                                    if (foundExtra == impl.textures.end()) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                                            "BeginRenderPass: unknown extra color texture "
                                            "handle; the submission's draws are skipped");
                                        skipPass = true;
                                        break;
                                    }
                                    if (IsTextureFormatCompressed(
                                            foundExtra->second.desc.format) ||
                                        IsDepthFormat(foundExtra->second.desc.format) ||
                                        !HasTextureUsage(
                                            GetEffectiveTextureUsage(foundExtra->second.desc),
                                            TextureUsage::RenderTarget) ||
                                        foundExtra->second.attachmentView == VK_NULL_HANDLE ||
                                        foundExtra->second.attachmentFormat == VK_FORMAT_UNDEFINED) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::
                                                kWarnedOffscreenUnsupported,
                                            "BeginRenderPass: an extra color attachment is not "
                                            "attachable (same rule as location 0 — a color-attachable "
                                            "texture created with TextureUsage::RenderTarget; the "
                                            "submission's draws are skipped)");
                                        skipPass = true;
                                        break;
                                    }
                                    if (foundExtra->second.desc.width !=
                                            foundColor->second.desc.width ||
                                        foundExtra->second.desc.height !=
                                            foundColor->second.desc.height) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::
                                                kWarnedOffscreenUnsupported,
                                            "BeginRenderPass: every color attachment must "
                                            "match location 0's dimensions (the GL FBO "
                                            "completeness rule, enforced for cross-backend "
                                            "determinism; the submission's draws are skipped)");
                                        skipPass = true;
                                        break;
                                    }
                                    if (slot.layer >= foundExtra->second.desc.arrayLayers) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::
                                                kWarnedOffscreenUnsupported,
                                            "BeginRenderPass: an extra color layer exceeds its "
                                            "attachment's layer count; the submission's draws "
                                            "are skipped");
                                        skipPass = true;
                                        break;
                                    }
                                    bool alreadyAttached =
                                        slot.target.value == op.desc.colorAttachment.value ||
                                        slot.target.value == op.desc.depthAttachment.value;
                                    for (std::uint32_t j = 0U;
                                         j < extraCount && !alreadyAttached; ++j) {
                                        alreadyAttached = op.desc.extraColorAttachments[j].target
                                                              .value == slot.target.value;
                                    }
                                    if (alreadyAttached) {
                                        impl.WarnOnce(
                                            VulkanRenderDevice::Impl::
                                                kWarnedOffscreenUnsupported,
                                            "BeginRenderPass: one texture may not feed two "
                                            "attachments of the same pass; the submission's "
                                            "draws are skipped");
                                        skipPass = true;
                                        break;
                                    }
                                    Impl::ExtraColorAttachment resolved{};
                                    resolved.record = &foundExtra->second;
                                    resolved.layer = slot.layer;
                                    resolved.loadOp = slot.loadOp;
                                    resolved.storeOp = slot.storeOp;
                                    resolved.clearColor = slot.clearColor;
                                    extras[extraCount] = resolved;
                                    ++extraCount;
                                }
                                if (!skipPass && 1U + extraCount > impl.maxColorAttachments) {
                                    impl.WarnOnce(
                                        VulkanRenderDevice::Impl::
                                            kWarnedOffscreenUnsupported,
                                        "BeginRenderPass: the pass names more color attachments "
                                        "than the device offers; the submission's draws are "
                                        "skipped");
                                    skipPass = true;
                                }
                            }
                            if (!skipPass) {
                                Impl::TextureRecord& color = foundColor->second;
                                // M2e: offscreen loadOps are REAL (Clear/Load/DontCare map to
                                // the attachment load ops; entry transitions preserve content).
                                if (impl.framePassState.passOpen) {
                                    impl.CloseCurrentPassDynamic();
                                }
                                if (impl.BeginOffscreenPassDynamic(
                                        &color,
                                        degradeToScratchDepth ? nullptr : depthRecord,
                                        VkExtent2D{color.desc.width, color.desc.height},
                                        op.desc.clearColor, op.desc.clearDepth,
                                        op.desc.clearStencil,
                                        op.desc.colorLoadOp, op.desc.depthLoadOp,
                                        op.desc.colorLayer, op.desc.depthLayer,
                                        op.desc.colorStoreOp, op.desc.depthStoreOp, extras,
                                        extraCount)) {
                                    passActiveForThisList = true;
                                    if (op.desc.viewportOverride.has_value()) {
                                        applyViewportOverride(*op.desc.viewportOverride,
                                                                 color.desc.height);
                                    }
                                }
                            }
                        }
                    }
                } else {
                    // ------------- classic M1-M2c pass scheduling (unchanged) -------------
                    bool classicHasExtras = false;
                    for (const ColorAttachment& extra : op.desc.extraColorAttachments) {
                        if (extra.target != kInvalidTextureHandle) {
                            classicHasExtras = true;
                            break;
                        }
                    }
                    if (op.desc.colorAttachment != kInvalidTextureHandle ||
                        op.desc.depthAttachment != kInvalidTextureHandle || classicHasExtras) {
                        impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedOffscreenPass,
                            "BeginRenderPass targeting actual texture attachments requires "
                            "core 1.3 dynamic rendering, which this device/instance does not "
                            "offer; this submission's draws are skipped");
                    } else {
                        passActiveForThisList = true;
                        if (op.desc.viewportOverride.has_value()) {
                            // Vulkan's positive-Y-down viewport convention places the same
                            // GL-style top-origin rect by flipping from the framebuffer's
                            // bottom edge.
                            applyViewportOverride(*op.desc.viewportOverride,
                                                     impl.swapchainExtent.height);
                        }
                    }
                }
            } else if constexpr (std::is_same_v<OpT, EndRenderPassCommand>) {
                passActiveForThisList = false;
            } else if constexpr (std::is_same_v<OpT, MemoryBarrierCommand>) {
                if (impl.useDynamicRendering && IsMemoryBarrierMaskValid(op.mask)) {
                    if (impl.framePassState.passOpen)
                        impl.CloseCurrentPassDynamic();
                    VkMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                    impl.vk.vkCmdPipelineBarrier(impl.commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 1U, &barrier, 0U,
                                                 nullptr, 0U, nullptr);
                } else {
                    AE_ERROR("Vulkan replay: unsupported or invalid explicit memory barrier");
                }
            } else if constexpr (std::is_same_v<OpT, BeginQueryCommand>) {
                // ------------- Foundation WP3: recorded occlusion bracket ----------------
                // The pool was reset in this frame's prologue (Present, outside any
                // rendering instance); the bracket itself may sit inside or outside one.
                const auto foundPool = impl.userQueries.find(op.query.value);
                if (foundPool == impl.userQueries.end() || impl.vk.vkCmdBeginQuery == nullptr) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedQueryReplay,
                                     "submit replay: BeginQuery named an unknown or destroyed query; "
                                     "the bracket is dropped and its result stays NotReady");
                } else if (impl.replayOpenQuery != 0U) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedQueryReplay,
                                     "submit replay: nested occlusion brackets across submissions; "
                                     "the inner bracket is dropped");
                } else {
                    impl.vk.vkCmdBeginQuery(impl.commandBuffer, foundPool->second, 0U, 0U);
                    impl.replayOpenQuery = op.query.value;
                    impl.replayOpenQueryPool = foundPool->second;
                }
            } else if constexpr (std::is_same_v<OpT, EndQueryCommand>) {
                if (impl.replayOpenQuery == op.query.value && impl.replayOpenQuery != 0U) {
                    impl.vk.vkCmdEndQuery(impl.commandBuffer, impl.replayOpenQueryPool, 0U);
                    impl.userQueryIssued[op.query.value] = true;
                    impl.replayOpenQuery = 0U;
                    impl.replayOpenQueryPool = VK_NULL_HANDLE;
                }
                // Otherwise the bracket was already closed (dropped begin, or ended early by a
                // rendering-instance switch); nothing to end.
            } else if constexpr (std::is_same_v<OpT, WriteTimestampCommand>) {
                const auto foundPool = impl.userQueries.find(op.query.value);
                if (foundPool == impl.userQueries.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedQueryReplay,
                                     "submit replay: WriteTimestamp named an unknown or destroyed query; "
                                     "the write is dropped");
                } else {
                    impl.vk.vkCmdWriteTimestamp(impl.commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                                foundPool->second, 0U);
                    impl.userQueryIssued[op.query.value] = true;
                }
            } else if constexpr (std::is_same_v<OpT, DispatchCommand>) {
                // ------------- M5a compute dispatch (outside pass markers) --------------
                if (!impl.useDynamicRendering) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDispatchClassic,
                        "compute requires core 1.3 dynamic rendering on this backend: the "
                        "classic arm wraps the whole replay in one native render pass instance "
                        "where vkCmdDispatch is illegal; compute commands are skipped");
                } else {
                    const auto found = impl.pipelines.find(impl.activePipelineValue);
                    if (found == impl.pipelines.end() || !found->second.isCompute) {
                        impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                            "submit replay: Dispatch without a compute pipeline bound; the "
                            "dispatch is skipped");
                    } else {
                        if (impl.framePassState.passOpen) {
                            // A lazily-open rendering instance is still active (EndRenderPass is
                            // only a marker) — dispatch inside one is a Vulkan error, so close it
                            // first; a later Begin reopens with LOAD, content preserved.
                            impl.CloseCurrentPassDynamic();
                            passActiveForThisList = false;
                        }
                        // Conservative global barriers around the dispatch: earlier shader
                        // writes (graphics or compute) must be visible to the compute shader,
                        // and its writes must be visible to every later reader — fragment SSBO
                        // sampling in the same frame, later dispatches, and the queue-idle
                        // host readback path.
                        VkMemoryBarrier preBarrier{};
                        preBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                        preBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                        preBarrier.dstAccessMask =
                            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                        impl.vk.vkCmdPipelineBarrier(
                            impl.commandBuffer,
                            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0U, 1U, &preBarrier, 0U, nullptr,
                            0U, nullptr);
                        if (flushStateForActivePipeline()) {
                            impl.vk.vkCmdDispatch(impl.commandBuffer, op.groupCountX, op.groupCountY,
                                                  op.groupCountZ);
                        }
                        VkMemoryBarrier postBarrier{};
                        postBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                        postBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                        // M5b widening: compute writes (imageStore into a texture that a LATER
                        // pass may ATTACH with Load semantics) must also be visible to the
                        // color/depth attachment stage, not only to shader readers.
                        postBarrier.dstAccessMask =
                            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                        impl.vk.vkCmdPipelineBarrier(
                            impl.commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            0U, 1U, &postBarrier, 0U, nullptr, 0U, nullptr);
                    }
                }
            } else if constexpr (std::is_same_v<OpT, BindPipelineCommand>) {
                // M5a: handled before the inside-pass gate — compute pipelines bind OUTSIDE
                // pass markers (a COMPUTE bind inside a rendering instance is illegal), while
                // graphics binds keep the M2a rule (ignored outside an accepted pass).
                const auto found = impl.pipelines.find(op.pipeline.value);
                if (found == impl.pipelines.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                        "submit replay: unknown pipeline handle; draws bound to it are skipped");
                    impl.activePipelineValue = 0U;
                } else if (found->second.isCompute) {
                    if (!impl.useDynamicRendering) {
                        impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDispatchClassic,
                            "compute requires core 1.3 dynamic rendering on this backend: the "
                            "classic arm wraps the whole replay in one native render pass instance "
                            "where vkCmdDispatch is illegal; compute commands are skipped");
                    } else {
                        if (impl.framePassState.passOpen) {
                            impl.CloseCurrentPassDynamic(); // COMPUTE bind inside an open
                            passActiveForThisList = false;     // instance would be illegal
                        }
                        impl.vk.vkCmdBindPipeline(impl.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                                  found->second.pipeline);
                        impl.activePipelineValue = op.pipeline.value;
                    }
                } else if (passActiveForThisList) {
                    const VkPipeline targetPipeline =
                        impl.useDynamicRendering
                            ? impl.GetOrCreateGraphicsPipelineVariant(
                                  found->second, impl.framePassState.openRenderingKey)
                            : found->second.pipeline;
                    if (targetPipeline != VK_NULL_HANDLE) {
                        impl.vk.vkCmdBindPipeline(impl.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                                  targetPipeline);
                        impl.boundGraphicsVkPipeline = targetPipeline;
                        impl.activePipelineValue = op.pipeline.value;
                    } else {
                        impl.activePipelineValue = 0U;
                    }
                }
                // else: graphics bind outside a pass — ignored (M2a rule, unchanged).
            } else if (!passActiveForThisList && !activePipelineIsCompute()) {
                // Anything outside an accepted pass is ignored: the same rule GL's world has,
                // where draws outside a pass bind land nowhere meaningful. M5a exception: while
                // a COMPUTE pipeline is bound, outside-pass storage binds and uniform writes
                // are real — they feed the next dispatch.
            } else if constexpr (std::is_same_v<OpT, BindVertexBufferCommand>) {
                const auto found = impl.buffers.find(op.buffer.value);
                if (found == impl.buffers.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                        "submit replay: unknown vertex-buffer handle; subsequent draws are skipped");
                } else {
                    const VkDeviceSize offset = 0U;
                    impl.vk.vkCmdBindVertexBuffers(impl.commandBuffer, op.slot, 1U,
                                                   &found->second.buffer, &offset);
                }
            } else if constexpr (std::is_same_v<OpT, BindIndexBufferCommand>) {
                const auto found = impl.buffers.find(op.buffer.value);
                if (found == impl.buffers.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownHandle,
                        "submit replay: unknown index-buffer handle; subsequent draws are skipped");
                } else {
                    // 32-bit indices, matching GlRenderDevice's GL_UNSIGNED_INT policy.
                    impl.vk.vkCmdBindIndexBuffer(impl.commandBuffer, found->second.buffer, 0U,
                                                 VK_INDEX_TYPE_UINT32);
                }
            } else if constexpr (std::is_same_v<OpT, BindTextureCommand>) {
                if (impl.textures.find(op.texture.value) == impl.textures.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownTexture,
                        "submit replay: unknown texture handle; that BindTexture call is "
                        "dropped (affected draws sample the fallback texture instead)");
                } else {
                    currentTextureValues[op.slot] = op.texture.value;
                    const auto activePipeline = impl.pipelines.find(impl.activePipelineValue);
                    if (activePipeline != impl.pipelines.end()) {
                        std::size_t totalTextureElemCount = 0U;
                        for (const TextureSlotRef& texSlot : activePipeline->second.textureSlots) {
                            totalTextureElemCount += std::max(1U, texSlot.arrayCount);
                        }
                        const std::size_t unitLimit =
                            totalTextureElemCount > 0U ? std::max<std::size_t>(totalTextureElemCount, 16U)
                                                       : 0U;
                        if (op.slot >= unitLimit) {
                            impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedTextureSlotOob,
                                "submit replay: BindTexture slot exceeds the bound pipeline's "
                                "reflected sampler count; the bind is recorded (GL texture-unit "
                                "semantics) but no sampler reads it in this pipeline");
                        }
                    }
                }
            } else if constexpr (std::is_same_v<OpT, BindSamplerCommand>) {
                if (impl.samplers.find(op.sampler.value) == impl.samplers.end()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownSampler,
                        "submit replay: unknown sampler handle; that BindSampler call is "
                        "dropped (affected slots keep the device-default sampling instead)");
                } else {
                    currentSamplerValues[op.slot] = op.sampler.value;
                    const auto activePipeline = impl.pipelines.find(impl.activePipelineValue);
                    if (activePipeline != impl.pipelines.end()) {
                        // A sampler slot feeds combined-image slots AND standalone M2f
                        // SAMPLER bindings — out-of-bounds means beyond both.
                        const std::size_t samplerSlotCount =
                            std::max(activePipeline->second.textureSlots.size(),
                                     activePipeline->second.samplerBindings.size());
                        if (op.slot >= samplerSlotCount) {
                            impl.WarnOnce(
                                VulkanRenderDevice::Impl::kWarnedSamplerSlotOob,
                                "submit replay: BindSampler slot exceeds the bound pipeline's "
                                "reflected sampler count; the bind is recorded (GL texture-unit "
                                "semantics) but no sampler reads it in this pipeline");
                        }
                    }
                }
            } else if constexpr (std::is_same_v<OpT, BindUniformBufferCommand>) {
                const auto foundBuffer = impl.buffers.find(op.buffer.value);
                if (foundBuffer == impl.buffers.end() ||
                    foundBuffer->second.usage != BufferUsage::Uniform) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedTextureNoop,
                        "submit replay: BindUniformBuffer referenced an unknown handle or a "
                        "buffer not created with Uniform usage; that bind is dropped (affected "
                        "draws read the SetUniform* frame ring instead)");
                } else {
                    currentUniformBufferValues[op.slot] = op.buffer.value;
                    const auto activePipeline = impl.pipelines.find(impl.activePipelineValue);
                    if (activePipeline != impl.pipelines.end() &&
                        op.slot >= activePipeline->second.uniformBlocks.size()) {
                        impl.WarnOnce(
                            VulkanRenderDevice::Impl::kWarnedUniformBufferSlotOob,
                            "submit replay: BindUniformBuffer slot exceeds the bound "
                            "pipeline's reflected uniform-block count; the bind is recorded "
                            "(GL binding-point semantics) but no uniform block reads it in this "
                            "pipeline");
                    }
                }
            } else if constexpr (std::is_same_v<OpT, BindStorageBufferCommand>) {
                const auto foundBuffer = impl.buffers.find(op.buffer.value);
                if (foundBuffer == impl.buffers.end() ||
                    !IsStorageBindableUsage(foundBuffer->second.usage)) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedUnknownStorage,
                        "submit replay: BindStorageBuffer referenced an unknown handle or a "
                        "buffer not created with Storage usage; that bind is dropped (affected "
                        "draws read the deterministic zero-filled fallback buffer instead)");
                } else {
                    currentStorageValues[op.slot] = op.buffer.value;
                    const auto activePipeline = impl.pipelines.find(impl.activePipelineValue);
                    if (activePipeline != impl.pipelines.end() &&
                        op.slot >= activePipeline->second.storageSlots.size()) {
                        impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedStorageSlotOob,
                            "submit replay: BindStorageBuffer slot exceeds the bound "
                            "pipeline's reflected storage-buffer count; the bind is recorded "
                            "(GL binding-point semantics) but no SSBO reads it in this pipeline");
                    }
                }
            } else if constexpr (std::is_same_v<OpT, SetUniformFloatCommand>) {
                writeUniform(op.name, ShaderDataType::Float, &op.value, sizeof(op.value), false);
            } else if constexpr (std::is_same_v<OpT, SetUniformIntCommand>) {
                bool handledSamplerOverride = false;
                if (const auto activePipeline = impl.pipelines.find(impl.activePipelineValue);
                    activePipeline != impl.pipelines.end()) {
                    for (const TextureSlotRef& texSlot : activePipeline->second.textureSlots) {
                        if (texSlot.name.empty()) {
                            continue;
                        }
                        bool matchesSlot = (op.name == texSlot.name);
                        if (!matchesSlot && texSlot.arrayCount > 0U &&
                            op.name.size() > texSlot.name.size() + 2U &&
                            op.name.compare(0U, texSlot.name.size(), texSlot.name) == 0 &&
                            op.name[texSlot.name.size()] == '[' && op.name.back() == ']') {
                            const std::string_view idxStr(
                                op.name.data() + texSlot.name.size() + 1U,
                                op.name.size() - texSlot.name.size() - 2U);
                            std::uint32_t idx = 0U;
                            const auto [ptr, ec] =
                                std::from_chars(idxStr.data(), idxStr.data() + idxStr.size(), idx);
                            if (ec == std::errc{} && ptr == idxStr.data() + idxStr.size() &&
                                idx < texSlot.arrayCount) {
                                matchesSlot = true;
                            }
                        }
                        if (matchesSlot) {
                            if (op.value >= 0) {
                                activePipeline->second.samplerUnitOverrides[op.name] =
                                    static_cast<std::uint32_t>(op.value);
                            }
                            handledSamplerOverride = true;
                            break;
                        }
                    }
                }
                if (!handledSamplerOverride) {
                    writeUniform(op.name, ShaderDataType::Int, &op.value, sizeof(op.value), true);
                }
            } else if constexpr (std::is_same_v<OpT, SetUniformBoolCommand>) {
                // SPIR-V bool block members occupy a 4-byte slot (0/1) in every standard layout.
                const std::int32_t packed = op.value ? 1 : 0;
                writeUniform(op.name, ShaderDataType::Bool, &packed, sizeof(packed), true);
            } else if constexpr (std::is_same_v<OpT, SetUniformVector2Command>) {
                // std140 vec2 occupies 8 dense bytes (the 16-byte alignment applies to the
                // member's slot, not to its extent), so exactly two lanes are written.
                const float lanes[2] = {op.value.x, op.value.y};
                writeUniform(op.name, ShaderDataType::Vec2, lanes, sizeof(lanes), false);
            } else if constexpr (std::is_same_v<OpT, SetUniformVector3Command>) {
                // std140/std430 vec3: 12 meaningful bytes inside a 16-byte slot; the reflected
                // member size is 16 but sits at a padded offset, so write just the three lanes.
                const float lanes[3] = {op.value.x, op.value.y, op.value.z};
                writeUniform(op.name, ShaderDataType::Vec3, lanes, sizeof(lanes), false);
            } else if constexpr (std::is_same_v<OpT, SetUniformVector4Command>) {
                const float lanes[4] = {op.value.x, op.value.y, op.value.z, op.value.w};
                writeUniform(op.name, ShaderDataType::Vec4, lanes, sizeof(lanes), false);
            } else if constexpr (std::is_same_v<OpT, SetUniformMatrix4x4Command>) {
                // AE::Math::Matrix4x4 is row-major (m[row][col]); GLSL std140 mat4 is
                // column-major, matching GlCommandBuffer::SetUniformMatrix4x4 (GL_TRUE).
                std::array<float, 16> columnMajor{};
                for (std::size_t row = 0U; row < 4U; ++row) {
                    for (std::size_t column = 0U; column < 4U; ++column) {
                        columnMajor[column * 4U + row] = op.value.m[row][column];
                    }
                }
                writeUniform(op.name, ShaderDataType::Mat4, columnMajor.data(),
                             sizeof(columnMajor), false);
            } else if constexpr (std::is_same_v<OpT, DrawCommand>) {
                if (activePipelineIsCompute()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDrawWithCompute,
                        "submit replay: Draw/DrawIndexed reached replay with a COMPUTE "
                        "pipeline bound; the draw is skipped (bind a graphics pipeline first)");
                } else if (flushStateForActivePipeline()) {
                    impl.vk.vkCmdDraw(impl.commandBuffer, op.vertexCount, op.instanceCount,
                                      op.firstVertex, 0U);
                }
            } else if constexpr (std::is_same_v<OpT, DrawIndexedCommand>) {
                if (activePipelineIsCompute()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDrawWithCompute,
                        "submit replay: Draw/DrawIndexed reached replay with a COMPUTE "
                        "pipeline bound; the draw is skipped (bind a graphics pipeline first)");
                } else if (flushStateForActivePipeline()) {
                    impl.vk.vkCmdDrawIndexed(impl.commandBuffer, op.indexCount, op.instanceCount,
                                             op.firstIndex, 0, 0U);
                }
            } else if constexpr (std::is_same_v<OpT, DrawIndexedIndirectCommandRecord>) {
                // CS7. Validation happens HERE rather than at record time because this backend
                // has no record-time resource state at all - the recorder is a pure op list.
                const auto foundIndirect = impl.buffers.find(op.buffer.value);
                if (activePipelineIsCompute()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDrawWithCompute,
                        "submit replay: DrawIndexedIndirect reached replay with a COMPUTE "
                        "pipeline bound; the draw is skipped (bind a graphics pipeline first)");
                } else if (foundIndirect == impl.buffers.end() ||
                           foundIndirect->second.usage != BufferUsage::IndirectStorage) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedIndirectBuffer,
                        "submit replay: DrawIndexedIndirect needs a live IndirectStorage "
                        "buffer; the draw is skipped");
                } else if (op.offsetBytes > foundIndirect->second.sizeBytes ||
                           foundIndirect->second.sizeBytes - op.offsetBytes <
                               sizeof(DrawIndexedIndirectCommand)) {
                    // Reading parameters off the end would draw with garbage counts - and with
                    // indirect draw nothing on the CPU ever sees those numbers, so this must be
                    // caught here rather than left to produce inexplicable geometry.
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedIndirectBuffer,
                        "submit replay: DrawIndexedIndirect offset leaves no whole command "
                        "inside the buffer; the draw is skipped");
                } else if (flushStateForActivePipeline()) {
                    // One command, so no stride is consulted; passing the struct's size keeps the
                    // call honest if a future slice raises drawCount.
                    impl.vk.vkCmdDrawIndexedIndirect(
                        impl.commandBuffer, foundIndirect->second.buffer,
                        static_cast<VkDeviceSize>(op.offsetBytes), 1U,
                        static_cast<std::uint32_t>(sizeof(DrawIndexedIndirectCommand)));
                }
            } else if constexpr (std::is_same_v<OpT, DrawIndexedIndirectBatchCommandRecord>) {
                const auto foundIndirect = impl.buffers.find(op.buffer.value);
                if (activePipelineIsCompute()) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedDrawWithCompute,
                        "submit replay: MultiDrawIndexedIndirect reached replay with a COMPUTE "
                        "pipeline bound; the draw is skipped");
                } else if (op.drawCount == 0U) {
                    // No-op zero-count batch.
                } else if (op.strideBytes < sizeof(DrawIndexedIndirectCommand)) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedIndirectBuffer,
                        "submit replay: MultiDrawIndexedIndirect strideBytes smaller than command "
                        "size; the draw is skipped");
                } else if (foundIndirect == impl.buffers.end() ||
                           foundIndirect->second.usage != BufferUsage::IndirectStorage) {
                    impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedIndirectBuffer,
                        "submit replay: MultiDrawIndexedIndirect needs a live IndirectStorage "
                        "buffer; the draw is skipped");
                } else {
                    const std::uint64_t spanBytes =
                        static_cast<std::uint64_t>(op.drawCount - 1U) * op.strideBytes +
                        sizeof(DrawIndexedIndirectCommand);
                    if (op.offsetBytes > foundIndirect->second.sizeBytes ||
                        foundIndirect->second.sizeBytes - op.offsetBytes < spanBytes) {
                        impl.WarnOnce(VulkanRenderDevice::Impl::kWarnedIndirectBuffer,
                            "submit replay: MultiDrawIndexedIndirect range exceeds buffer bounds; "
                            "the draw is skipped");
                    } else if (flushStateForActivePipeline()) {
                        impl.vk.vkCmdDrawIndexedIndirect(
                            impl.commandBuffer, foundIndirect->second.buffer,
                            static_cast<VkDeviceSize>(op.offsetBytes), op.drawCount,
                            op.strideBytes);
                    }
                }
            }
        }, command);
    }
}

void VulkanRenderDevice::Present() {
    ++m_presentEpoch;
    Impl& impl = *m_impl;
    if (!impl.usable) {
        return;
    }

    Impl::FrameSyncSlot& slot = impl.frameSlots[impl.currentFrameSlot];
    VkResult fenceWait = impl.vk.vkWaitForFences(impl.device, 1U, &slot.inFlightFence, VK_TRUE,
                                                 Impl::kInFlightFenceTimeoutNs);
    if (fenceWait == VK_TIMEOUT) {
        AE_WARNING("VulkanRenderDevice::Present: the previous frame did not complete within the "
                    "in-flight timeout (an unsatisfied SubmitWithSync wait?); releasing its waits and "
                    "going inert");
        for (const auto& [stuckSemaphore, stuckValue] : slot.inFlightWaits) {
            std::uint64_t current = 0U;
            if (impl.vk.vkGetSemaphoreCounterValue(impl.device, stuckSemaphore, &current) == VK_SUCCESS &&
                current < stuckValue) {
                VkSemaphoreSignalInfo release{};
                release.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
                release.semaphore = stuckSemaphore;
                release.value = stuckValue;
                static_cast<void>(impl.vk.vkSignalSemaphore(impl.device, &release));
            }
        }
        static_cast<void>(impl.vk.vkWaitForFences(impl.device, 1U, &slot.inFlightFence, VK_TRUE, UINT64_MAX));
        slot.inFlightWaits.clear();
        impl.FlushFrameSlotRetirements(slot);
        impl.usable = false;
        return;
    }
    if (fenceWait != VK_SUCCESS) {
        impl.usable = false;
        return;
    }
    slot.inFlightWaits.clear();
    impl.FlushFrameSlotRetirements(slot);
    CollectRetiredTextures();
    CollectRetiredBuffers();
    // Each frame-in-flight owns a disjoint slice [base, base + kFrameUboCapacity) in frameUbo.
    impl.frameUboBaseOffset = impl.currentFrameSlot * Impl::kFrameUboCapacity;
    impl.frameUboCursor = 0U;

    std::deque<Impl::Submission> frameSubmissions;
    {
        const std::lock_guard<std::mutex> submissionLock(impl.submissionMutex);
        frameSubmissions.swap(impl.frameSubmissions);
    }
    std::vector<std::pair<VkSemaphore, std::uint64_t>> frameTimelineWaits;
    std::vector<std::pair<VkSemaphore, std::uint64_t>> frameTimelineSignals;
    {
        const auto merge = [&impl](std::vector<std::pair<VkSemaphore, std::uint64_t>>& list,
                                      const std::uint32_t handleValue, const std::uint64_t value) {
            const auto found = impl.userSemaphores.find(handleValue);
            if (found == impl.userSemaphores.end()) {
                impl.WarnOnce(Impl::kWarnedUnknownHandle,
                                 "Present: a SubmitWithSync semaphore was destroyed before the frame "
                                 "was presented; its wait/signal is dropped");
                return;
            }
            for (auto& entry : list) {
                if (entry.first == found->second) {
                    entry.second = std::max(entry.second, value);
                    return;
                }
            }
            list.emplace_back(found->second, value);
        };
        for (const auto& submission : frameSubmissions) {
            for (const SemaphoreWait& wait : submission.waits)
                merge(frameTimelineWaits, wait.semaphore.value, wait.value);
            for (const SemaphoreSignal& signal : submission.signals)
                merge(frameTimelineSignals, signal.semaphore.value, signal.value);
        }
    }
    std::size_t leaseCount = 0U;
    for (const auto& submission : frameSubmissions) leaseCount += submission.resources.size();
    slot.inFlightResources.reserve(leaseCount);
    for (auto& submission : frameSubmissions) {
        for (auto& resource : submission.resources) slot.inFlightResources.push_back(std::move(resource));
    }

    const auto dropSubmissions = [&impl, &frameSubmissions](const char* /*why*/) {
        if (!frameSubmissions.empty()) {
            impl.WarnOnce(Impl::kWarnedDroppedSubmissions,
                "Present: recorded command buffers dropped because the frame was skipped "
                "(minimized/resizing/acquire failure); submissions carry per-frame content");
            frameSubmissions.clear();
        }
    };

    std::uint32_t framebufferWidth = 0;
    std::uint32_t framebufferHeight = 0;
    if (impl.headless) {
        framebufferWidth = Impl::kHeadlessFramebufferWidth;
        framebufferHeight = Impl::kHeadlessFramebufferHeight;
    } else {
        impl.bridge->GetVulkanFramebufferSize(framebufferWidth, framebufferHeight);
    }
    if (framebufferWidth == 0U || framebufferHeight == 0U) {
        dropSubmissions("");
        return;
    }
    if (framebufferWidth != impl.swapchainExtent.width ||
        framebufferHeight != impl.swapchainExtent.height) {
        (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
        for (Impl::FrameSyncSlot& frameSlot : impl.frameSlots) {
            impl.FlushFrameSlotRetirements(frameSlot);
        }
        impl.DestroySwapchainResources();
        if (!impl.CreateSwapchainResources()) {
            impl.usable = false;
            return;
        }
    }

    std::uint32_t imageIndex = 0;
    const VkResult acquireResult = impl.vk.vkAcquireNextImageKHR(
        impl.device, impl.swapchain, UINT64_MAX, slot.imageAvailableSemaphore, VK_NULL_HANDLE, &imageIndex);
    if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
        (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
        for (Impl::FrameSyncSlot& frameSlot : impl.frameSlots) {
            impl.FlushFrameSlotRetirements(frameSlot);
        }
        impl.DestroySwapchainResources();
        if (!impl.CreateSwapchainResources()) {
            impl.usable = false;
        }
        dropSubmissions("");
        return;
    }
    if (acquireResult != VK_SUCCESS && acquireResult != VK_SUBOPTIMAL_KHR) {
        AE_WARNING("VulkanRenderDevice::Present: vkAcquireNextImageKHR failed (result {})",
                    static_cast<int>(acquireResult));
        dropSubmissions("");
        return;
    }

    (void)impl.vk.vkResetFences(impl.device, 1U, &slot.inFlightFence);
    (void)impl.vk.vkResetCommandBuffer(slot.commandBuffer, 0U);
    impl.commandBuffer = slot.commandBuffer;

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (impl.vk.vkBeginCommandBuffer(impl.commandBuffer, &beginInfo) != VK_SUCCESS) {
        AE_WARNING("VulkanRenderDevice::Present: vkBeginCommandBuffer failed; device going inert");
        impl.commandBuffer = VK_NULL_HANDLE;
        impl.usable = false;
        return;
    }
    // Clear value: the M1 engineering clear stays the DEFAULT — but the first submitted pass
    // that targets the default framebuffer with LoadOp::Clear supplies the frame's clear
    // color, exactly as GL's world treats the caller's own BeginRenderPass clear request on
    // the back buffer. Scan (never consume) the submission FIFO for that first clear request.
    VkClearValue clearValues[2]{};
    clearValues[0].color.float32[0] = kBootstrapClearRed;
    clearValues[0].color.float32[1] = kBootstrapClearGreen;
    clearValues[0].color.float32[2] = kBootstrapClearBlue;
    clearValues[0].color.float32[3] = kBootstrapClearAlpha;
    clearValues[1].depthStencil = {1.0F, 0U}; // far plane, matching the GL depth-clear default
    // Foundation WP3: every query pool a recorded bracket or timestamp of this frame names is
    // reset ONCE here — after vkBeginCommandBuffer and before any rendering instance opens
    // (vkCmdResetQueryPool is illegal inside one). Re-recording a handle therefore destroys the
    // previous frame's result in queue order, which is why consumers double-buffer handles.
    impl.replayOpenQuery = 0U;
    impl.replayOpenQueryPool = VK_NULL_HANDLE;
    {
        std::vector<std::uint32_t> resetQueries;
        for (const auto& submission : frameSubmissions) {
            for (const RecordedCommand& command : submission.commands) {
                std::uint32_t queryValue = 0U;
                if (const auto* begin = std::get_if<BeginQueryCommand>(&command)) {
                    queryValue = begin->query.value;
                } else if (const auto* stamp = std::get_if<WriteTimestampCommand>(&command)) {
                    queryValue = stamp->query.value;
                }
                if (queryValue == 0U ||
                    std::find(resetQueries.begin(), resetQueries.end(), queryValue) != resetQueries.end()) {
                    continue;
                }
                const auto foundPool = impl.userQueries.find(queryValue);
                if (foundPool == impl.userQueries.end()) {
                    continue;
                }
                impl.vk.vkCmdResetQueryPool(impl.commandBuffer, foundPool->second, 0U, 1U);
                impl.userQueryIssued[queryValue] = false;
                resetQueries.push_back(queryValue);
            }
        }
    }
    VkAttachmentLoadOp firstSwapchainColorLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    VkAttachmentLoadOp firstSwapchainDepthLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    for (const auto& submission : frameSubmissions) {
        bool clearPicked = false;
        for (const RecordedCommand& command : submission.commands) {
            if (const auto* begin = std::get_if<BeginRenderPassCommand>(&command)) {
                if (begin->desc.colorAttachment == kInvalidTextureHandle &&
                    begin->desc.depthAttachment == kInvalidTextureHandle) {
                    // WP5c: the dynamic arm honours the first swapchain pass's load ops; the
                    // classic (pre-1.3) arm keeps its baked clear and says so once.
                    firstSwapchainColorLoadOp = ToVkLoadOp(begin->desc.colorLoadOp);
                    firstSwapchainDepthLoadOp = ToVkLoadOp(begin->desc.depthLoadOp);
                    if (!impl.useDynamicRendering && (begin->desc.colorLoadOp != LoadOp::Clear ||
                                                      begin->desc.depthLoadOp != LoadOp::Clear)) {
                        impl.WarnOnce(Impl::kWarnedLoadOpUnhonored,
                            "BeginRenderPass requested Load/DontCare, but the classic (pre-1.3) "
                            "swapchain render pass bakes a full-frame clear; the frame still "
                            "starts from the pass's clear values (decision: 1.3 dynamic rendering "
                            "is the floor for load-op semantics)");
                    }
                    const std::array<float, 4U>& requested = begin->desc.clearColor;
                    for (std::size_t channel = 0; channel < 4U; ++channel) {
                        clearValues[0].color.float32[channel] = requested[channel];
                    }
                    clearValues[1].depthStencil = {begin->desc.clearDepth, 0U};
                    clearPicked = true;
                }
                break; // only the first pass of the earliest submission decides
            }
        }
        if (clearPicked) {
            break;
        }
    }

    if (!impl.useDynamicRendering) {
        // Classic M1-M2c frame shape, unchanged: ONE swapchain render pass is opened upfront
        // and every submission replays inside it.
        VkRenderPassBeginInfo renderPassBegin{};
        renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        renderPassBegin.renderPass = impl.renderPass;
        renderPassBegin.framebuffer = impl.framebuffers[imageIndex];
        renderPassBegin.renderArea.offset = {0, 0};
        renderPassBegin.renderArea.extent = impl.swapchainExtent;
        renderPassBegin.clearValueCount = 2U; // one per attachment (color + depth)
        renderPassBegin.pClearValues = clearValues;
        impl.vk.vkCmdBeginRenderPass(impl.commandBuffer, &renderPassBegin,
                                     VK_SUBPASS_CONTENTS_INLINE);

        // Dynamic viewport/scissor cover the whole surface by default; per-pass
        // viewportOverride replays apply their own rects from here on.
        VkViewport viewport{};
        viewport.x = 0.0F;
        viewport.y = 0.0F;
        viewport.width = static_cast<float>(impl.swapchainExtent.width);
        viewport.height = static_cast<float>(impl.swapchainExtent.height);
        viewport.minDepth = 0.0F;
        viewport.maxDepth = 1.0F;
        VkRect2D scissor{};
        scissor.offset = {0, 0};
        scissor.extent = impl.swapchainExtent;
        impl.vk.vkCmdSetViewport(impl.commandBuffer, 0U, 1U, &viewport);
        impl.vk.vkCmdSetScissor(impl.commandBuffer, 0U, 1U, &scissor);
    } else {
        // M2d dynamic-rendering frame: NO pass is opened here. The replay opens the correct
        // rendering instance lazily at each pass marker (they know the chosen clear values
        // through framePassState), the tail below closes it and transitions to PRESENT.
        Impl::FramePassState& state = impl.framePassState;
        state.clearValues[0] = clearValues[0];
        state.clearValues[1] = clearValues[1];
        state.swapchainColorLoadOp = firstSwapchainColorLoadOp;
        state.swapchainDepthLoadOp = firstSwapchainDepthLoadOp;
        state.swapchainImageIndex = imageIndex;
        state.barrierDoneForSwapchain = false;
        state.swapchainPassBegunThisFrame = false;
        state.passOpen = false;
        state.openPassIsSwapchain = true;
        state.openOffscreenColorImage = VK_NULL_HANDLE;
        state.openOffscreenColorRecord = nullptr;
        state.openExtraColorRecords.fill(nullptr);
        state.openExtraColorCount = 0U;
        state.openRenderingKey = {};
    }

    // Replay every submitted recorded command buffer in submission order, inside THIS pass —
    // the M2a integration contract documented at ReplayRecordedCommands. Weakest-design
    // point honored deliberately: IRenderDevice's submission model assumes one pass chain
    // per frame against the back buffer (it matches how GlRenderDevice's FBO-0 world
    // works today); anything outside that shape is warned-about once, never silently mangled.
    impl.activePipelineValue = 0U; // pipeline binding is fresh command-buffer state each frame
    impl.boundGraphicsVkPipeline = VK_NULL_HANDLE;
    for (const auto& submission : frameSubmissions) {
        ReplayRecordedCommands(submission.commands);
    }
    frameSubmissions.clear(); // consumed — the local snapshot dies with this frame (M4: the
                              // shared FIFO was already drained under the submission lock)

    if (!impl.useDynamicRendering) {
        impl.vk.vkCmdEndRenderPass(impl.commandBuffer);
    } else {
        // Dynamic tail: close whatever rendering instance the replay left open; guarantee
        // the acquired image actually got an attachment instance this frame (GL parity: the
        // swapchain is ALWAYS cleared/ready-to-present, even when no default pass posted —
        // e.g. offscreen-only frames or empty submission streams).
        impl.CloseCurrentPassDynamic();
        if (!impl.framePassState.swapchainPassBegunThisFrame) {
            (void)impl.BeginSwapchainPassDynamic(); // runs the per-frame entry barriers
            impl.CloseCurrentPassDynamic();
        }
        VkImageMemoryBarrier toPresent{};
        toPresent.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toPresent.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toPresent.dstAccessMask = 0U;
        toPresent.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toPresent.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toPresent.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toPresent.image = impl.swapchainImages[imageIndex];
        toPresent.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
        impl.vk.vkCmdPipelineBarrier(impl.commandBuffer,
                                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0U, 0U, nullptr, 0U,
                                     nullptr, 1U, &toPresent);
    }
    if (impl.vk.vkEndCommandBuffer(impl.commandBuffer) != VK_SUCCESS) {
        AE_WARNING("VulkanRenderDevice::Present: vkEndCommandBuffer failed; device going inert");
        impl.usable = false;
        return;
    }

    // WP4: the swapchain's two binary semaphores come first; the frame's timeline waits/signals
    // follow with their values in VkTimelineSemaphoreSubmitInfo (the binary entries carry a 0
    // value, which the spec ignores for binary semaphores). Timeline waits gate every stage.
    // SwiftShader's headless present implementation waits synchronously for the render-finished
    // semaphore. That is incompatible with a deliberately unsatisfied SubmitWithSync wait:
    // the queue submit must return so the host can signal the gate. Keep the real queue wait and
    // signal, but defer the headless presentation bridge for this gated frame; ordinary headless
    // frames and all windowed frames retain the normal acquire/submit/present sequence.
    const bool deferHeadlessPresent = impl.headless && !frameTimelineWaits.empty();
    VkSemaphore renderFinished = impl.renderFinishedSemaphores[imageIndex];
    std::vector<VkSemaphore> waitSemaphores{slot.imageAvailableSemaphore};
    std::vector<VkPipelineStageFlags> waitStages{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    std::vector<std::uint64_t> waitValues{0U};
    std::vector<VkSemaphore> signalSemaphores;
    std::vector<std::uint64_t> signalValues;
    if (!deferHeadlessPresent) {
        signalSemaphores.push_back(renderFinished);
        signalValues.push_back(0U);
    }
    for (const auto& [timelineWaitSemaphore, timelineWaitValue] : frameTimelineWaits) {
        waitSemaphores.push_back(timelineWaitSemaphore);
        waitStages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        waitValues.push_back(timelineWaitValue);
    }
    for (const auto& [timelineSignalSemaphore, timelineSignalValue] : frameTimelineSignals) {
        signalSemaphores.push_back(timelineSignalSemaphore);
        signalValues.push_back(timelineSignalValue);
    }
    VkTimelineSemaphoreSubmitInfo timelineInfo{};
    timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timelineInfo.waitSemaphoreValueCount = static_cast<std::uint32_t>(waitValues.size());
    timelineInfo.pWaitSemaphoreValues = waitValues.data();
    timelineInfo.signalSemaphoreValueCount = static_cast<std::uint32_t>(signalValues.size());
    timelineInfo.pSignalSemaphoreValues = signalValues.data();
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    if (!frameTimelineWaits.empty() || !frameTimelineSignals.empty())
        submitInfo.pNext = &timelineInfo;
    submitInfo.waitSemaphoreCount = static_cast<std::uint32_t>(waitSemaphores.size());
    submitInfo.pWaitSemaphores = waitSemaphores.data();
    submitInfo.pWaitDstStageMask = waitStages.data();
    submitInfo.commandBufferCount = 1U;
    submitInfo.pCommandBuffers = &impl.commandBuffer;
    submitInfo.signalSemaphoreCount = static_cast<std::uint32_t>(signalSemaphores.size());
    submitInfo.pSignalSemaphores = signalSemaphores.data();
    slot.inFlightWaits = frameTimelineWaits;
    if (impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &submitInfo, slot.inFlightFence) != VK_SUCCESS) {
        AE_WARNING("VulkanRenderDevice::Present: vkQueueSubmit failed; device going inert");
        impl.commandBuffer = VK_NULL_HANDLE;
        impl.usable = false;
        return;
    }

    if (!deferHeadlessPresent) {
        VkPresentInfoKHR presentInfo{};
        presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        presentInfo.waitSemaphoreCount = 1U;
        presentInfo.pWaitSemaphores = &renderFinished;
        presentInfo.swapchainCount = 1U;
        presentInfo.pSwapchains = &impl.swapchain;
        presentInfo.pImageIndices = &imageIndex;
        const VkResult presentResult = impl.vk.vkQueuePresentKHR(impl.presentQueue, &presentInfo);
        if (presentResult == VK_SUCCESS || presentResult == VK_SUBOPTIMAL_KHR) {
            impl.lastPresentedImageIndex = imageIndex;
            if (imageIndex < impl.swapchainImagePresented.size()) {
                impl.swapchainImagePresented[imageIndex] = 1U;
            }
            if (imageIndex < impl.swapchainDepths.size()) {
                impl.swapchainDepths[imageIndex].holdsFrame = true;
            }
        }
        if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR) {
            // Resize visible to the driver after acquire: rebuild now so next frame uses a valid
            // swapchain (the just-completed present attempt was still in sync — the fence stands).
            (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
            for (Impl::FrameSyncSlot& frameSlot : impl.frameSlots) {
                impl.FlushFrameSlotRetirements(frameSlot);
            }
            impl.DestroySwapchainResources();
            if (!impl.CreateSwapchainResources()) {
                impl.usable = false;
            }
        } else if (presentResult != VK_SUCCESS) {
            AE_WARNING("VulkanRenderDevice::Present: vkQueuePresentKHR failed (result {})",
                        static_cast<int>(presentResult));
        }
    }
    impl.commandBuffer = VK_NULL_HANDLE;
    impl.currentFrameSlot = (impl.currentFrameSlot + 1U) % Impl::kFramesInFlight;
}

bool VulkanRenderDevice::IsUsable() const noexcept {
    return m_impl->usable;
}

bool VulkanRenderDevice::ReadbackLatestPresentedImage(std::span<std::byte> outRGBA8,
                                                            std::uint32_t& outWidth,
                                                            std::uint32_t& outHeight) {
    Impl& impl = *m_impl;
    outWidth = 0U;
    outHeight = 0U;

    const auto fail = [](const char* reason) {
        AE_WARNING("VulkanRenderDevice::ReadbackLatestPresentedImage: {}", reason);
        return false;
    };

    if (!impl.usable) {
        return fail("device is not usable");
    }
    if (impl.lastPresentedImageIndex == UINT32_MAX ||
        impl.lastPresentedImageIndex >= impl.swapchainImages.size()) {
        return fail("no frame has been presented yet");
    }
    const std::size_t requiredBytes =
        static_cast<std::size_t>(impl.swapchainExtent.width) * impl.swapchainExtent.height * 4U;
    if (outRGBA8.size() != requiredBytes) {
        // Fill the extent out-parameters even on this documented failure: drivers that lock the
        // surface extent to their own pick (SwiftShader's headless surface, for one) mean the
        // real size is only knowable here, and the two-call pattern (query with an empty span,
        // resize, call again) must stay possible for cold-path tooling.
        outWidth = impl.swapchainExtent.width;
        outHeight = impl.swapchainExtent.height;
        return fail("output span must be exactly width*height*4 bytes of the framebuffer extent");
    }
    outWidth = impl.swapchainExtent.width;
    outHeight = impl.swapchainExtent.height;

    const VkImage sourceImage = impl.swapchainImages[impl.lastPresentedImageIndex];

    // Staging buffer: host-visible since the goal is a CPU-side pixel copy, never performance.
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = requiredBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    if (impl.vk.vkCreateBuffer(impl.device, &bufferInfo, nullptr, &stagingBuffer) != VK_SUCCESS) {
        return fail("vkCreateBuffer for the staging buffer failed");
    }
    VkMemoryRequirements memoryRequirements{};
    impl.vk.vkGetBufferMemoryRequirements(impl.device, stagingBuffer, &memoryRequirements);

    VkPhysicalDeviceMemoryProperties memoryProperties{};
    impl.vk.vkGetPhysicalDeviceMemoryProperties(impl.physicalDevice, &memoryProperties);
    std::uint32_t memoryTypeIndex = UINT32_MAX;
    for (std::uint32_t index = 0; index < memoryProperties.memoryTypeCount; ++index) {
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if ((memoryRequirements.memoryTypeBits & (1U << index)) != 0U &&
            (memoryProperties.memoryTypes[index].propertyFlags & wanted) == wanted) {
            memoryTypeIndex = index;
            break;
        }
    }
    if (memoryTypeIndex == UINT32_MAX) {
        impl.vk.vkDestroyBuffer(impl.device, stagingBuffer, nullptr);
        return fail("no host-visible+coherent memory type reported by the physical device");
    }
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.allocationSize = memoryRequirements.size;
    allocateInfo.memoryTypeIndex = memoryTypeIndex;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    if (impl.vk.vkAllocateMemory(impl.device, &allocateInfo, nullptr, &stagingMemory) != VK_SUCCESS) {
        impl.vk.vkDestroyBuffer(impl.device, stagingBuffer, nullptr);
        return fail("vkAllocateMemory for the staging buffer failed");
    }
    impl.vk.vkBindBufferMemory(impl.device, stagingBuffer, stagingMemory, 0U);

    // Transient command buffer: PRESENT_SRC -> TRANSFER_SRC barrier, copy, barrier back.
    VkCommandBuffer copyCommands = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo commandAllocateInfo{};
    commandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandAllocateInfo.commandPool = impl.commandPool;
    commandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandAllocateInfo.commandBufferCount = 1U;
    bool ok = impl.vk.vkAllocateCommandBuffers(impl.device, &commandAllocateInfo, &copyCommands) == VK_SUCCESS;
    if (ok) {
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ok = impl.vk.vkBeginCommandBuffer(copyCommands, &beginInfo) == VK_SUCCESS;
    }
    if (ok) {
        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.srcAccessMask = 0U; // queue drained below — nothing pending to order against
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = sourceImage;
        toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel = 0U;
        toTransfer.subresourceRange.levelCount = 1U;
        toTransfer.subresourceRange.baseArrayLayer = 0U;
        toTransfer.subresourceRange.layerCount = 1U;
        impl.vk.vkCmdPipelineBarrier(copyCommands, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &toTransfer);

        VkBufferImageCopy copyRegion{};
        copyRegion.bufferOffset = 0U;
        copyRegion.bufferRowLength = 0U;  // tightly packed
        copyRegion.bufferImageHeight = 0U;
        copyRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copyRegion.imageSubresource.mipLevel = 0U;
        copyRegion.imageSubresource.baseArrayLayer = 0U;
        copyRegion.imageSubresource.layerCount = 1U;
        copyRegion.imageOffset = {0, 0, 0};
        copyRegion.imageExtent = {impl.swapchainExtent.width, impl.swapchainExtent.height, 1U};
        impl.vk.vkCmdCopyImageToBuffer(copyCommands, sourceImage,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stagingBuffer, 1U, &copyRegion);

        VkImageMemoryBarrier backToPresent = toTransfer;
        backToPresent.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        backToPresent.dstAccessMask = 0U;
        backToPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        backToPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        impl.vk.vkCmdPipelineBarrier(copyCommands, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &backToPresent);

        ok = impl.vk.vkEndCommandBuffer(copyCommands) == VK_SUCCESS;
    }
    VkFence readbackFence = VK_NULL_HANDLE;
    if (ok) {
        // The readback rides its own TRANSIENT fence; the frame's in-flight fence stays
        // strictly Present-owned. Reusing the presented-frame fence here was a latent M1
        // hazard with M2c+: presenting destroys its SubmissionSync pool objects mid-wait
        // paths and a second readback-twiddle could observe/perturb the frame fence between
        // its reset and signal, which deadlocked the following Present's infinite wait.
        (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        ok = impl.vk.vkCreateFence(impl.device, &fenceInfo, nullptr, &readbackFence) ==
             VK_SUCCESS;
    }
    if (ok) {
        VkSubmitInfo submitInfo{};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1U;
        submitInfo.pCommandBuffers = &copyCommands;
        ok = impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &submitInfo, readbackFence) ==
             VK_SUCCESS;
    }
    if (ok) {
        ok = impl.vk.vkWaitForFences(impl.device, 1U, &readbackFence, VK_TRUE, UINT64_MAX) ==
             VK_SUCCESS;
    }
    if (readbackFence != VK_NULL_HANDLE) {
        impl.vk.vkDestroyFence(impl.device, readbackFence, nullptr);
    }
    if (ok) {
        void* mapped = nullptr;
        if (impl.vk.vkMapMemory(impl.device, stagingMemory, 0U, requiredBytes, 0U, &mapped) == VK_SUCCESS &&
            mapped != nullptr) {
            std::memcpy(outRGBA8.data(), mapped, requiredBytes);
            impl.vk.vkUnmapMemory(impl.device, stagingMemory);
            if (impl.swapchainFormat == VK_FORMAT_B8G8R8A8_SRGB ||
                impl.swapchainFormat == VK_FORMAT_B8G8R8A8_UNORM) {
                // Surface is B,G,R,A-ordered; the contract promises R,G,B,A bytes — swap in place.
                for (std::size_t px = 0; px + 3U < outRGBA8.size(); px += 4U) {
                    std::swap(outRGBA8[px], outRGBA8[px + 2]);
                }
            }
            outWidth = impl.swapchainExtent.width;
            outHeight = impl.swapchainExtent.height;
        } else {
            ok = false;
        }
    }
    if (copyCommands != VK_NULL_HANDLE) {
        impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &copyCommands);
    }
    impl.vk.vkDestroyBuffer(impl.device, stagingBuffer, nullptr);
    impl.vk.vkFreeMemory(impl.device, stagingMemory, nullptr);
    if (!ok) {
        return fail("a Vulkan call in the staging/copy path failed (see device logs)");
    }
    return true;
}

std::string_view VulkanRenderDevice::GetBackendName() const noexcept {
    // Never the unqualified "Vulkan": the current slice must be identifiable in editor
    // overlays and bug reports (see the header's capability-reporting contract).
    return m_impl->useDynamicRendering ? "Vulkan (M5b storage images)"
                                       : "Vulkan (M2c textures+staging)";
}

bool VulkanRenderDevice::IsPresentationSurfaceSrgb() const noexcept {
    return m_impl != nullptr && m_impl->swapchainFormat != VK_FORMAT_UNDEFINED &&
           SrgbSiblingFormat(m_impl->swapchainFormat) == m_impl->swapchainFormat;
}

bool VulkanRenderDevice::UsesZeroToOneDepthBuffer() const noexcept {
    return true;
}

} // namespace AE::Render

namespace AE::Render {
RenderDeviceCapabilities VulkanRenderDevice::GetCapabilities() const noexcept {
    RenderDeviceCapabilities caps;
    if (!IsUsable())
        return caps;
    caps.fences = caps.bufferCopy = caps.surface = caps.retainedTextures =
        caps.storageBuffers = caps.halfFloatColorTargets = RenderFeatureSupport::Native;
    if (m_impl->timelineSemaphoresEnabled) {
        caps.timelineSemaphores = RenderFeatureSupport::Native;
    }
    if (m_impl->timestampQueriesSupported) {
        caps.timestampQueries = RenderFeatureSupport::Native;
    }
    // Occlusion queries are Native through the RECORDED bracket (ICommandBuffer::BeginQuery/
    // EndQuery replayed as vkCmdBeginQuery/vkCmdEndQuery around the caller's own draws);
    // the device-level begin/end pair stays Unsupported because it cannot bracket draws.
    if (m_impl->vk.vkCmdBeginQuery != nullptr && m_impl->vk.vkCmdEndQuery != nullptr &&
        m_impl->vk.vkCreateQueryPool != nullptr) {
        caps.occlusionQueries = RenderFeatureSupport::Native;
    }
    // Core-since-1.0 blit entry: format-specific blit support is still checked per call, so the
    // capabilities advertise the transfer paths this backend actually implements.
    if (m_impl->vk.vkCmdBlitImage != nullptr) {
        caps.textureBlit = RenderFeatureSupport::Native;
        caps.mipGeneration = RenderFeatureSupport::Native;
    }
    caps.bufferCopyAlignment = 4U;
    if (m_impl->useDynamicRendering) {
        caps.memoryBarriers = RenderFeatureSupport::Native;
        caps.bindlessTextures = m_impl->bindlessIndexingEnabled
                                    ? RenderFeatureSupport::Native
                                    : RenderFeatureSupport::Unsupported;
        caps.maxBindlessTextures = m_impl->bindlessIndexingEnabled ? kDefaultMaxBindlessTextures : 0U;
    }
    return caps;
}

std::uint32_t VulkanRenderDevice::RegisterBindlessTexture(const TextureHandle texture) {
    if (!IsUsable() || !m_impl->useDynamicRendering || !m_impl->bindlessIndexingEnabled) {
        return kInvalidBindlessTextureIndex;
    }
    const auto found = m_impl->textures.find(texture.value);
    if (found == m_impl->textures.end()) {
        return kInvalidBindlessTextureIndex;
    }
    const std::uint32_t slot = m_impl->bindlessTable.Register(texture);
    if (slot != kInvalidBindlessTextureIndex) {
        m_impl->WriteBindlessDescriptorSlot(slot, &found->second);
    }
    return slot;
}

void VulkanRenderDevice::UnregisterBindlessTexture(const std::uint32_t bindlessIndex) {
    if (!IsUsable()) {
        return;
    }
    m_impl->bindlessTable.UnregisterSlot(bindlessIndex);
    if (m_impl->bindlessIndexingEnabled) {
        m_impl->WriteBindlessDescriptorSlot(bindlessIndex, nullptr);
    }
}
RenderOperationResult VulkanRenderDevice::GetTextureDesc(TextureHandle texture,
                                                                  TextureDesc &out) const {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    const auto found = m_impl->textures.find(texture.value);
    if (found == m_impl->textures.end())
        return RenderOperationResult::InvalidHandle;
    out = found->second.desc;
    return RenderOperationResult::Success;
}
RenderOperationResult VulkanRenderDevice::GetBufferDesc(BufferHandle buffer,
                                                                 BufferDesc &out) const {
    if (!IsUsable()) {
        return RenderOperationResult::DeviceUnavailable;
    }
    const auto found = m_impl->buffers.find(buffer.value);
    if (found == m_impl->buffers.end()) {
        return RenderOperationResult::InvalidHandle;
    }
    out = BufferDesc{found->second.sizeBytes, found->second.usage, found->second.memoryHint,
                        found->second.updateFrequency};
    return RenderOperationResult::Success;
}
std::size_t VulkanRenderDevice::GetPooledMemorySlabCount() const noexcept {
    return m_impl != nullptr ? m_impl->slabs.size() : 0U;
}
RenderOperationResult VulkanRenderDevice::FlushPendingWork() {
    if (!IsUsable()) {
        return RenderOperationResult::DeviceUnavailable;
    }
    Impl& impl = *m_impl;
    std::deque<Impl::Submission> pendingSubmissions;
    {
        const std::lock_guard<std::mutex> lock(impl.submissionMutex);
        pendingSubmissions.swap(impl.frameSubmissions);
    }
    if (pendingSubmissions.empty()) {
        return RenderOperationResult::Success;
    }
    // Never silently replay a swapchain-targeting pass outside Present(): swapchain acquires happen
    // solely inside Present(). If all queued work is compute/transfer/offscreen, execute it on a
    // one-shot transient command buffer and wait on a transient fence.
    for (const auto& submission : pendingSubmissions) {
        for (const RecordedCommand& command : submission.commands) {
            if (const auto* beginPass = std::get_if<BeginRenderPassCommand>(&command)) {
                bool hasExtras = false;
                for (const ColorAttachment& extra : beginPass->desc.extraColorAttachments) {
                    if (extra.target != kInvalidTextureHandle) {
                        hasExtras = true;
                        break;
                    }
                }
                if (beginPass->desc.colorAttachment == kInvalidTextureHandle &&
                    beginPass->desc.depthAttachment == kInvalidTextureHandle && !hasExtras) {
                    const std::lock_guard<std::mutex> lock(impl.submissionMutex);
                    while (!pendingSubmissions.empty()) {
                        impl.frameSubmissions.push_front(std::move(pendingSubmissions.back()));
                        pendingSubmissions.pop_back();
                    }
                    return RenderOperationResult::InvalidState;
                }
            }
        }
    }

    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = impl.commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1U;
    VkCommandBuffer flushCmd = VK_NULL_HANDLE;
    if (impl.vk.vkAllocateCommandBuffers(impl.device, &allocInfo, &flushCmd) != VK_SUCCESS ||
        flushCmd == VK_NULL_HANDLE) {
        return RenderOperationResult::SystemError;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    bool ok = impl.vk.vkBeginCommandBuffer(flushCmd, &beginInfo) == VK_SUCCESS;
    VkFence fence = VK_NULL_HANDLE;
    if (ok) {
        impl.commandBuffer = flushCmd;
        impl.activePipelineValue = 0U;
        impl.boundGraphicsVkPipeline = VK_NULL_HANDLE;
        impl.replayOpenQuery = 0U;
        impl.replayOpenQueryPool = VK_NULL_HANDLE;
        impl.framePassState = {};
        std::vector<std::uint32_t> resetQueries;
        for (const auto& submission : pendingSubmissions) {
            for (const RecordedCommand& command : submission.commands) {
                std::uint32_t queryValue = 0U;
                if (const auto* begin = std::get_if<BeginQueryCommand>(&command)) {
                    queryValue = begin->query.value;
                } else if (const auto* stamp = std::get_if<WriteTimestampCommand>(&command)) {
                    queryValue = stamp->query.value;
                }
                if (queryValue != 0U &&
                    std::find(resetQueries.begin(), resetQueries.end(), queryValue) == resetQueries.end()) {
                    const auto foundPool = impl.userQueries.find(queryValue);
                    if (foundPool != impl.userQueries.end() && impl.vk.vkCmdResetQueryPool != nullptr) {
                        impl.vk.vkCmdResetQueryPool(flushCmd, foundPool->second, 0U, 1U);
                        impl.userQueryIssued[queryValue] = false;
                        resetQueries.push_back(queryValue);
                    }
                }
            }
        }
        for (const auto& submission : pendingSubmissions) {
            ReplayRecordedCommands(submission.commands);
        }
        if (impl.useDynamicRendering) {
            impl.CloseCurrentPassDynamic();
        }
        ok = impl.vk.vkEndCommandBuffer(flushCmd) == VK_SUCCESS;
        impl.commandBuffer = VK_NULL_HANDLE;
    }
    if (ok) {
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        ok = impl.vk.vkCreateFence(impl.device, &fenceInfo, nullptr, &fence) == VK_SUCCESS;
    }
    if (ok) {
        VkSubmitInfo submitInfo{};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1U;
        submitInfo.pCommandBuffers = &flushCmd;
        ok = impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &submitInfo, fence) == VK_SUCCESS;
    }
    if (ok) {
        ok = impl.vk.vkWaitForFences(impl.device, 1U, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    }
    if (fence != VK_NULL_HANDLE) {
        impl.vk.vkDestroyFence(impl.device, fence, nullptr);
    }
    impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &flushCmd);
    pendingSubmissions.clear();
    CollectRetiredTextures();
    CollectRetiredBuffers();
    return ok ? RenderOperationResult::Success : RenderOperationResult::SystemError;
}
RenderOperationResult VulkanRenderDevice::WaitIdle() {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    {
        const std::lock_guard lock(m_impl->submissionMutex);
        if (!m_impl->frameSubmissions.empty())
            return RenderOperationResult::InvalidState;
    }
    if (m_impl->vk.vkQueueWaitIdle(m_impl->presentQueue) != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    for (Impl::FrameSyncSlot& slot : m_impl->frameSlots) {
        m_impl->FlushFrameSlotRetirements(slot);
    }
    CollectRetiredTextures();
    CollectRetiredBuffers();
    return RenderOperationResult::Success;
}
RenderOperationResult VulkanRenderDevice::InsertFence(FenceHandle &output) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    {
        const std::lock_guard lock(impl.submissionMutex);
        if (!impl.frameSubmissions.empty())
            return RenderOperationResult::InvalidState;
    }
    if (impl.nextUserFence == 0U)
        return RenderOperationResult::SystemError;
    const FenceHandle handle{impl.nextUserFence++};
    auto [entry, inserted] = impl.userFences.emplace(handle.value, VK_NULL_HANDLE);
    static_cast<void>(inserted);
    VkFenceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (impl.vk.vkCreateFence(impl.device, &info, nullptr, &entry->second) != VK_SUCCESS) {
        impl.userFences.erase(entry);
        return RenderOperationResult::SystemError;
    }
    // An empty submit orders the fence after earlier GPU work. CPU FIFO work was explicitly
    // rejected above; a concurrent later Submit belongs to a later frame, as with Present.
    if (impl.vk.vkQueueSubmit(impl.presentQueue, 0U, nullptr, entry->second) != VK_SUCCESS) {
        impl.vk.vkDestroyFence(impl.device, entry->second, nullptr);
        impl.userFences.erase(entry);
        return RenderOperationResult::SystemError;
    }
    output = handle;
    return RenderOperationResult::Success;
}
RenderOperationResult VulkanRenderDevice::WaitFence(FenceHandle handle, std::uint64_t timeoutNs) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    const auto found = m_impl->userFences.find(handle.value);
    if (found == m_impl->userFences.end())
        return RenderOperationResult::InvalidHandle;
    const auto result = m_impl->vk.vkWaitForFences(m_impl->device, 1U, &found->second, VK_TRUE, timeoutNs);
    if (result == VK_SUCCESS)
        return RenderOperationResult::Success;
    if (result == VK_TIMEOUT)
        return RenderOperationResult::TimedOut;
    return RenderOperationResult::SystemError;
}
RenderOperationResult VulkanRenderDevice::DestroyFence(FenceHandle handle) {
    const auto waited = WaitFence(handle, 0U);
    if (waited == RenderOperationResult::TimedOut)
        return RenderOperationResult::NotReady;
    if (waited != RenderOperationResult::Success)
        return waited;
    m_impl->vk.vkDestroyFence(m_impl->device, m_impl->userFences.at(handle.value), nullptr);
    m_impl->userFences.erase(handle.value);
    return RenderOperationResult::Success;
}
namespace {
/// One image-layout transition for the Tier 2.6 transfer paths. The range is always an explicit
/// subresource set so a blit never rewrites the tracked layout of untouched mips or layers.
[[nodiscard]] VkImageMemoryBarrier MakeTransferBarrier(const VkImage image,
                                                          const VkImageLayout oldLayout,
                                                          const VkImageLayout newLayout,
                                                          const VkAccessFlags sourceAccess,
                                                          const VkAccessFlags destinationAccess,
                                                          const VkImageSubresourceRange range) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = sourceAccess;
    barrier.dstAccessMask = destinationAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = range;
    return barrier;
}

[[nodiscard]] VkImageSubresourceRange MakeColorSubresourceRange(const VkImageSubresourceLayers layers,
                                                                   const std::uint32_t layerCount) {
    return {VK_IMAGE_ASPECT_COLOR_BIT, layers.mipLevel, 1U, layers.baseArrayLayer, layerCount};
}

/// True when the image's channel order stores B before R in memory, i.e. the byte-order rule the
/// RHI's R,G,B,A contract has to compensate for on both upload and readback.
[[nodiscard]] bool IsBgraOrderFormat(const VkFormat format) noexcept {
    return format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
}

/// Formats whose linear-tiling features must honor both blit directions plus the filter the
/// caller asked for, or the operation is refused instead of silently changing filter.
[[nodiscard]] bool SupportsBlit(const VkFunctions &vk, const VkPhysicalDevice physicalDevice,
                                   const VkFormat format, const VkImageUsageFlags requiredFeature) {
    VkFormatProperties properties{};
    vk.vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &properties);
    return (properties.optimalTilingFeatures & requiredFeature) == requiredFeature;
}
} // namespace

/// Transient-command helpers for the Tier 2.6 transfer paths. They are templates over the
/// deduced Impl type on purpose: the public device header stays free of Vulkan types, and the
/// instantiation point (inside VulkanRenderDevice members) has access to the private impl.
template <typename ImplLike>
[[nodiscard]] VkCommandBuffer BeginTransientCommands(ImplLike &impl) {
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = impl.commandPool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1U;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (impl.vk.vkAllocateCommandBuffers(impl.device, &allocate, &commands) != VK_SUCCESS ||
        commands == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (impl.vk.vkBeginCommandBuffer(commands, &begin) != VK_SUCCESS) {
        impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &commands);
        return VK_NULL_HANDLE;
    }
    return commands;
}

template <typename ImplLike>
[[nodiscard]] RenderOperationResult SubmitTransientCommands(ImplLike &impl,
                                                                 VkCommandBuffer commands) {
    bool ok = impl.vk.vkEndCommandBuffer(commands) == VK_SUCCESS;
    if (ok) {
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1U;
        submit.pCommandBuffers = &commands;
        ok = impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &submit, VK_NULL_HANDLE) == VK_SUCCESS;
        if (ok) {
            ok = impl.vk.vkQueueWaitIdle(impl.presentQueue) == VK_SUCCESS;
        }
    }
    impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &commands);
    return ok ? RenderOperationResult::Success : RenderOperationResult::SystemError;
}

RenderOperationResult VulkanRenderDevice::CreateQuery(const RenderQueryKind kind,
                                                              QueryHandle &output) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    if (kind != RenderQueryKind::Timestamp && kind != RenderQueryKind::AnySamplesPassed)
        return RenderOperationResult::InvalidArgument;
    auto &impl = *m_impl;
    if (kind == RenderQueryKind::AnySamplesPassed) {
        // WP3: occlusion queries are issued through the recorded command-buffer bracket; the
        // device-level BeginQuery/EndQuery pair stays Unsupported (it cannot bracket draws).
        if (GetCapabilities().occlusionQueries != RenderFeatureSupport::Native)
            return RenderOperationResult::Unsupported;
    } else if (GetCapabilities().timestampQueries != RenderFeatureSupport::Native) {
        return RenderOperationResult::Unsupported;
    }
    if (impl.nextUserQuery == 0U)
        return RenderOperationResult::SystemError;
    VkQueryPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = kind == RenderQueryKind::AnySamplesPassed ? VK_QUERY_TYPE_OCCLUSION
                                                                  : VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = 1U;
    VkQueryPool pool = VK_NULL_HANDLE;
    if (impl.vk.vkCreateQueryPool(impl.device, &info, nullptr, &pool) != VK_SUCCESS ||
        pool == VK_NULL_HANDLE) {
        return RenderOperationResult::SystemError;
    }
    const QueryHandle handle{impl.nextUserQuery++};
    impl.userQueries.emplace(handle.value, pool);
    impl.userQueryKinds.emplace(handle.value, kind);
    impl.userQueryIssued.emplace(handle.value, false);
    output = handle;
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::BeginQuery(const QueryHandle query) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    if (!m_impl->userQueries.contains(query.value))
        return RenderOperationResult::InvalidHandle;
    return RenderOperationResult::Unsupported; // occlusion bracket, see CreateQuery
}

RenderOperationResult VulkanRenderDevice::EndQuery(const QueryHandle query) {
    return BeginQuery(query);
}

RenderOperationResult VulkanRenderDevice::WriteTimestamp(const QueryHandle query) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    const auto found = impl.userQueries.find(query.value);
    if (found == impl.userQueries.end())
        return RenderOperationResult::InvalidHandle;
    const auto kind = impl.userQueryKinds.find(query.value);
    if (kind == impl.userQueryKinds.end() || kind->second != RenderQueryKind::Timestamp)
        return RenderOperationResult::InvalidArgument;
    // A transient submission is the queue-ordered point in time a CPU-visible timestamp means:
    // reset it, write it at the end of everything submitted so far, and let the caller read the
    // result when this returns.
    const VkCommandBuffer commands = BeginTransientCommands(impl);
    if (commands == VK_NULL_HANDLE)
        return RenderOperationResult::SystemError;
    impl.vk.vkCmdResetQueryPool(commands, found->second, 0U, 1U);
    impl.vk.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, found->second, 0U);
    const auto submitted = SubmitTransientCommands(impl, commands);
    if (submitted == RenderOperationResult::Success)
        impl.userQueryIssued[query.value] = true;
    return submitted;
}

RenderOperationResult VulkanRenderDevice::GetQueryResult(const QueryHandle query,
                                                                  RenderQueryResult &output,
                                                                  const bool wait) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    const auto found = impl.userQueries.find(query.value);
    if (found == impl.userQueries.end())
        return RenderOperationResult::InvalidHandle;
    const auto kind = impl.userQueryKinds.find(query.value);
    if (kind == impl.userQueryKinds.end())
        return RenderOperationResult::InvalidArgument;
    // WP3: a pool that was never reset+written (or whose bracket is still queued for the next
    // Present) has no defined contents — NotReady, never a number.
    const auto issued = impl.userQueryIssued.find(query.value);
    if (issued == impl.userQueryIssued.end() || !issued->second)
        return RenderOperationResult::NotReady;
    std::uint64_t ticks = 0U;
    VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT;
    if (wait) {
        flags |= VK_QUERY_RESULT_WAIT_BIT;
    }
    const VkResult result = impl.vk.vkGetQueryPoolResults(impl.device, found->second, 0U, 1U,
                                                          sizeof(ticks), &ticks, sizeof(ticks), flags);
    if (result == VK_NOT_READY)
        return RenderOperationResult::NotReady;
    if (result != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    RenderQueryResult value{};
    value.kind = kind->second;
    if (kind->second == RenderQueryKind::AnySamplesPassed) {
        // An imprecise occlusion query is zero iff no sample passed, which is the whole
        // AnySamplesPassed contract; GL reports the same boolean.
        value.value = ticks != 0U ? 1U : 0U;
    } else {
        value.value = static_cast<std::uint64_t>(
            static_cast<double>(ticks) * impl.timestampPeriodNs + 0.5);
    }
    output = value;
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::DestroyQuery(const QueryHandle query) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    const auto found = impl.userQueries.find(query.value);
    if (found == impl.userQueries.end())
        return RenderOperationResult::InvalidHandle;
    impl.vk.vkDestroyQueryPool(impl.device, found->second, nullptr);
    impl.userQueries.erase(found);
    impl.userQueryKinds.erase(query.value);
    impl.userQueryIssued.erase(query.value);
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::CreateSemaphore(const SemaphoreDesc &desc,
                                                                   SemaphoreHandle &output) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    if (GetCapabilities().timelineSemaphores != RenderFeatureSupport::Native)
        return RenderOperationResult::Unsupported;
    VkSemaphoreTypeCreateInfo typeInfo{};
    typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = desc.initialValue;
    VkSemaphoreCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    createInfo.pNext = &typeInfo;
    if (impl.nextUserSemaphore == 0U)
        return RenderOperationResult::SystemError;
    const SemaphoreHandle handle{impl.nextUserSemaphore++};
    auto [entry, inserted] = impl.userSemaphores.emplace(handle.value, VK_NULL_HANDLE);
    static_cast<void>(inserted);
    if (impl.vk.vkCreateSemaphore(impl.device, &createInfo, nullptr, &entry->second) != VK_SUCCESS) {
        impl.userSemaphores.erase(entry);
        return RenderOperationResult::SystemError;
    }
    output = handle;
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::GetSemaphoreCounter(const SemaphoreHandle semaphore,
                                                                       std::uint64_t &output) const {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    const auto found = m_impl->userSemaphores.find(semaphore.value);
    if (found == m_impl->userSemaphores.end())
        return RenderOperationResult::InvalidHandle;
    std::uint64_t value = 0U;
    if (m_impl->vk.vkGetSemaphoreCounterValue(m_impl->device, found->second, &value) != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    output = value;
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::SignalSemaphore(const SemaphoreHandle semaphore,
                                                                   const std::uint64_t value) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    if (GetCapabilities().timelineSemaphores != RenderFeatureSupport::Native)
        return RenderOperationResult::Unsupported;
    const auto found = impl.userSemaphores.find(semaphore.value);
    if (found == impl.userSemaphores.end())
        return RenderOperationResult::InvalidHandle;
    std::uint64_t current = 0U;
    if (impl.vk.vkGetSemaphoreCounterValue(impl.device, found->second, &current) != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    if (!IsSemaphoreSignalValueValid(current, value)) {
        // The driver would reject this as a validation error; refusing first keeps the contract
        // and the log identical on every backend.
        AE_ERROR("VulkanRenderDevice: SignalSemaphore ignored a non-increasing value");
        return RenderOperationResult::InvalidArgument;
    }
    VkSemaphoreSignalInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    info.semaphore = found->second;
    info.value = value;
    if (impl.vk.vkSignalSemaphore(impl.device, &info) != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::WaitSemaphore(const SemaphoreHandle semaphore,
                                                                 const std::uint64_t value,
                                                                 const std::uint64_t timeoutNs) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    const auto found = m_impl->userSemaphores.find(semaphore.value);
    if (found == m_impl->userSemaphores.end())
        return RenderOperationResult::InvalidHandle;
    VkSemaphoreWaitInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    info.semaphoreCount = 1U;
    info.pSemaphores = &found->second;
    info.pValues = &value;
    const VkResult waited = m_impl->vk.vkWaitSemaphores(m_impl->device, &info, timeoutNs);
    if (waited == VK_SUCCESS)
        return RenderOperationResult::Success;
    if (waited == VK_TIMEOUT)
        return RenderOperationResult::TimedOut;
    return RenderOperationResult::SystemError;
}

RenderOperationResult VulkanRenderDevice::DestroySemaphore(const SemaphoreHandle semaphore) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    const auto found = impl.userSemaphores.find(semaphore.value);
    if (found == impl.userSemaphores.end())
        return RenderOperationResult::InvalidHandle;
    impl.vk.vkDestroySemaphore(impl.device, found->second, nullptr);
    impl.userSemaphores.erase(found);
    return RenderOperationResult::Success;
}

RenderOperationResult VulkanRenderDevice::CopyBuffer(const BufferCopyDesc &copy) {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    auto &impl = *m_impl;
    {
        const std::lock_guard lock(impl.submissionMutex);
        if (!impl.frameSubmissions.empty())
            return RenderOperationResult::InvalidState;
    }
    const auto source = impl.buffers.find(copy.source.value),
               target = impl.buffers.find(copy.destination.value);
    if (source == impl.buffers.end() || target == impl.buffers.end())
        return RenderOperationResult::InvalidHandle;
    if (!IsBufferCopyRangeValid(copy, source->second.sizeBytes, target->second.sizeBytes) ||
        copy.sourceOffset % 4U != 0U || copy.destinationOffset % 4U != 0U || copy.sizeBytes % 4U != 0U)
        return RenderOperationResult::InvalidArgument;
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = impl.commandPool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1U;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (impl.vk.vkAllocateCommandBuffers(impl.device, &allocate, &commands) != VK_SUCCESS)
        return RenderOperationResult::SystemError;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    bool ok = impl.vk.vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS;
    if (ok) {
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, nullptr, 0U,
                                     nullptr);
        const VkBufferCopy region{copy.sourceOffset, copy.destinationOffset, copy.sizeBytes};
        impl.vk.vkCmdCopyBuffer(commands, source->second.buffer, target->second.buffer, 1U, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask =
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U,
                                     &barrier, 0U, nullptr, 0U, nullptr);
        ok = impl.vk.vkEndCommandBuffer(commands) == VK_SUCCESS;
    }
    if (ok) {
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1U;
        submit.pCommandBuffers = &commands;
        ok = impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &submit, VK_NULL_HANDLE) == VK_SUCCESS;
        if (ok)
            ok = impl.vk.vkQueueWaitIdle(impl.presentQueue) == VK_SUCCESS;
    }
    impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &commands);
    return ok ? RenderOperationResult::Success : RenderOperationResult::SystemError;
}
RenderOperationResult VulkanRenderDevice::BlitTexture(const TextureBlitDesc &blit) {
    if (!IsUsable()) {
        return RenderOperationResult::DeviceUnavailable;
    }
    auto &impl = *m_impl;
    {
        const std::lock_guard lock(impl.submissionMutex);
        if (!impl.frameSubmissions.empty()) {
            return RenderOperationResult::InvalidState;
        }
    }
    if (impl.framePassState.passOpen) {
        return RenderOperationResult::InvalidState; // mid-pass layouts cannot be trusted
    }
    const auto source = impl.textures.find(blit.source.value);
    const auto destination = impl.textures.find(blit.destination.value);
    if (source == impl.textures.end() || destination == impl.textures.end()) {
        return RenderOperationResult::InvalidHandle;
    }
    if (!IsTextureBlitValid(blit, source->second.desc, destination->second.desc)) {
        return RenderOperationResult::InvalidArgument;
    }
    if (source->second.vkFormat != destination->second.vkFormat) {
        // Same RHI descriptor, different image format: the swapchain-format aliasing policy can
        // pair a B8G8R8A8-family image with an R8G8B8A8 one, and vkCmdBlitImage would need
        // format-compatible classes. Refuse instead of issuing a validation error.
        AE_WARNING("VulkanRenderDevice::BlitTexture: source and destination images were "
                    "allocated with different Vulkan formats");
        return RenderOperationResult::Unsupported;
    }
    const bool linearFilter = blit.filter == BlitFilter::Linear;
    VkImageUsageFlags sourceFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    if (linearFilter) {
        sourceFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    }
    if (!SupportsBlit(impl.vk, impl.physicalDevice, source->second.vkFormat, sourceFeatures)) {
        AE_WARNING("VulkanRenderDevice::BlitTexture: source format cannot be sampled by a "
                    "{}blit on this device",
                    linearFilter ? "linear-filtered " : "nearest-filtered ");
        return RenderOperationResult::Unsupported;
    }
    if (!SupportsBlit(impl.vk, impl.physicalDevice, destination->second.vkFormat,
                         VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        AE_WARNING("VulkanRenderDevice::BlitTexture: destination format cannot be a blit target");
        return RenderOperationResult::Unsupported;
    }
    const VkCommandBuffer commands = BeginTransientCommands(impl);
    if (commands == VK_NULL_HANDLE) {
        return RenderOperationResult::SystemError;
    }
    const VkAccessFlags priorAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    const TextureRegion &sourceRegion = blit.sourceRegion;
    const TextureRegion &destinationRegion = blit.destinationRegion;
    const VkImageSubresourceLayers sourceLayers =
        {VK_IMAGE_ASPECT_COLOR_BIT, sourceRegion.mip, sourceRegion.layer, 1U};
    const VkImageSubresourceLayers destinationLayers =
        {VK_IMAGE_ASPECT_COLOR_BIT, destinationRegion.mip, destinationRegion.layer, 1U};
    const VkImageMemoryBarrier toTransfer[2] = {
        MakeTransferBarrier(source->second.image, source->second.currentLayout,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, priorAccess, VK_ACCESS_TRANSFER_READ_BIT,
                               MakeColorSubresourceRange(sourceLayers, 1U)),
        MakeTransferBarrier(destination->second.image, destination->second.currentLayout,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, priorAccess, VK_ACCESS_TRANSFER_WRITE_BIT,
                               MakeColorSubresourceRange(destinationLayers, 1U))};
    impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0U, 0U, nullptr, 0U, nullptr, 2U, toTransfer);

    VkImageBlit region{};
    region.srcSubresource = sourceLayers;
    region.srcOffsets[0] = {static_cast<std::int32_t>(sourceRegion.x),
                            static_cast<std::int32_t>(sourceRegion.y), 0};
    region.srcOffsets[1] = {static_cast<std::int32_t>(sourceRegion.x + sourceRegion.width),
                            static_cast<std::int32_t>(sourceRegion.y + sourceRegion.height), 1};
    region.dstSubresource = destinationLayers;
    region.dstOffsets[0] = {static_cast<std::int32_t>(destinationRegion.x),
                            static_cast<std::int32_t>(destinationRegion.y), 0};
    region.dstOffsets[1] = {static_cast<std::int32_t>(destinationRegion.x + destinationRegion.width),
                            static_cast<std::int32_t>(destinationRegion.y + destinationRegion.height), 1};
    impl.vk.vkCmdBlitImage(commands, source->second.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           destination->second.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &region,
                           linearFilter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);

    // Both textures return to the layout the rest of the backend assumes between passes; the
    // destination's contents are what later sampling sees.
    const VkImageMemoryBarrier toSample[2] = {
        MakeTransferBarrier(source->second.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                               VK_ACCESS_MEMORY_READ_BIT, MakeColorSubresourceRange(sourceLayers, 1U)),
        MakeTransferBarrier(destination->second.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_MEMORY_READ_BIT, MakeColorSubresourceRange(destinationLayers, 1U))};
    impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0U, 0U, nullptr, 0U, nullptr, 2U, toSample);

    const auto result = SubmitTransientCommands(impl, commands);
    if (result == RenderOperationResult::Success) {
        source->second.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        destination->second.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    return result;
}

RenderOperationResult VulkanRenderDevice::GenerateMipmaps(const TextureHandle texture) {
    if (!IsUsable()) {
        return RenderOperationResult::DeviceUnavailable;
    }
    auto &impl = *m_impl;
    {
        const std::lock_guard lock(impl.submissionMutex);
        if (!impl.frameSubmissions.empty()) {
            return RenderOperationResult::InvalidState;
        }
    }
    if (impl.framePassState.passOpen) {
        return RenderOperationResult::InvalidState;
    }
    const auto found = impl.textures.find(texture.value);
    if (found == impl.textures.end()) {
        return RenderOperationResult::InvalidHandle;
    }
    const TextureDesc &desc = found->second.desc;
    // GL parity: level zero plus at least one lower level, the formats the blit path accepts and
    // a usage set that permits transfers in both directions (the shared rule). Anything else is
    // a caller error, not a capability limit. Volumes run the same chain with depth halving.
    if (!CanGenerateMipmaps(desc)) {
        return RenderOperationResult::InvalidArgument;
    }
    constexpr VkImageUsageFlags kChainFeatures =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!SupportsBlit(impl.vk, impl.physicalDevice, found->second.vkFormat, kChainFeatures)) {
        AE_WARNING("VulkanRenderDevice::GenerateMipmaps: this format cannot be downsampled by "
                    "a linear blit chain on this device");
        return RenderOperationResult::Unsupported;
    }
    const VkCommandBuffer commands = BeginTransientCommands(impl);
    if (commands == VK_NULL_HANDLE) {
        return RenderOperationResult::SystemError;
    }
    const VkAccessFlags priorAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    const auto levelBarrier = [&](const std::uint32_t mip, const VkImageLayout oldLayout,
                                  const VkImageLayout newLayout, const VkAccessFlags sourceAccess,
                                  const VkAccessFlags destinationAccess) {
        return MakeTransferBarrier(found->second.image, oldLayout, newLayout, sourceAccess,
                                      destinationAccess,
                                      {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1U, 0U, desc.arrayLayers});
    };
    std::uint32_t sourceWidth = desc.width;
    std::uint32_t sourceHeight = desc.height;
    std::uint32_t sourceDepth = desc.type == TextureType::Texture3D ? desc.depth : 1U;
    bool sourceIsLevelZero = true;
    for (std::uint32_t mip = 1U; mip < desc.mipLevels; ++mip) {
        const std::uint32_t destinationWidth = sourceWidth > 1U ? sourceWidth / 2U : 1U;
        const std::uint32_t destinationHeight = sourceHeight > 1U ? sourceHeight / 2U : 1U;
        const std::uint32_t destinationDepth = sourceDepth > 1U ? sourceDepth / 2U : 1U;
        const VkImageMemoryBarrier toSources[2] = {
            levelBarrier(mip - 1U,
                         sourceIsLevelZero ? found->second.currentLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         sourceIsLevelZero ? priorAccess
                                           : static_cast<VkAccessFlags>(VK_ACCESS_TRANSFER_WRITE_BIT),
                         VK_ACCESS_TRANSFER_READ_BIT),
            levelBarrier(mip, found->second.currentLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, priorAccess,
                         VK_ACCESS_TRANSFER_WRITE_BIT)};
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 2U,
                                     toSources);
        for (std::uint32_t layer = 0U; layer < desc.arrayLayers; ++layer) {
            VkImageBlit region{};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1U, layer, 1U};
            region.srcOffsets[0] = {0, 0, 0};
            region.srcOffsets[1] = {static_cast<std::int32_t>(sourceWidth),
                                    static_cast<std::int32_t>(sourceHeight),
                                    static_cast<std::int32_t>(sourceDepth)};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1U};
            region.dstOffsets[0] = {0, 0, 0};
            region.dstOffsets[1] = {static_cast<std::int32_t>(destinationWidth),
                                    static_cast<std::int32_t>(destinationHeight),
                                    static_cast<std::int32_t>(destinationDepth)};
            impl.vk.vkCmdBlitImage(commands, found->second.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   found->second.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &region,
                                   VK_FILTER_LINEAR);
        }
        const bool lastLevel = mip + 1U == desc.mipLevels;
        const VkImageMemoryBarrier settle =
            levelBarrier(mip, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         lastLevel ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                   : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_ACCESS_TRANSFER_WRITE_BIT,
                         lastLevel ? VK_ACCESS_MEMORY_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT);
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     lastLevel ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                                               : VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0U, 0U, nullptr, 0U, nullptr, 1U, &settle);
        sourceWidth = destinationWidth;
        sourceHeight = destinationHeight;
        sourceDepth = destinationDepth;
        sourceIsLevelZero = false;
    }
    // Level zero was the chain's first source and must return to the sampling layout too.
    const VkImageMemoryBarrier levelZeroSettle =
        levelBarrier(0U, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT);
    impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0U, 0U, nullptr, 0U, nullptr, 1U, &levelZeroSettle);
    const auto result = SubmitTransientCommands(impl, commands);
    if (result == RenderOperationResult::Success) {
        found->second.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    return result;
}

bool VulkanRenderDevice::ReadbackTextureRGBA8(const TextureHandle texture,
                                                    const std::uint32_t mipLevel,
                                                    const std::uint32_t layer,
                                                    const std::span<std::byte> outRGBA8) {
    if (!IsUsable()) {
        return false;
    }
    auto &impl = *m_impl;
    const auto found = impl.textures.find(texture.value);
    if (found == impl.textures.end()) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: unknown or destroyed texture");
        return false;
    }
    const TextureDesc &desc = found->second.desc;
    if (mipLevel >= desc.mipLevels || layer >= desc.arrayLayers) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: mip/layer is outside the texture");
        return false;
    }
    if (desc.type == TextureType::Texture3D) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: volume textures are not readable "
                    "through this 2D helper");
        return false;
    }
    if (!HasTextureUsage(GetEffectiveTextureUsage(desc), TextureUsage::TransferSrc)) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: the texture was created without "
                    "TextureUsage::TransferSrc");
        return false;
    }
    const std::uint32_t mipWidth = std::max(1U, desc.width >> mipLevel);
    const std::uint32_t mipHeight = std::max(1U, desc.height >> mipLevel);
    const std::size_t requiredBytes = static_cast<std::size_t>(mipWidth) * mipHeight * 4U;
    if (outRGBA8.size() != requiredBytes) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: output span must hold {} bytes",
                    requiredBytes);
        return false;
    }
    if ((found->second.vkFormat != VK_FORMAT_R8G8B8A8_UNORM &&
         found->second.vkFormat != VK_FORMAT_R8G8B8A8_SRGB &&
         !IsBgraOrderFormat(found->second.vkFormat))) {
        AE_WARNING("VulkanRenderDevice::ReadbackTextureRGBA8: only byte-per-channel color "
                    "textures are readable");
        return false;
    }
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = requiredBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    if (impl.vk.vkCreateBuffer(impl.device, &bufferInfo, nullptr, &staging) != VK_SUCCESS ||
        staging == VK_NULL_HANDLE) {
        return false;
    }
    VkMemoryRequirements requirements{};
    impl.vk.vkGetBufferMemoryRequirements(impl.device, staging, &requirements);
    const std::uint32_t memoryType = impl.FindMemoryType(
        requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = memoryType;
    if (memoryType == UINT32_MAX ||
        impl.vk.vkAllocateMemory(impl.device, &allocate, nullptr, &stagingMemory) != VK_SUCCESS ||
        impl.vk.vkBindBufferMemory(impl.device, staging, stagingMemory, 0U) != VK_SUCCESS) {
        impl.vk.vkDestroyBuffer(impl.device, staging, nullptr);
        if (stagingMemory != VK_NULL_HANDLE) {
            impl.vk.vkFreeMemory(impl.device, stagingMemory, nullptr);
        }
        return false;
    }
    bool ok = true;
    const VkCommandBuffer commands = BeginTransientCommands(impl);
    if (commands == VK_NULL_HANDLE) {
        ok = false;
    }
    if (ok) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, mipLevel, 1U, layer, 1U};
        const VkImageMemoryBarrier toTransfer = MakeTransferBarrier(
            found->second.image, found->second.currentLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, range);
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U,
                                     &toTransfer);
        VkBufferImageCopy copy{};
        copy.bufferOffset = 0U;
        copy.bufferRowLength = 0U;   // tightly packed
        copy.bufferImageHeight = 0U;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mipLevel, layer, 1U};
        copy.imageOffset = {0, 0, 0};
        copy.imageExtent = {mipWidth, mipHeight, 1U};
        impl.vk.vkCmdCopyImageToBuffer(commands, found->second.image,
                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1U, &copy);
        const VkImageMemoryBarrier backToSample = MakeTransferBarrier(
            found->second.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_MEMORY_READ_BIT, range);
        impl.vk.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U,
                                     &backToSample);
        ok = SubmitTransientCommands(impl, commands) == RenderOperationResult::Success;
        if (ok) {
            found->second.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
    }
    if (ok) {
        void *mapped = nullptr;
        ok = impl.vk.vkMapMemory(impl.device, stagingMemory, 0U, requiredBytes, 0U, &mapped) == VK_SUCCESS &&
             mapped != nullptr;
        if (ok) {
            const auto *sourceBytes = static_cast<const std::byte *>(mapped);
            if (IsBgraOrderFormat(found->second.vkFormat)) {
                for (std::size_t texel = 0U; texel < requiredBytes / 4U; ++texel) {
                    outRGBA8[texel * 4U + 0U] = sourceBytes[texel * 4U + 2U];
                    outRGBA8[texel * 4U + 1U] = sourceBytes[texel * 4U + 1U];
                    outRGBA8[texel * 4U + 2U] = sourceBytes[texel * 4U + 0U];
                    outRGBA8[texel * 4U + 3U] = sourceBytes[texel * 4U + 3U];
                }
            } else {
                std::memcpy(outRGBA8.data(), sourceBytes, requiredBytes);
            }
            impl.vk.vkUnmapMemory(impl.device, stagingMemory);
        }
    }
    impl.vk.vkDestroyBuffer(impl.device, staging, nullptr);
    impl.vk.vkFreeMemory(impl.device, stagingMemory, nullptr);
    return ok;
}

RenderOperationResult VulkanRenderDevice::GetSurfaceInfo(RenderSurfaceInfo &output) const {
    if (!IsUsable())
        return RenderOperationResult::DeviceUnavailable;
    RenderSurfaceInfo info;
    info.headless = m_impl->headless;
    if (info.headless) {
        info.width = Impl::kHeadlessFramebufferWidth;
        info.height = Impl::kHeadlessFramebufferHeight;
    } else
        m_impl->bridge->GetVulkanFramebufferSize(info.width, info.height);
    info.drawable = info.width != 0U && info.height != 0U;
    info.imageCount = static_cast<std::uint32_t>(m_impl->swapchainImages.size());
    output = info;
    return RenderOperationResult::Success;
}
} // namespace AE::Render
