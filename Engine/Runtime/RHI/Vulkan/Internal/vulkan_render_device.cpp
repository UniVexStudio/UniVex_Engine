// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "vulkan_render_device_impl.h"

namespace AE::Render {

bool VulkanRenderDevice::Impl::BeginSwapchainPassDynamic() {
    FramePassState& state = framePassState;
    const VkCommandBuffer activeCommandBuffer = frameSlots[currentFrameSlot].commandBuffer;
    SwapchainDepthTarget& depth = swapchainDepths[state.swapchainImageIndex];
    const bool colorPreserved = state.swapchainImageIndex < swapchainImagePresented.size() &&
                                swapchainImagePresented[state.swapchainImageIndex] != 0U;
    const bool loadColor = state.swapchainColorLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD && colorPreserved;
    const bool loadDepth = state.swapchainDepthLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD && depth.holdsFrame;
    const VkAttachmentLoadOp firstColorLoadOp =
        state.swapchainColorLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD
            ? (loadColor ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR)
            : state.swapchainColorLoadOp;
    const VkAttachmentLoadOp firstDepthLoadOp =
        state.swapchainDepthLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD
            ? (loadDepth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR)
            : state.swapchainDepthLoadOp;
    if (!state.barrierDoneForSwapchain) {
        VkImageMemoryBarrier entryBarriers[2]{};
        for (VkImageMemoryBarrier& barrier : entryBarriers) {
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        }
        entryBarriers[0].srcAccessMask =
            loadColor ? static_cast<VkAccessFlags>(VK_ACCESS_MEMORY_READ_BIT) : 0U;
        entryBarriers[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        entryBarriers[0].oldLayout = loadColor ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED;
        entryBarriers[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        entryBarriers[0].image = swapchainImages[state.swapchainImageIndex];
        entryBarriers[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
        entryBarriers[1].srcAccessMask =
            loadDepth ? static_cast<VkAccessFlags>(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) : 0U;
        entryBarriers[1].dstAccessMask =
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        entryBarriers[1].oldLayout = loadDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        entryBarriers[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        entryBarriers[1].image = depth.image;
        entryBarriers[1].subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0U, 1U, 0U, 1U};
        const VkPipelineStageFlags entrySourceStage =
            (loadColor || loadDepth)
                ? static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                : static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
        vk.vkCmdPipelineBarrier(activeCommandBuffer, entrySourceStage,
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                                0U, 0U, nullptr, 0U, nullptr, 2U, entryBarriers);
        state.barrierDoneForSwapchain = true;
    }
    const bool resume = state.swapchainPassBegunThisFrame;
    VkRenderingAttachmentInfo colorAttachmentInfo{};
    colorAttachmentInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAttachmentInfo.imageView = swapchainImageViews[state.swapchainImageIndex];
    colorAttachmentInfo.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachmentInfo.loadOp = resume ? VK_ATTACHMENT_LOAD_OP_LOAD : firstColorLoadOp;
    colorAttachmentInfo.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachmentInfo.clearValue = state.clearValues[0];
    VkRenderingAttachmentInfo depthAttachmentInfo{};
    depthAttachmentInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAttachmentInfo.imageView = depth.view;
    depthAttachmentInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depthAttachmentInfo.loadOp = resume ? VK_ATTACHMENT_LOAD_OP_LOAD : firstDepthLoadOp;
    depthAttachmentInfo.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAttachmentInfo.clearValue = state.clearValues[1];
    VkRenderingInfo renderingInfo{};
    renderingInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    renderingInfo.renderArea = {{0, 0}, swapchainExtent};
    renderingInfo.layerCount = 1U;
    renderingInfo.colorAttachmentCount = 1U;
    renderingInfo.pColorAttachments = &colorAttachmentInfo;
    renderingInfo.pDepthAttachment = &depthAttachmentInfo;
    vk.vkCmdBeginRendering(activeCommandBuffer, &renderingInfo);

    // Same full-extent dynamic state the classic path applies right after begin.
    VkViewport viewport{};
    viewport.x = 0.0F;
    viewport.y = 0.0F;
    viewport.width = static_cast<float>(swapchainExtent.width);
    viewport.height = static_cast<float>(swapchainExtent.height);
    viewport.minDepth = 0.0F;
    viewport.maxDepth = 1.0F;
    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = swapchainExtent;
    vk.vkCmdSetViewport(commandBuffer, 0U, 1U, &viewport);
    vk.vkCmdSetScissor(commandBuffer, 0U, 1U, &scissor);

    state.swapchainPassBegunThisFrame = true;
    state.passOpen = true;
    state.openPassIsSwapchain = true;
    state.openRenderingKey = {};
    state.openRenderingKey.colorAttachmentCount = 1U;
    state.openRenderingKey.colorFormats[0] = swapchainFormat;
    state.openRenderingKey.depthFormat = depthFormat;
    state.openRenderingKey.stencilFormat = VK_FORMAT_UNDEFINED;
    boundGraphicsVkPipeline = VK_NULL_HANDLE;
    return true;
}

VulkanRenderDevice::Impl::DepthScratch*
VulkanRenderDevice::Impl::GetDepthScratch(const std::uint32_t width, const std::uint32_t height) {
    const std::uint64_t key =
        (static_cast<std::uint64_t>(width) << 32U) | static_cast<std::uint64_t>(height);
    const auto found = offscreenDepthScratch.find(key);
    if (found != offscreenDepthScratch.end()) {
        return &found->second;
    }
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = depthFormat;
    imageInfo.extent = {width, height, 1U};
    imageInfo.mipLevels = 1U;
    imageInfo.arrayLayers = 1U;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; // every use re-enters via barriers
    VkImage image = VK_NULL_HANDLE;
    if (vk.vkCreateImage(device, &imageInfo, nullptr, &image) != VK_SUCCESS || image == VK_NULL_HANDLE) {
        AE_WARNING("VulkanRenderDevice: vkCreateImage failed for an offscreen scratch depth target");
        return nullptr;
    }
    VkMemoryRequirements requirements{};
    vk.vkGetImageMemoryRequirements(device, image, &requirements);
    const std::uint32_t memoryType = FindMemoryType(requirements.memoryTypeBits,
                                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memoryType == UINT32_MAX) {
        vk.vkDestroyImage(device, image, nullptr);
        AE_WARNING("VulkanRenderDevice: no DEVICE_LOCAL memory type for scratch depth");
        return nullptr;
    }
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = memoryType;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (vk.vkAllocateMemory(device, &allocateInfo, nullptr, &memory) != VK_SUCCESS ||
        vk.vkBindImageMemory(device, image, memory, 0U) != VK_SUCCESS) {
        if (memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, memory, nullptr);
        }
        vk.vkDestroyImage(device, image, nullptr);
        AE_WARNING("VulkanRenderDevice: scratch depth memory allocation/bind failed");
        return nullptr;
    }
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = depthFormat;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0U, 1U, 0U, 1U};
    VkImageView view = VK_NULL_HANDLE;
    if (vk.vkCreateImageView(device, &viewInfo, nullptr, &view) != VK_SUCCESS || view == VK_NULL_HANDLE) {
        vk.vkFreeMemory(device, memory, nullptr);
        vk.vkDestroyImage(device, image, nullptr);
        AE_WARNING("VulkanRenderDevice: vkCreateImageView failed for scratch depth");
        return nullptr;
    }
    DepthScratch scratch{image, memory, view};
    const auto [inserted, ok] = offscreenDepthScratch.emplace(key, scratch);
    (void)ok;
    return &inserted->second;
}

VkImageView VulkanRenderDevice::Impl::GetOrCreateLayerAttachmentView(
    TextureRecord& record, const std::uint32_t layer) {
    if (layer == 0U || record.desc.arrayLayers <= 1U) {
        return record.attachmentView;
    }
    const auto cached = record.layerAttachmentViews.find(layer);
    if (cached != record.layerAttachmentViews.end()) {
        return cached->second;
    }
    VkImageViewCreateInfo layerViewInfo{};
    layerViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    layerViewInfo.image = record.image;
    layerViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    layerViewInfo.format = record.attachmentFormat; // matching attachmentView (pipeline contract)
    layerViewInfo.subresourceRange = {
        IsDepthFormat(record.desc.format)
            ? DepthAspect(record.desc.format)
            : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
        0U, 1U, layer, 1U};
    VkImageView layerView = VK_NULL_HANDLE;
    if (vk.vkCreateImageView(device, &layerViewInfo, nullptr, &layerView) != VK_SUCCESS ||
        layerView == VK_NULL_HANDLE) {
        WarnOnce(VulkanRenderDevice::Impl::kWarnedOffscreenUnsupported,
                    "BeginRenderPass: a layer attachment view failed to create; "
                    "the submission's draws are skipped");
        return VK_NULL_HANDLE;
    }
    record.layerAttachmentViews.emplace(layer, layerView);
    return layerView;
}

bool VulkanRenderDevice::Impl::IsRecordAnOpenExtraColor(
    const TextureRecord* record) const {
    for (std::uint32_t i = 0U; i < framePassState.openExtraColorCount; ++i) {
        if (framePassState.openExtraColorRecords[i] == record) {
            return true;
        }
    }
    return false;
}

bool VulkanRenderDevice::Impl::BeginOffscreenPassDynamic(
    TextureRecord* color, TextureRecord* depth, const VkExtent2D extent,
    const std::array<float, 4>& clearColor, const float clearDepth,
    const std::uint32_t clearStencil,
    const LoadOp colorLoadOp, const LoadOp depthLoadOp,
    const std::uint32_t colorLayer, const std::uint32_t depthLayer,
    const StoreOp colorStoreOp, const StoreOp depthStoreOp,
    const ExtraColorAttachmentArray& extras, const std::uint32_t extraCount) {
    FramePassState& state = framePassState;
    DepthScratch* scratch = nullptr;
    if (depth == nullptr) {
        if (color == nullptr) {
            return false;
        }
        scratch = GetDepthScratch(extent.width, extent.height);
        if (scratch == nullptr) {
            return false;
        }
    }

    // Entry transitions: color images (if any) leave their invariant SHADER_READ_ONLY (previous
    // sampled reads ordered by the fragment-shader source scope), depth enters attachment.
    // WP5 5b/5e: depth-only passes have color == nullptr and submit only the depth barrier.
    VkImageMemoryBarrier entryBarriers[1U + kExtraColorAttachmentCount + 1U]{};
    for (VkImageMemoryBarrier& barrier : entryBarriers) {
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    }
    std::uint32_t barrierCount = 0U;
    if (color != nullptr) {
        VkImageMemoryBarrier& colorBarrier = entryBarriers[barrierCount++];
        colorBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        colorBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        colorBarrier.oldLayout = color->currentLayout; // SHADER_READ_ONLY by M2c invariant
        colorBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorBarrier.image = color->image;
        // Tier 2.3: only the rendered layer enters the attachment layout (untouched layers keep
        // the record's tracked rest layout, so the next pass's oldLayout stays truthful).
        colorBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, colorLayer, 1U};
        // Tier 2.4: extras enter the attachment layout exactly like location 0 (per-layer ranges).
        for (std::uint32_t i = 0U; i < extraCount; ++i) {
            VkImageMemoryBarrier& extraBarrier = entryBarriers[barrierCount++];
            extraBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            extraBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            extraBarrier.oldLayout = extras[i].record->currentLayout;
            extraBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            extraBarrier.image = extras[i].record->image;
            extraBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, extras[i].layer, 1U};
        }
    }
    VkImageMemoryBarrier& depthBarrier = entryBarriers[barrierCount++];
    depthBarrier.srcAccessMask = 0U;
    depthBarrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (depth != nullptr) {
        depthBarrier.oldLayout = depth->currentLayout; // SHADER_READ_ONLY by M2e invariant
    } else {
        depthBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // scratch: content never kept
    }
    depthBarrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depthBarrier.image = depth != nullptr ? depth->image : scratch->image;
    depthBarrier.subresourceRange = {
        depth != nullptr ? DepthAspect(depth->desc.format)
                         : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT),
        0U, 1U, depth != nullptr ? depthLayer : 0U, 1U};
    const VkPipelineStageFlags dstStageMask =
        (color != nullptr ? static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
                          : VkPipelineStageFlags{0U}) |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    vk.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            dstStageMask, 0U, 0U, nullptr, 0U, nullptr, barrierCount,
                            entryBarriers);

    // M2e: real load ops. The entry barriers above are layout transitions only and already
    // preserve content (oldLayout = the record's tracked layout — never UNDEFINED-discard for
    // caller textures), so LOAD preserves prior contents exactly like GL re-bound FBOs do,
    // CLEAR runs the one clear the caller asked for, and DontCare is a free forward of the
    // driver's discard prerogative.
    framePassState.openColorLayer = colorLayer;
    framePassState.openDepthLayer = depthLayer;
    std::array<VkRenderingAttachmentInfo, 1U + kExtraColorAttachmentCount> allColorInfos{};
    std::uint32_t colorAttachmentCount = 0U;
    if (color != nullptr) {
        VkRenderingAttachmentInfo colorAttachmentInfo{};
        colorAttachmentInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        colorAttachmentInfo.imageView = GetOrCreateLayerAttachmentView(*color, colorLayer);
        if (colorAttachmentInfo.imageView == VK_NULL_HANDLE) {
            return false;
        }
        colorAttachmentInfo.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAttachmentInfo.loadOp = ToVkLoadOp(colorLoadOp);
        colorAttachmentInfo.storeOp = ToVkStoreOp(colorStoreOp);
        colorAttachmentInfo.clearValue.color.float32[0] = clearColor[0];
        colorAttachmentInfo.clearValue.color.float32[1] = clearColor[1];
        colorAttachmentInfo.clearValue.color.float32[2] = clearColor[2];
        colorAttachmentInfo.clearValue.color.float32[3] = clearColor[3];
        allColorInfos[0] = colorAttachmentInfo;
        for (std::uint32_t i = 0U; i < extraCount; ++i) {
            VkRenderingAttachmentInfo& extraInfo = allColorInfos[1U + i];
            extraInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            extraInfo.imageView =
                GetOrCreateLayerAttachmentView(*extras[i].record, extras[i].layer);
            if (extraInfo.imageView == VK_NULL_HANDLE) {
                return false;
            }
            extraInfo.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            extraInfo.loadOp = ToVkLoadOp(extras[i].loadOp);
            extraInfo.storeOp = ToVkStoreOp(extras[i].storeOp);
            extraInfo.clearValue.color.float32[0] = extras[i].clearColor[0];
            extraInfo.clearValue.color.float32[1] = extras[i].clearColor[1];
            extraInfo.clearValue.color.float32[2] = extras[i].clearColor[2];
            extraInfo.clearValue.color.float32[3] = extras[i].clearColor[3];
        }
        colorAttachmentCount = 1U + extraCount;
    }
    VkRenderingAttachmentInfo depthAttachmentInfo{};
    depthAttachmentInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAttachmentInfo.imageView =
        depth != nullptr ? GetOrCreateLayerAttachmentView(*depth, depthLayer) : scratch->view;
    if (depth != nullptr && depthAttachmentInfo.imageView == VK_NULL_HANDLE) {
        return false;
    }
    depthAttachmentInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depthAttachmentInfo.loadOp = ToVkLoadOp(depthLoadOp);
    depthAttachmentInfo.storeOp = ToVkStoreOp(depthStoreOp);
    depthAttachmentInfo.clearValue.depthStencil = {clearDepth, clearStencil & 0xFFU};
    VkRenderingInfo renderingInfo{};
    renderingInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    renderingInfo.renderArea = {{0, 0}, extent};
    renderingInfo.layerCount = 1U;
    renderingInfo.colorAttachmentCount = colorAttachmentCount;
    renderingInfo.pColorAttachments = colorAttachmentCount > 0U ? allColorInfos.data() : nullptr;
    renderingInfo.pDepthAttachment = &depthAttachmentInfo;
    VkRenderingAttachmentInfo stencilAttachmentInfo = depthAttachmentInfo;
    if (depth != nullptr && IsDepthStencilFormat(depth->desc.format)) {
        renderingInfo.pStencilAttachment = &stencilAttachmentInfo;
    }
    vk.vkCmdBeginRendering(commandBuffer, &renderingInfo);

    VkViewport viewport{};
    viewport.x = 0.0F;
    viewport.y = 0.0F;
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.minDepth = 0.0F;
    viewport.maxDepth = 1.0F;
    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = extent;
    vk.vkCmdSetViewport(commandBuffer, 0U, 1U, &viewport);
    vk.vkCmdSetScissor(commandBuffer, 0U, 1U, &scissor);

    state.passOpen = true;
    state.openPassIsSwapchain = false;
    state.openOffscreenColorImage = color != nullptr ? color->image : VK_NULL_HANDLE;
    state.openOffscreenColorRecord = color;
    state.openOffscreenDepthRecord = depth; // restored to SHADER_READ_ONLY at pass close
    state.openExtraColorCount = extraCount;
    for (std::uint32_t i = 0U; i < extraCount; ++i) {
        state.openExtraColorRecords[i] = extras[i].record;
        state.openExtraColorLayers[i] = extras[i].layer;
    }
    state.openRenderingKey = {};
    state.openRenderingKey.colorAttachmentCount = colorAttachmentCount;
    if (color != nullptr) {
        state.openRenderingKey.colorFormats[0] = color->attachmentFormat;
        for (std::uint32_t i = 0U; i < extraCount; ++i) {
            state.openRenderingKey.colorFormats[1U + i] = extras[i].record->attachmentFormat;
        }
    }
    state.openRenderingKey.depthFormat =
        depth != nullptr ? depth->attachmentFormat : depthFormat;
    state.openRenderingKey.stencilFormat =
        (depth != nullptr && IsDepthStencilFormat(depth->desc.format))
            ? depth->attachmentFormat
            : VK_FORMAT_UNDEFINED;
    boundGraphicsVkPipeline = VK_NULL_HANDLE;
    return true;
}

void VulkanRenderDevice::Impl::CloseCurrentPassDynamic() {
    FramePassState& state = framePassState;
    if (!state.passOpen) {
        return;
    }
    if (replayOpenQuery != 0U) {
        // A query may not span rendering instances (VUID vkCmdEndQuery-None-01923); end it
        // with the draws it has seen so far rather than record an invalid stream.
        WarnOnce(kWarnedQueryReplay,
                    "submit replay: a rendering instance closed while an occlusion bracket was open "
                    "(in-pass layout transition); the bracket ends early");
        vk.vkCmdEndQuery(commandBuffer, replayOpenQueryPool, 0U);
        userQueryIssued[replayOpenQuery] = true;
        replayOpenQuery = 0U;
        replayOpenQueryPool = VK_NULL_HANDLE;
    }
    vk.vkCmdEndRendering(commandBuffer);
    boundGraphicsVkPipeline = VK_NULL_HANDLE;
    if (!state.openPassIsSwapchain && state.openOffscreenColorImage != VK_NULL_HANDLE) {
        // Restore the color image's invariant sampling layout so later passes may bind it.
        // M5b: storage-pinned textures rest in GENERAL instead (their cached descriptors say
        // GENERAL; restoring SHADER_READ_ONLY would contradict the tracked layout).
        const VkImageLayout restLayout =
            (state.openOffscreenColorRecord != nullptr &&
             state.openOffscreenColorRecord->pinnedGeneral)
                ? VK_IMAGE_LAYOUT_GENERAL
                : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkImageMemoryBarrier backToSample{};
        backToSample.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        backToSample.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        backToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        backToSample.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        backToSample.newLayout = restLayout;
        backToSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        backToSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        backToSample.image = state.openOffscreenColorImage;
        backToSample.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, state.openColorLayer,
                                          1U};
        vk.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, nullptr, 0U,
                                nullptr, 1U, &backToSample);
        if (state.openOffscreenColorRecord != nullptr) {
            state.openOffscreenColorRecord->currentLayout = restLayout;
        }
    }
    // Tier 2.4: extras restore exactly like location 0 (per-layer ranges, GENERAL rest for
    // storage-pinned records). StoreOp DontCare still transitions back — the layout must be
    // defined for the next use; only the CONTENTS are discarded.
    for (std::uint32_t i = 0U; i < state.openExtraColorCount; ++i) {
        TextureRecord* extraRecord = state.openExtraColorRecords[i];
        if (extraRecord == nullptr) {
            continue;
        }
        VkImageMemoryBarrier extraToSample{};
        extraToSample.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        extraToSample.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        extraToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        extraToSample.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        extraToSample.newLayout = extraRecord->pinnedGeneral
                                      ? VK_IMAGE_LAYOUT_GENERAL
                                      : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        extraToSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        extraToSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        extraToSample.image = extraRecord->image;
        extraToSample.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U,
                                           state.openExtraColorLayers[i], 1U};
        vk.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, nullptr, 0U,
                                nullptr, 1U, &extraToSample);
        extraRecord->currentLayout = extraToSample.newLayout;
    }
    if (!state.openPassIsSwapchain && state.openOffscreenDepthRecord != nullptr) {
        // M2e symmetric restore: caller depth textures return to their sampleable rest
        // layout, so a later pass/shader can bind them. (Scratch depth is excluded: its
        // content is throwaway by design and it never leaves the device-internal layout
        // rotation.)
        VkImageMemoryBarrier depthToSample{};
        depthToSample.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        depthToSample.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        depthToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        depthToSample.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthToSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        depthToSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        depthToSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        depthToSample.image = state.openOffscreenDepthRecord->image;
        depthToSample.subresourceRange = {DepthAspect(state.openOffscreenDepthRecord->desc.format),
                                          0U, 1U, state.openDepthLayer, 1U};
        vk.vkCmdPipelineBarrier(commandBuffer,
                                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, nullptr, 0U,
                                nullptr, 1U, &depthToSample);
        state.openOffscreenDepthRecord->currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    state.passOpen = false;
    state.openOffscreenColorImage = VK_NULL_HANDLE;
    state.openOffscreenColorRecord = nullptr;
    state.openOffscreenDepthRecord = nullptr;
    state.openExtraColorRecords.fill(nullptr);
    state.openExtraColorCount = 0U;
}

void VulkanRenderDevice::Impl::DestroySwapchainResources() {
    // Caller guarantees the queue has been drained (vkQueueWaitIdle) before entry.
    for (const VkFramebuffer framebuffer : framebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk.vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    framebuffers.clear();
    // The render pass outlives individual recreations (it's format-dependent, not
    // extent-dependent) — destroyed only from the destructor, never here.
    for (const VkImageView imageView : swapchainImageViews) {
        if (imageView != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, imageView, nullptr);
        }
    }
    swapchainImageViews.clear();
    swapchainImages.clear(); // the swapchain owns the images themselves; nothing to destroy here
    swapchainImagePresented.clear();
    for (SwapchainDepthTarget& depth : swapchainDepths) {
        if (depth.view != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, depth.view, nullptr);
        }
        if (depth.image != VK_NULL_HANDLE) {
            vk.vkDestroyImage(device, depth.image, nullptr);
        }
        if (depth.memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, depth.memory, nullptr);
        }
    }
    swapchainDepths.clear();
    for (VkSemaphore semaphore : renderFinishedSemaphores) {
        if (semaphore != VK_NULL_HANDLE) {
            vk.vkDestroySemaphore(device, semaphore, nullptr);
        }
    }
    renderFinishedSemaphores.clear();
    if (swapchain != VK_NULL_HANDLE) {
        vk.vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }
    swapchainExtent = {0U, 0U};
}

bool VulkanRenderDevice::Impl::CreateSwapchainResources() {
    // Extent: the surface capabilities win over the window's raw framebuffer size whenever the
    // driver reports a fixed extent (non-minimized Wayland and ioctl'd DRM clients do); only
    // the "currentExtent must be chosen" sentinel uses the framebuffer size, clamped into the
    // capabilities range.
    VkSurfaceCapabilitiesKHR capabilities{};
    if (vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities) != VK_SUCCESS) {
        return LogBail("swapchain recreation: surface capabilities query failed");
    }
    VkExtent2D extent = capabilities.currentExtent;
    if (extent.width == 0xFFFFFFFFU) { // VK_WHOLE_SURFACE sentinel — pick from the window.
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        if (headless) {
            width = kHeadlessFramebufferWidth;
            height = kHeadlessFramebufferHeight;
        } else {
            bridge->GetVulkanFramebufferSize(width, height);
        }
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }
    if (extent.width == 0U || extent.height == 0U) {
        return LogBail("swapchain recreation: zero-sized extent (minimized window?); refusing to build");
    }

    std::uint32_t imageCount = capabilities.minImageCount + 1U; // one ahead of the driver minimum
    if (capabilities.maxImageCount > 0U && imageCount > capabilities.maxImageCount) {
        imageCount = capabilities.maxImageCount;
    }

    std::vector<VkPresentModeKHR> availablePresentModes;
    std::uint32_t presentModeCount = 0U;
    if (vk.vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount, nullptr) ==
            VK_SUCCESS &&
        presentModeCount > 0U && presentModeCount <= 256U) {
        availablePresentModes.resize(presentModeCount);
        if (vk.vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount,
                                                         availablePresentModes.data()) != VK_SUCCESS) {
            availablePresentModes.clear();
        } else {
            availablePresentModes.resize(presentModeCount);
        }
    }
    const auto supportsPresentMode = [&availablePresentModes](const VkPresentModeKHR mode) {
        return std::find(availablePresentModes.begin(), availablePresentModes.end(), mode) !=
               availablePresentModes.end();
    };
    const Platform::VSyncMode requestedVSync = bridge != nullptr
                                                       ? bridge->GetRequestedVSyncMode()
                                                       : Platform::VSyncMode::On;
    const Vulkan::PresentModeAvailability presentModeAvailability{
        supportsPresentMode(VK_PRESENT_MODE_IMMEDIATE_KHR),
        supportsPresentMode(VK_PRESENT_MODE_FIFO_RELAXED_KHR),
        supportsPresentMode(VK_PRESENT_MODE_MAILBOX_KHR)};
    const Vulkan::PresentModeResolution presentModeResolution =
        Vulkan::ResolveVulkanPresentMode(requestedVSync, presentModeAvailability);
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    switch (presentModeResolution.mode) {
    case Vulkan::PresentModePolicy::Immediate:
        presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        break;
    case Vulkan::PresentModePolicy::Fifo:
        presentMode = VK_PRESENT_MODE_FIFO_KHR;
        break;
    case Vulkan::PresentModePolicy::FifoRelaxed:
        presentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        break;
    case Vulkan::PresentModePolicy::Mailbox:
        presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        break;
    }
    switch (presentModeResolution.fallback) {
    case Vulkan::PresentModeFallback::None:
    case Vulkan::PresentModeFallback::OffUsesMailbox:
        break;
    case Vulkan::PresentModeFallback::OffUsesFifo:
        AE_WARNING("VulkanRenderDevice: immediate/mailbox present mode is unavailable; falling back to FIFO");
        break;
    case Vulkan::PresentModeFallback::AdaptiveUsesFifo:
        AE_WARNING("VulkanRenderDevice: adaptive present mode is unavailable; falling back to FIFO");
        break;
    case Vulkan::PresentModeFallback::MailboxUsesFifo:
        AE_WARNING("VulkanRenderDevice: mailbox present mode is unavailable; falling back to FIFO");
        break;
    case Vulkan::PresentModeFallback::InvalidUsesFifo:
        AE_WARNING("VulkanRenderDevice: invalid V-sync mode; falling back to FIFO");
        break;
    }
    if (!supportsPresentMode(presentMode)) {
        AE_WARNING("VulkanRenderDevice: FIFO present mode is unavailable; swapchain creation may fail");
        presentMode = VK_PRESENT_MODE_FIFO_KHR;
    }

    const bool transparencyRequested = bridge != nullptr && bridge->IsTransparentFramebufferRequested();
    const Vulkan::CompositeAlphaAvailability compositeAlphaAvailability{
        (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0U,
        (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0U,
        (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) != 0U,
        (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) != 0U};
    const Vulkan::CompositeAlphaResolution compositeAlphaResolution =
        Vulkan::ResolveVulkanCompositeAlpha(transparencyRequested, compositeAlphaAvailability);
    if (compositeAlphaResolution.fallback == Vulkan::CompositeAlphaFallback::TransparencyUnavailable) {
        AE_WARNING(
            "VulkanRenderDevice: surface has no transparent composite-alpha mode; using opaque if supported");
    }
    if (!compositeAlphaResolution.mode.has_value()) {
        return LogBail("surface advertises no supported composite-alpha mode");
    }

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    switch (*compositeAlphaResolution.mode) {
    case Vulkan::CompositeAlphaMode::Opaque:
        compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        break;
    case Vulkan::CompositeAlphaMode::PreMultiplied:
        compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        break;
    case Vulkan::CompositeAlphaMode::PostMultiplied:
        compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
        break;
    case Vulkan::CompositeAlphaMode::Inherit:
        compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        break;
    }

    VkSwapchainCreateInfoKHR swapchainInfo{};
    swapchainInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swapchainInfo.surface = surface;
    swapchainInfo.minImageCount = imageCount;
    swapchainInfo.imageFormat = swapchainFormat;
    swapchainInfo.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    swapchainInfo.imageExtent = extent;
    swapchainInfo.imageArrayLayers = 1U;
    swapchainInfo.imageUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0U
             ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT}
             : VkImageUsageFlags{0U});
    swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE; // one queue family total (M1)
    swapchainInfo.preTransform = capabilities.currentTransform;
    swapchainInfo.compositeAlpha = compositeAlpha;
    swapchainInfo.presentMode = presentMode;
    swapchainInfo.clipped = VK_TRUE;
    swapchainInfo.oldSwapchain = VK_NULL_HANDLE;

    VkSwapchainKHR newSwapchain = VK_NULL_HANDLE;
    if (vk.vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &newSwapchain) != VK_SUCCESS ||
        newSwapchain == VK_NULL_HANDLE) {
        return LogBail("vkCreateSwapchainKHR failed");
    }
    swapchain = newSwapchain;
    swapchainExtent = extent;

    std::uint32_t actualImageCount = 0;
    vk.vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, nullptr);
    swapchainImages.resize(actualImageCount);
    vk.vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, swapchainImages.data());
    swapchainImagePresented.assign(actualImageCount, 0U);

    swapchainImageViews.resize(actualImageCount, VK_NULL_HANDLE);
    for (std::uint32_t index = 0; index < actualImageCount; ++index) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = swapchainImages[index];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = swapchainFormat;
        viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0U;
        viewInfo.subresourceRange.levelCount = 1U;
        viewInfo.subresourceRange.baseArrayLayer = 0U;
        viewInfo.subresourceRange.layerCount = 1U;
        if (vk.vkCreateImageView(device, &viewInfo, nullptr, &swapchainImageViews[index]) != VK_SUCCESS) {
            return LogBail("vkCreateImageView for a swapchain image failed");
        }
    }

    // Per-swapchain-image depth target and render-finished semaphore so kFramesInFlight
    // submissions never share a depth attachment or present semaphore simultaneously.
    swapchainDepths.assign(actualImageCount, SwapchainDepthTarget{});
    renderFinishedSemaphores.assign(actualImageCount, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (std::uint32_t index = 0; index < actualImageCount; ++index) {
        SwapchainDepthTarget& depth = swapchainDepths[index];
        VkImageCreateInfo depthImageInfo{};
        depthImageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        depthImageInfo.imageType = VK_IMAGE_TYPE_2D;
        depthImageInfo.format = depthFormat;
        depthImageInfo.extent = {extent.width, extent.height, 1U};
        depthImageInfo.mipLevels = 1U;
        depthImageInfo.arrayLayers = 1U;
        depthImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        depthImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        depthImageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (vk.vkCreateImage(device, &depthImageInfo, nullptr, &depth.image) != VK_SUCCESS) {
            return LogBail("vkCreateImage for a swapchain depth target failed");
        }
        VkMemoryRequirements depthRequirements{};
        vk.vkGetImageMemoryRequirements(device, depth.image, &depthRequirements);
        const std::uint32_t depthMemoryType =
            FindMemoryType(depthRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (depthMemoryType == UINT32_MAX) {
            return LogBail("no device-local memory type for a swapchain depth target");
        }
        VkMemoryAllocateInfo depthAllocateInfo{};
        depthAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        depthAllocateInfo.allocationSize = depthRequirements.size;
        depthAllocateInfo.memoryTypeIndex = depthMemoryType;
        if (vk.vkAllocateMemory(device, &depthAllocateInfo, nullptr, &depth.memory) != VK_SUCCESS) {
            return LogBail("vkAllocateMemory for a swapchain depth target failed");
        }
        vk.vkBindImageMemory(device, depth.image, depth.memory, 0U);

        VkImageViewCreateInfo depthViewInfo{};
        depthViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        depthViewInfo.image = depth.image;
        depthViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        depthViewInfo.format = depthFormat;
        depthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        depthViewInfo.subresourceRange.baseMipLevel = 0U;
        depthViewInfo.subresourceRange.levelCount = 1U;
        depthViewInfo.subresourceRange.baseArrayLayer = 0U;
        depthViewInfo.subresourceRange.layerCount = 1U;
        if (vk.vkCreateImageView(device, &depthViewInfo, nullptr, &depth.view) != VK_SUCCESS) {
            return LogBail("vkCreateImageView for a swapchain depth target failed");
        }
        if (vk.vkCreateSemaphore(device, &semaphoreInfo, nullptr, &renderFinishedSemaphores[index]) !=
                VK_SUCCESS ||
            renderFinishedSemaphores[index] == VK_NULL_HANDLE) {
            return LogBail("vkCreateSemaphore for renderFinishedSemaphores failed");
        }
    }

    framebuffers.resize(actualImageCount, VK_NULL_HANDLE);
    for (std::uint32_t index = 0; index < actualImageCount; ++index) {
        const VkImageView framebufferAttachments[] = {swapchainImageViews[index],
                                                      swapchainDepths[index].view};
        VkFramebufferCreateInfo framebufferInfo{};
        framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebufferInfo.renderPass = renderPass;
        framebufferInfo.attachmentCount = 2U;
        framebufferInfo.pAttachments = framebufferAttachments;
        framebufferInfo.width = extent.width;
        framebufferInfo.height = extent.height;
        framebufferInfo.layers = 1U;
        if (vk.vkCreateFramebuffer(device, &framebufferInfo, nullptr, &framebuffers[index]) != VK_SUCCESS) {
            return LogBail("vkCreateFramebuffer for a swapchain image failed");
        }
    }
    return true;
}

bool VulkanRenderDevice::Impl::Initialize() {
    // --- bridge capability: accepted directly or RTTI-queried off the window manager --------
    // (skipped entirely in headless mode: there is no bridge by design — the device drives
    // VK_EXT_headless_surface itself)
    if (bridge == nullptr && !headless) {
        bridge = dynamic_cast<Window::IVulkanWindowSurface*>(windowManager);
        if (bridge == nullptr) {
            return LogBail("window manager offers no IVulkanWindowSurface capability "
                              "(headless or stub backend); Vulkan windowed rendering needs it");
        }
    }
    if (windowManager != nullptr && !windowManager->IsValid()) {
        return LogBail("window manager is not valid; Vulkan needs a real window first");
    }

    // --- global level ----------------------------------------------------------------------
    if (!vk.LoadGlobal()) {
        return LogBail("Vulkan global entry points failed to resolve");
    }

    // API version: prefer the loader-reported ceiling, but only the MAJOR.MINOR the M1 code
    // was written against — newer minors remain valid to request at 1.x (loader validates).
    std::uint32_t apiVersion = VK_API_VERSION_1_0;
    if (vk.vkEnumerateInstanceVersion != nullptr &&
        vk.vkEnumerateInstanceVersion(&apiVersion) != VK_SUCCESS) {
        apiVersion = VK_API_VERSION_1_0; // query present but failed: pin to the guaranteed floor
    }
    if (apiVersion > VK_API_VERSION_1_3) {
        apiVersion = VK_API_VERSION_1_3;
    }

    // --- instance --------------------------------------------------------------------------
    std::vector<const char*> instanceExtensions;
    if (headless) {
        instanceExtensions = {"VK_KHR_surface", "VK_EXT_headless_surface"};
    } else {
        instanceExtensions = bridge->GetRequiredVulkanInstanceExtensions();
    }
    if (instanceExtensions.empty()) {
        return LogBail("surface bridge reported no required Vulkan instance extensions — "
                          "Vulkan WSI support is unavailable on this platform");
    }

    Vulkan::ValidationLayerPlan validationPlan;
    if (validationLayersRequested) {
        const auto enumerateLayers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
            vk.ResolveVkProc(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
        const bool validationLayerAvailable = HasInstanceLayer(enumerateLayers, "VK_LAYER_KHRONOS_validation");
        bool debugUtilsAvailable = false;
        if (validationLayerAvailable) {
            const auto enumerateExtensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
                vk.ResolveVkProc(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
            debugUtilsAvailable = HasInstanceExtension(enumerateExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        validationPlan = Vulkan::ResolveValidationLayerPlan(
            true, validationLayerAvailable, debugUtilsAvailable);
        if (validationPlan.validationLayerUnavailable) {
            AE_WARNING("Vulkan validation was requested but VK_LAYER_KHRONOS_validation is not installed; "
                        "continuing without validation");
        } else if (validationPlan.debugUtilsUnavailable) {
            AE_WARNING("VK_LAYER_KHRONOS_validation is available but VK_EXT_debug_utils is not; "
                        "validation runs without engine-log callbacks");
        }
    }
    if (validationPlan.enableDebugUtils) {
        const bool alreadyEnabled = std::any_of(
            instanceExtensions.begin(), instanceExtensions.end(), [](const char* extensionName) {
                return extensionName != nullptr &&
                       std::strcmp(extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
            });
        if (!alreadyEnabled) {
            instanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
    }

    VkApplicationInfo applicationInfo{};
    applicationInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    applicationInfo.pApplicationName = "AfterlightEngine";
    applicationInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    applicationInfo.pEngineName = "AfterlightEngine";
    applicationInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    applicationInfo.apiVersion = apiVersion;

    VkDebugUtilsMessengerCreateInfoEXT validationMessengerInfo{};
    validationMessengerInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    validationMessengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    validationMessengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    validationMessengerInfo.pfnUserCallback = &VulkanValidationMessageCallback;

    const char* const validationLayerName = "VK_LAYER_KHRONOS_validation";
    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &applicationInfo;
    instanceInfo.enabledExtensionCount = static_cast<std::uint32_t>(instanceExtensions.size());
    instanceInfo.ppEnabledExtensionNames = instanceExtensions.data();
    if (validationPlan.enableKhronosValidation) {
        instanceInfo.enabledLayerCount = 1U;
        instanceInfo.ppEnabledLayerNames = &validationLayerName;
    }
    if (validationPlan.enableDebugUtils) {
        // The pNext messenger receives diagnostics emitted during vkCreateInstance itself.
        instanceInfo.pNext = &validationMessengerInfo;
    }
    if (vk.vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE) {
        return LogBail("vkCreateInstance failed (is an ICD/driver installed?)");
    }
    if (!vk.LoadInstance(instance)) {
        return LogBail("Vulkan instance-level entry points failed to resolve");
    }
    if (validationPlan.enableDebugUtils) {
        const auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vk.ResolveVkProc(instance, "vkCreateDebugUtilsMessengerEXT"));
        destroyValidationMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vk.ResolveVkProc(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (createMessenger == nullptr || destroyValidationMessenger == nullptr) {
            destroyValidationMessenger = nullptr;
            AE_WARNING("VK_EXT_debug_utils was enabled but its messenger entry points are unavailable; "
                        "validation will run without engine-log callbacks");
        } else if (createMessenger(instance, &validationMessengerInfo, nullptr,
                                   &validationMessenger) != VK_SUCCESS) {
            destroyValidationMessenger = nullptr;
            validationMessenger = VK_NULL_HANDLE;
            AE_WARNING("Vulkan validation debug-messenger creation failed; validation remains enabled");
        }
    }

    // --- window surface --------------------------------------------------------------------
    if (headless) {
        // The CPU-ICD headless WSI entry point, pulled fresh from this instance (it is by
        // definition an instance-extension function). Present but unreachable ICDs refuse
        // with a null proc address — the honest "this ICD cannot headless" answer.
        const auto vkCreateHeadlessSurfaceEXT = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
            vk.ResolveVkProc(instance, "vkCreateHeadlessSurfaceEXT"));
        if (vkCreateHeadlessSurfaceEXT == nullptr) {
            return LogBail("VK_EXT_headless_surface entry point unavailable "
                              "(ICD lacks headless WSI)");
        }
        VkHeadlessSurfaceCreateInfoEXT surfaceInfo{};
        surfaceInfo.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
        if (vkCreateHeadlessSurfaceEXT(instance, &surfaceInfo, nullptr, &surface) != VK_SUCCESS) {
            surface = VK_NULL_HANDLE;
        }
    } else {
        surface = ToVkSurface(bridge->CreateVulkanWindowSurface(
            reinterpret_cast<std::uintptr_t>(instance)));
    }
    if (surface == VK_NULL_HANDLE) {
        return LogBail("window surface creation failed through the surface bridge");
    }

    // --- physical device + one queue family that both draws and presents --------------------
    std::uint32_t physicalCount = 0;
    if (vk.vkEnumeratePhysicalDevices(instance, &physicalCount, nullptr) != VK_SUCCESS || physicalCount == 0U) {
        return LogBail("no Vulkan physical devices found");
    }
    std::vector<VkPhysicalDevice> physicalDevices(physicalCount);
    vk.vkEnumeratePhysicalDevices(instance, &physicalCount, physicalDevices.data());

    bool found = false;
    for (const VkPhysicalDevice candidate : physicalDevices) {
        std::uint32_t queueFamilyCount = 0;
        vk.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &queueFamilyCount, nullptr);
        std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
        vk.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &queueFamilyCount, queueFamilies.data());
        for (std::uint32_t family = 0; family < queueFamilyCount; ++family) {
            if ((queueFamilies[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U) {
                continue;
            }
            VkBool32 presentSupported = VK_FALSE;
            if (vk.vkGetPhysicalDeviceSurfaceSupportKHR(candidate, family, surface, &presentSupported) != VK_SUCCESS ||
                presentSupported != VK_TRUE) {
                continue;
            }
            // Swapchain extension must be advertised by this physical device.
            std::uint32_t extensionCount = 0;
            vk.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extensionCount, nullptr);
            std::vector<VkExtensionProperties> extensions(extensionCount);
            vk.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extensionCount, extensions.data());
            const bool hasSwapchain = std::any_of(extensions.begin(), extensions.end(),
                [](const VkExtensionProperties& extension) {
                    return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
                });
            if (!hasSwapchain) {
                continue;
            }
            physicalDevice = candidate;
            queueFamilyIndex = family;
            // Timestamp queries need a queue family whose timestamps are actually valid.
            timestampQueriesSupported = queueFamilies[family].timestampValidBits != 0U;
            found = true;
            break;
        }
        if (found) {
            break;
        }
    }
    if (!found) {
        return LogBail("no physical device with a graphics+present queue family and "
                          "VK_KHR_swapchain was found");
    }

    VkPhysicalDeviceProperties deviceProperties{};
    vk.vkGetPhysicalDeviceProperties(physicalDevice, &deviceProperties);
    AE_INFO("VulkanRenderDevice: selected physical device \"{}\"", deviceProperties.deviceName);

    // --- logical device --------------------------------------------------------------------
    // Format properties do not enable Vulkan's optional texture-compression features. Query and
    // enable only the BC/ETC2/ASTC capabilities this physical device actually exposes so the RHI
    // capability query can truthfully advertise legal compressed-image creation paths.
    VkPhysicalDeviceFeatures availableFeatures{};
    vk.vkGetPhysicalDeviceFeatures(physicalDevice, &availableFeatures);
    VkPhysicalDeviceFeatures enabledFeatures{};
    enabledFeatures.textureCompressionBC = availableFeatures.textureCompressionBC;
    enabledFeatures.textureCompressionETC2 = availableFeatures.textureCompressionETC2;
    enabledFeatures.textureCompressionASTC_LDR = availableFeatures.textureCompressionASTC_LDR;
    enabledFeatures.samplerAnisotropy = availableFeatures.samplerAnisotropy;
    enabledFeatures.fillModeNonSolid = availableFeatures.fillModeNonSolid;
    enabledFeatures.multiDrawIndirect = availableFeatures.multiDrawIndirect;
    enabledFeatures.drawIndirectFirstInstance = availableFeatures.drawIndirectFirstInstance;
    textureCompressionBCEnabled = enabledFeatures.textureCompressionBC == VK_TRUE;
    textureCompressionETC2Enabled = enabledFeatures.textureCompressionETC2 == VK_TRUE;
    textureCompressionASTCLdrEnabled = enabledFeatures.textureCompressionASTC_LDR == VK_TRUE;
    samplerAnisotropyEnabled = enabledFeatures.samplerAnisotropy == VK_TRUE;
    fillModeNonSolidEnabled = enabledFeatures.fillModeNonSolid == VK_TRUE;
    maxSamplerAnisotropy = deviceProperties.limits.maxSamplerAnisotropy;
    maxTextureArrayLayers = deviceProperties.limits.maxImageArrayLayers;
    maxCubemapSize = deviceProperties.limits.maxImageDimensionCube;
    maxTexture3DSize = deviceProperties.limits.maxImageDimension3D;
    // ns per timestamp tick (Vulkan reports raw ticks); kept for GetQueryResult.
    timestampPeriodNs = deviceProperties.limits.timestampPeriod > 0.0F
                            ? static_cast<double>(deviceProperties.limits.timestampPeriod)
                            : 1.0;
    maxColorAttachments = // Tier 2.4: fail closed past the device's color limit
        deviceProperties.limits.maxColorAttachments > 0U
            ? deviceProperties.limits.maxColorAttachments
            : 1U;

    // M2d probe: is core dynamic rendering available on this physical device+instance?
    // (Instance apiVersion was already clamped at 1.3 above; the feature query needs the
    // 1.1+ vkGetPhysicalDeviceFeatures2 entry point, resolved optionally at instance load.)
    dynamicRenderingSupported = false;
    if (apiVersion >= VK_API_VERSION_1_3 && vk.vkGetPhysicalDeviceFeatures2 != nullptr) {
        VkPhysicalDeviceVulkan13Features v13Features{};
        v13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &v13Features;
        vk.vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
        dynamicRenderingSupported = v13Features.dynamicRendering == VK_TRUE;
    }

    // Timeline-semaphore & bindless descriptor-indexing probe via Vulkan 1.2 feature struct.
    bindlessIndexingEnabled = false;
    if (apiVersion >= VK_API_VERSION_1_2 && vk.vkGetPhysicalDeviceFeatures2 != nullptr) {
        VkPhysicalDeviceVulkan12Features v12Features{};
        v12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &v12Features;
        vk.vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
        timelineSemaphoresRequested = v12Features.timelineSemaphore == VK_TRUE;
        bindlessIndexingEnabled =
            v12Features.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
            v12Features.descriptorBindingPartiallyBound == VK_TRUE &&
            v12Features.runtimeDescriptorArray == VK_TRUE &&
            v12Features.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
    }

    const float queuePriority = 1.0F;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = queueFamilyIndex;
    queueInfo.queueCount = 1U;
    queueInfo.pQueuePriorities = &queuePriority;

    static constexpr const char* kDeviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceVulkan13Features enabledV13Features{};
    enabledV13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    if (dynamicRenderingSupported) {
        enabledV13Features.dynamicRendering = VK_TRUE;
    }
    VkPhysicalDeviceVulkan12Features enabledV12Features{};
    enabledV12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enabledV12Features.timelineSemaphore = timelineSemaphoresRequested ? VK_TRUE : VK_FALSE;
    if (bindlessIndexingEnabled) {
        enabledV12Features.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        enabledV12Features.descriptorBindingPartiallyBound = VK_TRUE;
        enabledV12Features.runtimeDescriptorArray = VK_TRUE;
        enabledV12Features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    }
    // Chain only what is really enabled, or a device would be asked for unsupported features.
    enabledV12Features.pNext = dynamicRenderingSupported ? &enabledV13Features : nullptr;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1U;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.pEnabledFeatures = &enabledFeatures;
    deviceInfo.enabledExtensionCount = 1U;
    deviceInfo.ppEnabledExtensionNames = kDeviceExtensions;
    if (timelineSemaphoresRequested || bindlessIndexingEnabled) {
        deviceInfo.pNext = &enabledV12Features;
    } else if (dynamicRenderingSupported) {
        deviceInfo.pNext = &enabledV13Features;
    }

    if (vk.vkCreateDevice(physicalDevice, &deviceInfo, nullptr, &device) != VK_SUCCESS || device == VK_NULL_HANDLE) {
        return LogBail("vkCreateDevice failed");
    }
    if (!vk.LoadDevice(device)) {
        return LogBail("Vulkan device-level entry points failed to resolve");
    }
    vk.vkGetDeviceQueue(device, queueFamilyIndex, 0U, &presentQueue);

    // Pipeline cache (seeded from persisted blob when pipelineCachePath is non-empty, or empty for
    // intra-session reuse). Any failure here is non-fatal — falls back cleanly.
    if (vk.vkCreatePipelineCache != nullptr) {
        const std::vector<std::byte> initialData =
            !pipelineCachePath.empty() ? ReadVulkanPipelineCacheBlob(pipelineCachePath)
                                       : std::vector<std::byte>{};
        VkPipelineCacheCreateInfo cacheInfo{};
        cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        cacheInfo.initialDataSize = initialData.size();
        cacheInfo.pInitialData = initialData.empty() ? nullptr : initialData.data();
        if (vk.vkCreatePipelineCache(device, &cacheInfo, nullptr, &pipelineCache) != VK_SUCCESS) {
            pipelineCache = VK_NULL_HANDLE;
            AE_WARNING("VulkanRenderDevice: pipeline cache creation failed; continuing without "
                       "pipeline cache reuse");
        }
    }

    useDynamicRendering = dynamicRenderingSupported && vk.vkCmdBeginRendering != nullptr &&
                          vk.vkCmdEndRendering != nullptr;
    if (dynamicRenderingSupported && !useDynamicRendering) {
        AE_WARNING("VulkanRenderDevice: dynamic rendering was reported but its device "
                    "entry points did not resolve; the device continues without offscreen "
                    "render-target support (classic render-pass mode)");
    }
    // Timeline semaphores are advertised only when the feature was actually enabled and all
    // three device-level entries resolved — the pre-create probe cannot see those entries, so
    // this is the earliest honest point to decide.
    timelineSemaphoresEnabled = timelineSemaphoresRequested && vk.vkGetSemaphoreCounterValue != nullptr &&
                                vk.vkWaitSemaphores != nullptr && vk.vkSignalSemaphore != nullptr;
    if (timelineSemaphoresRequested && !timelineSemaphoresEnabled) {
        AE_WARNING("VulkanRenderDevice: the timeline-semaphore feature was enabled but its "
                    "device entry points did not resolve; the device continues with the "
                    "timelineSemaphores capability reported as unsupported");
    }

    // --- surface format/present-mode picks ---------------------------------------------------
    std::uint32_t formatCount = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, formats.data());
    VkSurfaceFormatKHR chosenFormat{};
    bool formatChosen = false;
    for (const VkSurfaceFormatKHR& format : formats) {
        if ((format.format == VK_FORMAT_B8G8R8A8_SRGB || format.format == VK_FORMAT_R8G8B8A8_SRGB) &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosenFormat = format;
            formatChosen = true;
            break;
        }
    }
    if (!formatChosen && !formats.empty()) {
        chosenFormat = formats.front(); // any advertised format beats failing the backend
        formatChosen = true;
    }
    if (!formatChosen) {
        return LogBail("surface advertises no usable formats");
    }
    swapchainFormat = chosenFormat.format;

    // FIFO is mandatory by spec — no present-mode enumeration needed for M1 (mailbox relaxes
    // vsync; FIFO matches the GL device default exactly).

    // --- depth format pick ------------------------------------------------------------------
    // Color-only M2a render pass grew the M2b depth attachment here: prefer 32-bit float
    // depth, fall back to the packed 24-bit variant — both must be verified against the
    // physical device's format properties before the render pass binds to one.
    depthFormat = VK_FORMAT_UNDEFINED;
    for (const VkFormat candidate : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32}) {
        VkFormatProperties formatProperties{};
        vk.vkGetPhysicalDeviceFormatProperties(physicalDevice, candidate, &formatProperties);
        if ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U) {
            depthFormat = candidate;
            break;
        }
    }
    if (depthFormat == VK_FORMAT_UNDEFINED) {
        return LogBail("no supported depth format (D32_SFLOAT / D24_UNORM) on this physical device");
    }
    // Packed depth+stencil: prefer the 24-bit layout `Depth24Stencil8` is named after, fall back
    // to the 32-bit float + 8-bit stencil layout devices without it must offer instead.
    depthStencilFormat = VK_FORMAT_UNDEFINED;
    for (const VkFormat candidate : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties formatProperties{};
        vk.vkGetPhysicalDeviceFormatProperties(physicalDevice, candidate, &formatProperties);
        if ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U) {
            depthStencilFormat = candidate;
            break;
        }
    }

    // --- render pass + swapchain -------------------------------------------------------------
    // Attachment 0: color (clear-on-load, store for present). Attachment 1: depth — per-frame
    // transient content, so STORE is DONT_CARE (avoiding a wasted write-back). M2d+: classic
    // mode only — dynamic rendering needs no VkRenderPass; the declaration lives on pipelines
    // (VkPipelineRenderingCreateInfo) and on the frame's lazy rendering instances instead.
    if (!useDynamicRendering) {
    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = swapchainFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;   // the M1 "render": an initial clear
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE; // presented afterwards, so keep the bits
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription depthAttachment{};
    depthAttachment.format = depthFormat;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;   // per-frame depth always fresh-clears
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    const VkAttachmentDescription attachments[] = {colorAttachment, depthAttachment};

    VkAttachmentReference colorReference{};
    colorReference.attachment = 0U;
    colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthReference{};
    depthReference.attachment = 1U;
    depthReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1U;
    subpass.pColorAttachments = &colorReference;
    subpass.pDepthStencilAttachment = &depthReference;

    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0U;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0U;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = 2U;
    renderPassInfo.pAttachments = attachments;
    renderPassInfo.subpassCount = 1U;
    renderPassInfo.pSubpasses = &subpass;
    renderPassInfo.dependencyCount = 1U;
    renderPassInfo.pDependencies = &dependency;

    if (vk.vkCreateRenderPass(device, &renderPassInfo, nullptr, &renderPass) != VK_SUCCESS || renderPass == VK_NULL_HANDLE) {
        return LogBail("vkCreateRenderPass failed");
    }
    } // end classic-only render pass creation

    if (!CreateSwapchainResources()) {
        return false; // already logged inside
    }

    // --- transient command pool (synchronous uploads/compute) + multi-frame-in-flight slots ----
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = queueFamilyIndex;
    if (vk.vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool) != VK_SUCCESS ||
        commandPool == VK_NULL_HANDLE) {
        return LogBail("vkCreateCommandPool failed");
    }

    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT; // first Present()'s wait returns instantly
    for (FrameSyncSlot& slot : frameSlots) {
        VkCommandPoolCreateInfo slotPoolInfo{};
        slotPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        slotPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT |
                             VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        slotPoolInfo.queueFamilyIndex = queueFamilyIndex;
        if (vk.vkCreateCommandPool(device, &slotPoolInfo, nullptr, &slot.commandPool) !=
                VK_SUCCESS ||
            slot.commandPool == VK_NULL_HANDLE) {
            return LogBail("vkCreateCommandPool failed for FrameSyncSlot");
        }
        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = slot.commandPool;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 1U;
        if (vk.vkAllocateCommandBuffers(device, &allocateInfo, &slot.commandBuffer) !=
                VK_SUCCESS ||
            slot.commandBuffer == VK_NULL_HANDLE) {
            return LogBail("vkAllocateCommandBuffers failed for FrameSyncSlot");
        }
        if (vk.vkCreateSemaphore(device, &semaphoreInfo, nullptr, &slot.imageAvailableSemaphore) !=
                VK_SUCCESS ||
            vk.vkCreateFence(device, &fenceInfo, nullptr, &slot.inFlightFence) != VK_SUCCESS) {
            return LogBail("sync primitive creation failed for FrameSyncSlot");
        }
        slot.submitted = false;
    }

    // --- frame uniform ring (kFramesInFlight partitions) + shared descriptor pool ------------
    frameUboAlignment = std::max<std::uint64_t>(
        16U, deviceProperties.limits.minUniformBufferOffsetAlignment);

    VkBufferCreateInfo uboInfo{};
    uboInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    uboInfo.size = kFrameUboTotalCapacity;
    uboInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    uboInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk.vkCreateBuffer(device, &uboInfo, nullptr, &frameUbo) != VK_SUCCESS) {
        return LogBail("vkCreateBuffer for the frame uniform ring failed");
    }
    VkMemoryRequirements uboRequirements{};
    vk.vkGetBufferMemoryRequirements(device, frameUbo, &uboRequirements);
    const std::uint32_t uboMemoryType = FindMemoryType(
        uboRequirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (uboMemoryType == UINT32_MAX) {
        return LogBail("no host-visible+coherent memory type for the frame uniform ring");
    }
    VkMemoryAllocateInfo uboAllocateInfo{};
    uboAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    uboAllocateInfo.allocationSize = uboRequirements.size;
    uboAllocateInfo.memoryTypeIndex = uboMemoryType;
    if (vk.vkAllocateMemory(device, &uboAllocateInfo, nullptr, &frameUboMemory) != VK_SUCCESS) {
        return LogBail("vkAllocateMemory for the frame uniform ring failed");
    }
    vk.vkBindBufferMemory(device, frameUbo, frameUboMemory, 0U);
    if (vk.vkMapMemory(device, frameUboMemory, 0U, kFrameUboTotalCapacity, 0U, &frameUboMapped) !=
            VK_SUCCESS ||
        frameUboMapped == nullptr) {
        return LogBail("vkMapMemory for the frame uniform ring failed");
    }

    // --- M2f device-owned descriptor resources -------------------------------------------
    // Fixed sampler for standalone SAMPLER bindings. It shares the texture samplers' filtering
    // and address modes, while an open LOD ceiling lets each sampled image view expose its chain.
    VkSamplerCreateInfo fixedSamplerInfo{};
    fixedSamplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    fixedSamplerInfo.magFilter = VK_FILTER_LINEAR;
    fixedSamplerInfo.minFilter = VK_FILTER_LINEAR;
    fixedSamplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    fixedSamplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    fixedSamplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    fixedSamplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    fixedSamplerInfo.minLod = 0.0F;
    fixedSamplerInfo.maxLod = 32.0F; // dimension-derived RHI mip chains contain at most 32 levels
    fixedSamplerInfo.maxAnisotropy = 1.0F;
    fixedSamplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    if (vk.vkCreateSampler(device, &fixedSamplerInfo, nullptr, &fixedSampler) != VK_SUCCESS ||
        fixedSampler == VK_NULL_HANDLE) {
        return LogBail("vkCreateSampler for the M2f fixed sampler failed");
    }
    // The zero-filled SSBO fallback: an unbound (or destroyed-after-bind) storage slot's draws
    // read deterministic zeros from this buffer instead of undefined memory.
    VkBufferCreateInfo fallbackSsboInfo{};
    fallbackSsboInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    fallbackSsboInfo.size = kFallbackStorageBytes;
    fallbackSsboInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    fallbackSsboInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk.vkCreateBuffer(device, &fallbackSsboInfo, nullptr, &fallbackStorageBuffer) != VK_SUCCESS) {
        return LogBail("vkCreateBuffer for the M2f storage fallback failed");
    }
    VkMemoryRequirements fallbackSsboRequirements{};
    vk.vkGetBufferMemoryRequirements(device, fallbackStorageBuffer, &fallbackSsboRequirements);
    const std::uint32_t fallbackSsboMemoryType = FindMemoryType(
        fallbackSsboRequirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (fallbackSsboMemoryType == UINT32_MAX) {
        return LogBail("no host-visible+coherent memory type for the M2f storage fallback");
    }
    VkMemoryAllocateInfo fallbackSsboAllocateInfo{};
    fallbackSsboAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    fallbackSsboAllocateInfo.allocationSize = fallbackSsboRequirements.size;
    fallbackSsboAllocateInfo.memoryTypeIndex = fallbackSsboMemoryType;
    if (vk.vkAllocateMemory(device, &fallbackSsboAllocateInfo, nullptr, &fallbackStorageMemory) != VK_SUCCESS) {
        return LogBail("vkAllocateMemory for the M2f storage fallback failed");
    }
    vk.vkBindBufferMemory(device, fallbackStorageBuffer, fallbackStorageMemory, 0U);
    void* fallbackSsboMapped = nullptr;
    if (vk.vkMapMemory(device, fallbackStorageMemory, 0U, kFallbackStorageBytes, 0U,
                       &fallbackSsboMapped) != VK_SUCCESS || fallbackSsboMapped == nullptr) {
        return LogBail("vkMapMemory for the M2f storage fallback failed");
    }
    std::memset(fallbackSsboMapped, 0, static_cast<std::size_t>(kFallbackStorageBytes));
    vk.vkUnmapMemory(device, fallbackStorageMemory); // written once; no persistent map needed

    VkDescriptorPoolSize poolSizes[6]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    poolSizes[0].descriptorCount = kDescriptorPoolUboCapacity;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[1].descriptorCount = kDescriptorPoolSamplerCapacity;
    poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSizes[2].descriptorCount = kDescriptorPoolStorageCapacity;
    poolSizes[3].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    poolSizes[3].descriptorCount = kDescriptorPoolSampledImageCapacity;
    poolSizes[4].type = VK_DESCRIPTOR_TYPE_SAMPLER;
    poolSizes[4].descriptorCount = kDescriptorPoolFixedSamplerCapacity;
    poolSizes[5].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    poolSizes[5].descriptorCount = kDescriptorPoolStorageImageCapacity;
    VkDescriptorPoolCreateInfo descriptorPoolInfo{};
    descriptorPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    descriptorPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    descriptorPoolInfo.maxSets = kDescriptorPoolSetCapacity;
    descriptorPoolInfo.poolSizeCount = 6U;
    descriptorPoolInfo.pPoolSizes = poolSizes;
    if (vk.vkCreateDescriptorPool(device, &descriptorPoolInfo, nullptr, &descriptorPool) != VK_SUCCESS ||
        descriptorPool == VK_NULL_HANDLE) {
        return LogBail("vkCreateDescriptorPool failed");
    }

    if (bindlessIndexingEnabled && bindlessTable.Capacity() > 0U) {
        VkDescriptorPoolSize bindlessPoolSize{};
        bindlessPoolSize.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        bindlessPoolSize.descriptorCount = bindlessTable.Capacity();
        VkDescriptorPoolCreateInfo bindlessPoolInfo{};
        bindlessPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        bindlessPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        bindlessPoolInfo.maxSets = 1U;
        bindlessPoolInfo.poolSizeCount = 1U;
        bindlessPoolInfo.pPoolSizes = &bindlessPoolSize;
        if (vk.vkCreateDescriptorPool(device, &bindlessPoolInfo, nullptr, &bindlessDescriptorPool) ==
                VK_SUCCESS &&
            bindlessDescriptorPool != VK_NULL_HANDLE) {
            constexpr VkDescriptorBindingFlags kBindlessBindingFlags =
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
            VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlagsInfo{};
            bindingFlagsInfo.sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
            bindingFlagsInfo.bindingCount = 1U;
            bindingFlagsInfo.pBindingFlags = &kBindlessBindingFlags;
            VkDescriptorSetLayoutBinding bindlessBinding{};
            bindlessBinding.binding = 0U;
            bindlessBinding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            bindlessBinding.descriptorCount = bindlessTable.Capacity();
            bindlessBinding.stageFlags = VK_SHADER_STAGE_ALL;
            VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
            setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            setLayoutInfo.pNext = &bindingFlagsInfo;
            setLayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
            setLayoutInfo.bindingCount = 1U;
            setLayoutInfo.pBindings = &bindlessBinding;
            if (vk.vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &bindlessSetLayout) ==
                    VK_SUCCESS &&
                bindlessSetLayout != VK_NULL_HANDLE) {
                VkDescriptorSetAllocateInfo allocInfo{};
                allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                allocInfo.descriptorPool = bindlessDescriptorPool;
                allocInfo.descriptorSetCount = 1U;
                allocInfo.pSetLayouts = &bindlessSetLayout;
                if (vk.vkAllocateDescriptorSets(device, &allocInfo, &bindlessDescriptorSet) !=
                        VK_SUCCESS ||
                    bindlessDescriptorSet == VK_NULL_HANDLE) {
                    bindlessIndexingEnabled = false;
                }
            } else {
                bindlessIndexingEnabled = false;
            }
        } else {
            bindlessIndexingEnabled = false;
        }
        if (!bindlessIndexingEnabled) {
            if (bindlessSetLayout != VK_NULL_HANDLE) {
                vk.vkDestroyDescriptorSetLayout(device, bindlessSetLayout, nullptr);
                bindlessSetLayout = VK_NULL_HANDLE;
            }
            if (bindlessDescriptorPool != VK_NULL_HANDLE) {
                vk.vkDestroyDescriptorPool(device, bindlessDescriptorPool, nullptr);
                bindlessDescriptorPool = VK_NULL_HANDLE;
            }
            bindlessDescriptorSet = VK_NULL_HANDLE;
        }
    }

    usable = true;
    AE_INFO("VulkanRenderDevice: M1 bootstrap initialized ({}x{}, format {}, {} swapchain images)",
        swapchainExtent.width, swapchainExtent.height,
        static_cast<int>(swapchainFormat), swapchainImages.size());
    return true;
}


bool VulkanRenderDevice::Impl::AllFencesSignaled() const noexcept {
    if (device == VK_NULL_HANDLE || vk.vkGetFenceStatus == nullptr) {
        return true;
    }
    for (const FrameSyncSlot& slot : frameSlots) {
        if (slot.inFlightFence != VK_NULL_HANDLE &&
            vk.vkGetFenceStatus(device, slot.inFlightFence) == VK_NOT_READY) {
            return false;
        }
    }
    return true;
}

bool VulkanRenderDevice::Impl::AreAllFrameSlotsIdle() const noexcept {
    return frameSubmissions.empty() && AllFencesSignaled();
}

void VulkanRenderDevice::Impl::FlushFrameSlotRetirements(FrameSyncSlot& slot, const bool forceDrain) {
    if (device == VK_NULL_HANDLE) {
        return;
    }
    slot.inFlightResources.clear();
    const auto freeSetList = [&](const std::vector<VkDescriptorSet>& sets) {
        if (sets.empty() || descriptorPool == VK_NULL_HANDLE || vk.vkFreeDescriptorSets == nullptr) {
            return;
        }
        std::vector<VkDescriptorSet> validSets;
        validSets.reserve(sets.size());
        for (const VkDescriptorSet set : sets) {
            if (set != VK_NULL_HANDLE) {
                validSets.push_back(set);
            }
        }
        if (!validSets.empty()) {
            (void)vk.vkFreeDescriptorSets(device, descriptorPool,
                                          static_cast<std::uint32_t>(validSets.size()),
                                          validSets.data());
        }
    };

    freeSetList(slot.deferredDescriptorSetFrees);
    slot.deferredDescriptorSetFrees.clear();

    const bool drainAll = forceDrain || (frameSubmissions.empty() && AllFencesSignaled());

    {
        std::vector<RetiredBuffer> keepBuffers;
        for (RetiredBuffer& item : slot.retiredBuffers) {
            if (drainAll || item.retireAfterEpoch == 0ULL) {
                freeSetList(item.descriptorSets);
                if (item.buffer != VK_NULL_HANDLE) {
                    vk.vkDestroyBuffer(device, item.buffer, nullptr);
                }
                FreePooledMemory(item.allocation);
            } else {
                --item.retireAfterEpoch;
                keepBuffers.push_back(std::move(item));
            }
        }
        slot.retiredBuffers = std::move(keepBuffers);
    }

    {
        std::vector<RetiredTexture> keepTextures;
        for (RetiredTexture& item : slot.retiredTextures) {
            if (drainAll || item.retireAfterEpoch == 0ULL) {
                freeSetList(item.descriptorSets);
                if (item.sampler != VK_NULL_HANDLE) {
                    vk.vkDestroySampler(device, item.sampler, nullptr);
                }
                if (item.storageView != VK_NULL_HANDLE) {
                    vk.vkDestroyImageView(device, item.storageView, nullptr);
                }
                if (item.attachmentView != VK_NULL_HANDLE) {
                    vk.vkDestroyImageView(device, item.attachmentView, nullptr);
                }
                for (const VkImageView extraView : item.extraViews) {
                    if (extraView != VK_NULL_HANDLE) {
                        vk.vkDestroyImageView(device, extraView, nullptr);
                    }
                }
                if (item.view != VK_NULL_HANDLE) {
                    vk.vkDestroyImageView(device, item.view, nullptr);
                }
                if (item.image != VK_NULL_HANDLE) {
                    vk.vkDestroyImage(device, item.image, nullptr);
                }
                FreePooledMemory(item.allocation);
            } else {
                --item.retireAfterEpoch;
                keepTextures.push_back(std::move(item));
            }
        }
        slot.retiredTextures = std::move(keepTextures);
    }

    {
        std::vector<RetiredSampler> keepSamplers;
        for (RetiredSampler& item : slot.retiredSamplers) {
            if (drainAll || item.retireAfterEpoch == 0ULL) {
                freeSetList(item.descriptorSets);
                if (item.sampler != VK_NULL_HANDLE) {
                    vk.vkDestroySampler(device, item.sampler, nullptr);
                }
            } else {
                --item.retireAfterEpoch;
                keepSamplers.push_back(std::move(item));
            }
        }
        slot.retiredSamplers = std::move(keepSamplers);
    }

    {
        std::vector<RetiredPipeline> keepPipelines;
        for (RetiredPipeline& item : slot.retiredPipelines) {
            if (drainAll || item.retireAfterEpoch == 0ULL) {
                freeSetList(item.descriptorSets);
                for (const VkPipeline variant : item.pipelineVariants) {
                    if (variant != VK_NULL_HANDLE && variant != item.pipeline) {
                        vk.vkDestroyPipeline(device, variant, nullptr);
                    }
                }
                if (item.pipeline != VK_NULL_HANDLE) {
                    vk.vkDestroyPipeline(device, item.pipeline, nullptr);
                }
                if (item.layout != VK_NULL_HANDLE) {
                    vk.vkDestroyPipelineLayout(device, item.layout, nullptr);
                }
                for (const VkDescriptorSetLayout setLayout : item.descriptorSetLayouts) {
                    if (setLayout != VK_NULL_HANDLE) {
                        vk.vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
                    }
                }
            } else {
                --item.retireAfterEpoch;
                keepPipelines.push_back(std::move(item));
            }
        }
        slot.retiredPipelines = std::move(keepPipelines);
    }
}

void VulkanRenderDevice::Impl::WriteBindlessDescriptorSlot(const std::uint32_t slotIndex,
                                                             const TextureRecord* texture) {
    if (!bindlessIndexingEnabled || bindlessDescriptorSet == VK_NULL_HANDLE ||
        device == VK_NULL_HANDLE || slotIndex >= bindlessTable.Capacity()) {
        return;
    }
    VkImageView targetView = VK_NULL_HANDLE;
    if (texture != nullptr && texture->view != VK_NULL_HANDLE) {
        targetView = texture->view;
    } else if (fallbackTextureValue != 0U) {
        const auto fallbackIt = textures.find(fallbackTextureValue);
        if (fallbackIt != textures.end()) {
            targetView = fallbackIt->second.view;
        }
    }
    if (targetView == VK_NULL_HANDLE) {
        return;
    }
    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = VK_NULL_HANDLE;
    imageInfo.imageView = targetView;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = bindlessDescriptorSet;
    write.dstBinding = 0U;
    write.dstArrayElement = slotIndex;
    write.descriptorCount = 1U;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &imageInfo;
    vk.vkUpdateDescriptorSets(device, 1U, &write, 0U, nullptr);
}

bool VulkanRenderDevice::Impl::AllocatePooledMemory(const std::uint64_t size,
                                                     const std::uint64_t alignment,
                                                     const std::uint32_t memoryTypeIndex,
                                                     const bool hostVisible, const bool isImage,
                                                     PooledMemoryAllocation& outAllocation) {
    outAllocation = {};
    const std::uint64_t allocSize = std::max<std::uint64_t>(1U, size);
    const std::uint64_t allocAlign = std::max<std::uint64_t>(1U, alignment);
    const auto alignUp = [](const std::uint64_t value, const std::uint64_t align) noexcept {
        if (align <= 1U) {
            return value;
        }
        const std::uint64_t rem = value % align;
        return rem == 0U ? value : (value + (align - rem));
    };

    if (allocSize <= kPooledMaxAllocationSize) {
        for (std::size_t slabIdx = 0U; slabIdx < slabs.size(); ++slabIdx) {
            MemorySlab& slab = slabs[slabIdx];
            if (slab.memoryTypeIndex != memoryTypeIndex || slab.hostVisible != hostVisible ||
                slab.isImage != isImage) {
                continue;
            }
            for (std::size_t rangeIdx = 0U; rangeIdx < slab.freeRanges.size(); ++rangeIdx) {
                const MemorySlab::Range range = slab.freeRanges[rangeIdx];
                const std::uint64_t alignedOffset = alignUp(range.offset, allocAlign);
                const std::uint64_t pad = alignedOffset - range.offset;
                if (range.size < pad || (range.size - pad) < allocSize) {
                    continue;
                }
                const std::uint64_t rangeEnd = range.offset + range.size;
                const std::uint64_t allocEnd = alignedOffset + allocSize;
                slab.freeRanges.erase(slab.freeRanges.begin() +
                                      static_cast<std::ptrdiff_t>(rangeIdx));
                std::size_t insertPos = rangeIdx;
                if (pad > 0U) {
                    slab.freeRanges.insert(slab.freeRanges.begin() +
                                               static_cast<std::ptrdiff_t>(insertPos),
                                           MemorySlab::Range{range.offset, pad});
                    ++insertPos;
                }
                if (rangeEnd > allocEnd) {
                    slab.freeRanges.insert(slab.freeRanges.begin() +
                                               static_cast<std::ptrdiff_t>(insertPos),
                                           MemorySlab::Range{allocEnd, rangeEnd - allocEnd});
                }
                outAllocation.memory = slab.memory;
                outAllocation.offset = alignedOffset;
                outAllocation.size = allocSize;
                outAllocation.slabIndex = slabIdx;
                outAllocation.dedicated = false;
                outAllocation.mapped = hostVisible && slab.mapped != nullptr
                                           ? static_cast<std::byte*>(slab.mapped) + alignedOffset
                                           : nullptr;
                return true;
            }
        }

        MemorySlab newSlab{};
        newSlab.size = kMemorySlabSize;
        newSlab.memoryTypeIndex = memoryTypeIndex;
        newSlab.hostVisible = hostVisible;
        newSlab.isImage = isImage;
        VkMemoryAllocateInfo slabAllocInfo{};
        slabAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        slabAllocInfo.allocationSize = kMemorySlabSize;
        slabAllocInfo.memoryTypeIndex = memoryTypeIndex;
        if (vk.vkAllocateMemory(device, &slabAllocInfo, nullptr, &newSlab.memory) != VK_SUCCESS ||
            newSlab.memory == VK_NULL_HANDLE) {
            return false;
        }
        if (hostVisible) {
            if (vk.vkMapMemory(device, newSlab.memory, 0U, kMemorySlabSize, 0U, &newSlab.mapped) !=
                    VK_SUCCESS ||
                newSlab.mapped == nullptr) {
                vk.vkFreeMemory(device, newSlab.memory, nullptr);
                return false;
            }
        }
        if (allocSize < kMemorySlabSize) {
            newSlab.freeRanges.push_back(MemorySlab::Range{allocSize, kMemorySlabSize - allocSize});
        }
        slabs.push_back(std::move(newSlab));
        const MemorySlab& storedSlab = slabs.back();
        outAllocation.memory = storedSlab.memory;
        outAllocation.offset = 0U;
        outAllocation.size = allocSize;
        outAllocation.slabIndex = slabs.size() - 1U;
        outAllocation.dedicated = false;
        outAllocation.mapped = storedSlab.mapped;
        return true;
    }

    VkMemoryAllocateInfo dedicatedInfo{};
    dedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    dedicatedInfo.allocationSize = allocSize;
    dedicatedInfo.memoryTypeIndex = memoryTypeIndex;
    VkDeviceMemory dedicatedMem = VK_NULL_HANDLE;
    if (vk.vkAllocateMemory(device, &dedicatedInfo, nullptr, &dedicatedMem) != VK_SUCCESS ||
        dedicatedMem == VK_NULL_HANDLE) {
        return false;
    }
    void* dedicatedMapped = nullptr;
    if (hostVisible) {
        if (vk.vkMapMemory(device, dedicatedMem, 0U, allocSize, 0U, &dedicatedMapped) != VK_SUCCESS ||
            dedicatedMapped == nullptr) {
            vk.vkFreeMemory(device, dedicatedMem, nullptr);
            return false;
        }
    }
    outAllocation.memory = dedicatedMem;
    outAllocation.offset = 0U;
    outAllocation.size = allocSize;
    outAllocation.slabIndex = SIZE_MAX;
    outAllocation.dedicated = true;
    outAllocation.mapped = dedicatedMapped;
    return true;
}

void VulkanRenderDevice::Impl::FreePooledMemory(PooledMemoryAllocation& allocation) {
    if (allocation.memory == VK_NULL_HANDLE) {
        allocation = {};
        return;
    }
    if (allocation.dedicated) {
        if (allocation.mapped != nullptr) {
            vk.vkUnmapMemory(device, allocation.memory);
        }
        vk.vkFreeMemory(device, allocation.memory, nullptr);
        allocation = {};
        return;
    }
    if (allocation.slabIndex < slabs.size()) {
        MemorySlab& slab = slabs[allocation.slabIndex];
        MemorySlab::Range freed{allocation.offset, allocation.size};
        auto insertIt = std::upper_bound(
            slab.freeRanges.begin(), slab.freeRanges.end(), freed.offset,
            [](const std::uint64_t value, const MemorySlab::Range& rhs) noexcept {
                return value < rhs.offset;
            });
        auto mergedIt = slab.freeRanges.insert(insertIt, freed);
        if (mergedIt != slab.freeRanges.begin()) {
            auto prev = mergedIt - 1;
            if (prev->offset + prev->size == mergedIt->offset) {
                prev->size += mergedIt->size;
                mergedIt = slab.freeRanges.erase(mergedIt);
                mergedIt = prev;
            }
        }
        auto next = mergedIt + 1;
        if (next != slab.freeRanges.end() &&
            mergedIt->offset + mergedIt->size == next->offset) {
            mergedIt->size += next->size;
            slab.freeRanges.erase(next);
        }
    }
    allocation = {};
}

void VulkanRenderDevice::Impl::DestroyMemorySlabs() {
    for (MemorySlab& slab : slabs) {
        if (slab.mapped != nullptr && slab.memory != VK_NULL_HANDLE) {
            vk.vkUnmapMemory(device, slab.memory);
            slab.mapped = nullptr;
        }
        if (slab.memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, slab.memory, nullptr);
            slab.memory = VK_NULL_HANDLE;
        }
    }
    slabs.clear();
}

void VulkanRenderDevice::Impl::DestroyAllResources() {
    // Caller (the destructor) has already drained the queue — destruction must never race an
    // in-flight submit holding any of these objects.
    for (const auto &[id, pool] : userQueries) {
        (void)id;
        vk.vkDestroyQueryPool(device, pool, nullptr);
    }
    userQueries.clear();
    userQueryKinds.clear();
    for (const auto &[id, semaphore] : userSemaphores) {
        (void)id;
        vk.vkDestroySemaphore(device, semaphore, nullptr);
    }
    userSemaphores.clear();
    for (const auto &[id, fence] : userFences) {
        static_cast<void>(id);
        vk.vkDestroyFence(device, fence, nullptr);
    }
    userFences.clear();
    for (auto& [handle, record] : pipelines) {
        for (const auto& [variantKey, variantPipeline] : record.pipelineVariants) {
            (void)variantKey;
            if (variantPipeline != VK_NULL_HANDLE && variantPipeline != record.pipeline) {
                vk.vkDestroyPipeline(device, variantPipeline, nullptr);
            }
        }
        record.pipelineVariants.clear();
        if (record.pipeline != VK_NULL_HANDLE) {
            vk.vkDestroyPipeline(device, record.pipeline, nullptr);
        }
        if (record.layout != VK_NULL_HANDLE) {
            vk.vkDestroyPipelineLayout(device, record.layout, nullptr);
        }
        for (const VkDescriptorSetLayout setLayout : record.descriptorSetLayouts) {
            if (setLayout != VK_NULL_HANDLE) {
                vk.vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
            }
        }
    }
    pipelines.clear();
    if (descriptorPool != VK_NULL_HANDLE) {
        // Destroying the pool implicitly frees every descriptor set allocated from it.
        vk.vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    if (bindlessSetLayout != VK_NULL_HANDLE) {
        vk.vkDestroyDescriptorSetLayout(device, bindlessSetLayout, nullptr);
        bindlessSetLayout = VK_NULL_HANDLE;
    }
    if (bindlessDescriptorPool != VK_NULL_HANDLE) {
        vk.vkDestroyDescriptorPool(device, bindlessDescriptorPool, nullptr);
        bindlessDescriptorPool = VK_NULL_HANDLE;
        bindlessDescriptorSet = VK_NULL_HANDLE;
    }
    if (frameUbo != VK_NULL_HANDLE) {
        if (frameUboMapped != nullptr) {
            vk.vkUnmapMemory(device, frameUboMemory);
            frameUboMapped = nullptr;
        }
        vk.vkDestroyBuffer(device, frameUbo, nullptr);
        frameUbo = VK_NULL_HANDLE;
    }
    if (frameUboMemory != VK_NULL_HANDLE) {
        vk.vkFreeMemory(device, frameUboMemory, nullptr);
        frameUboMemory = VK_NULL_HANDLE;
    }
    // M2f device-owned descriptor resources (created in Initialize's bring-up tail).
    if (fixedSampler != VK_NULL_HANDLE) {
        vk.vkDestroySampler(device, fixedSampler, nullptr);
        fixedSampler = VK_NULL_HANDLE;
    }
    for (auto& [samplerValue, samplerRecord] : samplers) {
        static_cast<void>(samplerValue);
        vk.vkDestroySampler(device, samplerRecord.sampler, nullptr);
    }
    samplers.clear();
    if (fallbackStorageBuffer != VK_NULL_HANDLE) {
        vk.vkDestroyBuffer(device, fallbackStorageBuffer, nullptr);
        fallbackStorageBuffer = VK_NULL_HANDLE;
    }
    if (fallbackStorageMemory != VK_NULL_HANDLE) {
        vk.vkFreeMemory(device, fallbackStorageMemory, nullptr);
        fallbackStorageMemory = VK_NULL_HANDLE;
    }
    for (auto& [handle, record] : shaders) {
        (void)handle;
        if (record.module != VK_NULL_HANDLE) {
            vk.vkDestroyShaderModule(device, record.module, nullptr);
        }
    }
    shaders.clear();
    for (auto& [handle, record] : buffers) {
        (void)handle;
        if (record.buffer != VK_NULL_HANDLE) {
            vk.vkDestroyBuffer(device, record.buffer, nullptr);
        }
        FreePooledMemory(record.allocation);
    }
    buffers.clear();
    frameSubmissions.clear(); // recorded-only state; nothing borrowed from Vulkan
    for (auto& [handle, record] : textures) {
        (void)handle;
        if (record.sampler != VK_NULL_HANDLE) {
            vk.vkDestroySampler(device, record.sampler, nullptr);
        }
        if (record.attachmentView != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, record.attachmentView, nullptr);
        }
        for (const auto& [layer, layerView] : record.layerAttachmentViews) {
            (void)layer;
            vk.vkDestroyImageView(device, layerView, nullptr);
        }
        if (record.storageView != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, record.storageView, nullptr);
        }
        if (record.view != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, record.view, nullptr);
        }
        if (record.image != VK_NULL_HANDLE) {
            vk.vkDestroyImage(device, record.image, nullptr);
        }
        FreePooledMemory(record.allocation);
    }
    textures.clear();
    fallbackTextureValue = 0U;
    fallbackCubemapValue = 0U;
    fallbackStorageImageValue = 0U;
    for (auto& [key, scratch] : offscreenDepthScratch) {
        (void)key;
        if (scratch.view != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, scratch.view, nullptr);
        }
        if (scratch.image != VK_NULL_HANDLE) {
            vk.vkDestroyImage(device, scratch.image, nullptr);
        }
        if (scratch.memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, scratch.memory, nullptr);
        }
    }
    offscreenDepthScratch.clear();
    DestroyMemorySlabs();
}

VulkanRenderDevice::VulkanRenderDevice(Window::IWindowManager* windowManager,
                                             Window::IVulkanWindowSurface* bridge,
                                             const bool enableValidationLayers)
    : m_impl(std::make_unique<Impl>(windowManager, bridge, enableValidationLayers)) {}

VulkanRenderDevice::~VulkanRenderDevice() {
    if (m_impl->device != VK_NULL_HANDLE) {
        // Everything below requires a drained queue — never destroy objects mid-frame.
        // Release any host-unsignaled timeline waits across all frame slots first.
        for (Impl::FrameSyncSlot& slot : m_impl->frameSlots) {
            for (const auto& [stuckSemaphore, stuckValue] : slot.inFlightWaits) {
                std::uint64_t current = 0U;
                if (m_impl->vk.vkGetSemaphoreCounterValue != nullptr &&
                    m_impl->vk.vkSignalSemaphore != nullptr &&
                    m_impl->vk.vkGetSemaphoreCounterValue(m_impl->device, stuckSemaphore,
                                                            &current) == VK_SUCCESS &&
                    current < stuckValue) {
                    VkSemaphoreSignalInfo release{};
                    release.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
                    release.semaphore = stuckSemaphore;
                    release.value = stuckValue;
                    static_cast<void>(m_impl->vk.vkSignalSemaphore(m_impl->device, &release));
                }
            }
            slot.inFlightWaits.clear();
        }
        if (m_impl->presentQueue != VK_NULL_HANDLE) {
            m_impl->vk.vkQueueWaitIdle(m_impl->presentQueue);
        }
        m_impl->frameSubmissions.clear();
        for (Impl::FrameSyncSlot& slot : m_impl->frameSlots) {
            slot.submitted = false;
            slot.inFlightResources.clear();
            m_impl->FlushFrameSlotRetirements(slot, true);
            if (slot.inFlightFence != VK_NULL_HANDLE) {
                m_impl->vk.vkDestroyFence(m_impl->device, slot.inFlightFence, nullptr);
                slot.inFlightFence = VK_NULL_HANDLE;
            }
            if (slot.imageAvailableSemaphore != VK_NULL_HANDLE) {
                m_impl->vk.vkDestroySemaphore(m_impl->device, slot.imageAvailableSemaphore, nullptr);
                slot.imageAvailableSemaphore = VK_NULL_HANDLE;
            }
            if (slot.commandPool != VK_NULL_HANDLE) {
                m_impl->vk.vkDestroyCommandPool(m_impl->device, slot.commandPool, nullptr);
                slot.commandPool = VK_NULL_HANDLE;
                slot.commandBuffer = VK_NULL_HANDLE;
            }
        }
        CollectRetiredTextures();
        CollectRetiredBuffers();
        m_impl->DestroyAllResources();
        if (m_impl->commandPool != VK_NULL_HANDLE) {
            m_impl->vk.vkDestroyCommandPool(m_impl->device, m_impl->commandPool, nullptr);
        }
        m_impl->DestroySwapchainResources();
        for (VkSemaphore semaphore : m_impl->renderFinishedSemaphores) {
            if (semaphore != VK_NULL_HANDLE) {
                m_impl->vk.vkDestroySemaphore(m_impl->device, semaphore, nullptr);
            }
        }
        m_impl->renderFinishedSemaphores.clear();
        if (m_impl->renderPass != VK_NULL_HANDLE) {
            m_impl->vk.vkDestroyRenderPass(m_impl->device, m_impl->renderPass, nullptr);
        }
        // Persist the pipeline cache before the device goes away so the next launch reuses it.
        if (m_impl->pipelineCache != VK_NULL_HANDLE) {
            if (!m_impl->pipelineCachePath.empty() && m_impl->vk.vkGetPipelineCacheData != nullptr) {
                std::size_t cacheSize = 0U;
                if (m_impl->vk.vkGetPipelineCacheData(m_impl->device, m_impl->pipelineCache, &cacheSize, nullptr) == VK_SUCCESS &&
                    cacheSize > 0U) {
                    std::vector<std::byte> cacheData(cacheSize);
                    if (m_impl->vk.vkGetPipelineCacheData(m_impl->device, m_impl->pipelineCache, &cacheSize, cacheData.data()) == VK_SUCCESS) {
                        if (!WriteVulkanPipelineCacheBlob(m_impl->pipelineCachePath, cacheData)) {
                            AE_WARNING("VulkanRenderDevice: could not write pipeline cache to '{}'",
                                       m_impl->pipelineCachePath.string());
                        }
                    }
                }
            }
            m_impl->vk.vkDestroyPipelineCache(m_impl->device, m_impl->pipelineCache, nullptr);
            m_impl->pipelineCache = VK_NULL_HANDLE;
        }
        m_impl->vk.vkDestroyDevice(m_impl->device, nullptr);
    }
    if (m_impl->surface != VK_NULL_HANDLE && m_impl->instance != VK_NULL_HANDLE) {
        // Surface destruction goes through this device's own function table, not the bridge
        // (see DestroyVulkanWindowSurface's documented bridge no-op contract).
        m_impl->vk.vkDestroySurfaceKHR(m_impl->instance, m_impl->surface, nullptr);
    }
    if (m_impl->validationMessenger != VK_NULL_HANDLE &&
        m_impl->destroyValidationMessenger != nullptr && m_impl->instance != VK_NULL_HANDLE) {
        m_impl->destroyValidationMessenger(m_impl->instance, m_impl->validationMessenger, nullptr);
    }
    if (m_impl->instance != VK_NULL_HANDLE) {
        m_impl->vk.vkDestroyInstance(m_impl->instance, nullptr);
    }
}

std::unique_ptr<VulkanRenderDevice> VulkanRenderDevice::Create(
    Window::IWindowManager& windowManager, const bool enableValidationLayers,
    const std::filesystem::path& pipelineCachePath) {
    auto device = std::unique_ptr<VulkanRenderDevice>(
        new VulkanRenderDevice(&windowManager, nullptr, enableValidationLayers));
    device->m_impl->pipelineCachePath = pipelineCachePath;
    if (!device->m_impl->Initialize()) {
        // Partially-constructed state is torn down by the destructor — every bail in
        // Initialize() has already logged its own reason.
        return nullptr;
    }
    if (!device->CreateFallbackTexture()) {
        return nullptr;
    }
    return device;
}

// M2c fallback texture (1x1 opaque white): any sampler binding left unbound — or bound to a
// texture destroyed mid-sequence — resolves to this record so every descriptor set the replay
// binds is fully populated; sampling an unbound slot yields a deterministic value instead of
// undefined behavior (strictly better than GL's texture-unit-0-unbound analogue).
bool VulkanRenderDevice::CreateFallbackTexture() {
    TextureDesc fallbackDesc{};
    fallbackDesc.width = 1U;
    fallbackDesc.height = 1U;
    fallbackDesc.format = TextureFormat::RGBA8Unorm;
    fallbackDesc.mipLevels = 1U;
    const std::byte whitePixel[4] = {std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    const TextureHandle fallbackHandle =
        CreateTexture(fallbackDesc, std::span<const std::byte>(whitePixel, 4U));
    if (fallbackHandle == kInvalidTextureHandle) {
        AE_WARNING("VulkanRenderDevice: fallback texture creation failed");
        return false;
    }
    m_impl->fallbackTextureValue = fallbackHandle.value;
    TextureDesc fallbackCubeDesc{};
    fallbackCubeDesc.type = TextureType::Cubemap;
    fallbackCubeDesc.width = 1U;
    fallbackCubeDesc.height = 1U;
    fallbackCubeDesc.arrayLayers = 6U;
    fallbackCubeDesc.format = TextureFormat::RGBA8Unorm;
    fallbackCubeDesc.mipLevels = 1U;
    std::array<std::byte, 6U * 4U> whiteCubePixels{};
    whiteCubePixels.fill(std::byte{255});
    const TextureHandle fallbackCubeHandle =
        CreateTexture(fallbackCubeDesc, std::span<const std::byte>(whiteCubePixels));
    if (fallbackCubeHandle == kInvalidTextureHandle) {
        AE_WARNING("VulkanRenderDevice: fallback cubemap creation failed");
        return false;
    }
    m_impl->fallbackCubemapValue = fallbackCubeHandle.value;
    // M5b: the storage-image sink is a SEPARATE 1x1 black image — imageStore into the shared
    // white sampling fallback would corrupt its "unbound slots sample white" invariant. It is
    // an ordinary texture entry (teardown reaps it with the textures map); its transition to
    // GENERAL happens lazily at first storage-slot use, exactly like any caller texture's.
    const std::byte blackPixel[4] = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
    const TextureHandle storageFallbackHandle =
        CreateTexture(fallbackDesc, std::span<const std::byte>(blackPixel, 4U));
    if (storageFallbackHandle == kInvalidTextureHandle) {
        AE_WARNING("VulkanRenderDevice: fallback storage-image creation failed");
        return false;
    }
    m_impl->fallbackStorageImageValue = storageFallbackHandle.value;
    return true;
}

std::unique_ptr<VulkanRenderDevice> VulkanRenderDevice::CreateFromBridge(
    Window::IVulkanWindowSurface& surfaceBridge, const bool enableValidationLayers) {
    auto device = std::unique_ptr<VulkanRenderDevice>(
        new VulkanRenderDevice(nullptr, &surfaceBridge, enableValidationLayers));
    if (!device->m_impl->Initialize()) {
        return nullptr; // partially-initialized state torn down by the destructor
    }
    if (!device->CreateFallbackTexture()) {
        return nullptr; // teardown covers anything the fallback path created
    }
    return device;
}

std::unique_ptr<VulkanRenderDevice> VulkanRenderDevice::CreateHeadless(
    const bool enableValidationLayers, const std::filesystem::path& pipelineCachePath) {
    auto device = std::unique_ptr<VulkanRenderDevice>(
        new VulkanRenderDevice(nullptr, nullptr, enableValidationLayers));
    device->m_impl->headless = true; // Initialize() branches on this at the WSI edges
    device->m_impl->pipelineCachePath = pipelineCachePath;
    if (!device->m_impl->Initialize()) {
        return nullptr; // partially-initialized state torn down by the destructor
    }
    if (!device->CreateFallbackTexture()) {
        return nullptr; // teardown covers anything the fallback path created
    }
    return device;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// M2a "draw slice" resource methods: buffers, shaders, and pipelines are real
// implementations; textures, uniform/descriptor bindings, reflection, and
// pipeline binaries remain documented later-milestone stubs.
// ---------------------------------------------------------------------------


} // namespace AE::Render
