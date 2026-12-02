// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "vulkan_render_device_impl.h"

namespace AE::Render {

BufferHandle VulkanRenderDevice::CreateBuffer(const BufferDesc& desc,
                                                       std::span<const std::byte> initialData) {
    Impl& impl = *m_impl;
    if (!impl.usable) {
        return kInvalidBufferHandle;
    }
    if (!ValidateBufferUpload(desc, initialData) || !IsBufferDescValid(desc)) {
        AE_WARNING("VulkanRenderDevice::CreateBuffer: invalid buffer descriptor "
                    "(size {} bytes, {} bytes initial data, usage {}, memory {}, update frequency {})",
                    desc.sizeBytes, initialData.size(), static_cast<int>(desc.usage),
                    static_cast<int>(desc.memory), static_cast<int>(desc.updateFrequency));
        return kInvalidBufferHandle;
    }

    VkBufferUsageFlags usageFlags = 0;
    switch (desc.usage) {
        // M3: staged usages carry TRANSFER_DST so the one-shot staging copy can feed them.
        case BufferUsage::Vertex:  usageFlags = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT; break;
        case BufferUsage::Index:   usageFlags = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;  break;
        case BufferUsage::Uniform: usageFlags = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT; break;
        case BufferUsage::Storage: usageFlags = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; break;
        // CS7: both bits, because an indirect buffer whose parameters compute cannot write is an
        // indirect buffer with no reason to exist - see BufferUsage's doc comment.
        case BufferUsage::IndirectStorage:
            usageFlags = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            break;
    }

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = desc.sizeBytes;
    bufferInfo.usage = usageFlags | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (impl.vk.vkCreateBuffer(impl.device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS) {
        AE_WARNING("VulkanRenderDevice::CreateBuffer: vkCreateBuffer failed");
        return kInvalidBufferHandle;
    }

    VkMemoryRequirements requirements{};
    impl.vk.vkGetBufferMemoryRequirements(impl.device, buffer, &requirements);
    // M3 memory policy: VERTEX/INDEX buffers live in DEVICE_LOCAL memory — the performance
    // shape the M2a host-visible policy explicitly documented as later-milestone work. Their
    // initial data and every UpdateBuffer reach them through the one-shot staging-copy
    // discipline M2c established for textures (UploadToDeviceLocalBuffer). UNIFORM buffers
    // stay HOST_VISIBLE + persistently mapped: they feed the SetUniform ring/dynamic-offset
    // machinery, where host writes ARE the mechanism. STORAGE buffers stay host-visible in
    // this slice as well — SSBO traffic (whole-buffer author-side writes, frequent updates)
    // benefits least from device placement, and the M2f zero-fallback contract stays simple.
    // The exposed behavior (copy-on-update correctness) is identical for every usage.
    // Buffer memory hints refine that policy without changing any contract: `Auto` is the
    // usage rule above; `DeviceLocal` puts any usage behind the staging copies (uploads AND
    // readbacks — ReadbackFromDeviceLocalBuffer); `Upload` keeps a vertex/index buffer
    // host-visible and persistently mapped so a per-frame rewrite is a memcpy instead of a
    // staging submit; `Readback` is host-visible too and prefers HOST_CACHED memory when the
    // device offers it, falling back to plain coherent memory otherwise.
    bool deviceLocal = (desc.usage == BufferUsage::Vertex || desc.usage == BufferUsage::Index);
    bool preferCached = false;
    switch (desc.memory) {
        case BufferMemory::Auto:
            break;
        case BufferMemory::DeviceLocal:
            deviceLocal = true;
            break;
        case BufferMemory::Upload:
            deviceLocal = false;
            break;
        case BufferMemory::Readback:
            deviceLocal = false;
            preferCached = true;
            break;
    }
    constexpr VkMemoryPropertyFlags kHostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags wantedFlags =
        deviceLocal ? VkMemoryPropertyFlags{VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT} : kHostFlags;
    std::uint32_t memoryTypeIndex = UINT32_MAX;
    if (preferCached) {
        memoryTypeIndex = impl.FindMemoryType(requirements.memoryTypeBits,
                                                 kHostFlags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
    if (memoryTypeIndex == UINT32_MAX) {
        memoryTypeIndex = impl.FindMemoryType(requirements.memoryTypeBits, wantedFlags);
    }
    if (memoryTypeIndex == UINT32_MAX) {
        impl.vk.vkDestroyBuffer(impl.device, buffer, nullptr);
        AE_WARNING("VulkanRenderDevice::CreateBuffer: no {} memory type satisfies the "
                    "buffer allocation",
                    deviceLocal ? "DEVICE_LOCAL" : "host-visible+coherent");
        return kInvalidBufferHandle;
    }
    Impl::PooledMemoryAllocation allocation{};
    if (!impl.AllocatePooledMemory(requirements.size, requirements.alignment, memoryTypeIndex,
                                   !deviceLocal, false, allocation)) {
        impl.vk.vkDestroyBuffer(impl.device, buffer, nullptr);
        AE_WARNING("VulkanRenderDevice::CreateBuffer: AllocatePooledMemory failed");
        return kInvalidBufferHandle;
    }
    if (impl.vk.vkBindBufferMemory(impl.device, buffer, allocation.memory, allocation.offset) !=
        VK_SUCCESS) {
        impl.vk.vkDestroyBuffer(impl.device, buffer, nullptr);
        impl.FreePooledMemory(allocation);
        AE_WARNING("VulkanRenderDevice::CreateBuffer: vkBindBufferMemory failed");
        return kInvalidBufferHandle;
    }
    void* mapped = deviceLocal ? nullptr : allocation.mapped;
    if (!deviceLocal && mapped == nullptr) {
        impl.vk.vkDestroyBuffer(impl.device, buffer, nullptr);
        impl.FreePooledMemory(allocation);
        AE_WARNING("VulkanRenderDevice::CreateBuffer: pooled host-visible memory is not mapped");
        return kInvalidBufferHandle;
    }

    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.buffers.emplace(handleValue,
                         Impl::BufferRecord{buffer, allocation, desc.sizeBytes, desc.usage, mapped,
                                            desc.memory, desc.updateFrequency});
    if (!initialData.empty() && !UpdateBuffer(BufferHandle{handleValue}, initialData, 0U)) {
        // Creation did succeed — the failed upload is reported but the handle stays valid,
        // following GlRenderDevice's convention of treating upload failure as non-fatal.
        AE_WARNING("VulkanRenderDevice::CreateBuffer: initial upload failed; buffer is zero-initialized");
    }
    return BufferHandle{handleValue};
}

void VulkanRenderDevice::DestroyBuffer(const BufferHandle buffer) {
    Impl& impl = *m_impl;
    const auto found = impl.buffers.find(buffer.value);
    if (found == impl.buffers.end()) {
        return; // safe no-op for invalid/already-destroyed handles, per interface contract
    }
    const bool allIdle = impl.AreAllFrameSlotsIdle();
    const std::uint64_t retireEpoch = allIdle ? 0ULL : impl.ComputeSafeRetireEpoch();
    std::vector<VkDescriptorSet> retiredDescriptorSets;

    // Invalidate every cached descriptor set that mentions this buffer as a storage or
    // uniform binding — after destruction their VkBuffer handles dangle.
    for (auto& [pipelineValue, pipelineRecord] : impl.pipelines) {
        (void)pipelineValue;
        for (auto cacheIt = pipelineRecord.cachedTextureSets.begin();
             cacheIt != pipelineRecord.cachedTextureSets.end();) {
            const auto mentionedStorage = pipelineRecord.cachedStorageBuffers.find(cacheIt->first);
            const auto mentionedUniform = pipelineRecord.cachedUniformBuffers.find(cacheIt->first);
            const bool inStorage =
                mentionedStorage != pipelineRecord.cachedStorageBuffers.end() &&
                std::find(mentionedStorage->second.begin(), mentionedStorage->second.end(),
                          buffer.value) != mentionedStorage->second.end();
            const bool inUniform =
                mentionedUniform != pipelineRecord.cachedUniformBuffers.end() &&
                std::find(mentionedUniform->second.begin(), mentionedUniform->second.end(),
                          buffer.value) != mentionedUniform->second.end();
            if (inStorage || inUniform) {
                for (std::uint32_t s = 0U; s < pipelineRecord.descriptorSetLayoutCount; ++s) {
                    if (cacheIt->second[s] != VK_NULL_HANDLE) {
                        if (allIdle && impl.descriptorPool != VK_NULL_HANDLE &&
                            impl.vk.vkFreeDescriptorSets != nullptr) {
                            (void)impl.vk.vkFreeDescriptorSets(impl.device, impl.descriptorPool, 1U,
                                                               &cacheIt->second[s]);
                        } else {
                            retiredDescriptorSets.push_back(cacheIt->second[s]);
                        }
                    }
                }
                pipelineRecord.cachedStorageBuffers.erase(cacheIt->first);
                pipelineRecord.cachedUniformBuffers.erase(cacheIt->first);
                pipelineRecord.cachedTextureTextures.erase(cacheIt->first);
                pipelineRecord.cachedTextureSamplers.erase(cacheIt->first);
                cacheIt = pipelineRecord.cachedTextureSets.erase(cacheIt);
            } else {
                ++cacheIt;
            }
        }
    }

    if (allIdle) {
        if (found->second.buffer != VK_NULL_HANDLE) {
            impl.vk.vkDestroyBuffer(impl.device, found->second.buffer, nullptr);
        }
        impl.FreePooledMemory(found->second.allocation);
        impl.buffers.erase(found);
        return;
    }

    Impl::RetiredBuffer retired{};
    retired.retireAfterEpoch = retireEpoch;
    retired.buffer = found->second.buffer;
    retired.allocation = found->second.allocation;
    retired.descriptorSets = std::move(retiredDescriptorSets);
    impl.frameSlots[impl.currentFrameSlot].retiredBuffers.push_back(std::move(retired));
    impl.buffers.erase(found);
}

bool VulkanRenderDevice::UpdateBuffer(const BufferHandle buffer,
                                            const std::span<const std::byte> data,
                                            const std::size_t offset) {
    Impl& impl = *m_impl;
    const auto found = impl.buffers.find(buffer.value);
    if (found == impl.buffers.end()) {
        return false; // silent false for unknown handles, per interface contract
    }
    const Impl::BufferRecord& record = found->second;
    if (!ValidateBufferUpdate(record.sizeBytes, data.size(), offset)) {
        AE_WARNING("VulkanRenderDevice::UpdateBuffer: out-of-range update "
                    "(buffer {} bytes, {} bytes at offset {})", record.sizeBytes, data.size(), offset);
        return false;
    }
    if (data.empty()) {
        return true;
    }
    if (record.mapped == nullptr) {
        // M3: DEVICE_LOCAL vertex/index buffers are never host-mapped — the update re-stages
        // through the one-shot transfer copy, which does its own queue-idle wait around the
        // submission, so the copy-on-update contract matches the host-visible path exactly.
        if (!impl.UploadToDeviceLocalBuffer(record, data, offset)) {
            AE_WARNING("VulkanRenderDevice::UpdateBuffer: staged device-local upload "
                        "failed ({} bytes at offset {})", data.size(), offset);
            return false;
        }
        return true;
    }
    // Never write into host memory the GPU might still be reading via a pending submit.
    if (!impl.AreAllFrameSlotsIdle()) {
        (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
    }
    std::memcpy(static_cast<std::byte*>(record.mapped) + offset, data.data(), data.size());
    return true;
}

bool VulkanRenderDevice::ReadbackBuffer(const BufferHandle buffer,
                                              const std::span<std::byte> outData,
                                              const std::uint64_t offsetBytes) {
    Impl& impl = *m_impl;
    const auto found = impl.buffers.find(buffer.value);
    if (found == impl.buffers.end()) {
        AE_WARNING("VulkanRenderDevice::ReadbackBuffer: unknown buffer handle ({})", buffer.value);
        return false;
    }
    const Impl::BufferRecord& record = found->second;
    if (!ValidateBufferUpdate(record.sizeBytes, outData.size(), offsetBytes)) {
        AE_WARNING("VulkanRenderDevice::ReadbackBuffer: out-of-range read "
                    "(buffer {} bytes, {} bytes at offset {})", record.sizeBytes, outData.size(), offsetBytes);
        return false;
    }
    if (outData.empty()) {
        return true;
    }
    if (record.mapped == nullptr) {
        // Device-local placement (Auto vertex/index, or an explicit DeviceLocal hint): copy out
        // through a transient staging buffer. Every buffer is created with TRANSFER_SRC usage,
        // so this is a real readback of what the GPU last wrote, not a refusal.
        if (!impl.ReadbackFromDeviceLocalBuffer(record, outData, offsetBytes)) {
            AE_WARNING("VulkanRenderDevice::ReadbackBuffer: staged device-local readback "
                        "failed ({} bytes at offset {})", outData.size(), offsetBytes);
            return false;
        }
        return true;
    }
    // Cold path, as documented: drain the queue so any submitted compute/graphics work that
    // could still be writing this buffer has completed before the host reads it. The memory is
    // HOST_COHERENT, so no explicit invalidate is required once the queue is idle.
    if (!impl.AreAllFrameSlotsIdle()) {
        (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
    }
    std::memcpy(outData.data(), static_cast<const std::byte*>(record.mapped) + offsetBytes,
                outData.size());
    return true;
}

TextureHandle VulkanRenderDevice::CreateTexture(const TextureDesc& desc,
                                                         std::span<const std::byte> initialData) {
    Impl& impl = *m_impl;
    const auto fail = [](std::string reason) {
        AE_WARNING("VulkanRenderDevice::CreateTexture: {}", reason);
        return kInvalidTextureHandle;
    };
    if (!ValidateTextureUpload(desc, initialData)) {
        return fail("invalid descriptor or initial upload (rejected by ValidateTextureUpload)");
    }
    if (!SupportsTextureFormat(desc.format, desc.colorSpace)) {
        return fail("device does not support the requested texture sampling format/color space");
    }
    // Every RGBA8 color texture's IMAGE takes the swapchain's exact format whenever it belongs
    // to the 4x8 RGBA family (sRGB or unorm) — pipelines and dynamic-rendering instances declare
    // that same format, so every texture can be a legal render target. The SAMPLED view uses the
    // requested color-space sibling: unorm preserves raw linear values, while sRGB sampling
    // performs the hardware decode to linear. The ATTACHMENT view remains image-native, and the
    // dedicated R8G8B8A8_UNORM storage alias remains unchanged. Everything outside the 4x8 family
    // (and RGBA16Float) keeps its native format: still fully sampleable, but attaching it to a
    // render pass warns and skips (documented M2d boundary). RGBA8 initial uploads are swizzled
    // in the staging copy when the image is B,G,R,A-typed (the RHI's byte-order contract is
    // R,G,B,A), so the stored texels are identical either way.
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkFormat sampledFormat = VK_FORMAT_UNDEFINED;
    VkImageCreateFlags imageFlags = 0U;
    // Uncompressed color resources may be storage-bound. Block-compressed textures are sampled
    // only (Vulkan does not allow compressed formats as storage images or color attachments),
    // and the depth arm below reassigns usage without STORAGE as well.
    // Tier 2.6: TRANSFER_SRC joins unconditionally so blit sources and mip chains work; the
    // depth arm below reassigns usage because depth textures are never transfer sources here.
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkFormat attachmentFormat = VK_FORMAT_UNDEFINED; // resolved below; defaults to `format`
    switch (desc.format) {
        case TextureFormat::RGBA8Unorm: {
            // Allocate the image in the swapchain's unorm sibling so storage-image usage remains
            // legal on devices that expose sRGB only as a sampled format. Both sampled and
            // attachment views honour desc.colorSpace so linear offscreen targets (such as AO,
            // masks, and linear viewport textures) are never corrupted by hardware sRGB encoding,
            // while sRGB targets keep hardware encode/decode on dynamic rendering.
            const VkFormat unormSibling = UnormSiblingFormat(impl.swapchainFormat);
            const VkFormat srgbSibling = SrgbSiblingFormat(impl.swapchainFormat);
            if (unormSibling != VK_FORMAT_UNDEFINED &&
                (desc.colorSpace == TextureColorSpace::Linear || srgbSibling != VK_FORMAT_UNDEFINED)) {
                format = unormSibling;
                sampledFormat = desc.colorSpace == TextureColorSpace::Srgb ? srgbSibling : unormSibling;
                attachmentFormat = sampledFormat;
            } else {
                format = VK_FORMAT_R8G8B8A8_UNORM;
                sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                     ? VK_FORMAT_R8G8B8A8_SRGB
                                     : format;
                attachmentFormat = sampledFormat;
            }
            // M5b fix: RGBA8 images are ALWAYS mutable-format — the storage alias view
            // (R8G8B8A8_UNORM over a B,G,R,A-family or sRGB image) needs
            // VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT even when the sampled sibling equals the
            // image format.
            imageFlags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
            break;
        }
        case TextureFormat::RGBA16Float:
            format = VK_FORMAT_R16G16B16A16_SFLOAT;
            sampledFormat = format;
            usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
            break;
        case TextureFormat::R8Unorm:
        case TextureFormat::RG8Unorm:
        case TextureFormat::R16Float:
        case TextureFormat::RG16Float:
        case TextureFormat::R32Float:
        case TextureFormat::RG32Float:
        case TextureFormat::RGBA32Float: {
            // Native-format colour textures: image, sampled and attachment views share one
            // VkFormat (never a swapchain alias), uploads are tightly packed rows of the format's
            // texel size, and a missing channel samples as 0 (alpha 1) per the Vulkan component
            // defaults. The storage usage bit joins only when the device advertises
            // STORAGE_IMAGE for the format (guaranteed for the 32-bit floats, optional for the
            // rest) — asking for it unconditionally would make image creation invalid there.
            // Attaching one still skips with the M2d warning until pipelines carry per-target
            // formats; the COLOR_ATTACHMENT usage is requested now so that slice needs no
            // texture re-creation.
            format = NativeColorFormat(desc.format);
            sampledFormat = format;
            VkFormatProperties nativeProperties{};
            impl.vk.vkGetPhysicalDeviceFormatProperties(impl.physicalDevice, format, &nativeProperties);
            if ((nativeProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0U) {
                usage |= VK_IMAGE_USAGE_STORAGE_BIT;
            }
            usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            break;
        }
        case TextureFormat::BC1RGB:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_BC1_RGB_SRGB_BLOCK
                                         : VK_FORMAT_BC1_RGB_UNORM_BLOCK;
            break;
        case TextureFormat::BC3RGBA:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_BC3_SRGB_BLOCK
                                         : VK_FORMAT_BC3_UNORM_BLOCK;
            break;
        case TextureFormat::BC7RGBA:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_BC7_SRGB_BLOCK
                                         : VK_FORMAT_BC7_UNORM_BLOCK;
            break;
        case TextureFormat::ETC2RGB8:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK
                                         : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
            break;
        case TextureFormat::ETC2RGBA8:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK
                                         : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
            break;
        case TextureFormat::ASTC4x4RGBA:
            format = sampledFormat = desc.colorSpace == TextureColorSpace::Srgb
                                         ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK
                                         : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
            break;
        case TextureFormat::Depth32Float:
            // Depth textures exist so the render-target milestone can attach them; they are
            // created attachment-ready AND sampled-ready (M2e: their rest layout is the
            // shader-readable one, and the dynamic offscreen arm transitions around attachment
            // use — initial uploads of depth data are still rejected: a host depth upload has
            // no RHI consumer today, so refusing it is the honest boundary).
            format = VK_FORMAT_D32_SFLOAT;
            sampledFormat = format;
            aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (!initialData.empty()) {
                return fail("Depth32Float initial uploads are not supported (attachment-ready "
                            "only; the render-target slice owns population)");
            }
            break;
        case TextureFormat::Depth24Stencil8:
            if (impl.depthStencilFormat == VK_FORMAT_UNDEFINED) {
                return fail("this device advertises neither D24_UNORM_S8_UINT nor D32_SFLOAT_S8_UINT "
                            "as a depth/stencil attachment; Depth24Stencil8 textures are unavailable");
            }
            format = impl.depthStencilFormat;
            sampledFormat = format;
            aspect = DepthAspect(desc.format);
            usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (!initialData.empty()) {
                return fail("Depth24Stencil8 initial uploads are not supported (attachment-ready "
                            "only; the render-target slice owns population)");
            }
            break;
    }
    // Usage set: the switch above computed what the format CAN do on this device; the
    // descriptor's effective usage narrows the VkImage to what the caller declared (Default
    // keeps everything, so pre-flag textures allocate exactly as before). TRANSFER_DST stays
    // whenever the format allows it (uploads), and the image keeps SAMPLED when the caller
    // asked for no view-bearing usage at all, since a view needs at least one.
    const TextureUsage effectiveUsage = GetEffectiveTextureUsage(desc);
    {
        VkImageUsageFlags requested = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (HasTextureUsage(effectiveUsage, TextureUsage::Sampled)) {
            requested |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        if (HasTextureUsage(effectiveUsage, TextureUsage::RenderTarget)) {
            requested |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        }
        if (HasTextureUsage(effectiveUsage, TextureUsage::Storage)) {
            requested |= VK_IMAGE_USAGE_STORAGE_BIT;
        }
        if (HasTextureUsage(effectiveUsage, TextureUsage::TransferSrc)) {
            requested |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        usage &= requested;
        constexpr VkImageUsageFlags kViewBearing = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if ((usage & kViewBearing) == 0U) {
            usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
    }
    if (attachmentFormat == VK_FORMAT_UNDEFINED) {
        attachmentFormat = format;
    }
    {
        VkFormatProperties formatProperties{};
        impl.vk.vkGetPhysicalDeviceFormatProperties(impl.physicalDevice, format, &formatProperties);
        const VkFormatFeatureFlags required =
            IsDepthFormat(desc.format)
                ? static_cast<VkFormatFeatureFlags>(VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            : (desc.format == TextureFormat::RGBA8Unorm)
                ? (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                   VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
            : IsTextureFormatCompressed(desc.format)
                ? (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)
            : (NativeColorFormat(desc.format) != VK_FORMAT_UNDEFINED)
                ? kNativeColorFormatFeatures
                : (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                   VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
        if ((formatProperties.optimalTilingFeatures & required) != required) {
            return fail("device lacks required format features for the requested texture format");
        }
        VkFormatProperties sampledProperties{};
        impl.vk.vkGetPhysicalDeviceFormatProperties(impl.physicalDevice, sampledFormat, &sampledProperties);
        constexpr VkFormatFeatureFlags kSampledViewFeatures =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((sampledProperties.optimalTilingFeatures & kSampledViewFeatures) != kSampledViewFeatures) {
            return fail("device lacks sampled-image or linear-filter support for the requested texture view");
        }
        if (desc.format == TextureFormat::RGBA8Unorm) {
            // M5b fix: the storage alias format (R8G8B8A8_UNORM — the ONLY format matching
            // SPIR-V's rgba8 image qualifier) must support storage images. Its
            // VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT is a spec-REQUIRED format feature, so every
            // conformant device passes — refusing loudly here beats undefined descriptor
            // writes later. The IMAGE format itself is not checked for storage: it may be an
            // sRGB or B,G,R,A swapchain alias, which storage access never goes through.
            VkFormatProperties storageAliasProperties{};
            impl.vk.vkGetPhysicalDeviceFormatProperties(
                impl.physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &storageAliasProperties);
            if ((storageAliasProperties.optimalTilingFeatures &
                 VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0U) {
                return fail("device lacks VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT for "
                            "R8G8B8A8_UNORM (storage-image slots need it since M5b)");
            }
        }
    }

    std::array<VkDeviceSize, 32U> mipUploadOffsets{};
    std::array<VkDeviceSize, 32U> mipLevelBytes{}; // Tier 2.3: per-level, per-layer bytes
    // Tier 2.3: one copy region per (level, layer). Reserved here — before image acquisition
    // — so the fill below cannot throw after acquire (preserves the old stack array's
    // guarantee for the levels x layers region count, which no longer fits on the stack).
    std::vector<VkBufferImageCopy> copyRegions;
    copyRegions.reserve(static_cast<std::size_t>(desc.mipLevels) * desc.arrayLayers);
    TextureMipExtent uploadExtent{desc.width, desc.height};
    VkDeviceSize uploadOffset = 0U;
    for (std::uint32_t level = 0U; level < desc.mipLevels; ++level) {
        std::uint64_t levelBytes = 0U;
        if (!CalculateTextureMipByteCount(desc.format, uploadExtent.width, uploadExtent.height, levelBytes)) {
            return fail("could not calculate block-aware mip upload size");
        }
        mipUploadOffsets[level] = uploadOffset;
        mipLevelBytes[level] = static_cast<VkDeviceSize>(levelBytes);
        // Level-major: all layers of L0, then all of L1, … (the shared upload validator
        // already bounded this total). A volume's level holds its mip depth of slices.
        uploadOffset += static_cast<VkDeviceSize>(levelBytes) *
                        (desc.type == TextureType::Texture3D ? GetTextureMipDepth(desc.depth, level)
                                                                : desc.arrayLayers);
        uploadExtent.width = uploadExtent.width > 1U ? uploadExtent.width / 2U : 1U;
        uploadExtent.height = uploadExtent.height > 1U ? uploadExtent.height / 2U : 1U;
    }

    // Tier 2.3: array/cubemap caps — 2D textures always pass (arrayLayers == 1, and the
    // cubemap check only applies to cubes).
    if (desc.arrayLayers > impl.maxTextureArrayLayers) {
        return fail("array layer count exceeds the device's maxImageArrayLayers limit");
    }
    if (desc.type == TextureType::Cubemap && desc.width > impl.maxCubemapSize) {
        return fail("cubemap face size exceeds the device's maxImageDimensionCube limit");
    }
    const bool isVolume = desc.type == TextureType::Texture3D;
    if (isVolume && (desc.width > impl.maxTexture3DSize || desc.height > impl.maxTexture3DSize ||
                     desc.depth > impl.maxTexture3DSize)) {
        return fail("volume extent exceeds the device's maxImageDimension3D limit");
    }
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.flags = imageFlags |
                      (desc.type == TextureType::Cubemap
                           ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)
                           : 0U);
    imageInfo.imageType = isVolume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = {desc.width, desc.height, isVolume ? desc.depth : 1U};
    imageInfo.mipLevels = desc.mipLevels;
    imageInfo.arrayLayers = desc.arrayLayers; // Tier 2.3: 1 for 2D, N for arrays, 6 for cubes
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    if (impl.vk.vkCreateImage(impl.device, &imageInfo, nullptr, &image) != VK_SUCCESS ||
        image == VK_NULL_HANDLE) {
        return fail("vkCreateImage failed");
    }
    VkMemoryRequirements imageRequirements{};
    impl.vk.vkGetImageMemoryRequirements(impl.device, image, &imageRequirements);
    const std::uint32_t imageMemoryType = impl.FindMemoryType(
        imageRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (imageMemoryType == UINT32_MAX) {
        impl.vk.vkDestroyImage(impl.device, image, nullptr);
        return fail("no DEVICE_LOCAL memory type satisfies the texture image");
    }
    Impl::PooledMemoryAllocation imageAllocation{};
    if (!impl.AllocatePooledMemory(imageRequirements.size, imageRequirements.alignment,
                                   imageMemoryType, false, true, imageAllocation)) {
        impl.vk.vkDestroyImage(impl.device, image, nullptr);
        return fail("AllocatePooledMemory failed for the texture image");
    }
    if (impl.vk.vkBindImageMemory(impl.device, image, imageAllocation.memory,
                                  imageAllocation.offset) != VK_SUCCESS) {
        impl.vk.vkDestroyImage(impl.device, image, nullptr);
        impl.FreePooledMemory(imageAllocation);
        return fail("vkBindImageMemory failed");
    }

    // Staging buffer + upload lives entirely inside this call: the documented M2c upload
    // contract is "create/upload synchronously" — a load-time path, never a per-frame one.
    // The byte span contains every declared mip level in tightly packed level order.
    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    void* stagingMapped = nullptr;
    const std::uint64_t uploadBytes = initialData.empty()
        ? 0U : static_cast<std::uint64_t>(initialData.size());
    const auto destroyStagingResources = [&]() {
        if (stagingMapped != nullptr && stagingMemory != VK_NULL_HANDLE) {
            impl.vk.vkUnmapMemory(impl.device, stagingMemory);
            stagingMapped = nullptr;
        }
        if (stagingBuffer != VK_NULL_HANDLE) {
            impl.vk.vkDestroyBuffer(impl.device, stagingBuffer, nullptr);
            stagingBuffer = VK_NULL_HANDLE;
        }
        if (stagingMemory != VK_NULL_HANDLE) {
            impl.vk.vkFreeMemory(impl.device, stagingMemory, nullptr);
            stagingMemory = VK_NULL_HANDLE;
        }
    };
    const auto destroyImageResources = [&]() {
        destroyStagingResources();
        if (image != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImage(impl.device, image, nullptr);
            image = VK_NULL_HANDLE;
        }
        impl.FreePooledMemory(imageAllocation);
    };
    if (uploadBytes != 0U) {
        VkBufferCreateInfo stagingInfo{};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = uploadBytes;
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (impl.vk.vkCreateBuffer(impl.device, &stagingInfo, nullptr, &stagingBuffer) != VK_SUCCESS) {
            destroyImageResources();
            return fail("vkCreateBuffer failed for the staging upload");
        }
        VkMemoryRequirements stagingRequirements{};
        impl.vk.vkGetBufferMemoryRequirements(impl.device, stagingBuffer, &stagingRequirements);
        const std::uint32_t stagingMemoryType = impl.FindMemoryType(
            stagingRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (stagingMemoryType == UINT32_MAX) {
            destroyImageResources();
            return fail("no HOST_VISIBLE|COHERENT memory type satisfies the staging buffer");
        }
        VkMemoryAllocateInfo stagingAllocateInfo{};
        stagingAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAllocateInfo.allocationSize = stagingRequirements.size;
        stagingAllocateInfo.memoryTypeIndex = stagingMemoryType;
        if (impl.vk.vkAllocateMemory(impl.device, &stagingAllocateInfo, nullptr, &stagingMemory) != VK_SUCCESS ||
            impl.vk.vkBindBufferMemory(impl.device, stagingBuffer, stagingMemory, 0U) != VK_SUCCESS ||
            impl.vk.vkMapMemory(impl.device, stagingMemory, 0U, uploadBytes, 0U, &stagingMapped) != VK_SUCCESS ||
            stagingMapped == nullptr) {
            destroyImageResources();
            return fail("staging buffer allocation/bind/map failed");
        }
        if (desc.format == TextureFormat::RGBA8Unorm &&
            (format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_B8G8R8A8_UNORM)) {
            // The RHI's RGBA8 initial-data contract is R,G,B,A byte order (GL parity). When the
            // swapchain-format allocation picked the B,G,R,A family (SwiftShader's pick, and
            // the most common desktop surface class), swizzle host bytes here in the copy
            // path; the same code already exists in the present-side readback.
            auto* dst = static_cast<std::byte*>(stagingMapped);
            const auto* src = initialData.data();
            const std::size_t texelCount = initialData.size() / 4U;
            for (std::size_t texel = 0; texel < texelCount; ++texel) {
                dst[texel * 4U + 0U] = src[texel * 4U + 2U]; // blue channel to slot 0
                dst[texel * 4U + 1U] = src[texel * 4U + 1U];
                dst[texel * 4U + 2U] = src[texel * 4U + 0U]; // red channel to slot 2
                dst[texel * 4U + 3U] = src[texel * 4U + 3U];
            }
        } else {
            std::memcpy(stagingMapped, initialData.data(), initialData.size());
        }
        impl.vk.vkUnmapMemory(impl.device, stagingMemory);
        stagingMapped = nullptr;
    }

    // One-shot transfer submission on the present queue (graphics queues accept transfer
    // commands; SwiftShader exposes a unified family, and the device already submits every
    // legal command type there), then a full-idle wait so the returned texture is ready.
    VkCommandBufferAllocateInfo commandAllocateInfo{};
    commandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandAllocateInfo.commandPool = impl.commandPool;
    commandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandAllocateInfo.commandBufferCount = 1U;
    VkCommandBuffer transferCommands = VK_NULL_HANDLE;
    if (impl.vk.vkAllocateCommandBuffers(impl.device, &commandAllocateInfo, &transferCommands) != VK_SUCCESS ||
        transferCommands == VK_NULL_HANDLE) {
        destroyImageResources();
        return fail("vkAllocateCommandBuffers failed for the upload submission");
    }
    VkCommandBufferBeginInfo transferBegin{};
    transferBegin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    transferBegin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (impl.vk.vkBeginCommandBuffer(transferCommands, &transferBegin) != VK_SUCCESS) {
        impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &transferCommands);
        destroyImageResources();
        return fail("vkBeginCommandBuffer failed for the upload submission");
    }
    VkImageMemoryBarrier toTransferDst{};
    toTransferDst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransferDst.srcAccessMask = 0U;
    toTransferDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransferDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransferDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransferDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransferDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransferDst.image = image;
    toTransferDst.subresourceRange = {aspect, 0U, desc.mipLevels, 0U, desc.arrayLayers};
    if (uploadBytes != 0U) {
        impl.vk.vkCmdPipelineBarrier(transferCommands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                     1U, &toTransferDst);
        // Tier 2.3: one region per (level, layer) — level-major, matching the upload contract
        // (all layers of L0, then all of L1…). Cube faces upload in CubemapFace order.
        // The vector was reserved before image acquisition, so push_back cannot throw after
        // acquire (preserving the old stack array's guarantee). Offsets are block-aware for
        // BC, ETC2, and ASTC uploads as well as texel-based formats.
        TextureMipExtent mipExtent{desc.width, desc.height};
        for (std::uint32_t level = 0U; level < desc.mipLevels; ++level) {
            for (std::uint32_t layer = 0U; layer < desc.arrayLayers; ++layer) {
                VkBufferImageCopy copyRegion{};
                copyRegion.bufferOffset = mipUploadOffsets[level] + mipLevelBytes[level] * layer;
                copyRegion.bufferRowLength = 0U; // tightly packed, matching the upload contract
                copyRegion.bufferImageHeight = 0U; // zero means use the extent/block geometry
                copyRegion.imageSubresource = {aspect, level, layer, 1U};
                copyRegion.imageOffset = {0, 0, 0};
                // A volume level copies all of its slices in one region (slice-major bytes).
                copyRegion.imageExtent = {mipExtent.width, mipExtent.height,
                                          isVolume ? GetTextureMipDepth(desc.depth, level) : 1U};
                copyRegions.push_back(copyRegion);
            }
            mipExtent.width = mipExtent.width > 1U ? mipExtent.width / 2U : 1U;
            mipExtent.height = mipExtent.height > 1U ? mipExtent.height / 2U : 1U;
        }
        impl.vk.vkCmdCopyBufferToImage(transferCommands, stagingBuffer, image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<std::uint32_t>(copyRegions.size()),
                                       copyRegions.data());
    }
    VkImageMemoryBarrier toFinal{};
    toFinal.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toFinal.srcAccessMask = uploadBytes != 0U ? static_cast<VkAccessFlags>(VK_ACCESS_TRANSFER_WRITE_BIT)
                                               : VkAccessFlags{0U};
    toFinal.dstAccessMask = (finalLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                                ? VK_ACCESS_SHADER_READ_BIT
                                : (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    toFinal.oldLayout =
        uploadBytes != 0U ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    toFinal.newLayout = finalLayout;
    toFinal.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toFinal.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toFinal.image = image;
    toFinal.subresourceRange = {aspect, 0U, desc.mipLevels, 0U, desc.arrayLayers};
    const VkPipelineStageFlags finalStage =
        finalLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
            : VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    impl.vk.vkCmdPipelineBarrier(transferCommands,
                                 uploadBytes != 0U ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                                   : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 finalStage, 0U, 0U, nullptr, 0U, nullptr, 1U, &toFinal);
    bool uploadSubmitted = true;
    if (impl.vk.vkEndCommandBuffer(transferCommands) != VK_SUCCESS) {
        uploadSubmitted = false;
    } else {
        VkSubmitInfo transferSubmit{};
        transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        transferSubmit.commandBufferCount = 1U;
        transferSubmit.pCommandBuffers = &transferCommands;
        if (impl.vk.vkQueueSubmit(impl.presentQueue, 1U, &transferSubmit, VK_NULL_HANDLE) != VK_SUCCESS ||
            impl.vk.vkQueueWaitIdle(impl.presentQueue) != VK_SUCCESS) {
            uploadSubmitted = false;
        }
    }
    impl.vk.vkFreeCommandBuffers(impl.device, impl.commandPool, 1U, &transferCommands);
    if (!uploadSubmitted) {
        destroyImageResources();
        return fail("the one-shot upload submission failed");
    }
    destroyStagingResources();

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    // Tier 2.3: cubes sample through a CUBE view, arrays through 2D_ARRAY, 2D unchanged.
    viewInfo.viewType = desc.type == TextureType::Cubemap          ? VK_IMAGE_VIEW_TYPE_CUBE
                        : desc.type == TextureType::Texture2DArray ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                        : isVolume                                    ? VK_IMAGE_VIEW_TYPE_3D
                                                                      : VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = sampledFormat;
    viewInfo.subresourceRange = {desc.format == TextureFormat::Depth24Stencil8
                                     ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT)
                                     : aspect,
                                 0U, desc.mipLevels, 0U, desc.arrayLayers};
    VkImageView view = VK_NULL_HANDLE;
    if (impl.vk.vkCreateImageView(impl.device, &viewInfo, nullptr, &view) != VK_SUCCESS ||
        view == VK_NULL_HANDLE) {
        destroyImageResources();
        return fail("vkCreateImageView failed for the texture");
    }
    VkImageView attachmentView = VK_NULL_HANDLE;
    // Only render-target-capable textures carry an attachment view (volumes and textures created
    // without TextureUsage::RenderTarget are refused at BeginRenderPass, so they need none).
    if (!IsTextureFormatCompressed(desc.format) && !isVolume &&
        HasTextureUsage(effectiveUsage, TextureUsage::RenderTarget)) {
        viewInfo.format = attachmentFormat; // the view dynamic rendering attaches (pipeline contract)
        viewInfo.subresourceRange.aspectMask = aspect;
        viewInfo.subresourceRange.levelCount = 1U; // render-target attachment is always level 0
        viewInfo.subresourceRange.layerCount = 1U; // …and always layer 0 (deeper layers attach
                                                   // via the Tier 2.3 layer cache)
        if (impl.vk.vkCreateImageView(impl.device, &viewInfo, nullptr, &attachmentView) != VK_SUCCESS ||
            attachmentView == VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, view, nullptr);
            destroyImageResources();
            return fail("vkCreateImageView failed for the texture's attachment view");
        }
    }
    // Storage-image descriptors address one mip level. RGBA8 uses the R8G8B8A8_UNORM view
    // required by SPIR-V's rgba8 qualifier; other storage-capable formats use their native
    // format. Create a dedicated level-0 view when an alias is needed or the sampled view spans
    // multiple mips, keeping sampled chains intact without exposing a multi-level storage view.
    VkImageView storageView = VK_NULL_HANDLE;
    const bool storageViewNeeded =
        HasTextureUsage(effectiveUsage, TextureUsage::Storage) &&
        ((desc.format == TextureFormat::RGBA8Unorm &&
          (desc.mipLevels > 1U || sampledFormat != VK_FORMAT_R8G8B8A8_UNORM)) ||
         (desc.format == TextureFormat::RGBA16Float && desc.mipLevels > 1U));
    if (storageViewNeeded) {
        viewInfo.format = desc.format == TextureFormat::RGBA8Unorm
                              ? VK_FORMAT_R8G8B8A8_UNORM
                              : format;
        viewInfo.subresourceRange.levelCount = 1U;
        // Storage views stay single-layer 2D (layered storage images are out of Tier 2.3
        // scope — the bind-time fallback below keeps them out of storage slots entirely).
        viewInfo.subresourceRange.layerCount = 1U;
        if (impl.vk.vkCreateImageView(impl.device, &viewInfo, nullptr, &storageView) != VK_SUCCESS ||
            storageView == VK_NULL_HANDLE) {
            if (attachmentView != VK_NULL_HANDLE) {
                impl.vk.vkDestroyImageView(impl.device, attachmentView, nullptr);
            }
            if (view != VK_NULL_HANDLE) {
                impl.vk.vkDestroyImageView(impl.device, view, nullptr);
            }
            destroyImageResources();
            return fail("vkCreateImageView failed for the texture's level-0 storage view");
        }
    }

    // Match OpenGL's linear texel filtering and trilinear mip interpolation; the explicit
    // maxLod prevents the sampler from addressing levels outside this texture's declared chain.
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.minLod = 0.0F;
    samplerInfo.maxLod = static_cast<float>(desc.mipLevels - 1U);
    samplerInfo.maxAnisotropy = 1.0F;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    VkSampler sampler = VK_NULL_HANDLE;
    if (impl.vk.vkCreateSampler(impl.device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS ||
        sampler == VK_NULL_HANDLE) {
        if (storageView != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, storageView, nullptr);
        }
        if (attachmentView != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, attachmentView, nullptr);
        }
        if (view != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, view, nullptr);
        }
        destroyImageResources();
        return fail("vkCreateSampler failed for the texture");
    }

    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.textures.emplace(handleValue,
        Impl::TextureRecord{image, imageAllocation, view, attachmentView, storageView,
                                  sampler, format, attachmentFormat, desc, finalLayout, false, {}});
    return TextureHandle{handleValue};
}

SamplerHandle VulkanRenderDevice::CreateSampler(const SamplerDesc& desc) {
    Impl& impl = *m_impl;
    if (!impl.usable) {
        AE_WARNING("VulkanRenderDevice::CreateSampler: device is not usable");
        return kInvalidSamplerHandle;
    }
    if (!IsSamplerDescValid(desc)) {
        AE_WARNING("VulkanRenderDevice::CreateSampler: malformed sampler descriptor");
        return kInvalidSamplerHandle;
    }
    // Anisotropy resolves here, once: unsupported devices and above-limit requests both land
    // on a clamped value (warn-once), never a creation failure — the interface contract.
    float anisotropy = 1.0F;
    if (desc.maxAnisotropy > 1.0F) {
        if (!impl.samplerAnisotropyEnabled) {
            impl.WarnOnce(Impl::kWarnedSamplerAnisoClamped,
                "CreateSampler: device lacks samplerAnisotropy; anisotropy clamps to 1.0");
        } else {
            anisotropy = std::min(desc.maxAnisotropy, impl.maxSamplerAnisotropy);
            if (anisotropy < desc.maxAnisotropy) {
                impl.WarnOnce(Impl::kWarnedSamplerAnisoClamped,
                    "CreateSampler: anisotropy above the device limit; clamped");
            }
        }
    }
    const auto toFilter = [](const SamplerFilter filter) noexcept {
        return filter == SamplerFilter::Point ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    };
    const auto toWrap = [](const SamplerWrap wrap) noexcept {
        switch (wrap) {
            case SamplerWrap::Repeat:         return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            case SamplerWrap::MirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case SamplerWrap::ClampToEdge:    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        }
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; // unreachable; desc was validated
    };
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = toFilter(desc.magFilter);
    samplerInfo.minFilter = toFilter(desc.minFilter);
    samplerInfo.mipmapMode = desc.mipMode == SamplerMipMode::Point
        ? VK_SAMPLER_MIPMAP_MODE_NEAREST
        : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.addressModeU = toWrap(desc.wrapU);
    samplerInfo.addressModeV = toWrap(desc.wrapV);
    samplerInfo.addressModeW = toWrap(desc.wrapW);
    samplerInfo.mipLodBias = 0.0F;
    samplerInfo.anisotropyEnable = anisotropy > 1.0F ? VK_TRUE : VK_FALSE;
    samplerInfo.maxAnisotropy = anisotropy;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.minLod = 0.0F;
    // MipMode::None pins level 0 (Vulkan has no "no mips" mode — maxLod 0 selects it); a bound
    // sampler never knows its textures' chain lengths, so anything else takes the same wide
    // ceiling as the M2f fixed sampler.
    samplerInfo.maxLod = desc.mipMode == SamplerMipMode::None ? 0.0F : 32.0F;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; // no border knob in v1 (see SamplerWrap)
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    VkSampler sampler = VK_NULL_HANDLE;
    if (impl.vk.vkCreateSampler(impl.device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS ||
        sampler == VK_NULL_HANDLE) {
        AE_WARNING("VulkanRenderDevice::CreateSampler: vkCreateSampler failed");
        return kInvalidSamplerHandle;
    }
    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.samplers.emplace(handleValue, Impl::SamplerRecord{sampler, desc});
    return SamplerHandle{handleValue};
}

bool VulkanRenderDevice::SupportsTextureFormat(const TextureFormat format,
                                                      const TextureColorSpace colorSpace) const noexcept {
    if (m_impl == nullptr || !m_impl->usable || m_impl->physicalDevice == VK_NULL_HANDLE ||
        GetTextureFormatBlockInfo(format).bytes == 0U) {
        return false;
    }
    switch (colorSpace) {
        case TextureColorSpace::Linear:
            break;
        case TextureColorSpace::Srgb:
            if (!IsTextureFormatSrgbCapable(format)) {
                return false;
            }
            break;
        default:
            return false;
    }
    if (const VkFormat nativeFormat = NativeColorFormat(format); nativeFormat != VK_FORMAT_UNDEFINED) {
        // Same gate CreateTexture applies, so "supported" and "creatable" never disagree.
        VkFormatProperties properties{};
        m_impl->vk.vkGetPhysicalDeviceFormatProperties(m_impl->physicalDevice, nativeFormat, &properties);
        return (properties.optimalTilingFeatures & kNativeColorFormatFeatures) ==
               kNativeColorFormatFeatures;
    }
    if (!IsTextureFormatCompressed(format)) {
        return true;
    }
    switch (format) {
        case TextureFormat::BC1RGB:
        case TextureFormat::BC3RGBA:
        case TextureFormat::BC7RGBA:
            if (!m_impl->textureCompressionBCEnabled) {
                return false;
            }
            break;
        case TextureFormat::ETC2RGB8:
        case TextureFormat::ETC2RGBA8:
            if (!m_impl->textureCompressionETC2Enabled) {
                return false;
            }
            break;
        case TextureFormat::ASTC4x4RGBA:
            if (!m_impl->textureCompressionASTCLdrEnabled) {
                return false;
            }
            break;
        case TextureFormat::RGBA8Unorm:
        case TextureFormat::RGBA16Float:
        case TextureFormat::Depth32Float:
        case TextureFormat::Depth24Stencil8:
        case TextureFormat::R8Unorm:
        case TextureFormat::RG8Unorm:
        case TextureFormat::R16Float:
        case TextureFormat::RG16Float:
        case TextureFormat::R32Float:
        case TextureFormat::RG32Float:
        case TextureFormat::RGBA32Float:
            return false;
    }

    VkFormat vkFormat = VK_FORMAT_UNDEFINED;
    switch (format) {
        case TextureFormat::BC1RGB:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_BC1_RGB_SRGB_BLOCK
                                                                 : VK_FORMAT_BC1_RGB_UNORM_BLOCK;
            break;
        case TextureFormat::BC3RGBA:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_BC3_SRGB_BLOCK
                                                                 : VK_FORMAT_BC3_UNORM_BLOCK;
            break;
        case TextureFormat::BC7RGBA:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_BC7_SRGB_BLOCK
                                                                 : VK_FORMAT_BC7_UNORM_BLOCK;
            break;
        case TextureFormat::ETC2RGB8:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK
                                                                 : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
            break;
        case TextureFormat::ETC2RGBA8:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK
                                                                 : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
            break;
        case TextureFormat::ASTC4x4RGBA:
            vkFormat = colorSpace == TextureColorSpace::Srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK
                                                                 : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
            break;
        case TextureFormat::RGBA8Unorm:
        case TextureFormat::RGBA16Float:
        case TextureFormat::Depth32Float:
        case TextureFormat::Depth24Stencil8:
        case TextureFormat::R8Unorm:
        case TextureFormat::RG8Unorm:
        case TextureFormat::R16Float:
        case TextureFormat::RG16Float:
        case TextureFormat::R32Float:
        case TextureFormat::RG32Float:
        case TextureFormat::RGBA32Float:
            return false;
    }
    if (vkFormat == VK_FORMAT_UNDEFINED) {
        return false;
    }
    VkFormatProperties properties{};
    m_impl->vk.vkGetPhysicalDeviceFormatProperties(m_impl->physicalDevice, vkFormat, &properties);
    constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                               VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                               VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (properties.optimalTilingFeatures & required) == required;
}

void VulkanRenderDevice::DestroyTexture(const TextureHandle texture) {
    Impl& impl = *m_impl;
    const auto found = impl.textures.find(texture.value);
    if (found == impl.textures.end()) {
        // Safe no-op for invalid/already-destroyed handles, matching the interface contract
        // and the GL backend's logged-but-tolerant destruction policy.
        return;
    }
    const std::uint32_t destroyedValue = texture.value;
    if (const std::uint32_t bindlessSlot = impl.bindlessTable.FindSlot(texture);
        bindlessSlot != kInvalidBindlessTextureIndex) {
        UnregisterBindlessTexture(bindlessSlot);
    }
    const bool allIdle = impl.AreAllFrameSlotsIdle();
    const std::uint64_t retireEpoch = allIdle ? 0ULL : impl.ComputeSafeRetireEpoch();
    std::vector<VkDescriptorSet> retiredDescriptorSets;

    // Invalidate every cached descriptor set that mentions this texture: after destruction
    // their image views dangle, and rebinding a stale set would be undefined.
    for (auto& [pipelineValue, record] : impl.pipelines) {
        (void)pipelineValue;
        for (auto cacheIt = record.cachedTextureSets.begin();
             cacheIt != record.cachedTextureSets.end();) {
            const auto mentioned = record.cachedTextureTextures.find(cacheIt->first);
            if (mentioned != record.cachedTextureTextures.end() &&
                std::find(mentioned->second.begin(), mentioned->second.end(), destroyedValue) !=
                    mentioned->second.end()) {
                for (std::uint32_t s = 0U; s < record.descriptorSetLayoutCount; ++s) {
                    if (cacheIt->second[s] != VK_NULL_HANDLE) {
                        if (allIdle && impl.descriptorPool != VK_NULL_HANDLE &&
                            impl.vk.vkFreeDescriptorSets != nullptr) {
                            (void)impl.vk.vkFreeDescriptorSets(impl.device, impl.descriptorPool, 1U,
                                                               &cacheIt->second[s]);
                        } else {
                            retiredDescriptorSets.push_back(cacheIt->second[s]);
                        }
                    }
                }
                record.cachedTextureTextures.erase(mentioned);
                record.cachedStorageBuffers.erase(cacheIt->first);
                record.cachedUniformBuffers.erase(cacheIt->first);
                record.cachedTextureSamplers.erase(cacheIt->first);
                cacheIt = record.cachedTextureSets.erase(cacheIt);
            } else {
                ++cacheIt;
            }
        }
    }

    if (allIdle) {
        if (found->second.sampler != VK_NULL_HANDLE) {
            impl.vk.vkDestroySampler(impl.device, found->second.sampler, nullptr);
        }
        if (found->second.storageView != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, found->second.storageView, nullptr);
        }
        if (found->second.attachmentView != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, found->second.attachmentView, nullptr);
        }
        for (const auto& [layer, layerView] : found->second.layerAttachmentViews) {
            (void)layer;
            if (layerView != VK_NULL_HANDLE) {
                impl.vk.vkDestroyImageView(impl.device, layerView, nullptr);
            }
        }
        if (found->second.view != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImageView(impl.device, found->second.view, nullptr);
        }
        if (found->second.image != VK_NULL_HANDLE) {
            impl.vk.vkDestroyImage(impl.device, found->second.image, nullptr);
        }
        impl.FreePooledMemory(found->second.allocation);
        impl.textures.erase(found);
        return;
    }

    Impl::RetiredTexture retired{};
    retired.retireAfterEpoch = retireEpoch;
    retired.sampler = found->second.sampler;
    retired.storageView = found->second.storageView;
    retired.attachmentView = found->second.attachmentView;
    for (const auto& [layer, layerView] : found->second.layerAttachmentViews) {
        (void)layer;
        if (layerView != VK_NULL_HANDLE) {
            retired.extraViews.push_back(layerView);
        }
    }
    retired.view = found->second.view;
    retired.image = found->second.image;
    retired.allocation = found->second.allocation;
    retired.descriptorSets = std::move(retiredDescriptorSets);
    impl.frameSlots[impl.currentFrameSlot].retiredTextures.push_back(std::move(retired));
    impl.textures.erase(found);
}

void VulkanRenderDevice::DestroySampler(const SamplerHandle sampler) {
    Impl& impl = *m_impl;
    const auto found = impl.samplers.find(sampler.value);
    if (found == impl.samplers.end()) {
        // Safe no-op for invalid/already-destroyed handles, matching the interface contract
        // and the GL backend's logged-but-tolerant destruction policy.
        return;
    }
    const std::uint32_t destroyedValue = sampler.value;
    const bool allIdle = impl.AreAllFrameSlotsIdle();
    const std::uint64_t retireEpoch = allIdle ? 0ULL : impl.ComputeSafeRetireEpoch();
    std::vector<VkDescriptorSet> retiredDescriptorSets;

    // Same invalidation DestroyTexture runs: cached sets mentioning this sampler dangle
    // after vkDestroySampler, so they are retired/freed and rebuilt on next use.
    for (auto& [pipelineValue, record] : impl.pipelines) {
        (void)pipelineValue;
        for (auto cacheIt = record.cachedTextureSets.begin();
             cacheIt != record.cachedTextureSets.end();) {
            const auto mentioned = record.cachedTextureSamplers.find(cacheIt->first);
            if (mentioned != record.cachedTextureSamplers.end() &&
                std::find(mentioned->second.begin(), mentioned->second.end(), destroyedValue) !=
                    mentioned->second.end()) {
                for (std::uint32_t s = 0U; s < record.descriptorSetLayoutCount; ++s) {
                    if (cacheIt->second[s] != VK_NULL_HANDLE) {
                        if (allIdle && impl.descriptorPool != VK_NULL_HANDLE &&
                            impl.vk.vkFreeDescriptorSets != nullptr) {
                            (void)impl.vk.vkFreeDescriptorSets(impl.device, impl.descriptorPool, 1U,
                                                               &cacheIt->second[s]);
                        } else {
                            retiredDescriptorSets.push_back(cacheIt->second[s]);
                        }
                    }
                }
                record.cachedTextureSamplers.erase(mentioned);
                record.cachedTextureTextures.erase(cacheIt->first);
                record.cachedStorageBuffers.erase(cacheIt->first);
                record.cachedUniformBuffers.erase(cacheIt->first);
                cacheIt = record.cachedTextureSets.erase(cacheIt);
            } else {
                ++cacheIt;
            }
        }
    }

    if (allIdle) {
        if (found->second.sampler != VK_NULL_HANDLE) {
            impl.vk.vkDestroySampler(impl.device, found->second.sampler, nullptr);
        }
        impl.samplers.erase(found);
        return;
    }

    Impl::RetiredSampler retired{};
    retired.retireAfterEpoch = retireEpoch;
    retired.sampler = found->second.sampler;
    retired.descriptorSets = std::move(retiredDescriptorSets);
    impl.frameSlots[impl.currentFrameSlot].retiredSamplers.push_back(std::move(retired));
    impl.samplers.erase(found);
}

ShaderHandle VulkanRenderDevice::CreateShader(const ShaderDesc& desc,
                                                       std::string* outInfoLog) {
    Impl& impl = *m_impl;
    const auto fail = [outInfoLog](std::string reason) {
        AE_WARNING("VulkanRenderDevice::CreateShader: {}", reason);
        if (outInfoLog != nullptr) {
            *outInfoLog = std::move(reason);
        }
        return kInvalidShaderHandle;
    };
    if (!impl.usable) {
        return fail("device is not usable");
    }
    // Geometry remains unsupported: the device feature, reflection and stage visibility paths
    // are not enabled here. The common optional pipeline slot must not silently drop the stage.
    if (!IsShaderStageValid(desc.stage) || desc.stage == ShaderStage::Geometry) {
        return fail("only Vertex/Fragment/Compute stages are supported (Geometry needs a future slice)");
    }
    if (desc.entryPointName.empty()) {
        return fail("entry point name must not be empty");
    }
    // Contract: `sourceCode` carries SPIR-V BYTECODE as raw bytes (little-endian words),
    // never GLSL source text — unlike GlRenderDevice, which compiles GLSL with the
    // driver's compiler. GLSL->SPIR-V cross-compilation is a separately tracked ROADMAP item
    // (shader toolchain); until then, Vulkan callers pass pre-compiled SPIR-V. Validation:
    // word alignment + the little-endian SPIR-V magic in the first word.
    constexpr std::uint32_t kSpirvMagicLe = 0x07230203U;
    if (desc.sourceCode.size() < 4U || (desc.sourceCode.size() % 4U) != 0U) {
        return fail("sourceCode does not look like SPIR-V bytecode (size must be a nonzero "
                    "multiple of 4 bytes); the Vulkan backend takes SPIR-V, not GLSL text");
    }
    std::uint32_t magic = 0;
    std::memcpy(&magic, desc.sourceCode.data(), sizeof(magic));
    if (magic != kSpirvMagicLe) {
        return fail("sourceCode lacks the SPIR-V magic word (0x07230203 LE); the Vulkan "
                    "backend takes SPIR-V bytecode, not GLSL text");
    }
    VkShaderModuleCreateInfo moduleInfo{};
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = desc.sourceCode.size();
    moduleInfo.pCode = reinterpret_cast<const std::uint32_t*>(desc.sourceCode.data());
    VkShaderModule shaderModule = VK_NULL_HANDLE;
    if (impl.vk.vkCreateShaderModule(impl.device, &moduleInfo, nullptr, &shaderModule) != VK_SUCCESS ||
        shaderModule == VK_NULL_HANDLE) {
        return fail("vkCreateShaderModule rejected the SPIR-V module");
    }
    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.shaders.emplace(handleValue,
        Impl::ShaderRecord{shaderModule, desc.stage, desc.entryPointName, desc.sourceCode});
    return ShaderHandle{handleValue};
}

void VulkanRenderDevice::DestroyShader(const ShaderHandle shader) {
    Impl& impl = *m_impl;
    const auto found = impl.shaders.find(shader.value);
    if (found == impl.shaders.end()) {
        return; // safe no-op for invalid/already-destroyed handles, per interface contract
    }
    // A pipeline referencing this module may still be mid-replay: drain before destroying.
    (void)impl.vk.vkQueueWaitIdle(impl.presentQueue);
    impl.vk.vkDestroyShaderModule(impl.device, found->second.module, nullptr);
    impl.shaders.erase(found);
}

PipelineHandle VulkanRenderDevice::CreatePipeline(const PipelineDesc& desc,
                                                           std::string* outInfoLog) {
    Impl& impl = *m_impl;
    const auto fail = [outInfoLog](std::string reason) {
        AE_WARNING("VulkanRenderDevice::CreatePipeline: {}", reason);
        if (outInfoLog != nullptr) {
            *outInfoLog = std::move(reason);
        }
        return kInvalidPipelineHandle;
    };
    if (desc.geometryShader != kInvalidShaderHandle) {
        return fail("geometry shader pipelines are unsupported by this Vulkan backend");
    }
    if (!impl.usable) {
        return fail("device is not usable");
    }
    const auto vertexFound = impl.shaders.find(desc.vertexShader.value);
    const auto fragmentFound = impl.shaders.find(desc.fragmentShader.value);
    if (vertexFound == impl.shaders.end() || fragmentFound == impl.shaders.end()) {
        return fail("vertex/fragment shader handles do not reference live shaders");
    }
    if (vertexFound->second.stage != ShaderStage::Vertex ||
        fragmentFound->second.stage != ShaderStage::Fragment) {
        return fail("shader handles bound to the wrong stages");
    }
    if (!IsVertexLayoutValid(desc.vertexLayout) ||
        !IsVertexLayoutWithinStride(desc.vertexLayout, desc.vertexStride) ||
        !IsPrimitiveTopologyValid(desc.topology) || !IsPipelineBlendModeValid(desc.blendMode) ||
        !IsCullModeValid(desc.cullMode) || !IsFrontFaceValid(desc.frontFace) ||
        !IsFillModeValid(desc.fillMode) || !IsDepthCompareValid(desc.depthCompare) ||
        !IsStencilStateValid(desc.stencil)) {
        return fail("malformed pipeline descriptor (vertex layout/stride, topology, blend mode, or rasterizer state)");
    }
    if (desc.stencil.enabled && !impl.useDynamicRendering) {
        return fail("stencil pipelines require the dynamic-rendering depth/stencil attachment path");
    }
    if (desc.stencil.enabled && impl.depthStencilFormat == VK_FORMAT_UNDEFINED) {
        return fail("stencil pipelines need a packed depth/stencil attachment format and this device "
                    "advertises neither D24_UNORM_S8_UINT nor D32_SFLOAT_S8_UINT");
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexFound->second.module;
    stages[0].pName = vertexFound->second.entryPoint.c_str();
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentFound->second.module;
    stages[1].pName = fragmentFound->second.entryPoint.c_str();

    // Vertex input: attribute location = index in desc.vertexLayout (matching GlRenderDevice's
    // glVertexAttribPointer layout-location upper pathology — the RHI semantics carry the meaning;
    // the Vulkan shader is bound positionally by layout(loc=<index>)).
    std::vector<VkVertexInputAttributeDescription> attributes(desc.vertexLayout.size());
    for (std::size_t index = 0; index < desc.vertexLayout.size(); ++index) {
        VkFormat format = VK_FORMAT_UNDEFINED;
        switch (desc.vertexLayout[index].format) {
            case VertexAttributeFormat::Float2: format = VK_FORMAT_R32G32_SFLOAT; break;
            case VertexAttributeFormat::Float3: format = VK_FORMAT_R32G32B32_SFLOAT; break;
            case VertexAttributeFormat::Float4: format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
            case VertexAttributeFormat::UByte4Norm: format = VK_FORMAT_R8G8B8A8_UNORM; break;
            case VertexAttributeFormat::UShort4: format = VK_FORMAT_R16G16B16A16_UINT; break;
            case VertexAttributeFormat::UInt4: format = VK_FORMAT_R32G32B32A32_UINT; break;
            case VertexAttributeFormat::Short2Norm: format = VK_FORMAT_R16G16_SNORM; break;
            case VertexAttributeFormat::Half2: format = VK_FORMAT_R16G16_SFLOAT; break;
            case VertexAttributeFormat::Half4: format = VK_FORMAT_R16G16B16A16_SFLOAT; break;
        }
        attributes[index].location = static_cast<std::uint32_t>(index);
        attributes[index].binding = 0U;
        attributes[index].format = format;
        attributes[index].offset = desc.vertexLayout[index].offset;
    }
    VkVertexInputBindingDescription binding{};
    binding.binding = 0U;
    binding.stride = desc.vertexStride;
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1U;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    vertexInput.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    // desc.topology passed IsPrimitiveTopologyValid above, so only the RHI modes arrive.
    switch (desc.topology) {
        case PrimitiveTopology::Lines:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            break;
        case PrimitiveTopology::Points:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            break;
        case PrimitiveTopology::LineStrip:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
            break;
        case PrimitiveTopology::TriangleStrip:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            break;
        case PrimitiveTopology::Triangles:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            break;
    }
    assembly.primitiveRestartEnable = VK_FALSE;

    // Viewport/scissor are DYNAMIC (set once per frame inside Present): the swapchain
    // render pass owns pixel coverage, never an individual pipeline.
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1U;
    viewportState.scissorCount = 1U;
    constexpr VkDynamicState kDynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2U;
    dynamicState.pDynamicStates = kDynamicStates;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    // Tier 2.1: rasterizer state threads from the desc (defaults reproduce these pre-2.1 values).
    if (desc.fillMode == FillMode::Wireframe && !impl.fillModeNonSolidEnabled) {
        impl.WarnOnce(Impl::kWarnedWireframeFallback,
                      "CreatePipeline: physical device lacks fillModeNonSolid; "
                      "falling back to FillMode::Solid");
        rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    } else {
        rasterizer.polygonMode = ToVkFillMode(desc.fillMode);
    }
    rasterizer.cullMode = ToVkCullMode(desc.cullMode);
    rasterizer.frontFace = ToVkFrontFace(desc.frontFace);
    rasterizer.depthBiasEnable = desc.depthBiasEnabled ? VK_TRUE : VK_FALSE;
    rasterizer.depthBiasConstantFactor = desc.depthBiasConstantFactor;
    rasterizer.depthBiasSlopeFactor = desc.depthBiasSlopeFactor;
    rasterizer.depthBiasClamp = 0.0F; // the RHI has no clamp knob; Vulkan still needs SOME value
    rasterizer.lineWidth = 1.0F;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    // M2b: the swapchain render pass now carries a real depth attachment, so the RHI's two
    // depth flags bind exactly as they do in GlRenderDevice. Tier 2.1: the compare op threads
    // from the desc — Less is the unified default, matching GL's effective behavior (GL never
    // calls glDepthFunc, so the context default LESS rules; the old claim that LESS_OR_EQUAL
    // matched GL was wrong).
    depthStencil.depthTestEnable = desc.depthTestEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthWriteEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = ToVkDepthCompare(desc.depthCompare);
    depthStencil.stencilTestEnable = desc.stencil.enabled ? VK_TRUE : VK_FALSE;
    depthStencil.front = ToVkStencilState(desc.stencil.front);
    depthStencil.back = ToVkStencilState(desc.stencil.back);

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    switch (desc.blendMode) {
        case PipelineBlendMode::Opaque:
            break; // blendEnable stays false
        case PipelineBlendMode::SourceAlphaOver:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case PipelineBlendMode::Additive: // GL contract: glBlendFunc(GL_ONE, GL_ONE)
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            break;
        case PipelineBlendMode::Multiply: // GL contract: glBlendFunc(GL_DST_COLOR, GL_ZERO)
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            // Alpha: GL's one-call blend function applies the same factors to alpha; mirror it
            // exactly (dst alpha *= src alpha channel behavior of GL_DST_COLOR/GL_ZERO on A is
            // documented-modeled as keep-destination for a color-only render pass).
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            break;
        case PipelineBlendMode::PremultipliedAlpha: // GL: glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case PipelineBlendMode::Subtractive: // GL: glBlendFunc(GL_SRC_ALPHA, GL_ONE) + REVERSE_SUBTRACT
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            // dst - src*srcA, the reverse of the additive pair above. Left as ADD the same
            // factors would brighten instead of darken, which is the failure a shared equation
            // default would produce. Alpha takes the same equation as colour, not a separate
            // "over" rule, because GL's one-call glBlendFunc/glBlendEquation pair applies to both
            // channels and the two backends have to composite identically.
            blendAttachment.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
            break;
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = 1U; // color-only M2a render pass: exactly one attachment
    colorBlend.pAttachments = &blendAttachment;

    // --- M2b reflection: SPIR-V resource layout -> descriptor-set layout + push ranges --------
    Impl::PipelineRecord record;
    {
        struct StageModule {
            const Impl::ShaderRecord* record;
            VkShaderStageFlagBits flag;
        };
        const StageModule stageModules[2] = {
            {&vertexFound->second, VK_SHADER_STAGE_VERTEX_BIT},
            {&fragmentFound->second, VK_SHADER_STAGE_FRAGMENT_BIT},
        };
        using SetBindingKey = std::pair<std::uint32_t, std::uint32_t>;
        std::map<SetBindingKey, UniformBlockRef> blocksByBinding; // sorted by (set, binding)
        std::map<SetBindingKey, TextureSlotRef> textureSlotsByBinding; // same ordering rule
        std::map<SetBindingKey, StorageSlotRef> storageSlotsByBinding; // M2f, same rule
        std::map<SetBindingKey, SamplerSlotRef> samplerSlotsByBinding; // M2f, same rule
        // NOTE: members are extracted into an owning vector IMMEDIATELY — the SPIRV-Reflect
        // block pointers dangle the moment spvReflectDestroyShaderModule() runs at the end of
        // each stage's scope (a copied SpvReflectBlockVariable keeps a borrowed members
        // pointer). Storing the member list itself is the safe pattern.
        struct PushRange {
            std::uint32_t offset = 0U;
            std::uint32_t size = 0U;
            VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
            std::vector<UniformMemberRef> members;
        };
        std::vector<PushRange> pushRanges;
        bool reflectionFailed = false;
        std::string reflectionError;
        for (const StageModule& stageModule : stageModules) {
            SpvReflectShaderModule reflection{};
            if (spvReflectCreateShaderModule(stageModule.record->spirvBytes.size(),
                                             stageModule.record->spirvBytes.data(),
                                             &reflection) != SPV_REFLECT_RESULT_SUCCESS) {
                reflectionError = "SPIRV-Reflect could not parse a shader module";
                reflectionFailed = true;
                break;
            }
            std::uint32_t bindingCount = 0;
            spvReflectEnumerateDescriptorBindings(&reflection, &bindingCount, nullptr);
            std::vector<SpvReflectDescriptorBinding*> bindings(bindingCount);
            spvReflectEnumerateDescriptorBindings(&reflection, &bindingCount, bindings.data());
            for (const SpvReflectDescriptorBinding* binding : bindings) {
                if (binding->set >= kMaxDescriptorSets) {
                    reflectionError = "SPIR-V uses descriptor set " + std::to_string(binding->set) +
                        " — exceeds the RHI's 4-set limit (sets 0..3)";
                    reflectionFailed = true;
                    break;
                }
                const SetBindingKey setBindingKey{binding->set, binding->binding};
                // M2c: combined image samplers bind through the per-tuple set cache.
                // M2f: the separate SAMPLED_IMAGE form joins the same slot rule (the RHI's one
                // sampler shape is written into the pipeline's standalone SAMPLER bindings).
                // M5b: STORAGE_IMAGE joins the SAME slot space too — one ascending-(set, binding)
                // ordering across the whole texture family, each slot remembering its form.
                const bool isCombinedSampler =
                    binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                const bool isSampledImage =
                    binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                const bool isStorageImage =
                    binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                if (isCombinedSampler || isSampledImage || isStorageImage) {
                    const bool isCubemap = binding->image.dim == SpvDimCube;
                    const std::uint32_t arrayCount = binding->count > 0U ? binding->count : 1U;
                    TextureSlotRef& slot = textureSlotsByBinding[setBindingKey];
                    if (slot.stageFlags != 0U &&
                        (slot.name != (binding->name != nullptr ? binding->name : "") ||
                         slot.arrayCount != arrayCount ||
                         slot.separateSampler != isSampledImage ||
                         slot.isStorageImage != isStorageImage ||
                         slot.isCubemap != isCubemap)) {
                        reflectionError = "the same texture binding carries different names, array "
                                          "counts, or descriptor kinds (combined vs separate vs "
                                          "storage) across stages";
                        reflectionFailed = true;
                        break;
                    }
                    slot.set = binding->set;
                    slot.binding = binding->binding;
                    slot.name = binding->name != nullptr ? binding->name : "";
                    slot.arrayCount = arrayCount;
                    slot.separateSampler = isSampledImage;
                    slot.isStorageImage = isStorageImage;
                    slot.isCubemap = isCubemap;
                    slot.stageFlags |= stageModule.flag;
                    continue;
                }
                if (binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER) {
                    SamplerSlotRef& samplerSlot = samplerSlotsByBinding[setBindingKey];
                    samplerSlot.set = binding->set;
                    samplerSlot.binding = binding->binding;
                    samplerSlot.stageFlags |= stageModule.flag;
                    continue;
                }
                if (binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                    StorageSlotRef& storageSlot = storageSlotsByBinding[setBindingKey];
                    if (storageSlot.stageFlags != 0U &&
                        storageSlot.name != (binding->name != nullptr ? binding->name : "")) {
                        reflectionError = "the same storage-buffer binding carries different "
                                          "names across stages";
                        reflectionFailed = true;
                        break;
                    }
                    storageSlot.set = binding->set;
                    storageSlot.binding = binding->binding;
                    storageSlot.name = binding->name != nullptr ? binding->name : "";
                    storageSlot.stageFlags |= stageModule.flag;
                    continue;
                }
                if (binding->descriptor_type != SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                    binding->descriptor_type != SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
                    reflectionError = std::string("SPIR-V binding [") +
                        (binding->name != nullptr ? binding->name : "?") +
                        "] is not a descriptor form the RHI binds: through M5b the compute "
                        "milestone this RHI accepts uniform blocks, combined image samplers, "
                        "separate sampled-image+sampler pairs, storage buffers (SSBOs), and "
                        "storage images; any other descriptor type is not bound by this RHI";
                    reflectionFailed = true;
                    break;
                }
                UniformBlockRef& block = blocksByBinding[setBindingKey];
                if (block.size != 0U && block.size != binding->block.padded_size) {
                    reflectionError = "the same uniform binding disagrees across stages on its "
                                      "block size — inconsistent block declarations";
                    reflectionFailed = true;
                    break;
                }
                block.set = binding->set;
                block.binding = binding->binding;
                block.size = binding->block.padded_size;
                block.stageFlags |= stageModule.flag;
                std::vector<UniformMemberRef> membersFromThisStage;
                CollectBlockMembers(binding->block, stageModule.flag, -1, membersFromThisStage);
                for (UniformMemberRef& member : membersFromThisStage) {
                    bool merged = false;
                    for (UniformMemberRef& existing : block.members) {
                        if (existing.name == member.name) {
                            if (existing.offset != member.offset || existing.type != member.type) {
                                reflectionError = "uniform member [" + member.name +
                                    "] disagrees across stages on offset/type";
                                reflectionFailed = true;
                            }
                            merged = true;
                            break;
                        }
                    }
                    if (reflectionFailed) {
                        break;
                    }
                    if (!merged) {
                        block.members.push_back(std::move(member));
                    }
                }
                if (reflectionFailed) {
                    break;
                }
            }
            if (reflectionFailed) {
                spvReflectDestroyShaderModule(&reflection);
                break;
            }
            std::uint32_t pushCount = 0;
            spvReflectEnumeratePushConstantBlocks(&reflection, &pushCount, nullptr);
            std::vector<SpvReflectBlockVariable*> pushBlocks(pushCount);
            spvReflectEnumeratePushConstantBlocks(&reflection, &pushCount, pushBlocks.data());
            for (SpvReflectBlockVariable* block : pushBlocks) {
                PushRange range;
                range.offset = block->offset;
                range.size = block->padded_size != 0U ? block->padded_size : block->size;
                range.stage = stageModule.flag;
                CollectBlockMembers(*block, stageModule.flag, -1, range.members);
                pushRanges.push_back(std::move(range));
            }
            spvReflectDestroyShaderModule(&reflection);
        }
        if (reflectionFailed) {
            return fail(reflectionError);
        }

        // Uniform blocks -> one dynamic-UBO binding each, ordered by (set, binding) (order
        // matters: vkCmdBindDescriptorSets' dynamicOffsets array is indexed by set then binding).
        for (auto& [setBindingKey, block] : blocksByBinding) {
            (void)setBindingKey;
            UniformBlockRef finalBlock = std::move(block);
            const std::int32_t blockIndex = static_cast<std::int32_t>(record.uniformBlocks.size());
            for (UniformMemberRef& member : finalBlock.members) {
                member.blockIndex = blockIndex;
            }
            finalBlock.shadow.assign(finalBlock.size, std::byte{0});
            record.uniformBlocks.push_back(std::move(finalBlock));
        }
        // Texture slots: sorted by (set, binding); the RHI "slot" is the position in this list.
        for (auto& [setBindingKey, slot] : textureSlotsByBinding) {
            (void)setBindingKey;
            record.textureSlots.push_back(std::move(slot));
        }
        // M2f: storage-buffer slots and standalone sampler bindings follow the same rule.
        for (auto& [setBindingKey, slot] : storageSlotsByBinding) {
            (void)setBindingKey;
            record.storageSlots.push_back(std::move(slot));
        }
        for (auto& [setBindingKey, slot] : samplerSlotsByBinding) {
            (void)setBindingKey;
            record.samplerBindings.push_back(std::move(slot));
        }
        // Push constants: at most one block per entry point by SPIR-V rules; take the first,
        // and verify every additional range matches the same block extent across stages.
        if (!pushRanges.empty()) {
            record.pushBlock.valid = true;
            record.pushBlock.offset = pushRanges.front().offset;
            record.pushBlock.size = pushRanges.front().size;
            for (const PushRange& range : pushRanges) {
                if (range.offset != record.pushBlock.offset || range.size != record.pushBlock.size) {
                    return fail("inconsistent push-constant ranges across stages");
                }
                record.pushBlock.stageFlags |= range.stage;
                for (const UniformMemberRef& member : range.members) { // blockIndex already -1
                    bool merged = false;
                    for (UniformMemberRef& existing : record.pushBlock.members) {
                        if (existing.name == member.name) {
                            if (existing.offset != member.offset || existing.type != member.type) {
                                return fail("push-constant member [" + member.name +
                                            "] disagrees across stages on offset/type");
                            }
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) {
                        record.pushBlock.members.push_back(std::move(member));
                    }
                }
            }
            record.pushBlock.shadow.assign(record.pushBlock.size, std::byte{0});
        }
    }

    // WP5a: per-set VkDescriptorSetLayout (sets 0..maxSet, up to kMaxDescriptorSets = 4):
    // one dynamic-UBO binding per uniform block, one image binding per texture slot (combined,
    // separate sampled-image, or storage image), one STORAGE_BUFFER binding per storage slot,
    // and one SAMPLER binding per standalone sampler. Pipelines without texture/storage slots
    // allocate their static sets right here (rewritten only via tuple cache if BindUniformBuffer
    // overrides a UBO slot); tuple-bearing pipelines allocate per bound-resource-tuple sets lazily.
    std::array<VkDescriptorSetLayout, kMaxDescriptorSets> descriptorSetLayouts{
        VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    std::uint32_t descriptorSetLayoutCount = 0U;
    Impl::PipelineRecord::DescriptorSetArray descriptorSets{
        VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    const auto destroyCreatedSetLayouts = [&]() {
        for (VkDescriptorSetLayout& setLayout : descriptorSetLayouts) {
            if (setLayout != VK_NULL_HANDLE) {
                impl.vk.vkDestroyDescriptorSetLayout(impl.device, setLayout, nullptr);
                setLayout = VK_NULL_HANDLE;
            }
        }
    };
    if (!record.uniformBlocks.empty() || !record.textureSlots.empty() ||
        !record.storageSlots.empty() || !record.samplerBindings.empty()) {
        std::uint32_t maxSet = 0U;
        for (const UniformBlockRef& block : record.uniformBlocks) {
            maxSet = std::max(maxSet, block.set);
        }
        for (const TextureSlotRef& slot : record.textureSlots) {
            maxSet = std::max(maxSet, slot.set);
        }
        for (const StorageSlotRef& slot : record.storageSlots) {
            maxSet = std::max(maxSet, slot.set);
        }
        for (const SamplerSlotRef& slot : record.samplerBindings) {
            maxSet = std::max(maxSet, slot.set);
        }
        descriptorSetLayoutCount = maxSet + 1U;
        for (std::uint32_t setIndex = 0U; setIndex < descriptorSetLayoutCount; ++setIndex) {
            std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
            for (const UniformBlockRef& block : record.uniformBlocks) {
                if (block.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = block.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = block.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const TextureSlotRef& slot : record.textureSlots) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = slot.isStorageImage
                    ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                    : (slot.separateSampler ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                            : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
                layoutBinding.descriptorCount = slot.arrayCount;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const StorageSlotRef& slot : record.storageSlots) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const SamplerSlotRef& slot : record.samplerBindings) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
            setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            setLayoutInfo.bindingCount = static_cast<std::uint32_t>(layoutBindings.size());
            setLayoutInfo.pBindings = layoutBindings.empty() ? nullptr : layoutBindings.data();
            if (impl.vk.vkCreateDescriptorSetLayout(impl.device, &setLayoutInfo, nullptr,
                                                    &descriptorSetLayouts[setIndex]) != VK_SUCCESS ||
                descriptorSetLayouts[setIndex] == VK_NULL_HANDLE) {
                destroyCreatedSetLayouts();
                return fail("vkCreateDescriptorSetLayout failed");
            }
        }
        if (record.textureSlots.empty() && record.storageSlots.empty()) {
            VkDescriptorSetAllocateInfo setAllocateInfo{};
            setAllocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            setAllocateInfo.descriptorPool = impl.descriptorPool;
            setAllocateInfo.descriptorSetCount = descriptorSetLayoutCount;
            setAllocateInfo.pSetLayouts = descriptorSetLayouts.data();
            if (impl.vk.vkAllocateDescriptorSets(impl.device, &setAllocateInfo,
                                                 descriptorSets.data()) != VK_SUCCESS ||
                descriptorSets[0] == VK_NULL_HANDLE) {
                destroyCreatedSetLayouts();
                return fail("vkAllocateDescriptorSets failed (shared M2c pool exhausted?)");
            }
            // Bind the whole frame UBO once per binding; per-draw selection happens purely
            // through vkCmdBindDescriptorSets' dynamic offsets - no per-draw descriptor writes.
            // M2f: standalone SAMPLER bindings get the device's fixed sampler here — it never
            // changes, so the static-set contract ("written once, never rewritten") holds.
            std::vector<VkWriteDescriptorSet> writes;
            std::vector<VkDescriptorBufferInfo> bufferInfos(record.uniformBlocks.size());
            std::vector<VkDescriptorImageInfo> samplerInfos(record.samplerBindings.size());
            writes.reserve(record.uniformBlocks.size() + record.samplerBindings.size());
            for (std::size_t index = 0; index < record.uniformBlocks.size(); ++index) {
                VkDescriptorBufferInfo& bufferInfo = bufferInfos[index];
                bufferInfo = {};
                bufferInfo.buffer = impl.frameUbo;
                bufferInfo.offset = 0U;
                bufferInfo.range = record.uniformBlocks[index].size;
                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = descriptorSets[record.uniformBlocks[index].set];
                write.dstBinding = record.uniformBlocks[index].binding;
                write.dstArrayElement = 0U;
                write.descriptorCount = 1U;
                write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                write.pBufferInfo = &bufferInfo;
                writes.push_back(write);
            }
            for (std::size_t index = 0; index < record.samplerBindings.size(); ++index) {
                VkDescriptorImageInfo& samplerInfo = samplerInfos[index];
                samplerInfo = {};
                samplerInfo.sampler = impl.fixedSampler;
                samplerInfo.imageView = VK_NULL_HANDLE; // ignored for SAMPLER-type writes
                samplerInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = descriptorSets[record.samplerBindings[index].set];
                write.dstBinding = record.samplerBindings[index].binding;
                write.dstArrayElement = 0U;
                write.descriptorCount = 1U;
                write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                write.pImageInfo = &samplerInfo;
                writes.push_back(write);
            }
            if (!writes.empty()) {
                impl.vk.vkUpdateDescriptorSets(impl.device, static_cast<std::uint32_t>(writes.size()),
                                               writes.data(), 0U, nullptr);
            }
        }
    }

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (descriptorSetLayoutCount > 0U) {
        layoutInfo.setLayoutCount = descriptorSetLayoutCount;
        layoutInfo.pSetLayouts = descriptorSetLayouts.data();
    }
    VkPushConstantRange pushRange{};
    if (record.pushBlock.valid) {
        pushRange.stageFlags = record.pushBlock.stageFlags;
        pushRange.offset = record.pushBlock.offset;
        pushRange.size = record.pushBlock.size;
        layoutInfo.pushConstantRangeCount = 1U;
        layoutInfo.pPushConstantRanges = &pushRange;
    }
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    if (impl.vk.vkCreatePipelineLayout(impl.device, &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS ||
        pipelineLayout == VK_NULL_HANDLE) {
        destroyCreatedSetLayouts();
        return fail("vkCreatePipelineLayout failed");
    }

    // M2d: in dynamic-rendering mode the pipeline never names a VkRenderPass; instead it
    // declares the one-color(RGBA8)-plus-depth attachment contract that every rendering
    // instance it will ever join satisfies (swapchain pass or offscreen RT pass — the whole
    // reason textures here allocate in the swapchain's exact format). Classic mode is
    // byte-identical to M2c: the device render pass is bound as before.
    VkPipelineRenderingCreateInfo renderingCreateInfo{};
    renderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    renderingCreateInfo.colorAttachmentCount = 1U;
    renderingCreateInfo.pColorAttachmentFormats = &impl.swapchainFormat;
    renderingCreateInfo.depthAttachmentFormat =
        desc.stencil.enabled ? impl.depthStencilFormat : impl.depthFormat;
    renderingCreateInfo.stencilAttachmentFormat =
        desc.stencil.enabled ? impl.depthStencilFormat : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.pNext = impl.useDynamicRendering ? &renderingCreateInfo : nullptr;
    pipelineInfo.stageCount = 2U;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &assembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass =
        impl.useDynamicRendering ? VK_NULL_HANDLE : impl.renderPass;
    pipelineInfo.subpass = 0U;

    VkPipeline graphicsPipeline = VK_NULL_HANDLE;
    const VkResult pipelineResult = impl.vk.vkCreateGraphicsPipelines(
        impl.device, impl.pipelineCache, 1U, &pipelineInfo, nullptr, &graphicsPipeline);
    if (pipelineResult != VK_SUCCESS || graphicsPipeline == VK_NULL_HANDLE) {
        impl.vk.vkDestroyPipelineLayout(impl.device, pipelineLayout, nullptr);
        destroyCreatedSetLayouts();
        return fail("vkCreateGraphicsPipelines failed (driver validation error)");
    }
    // Reflection table for GetPipelineUniforms(): one entry per reflected member (UBO first,
    // then push constants), `location` is the internal resolve-table index consumed at replay.
    for (const UniformBlockRef& block : record.uniformBlocks) {
        for (const UniformMemberRef& member : block.members) {
            UniformReflection reflectionEntry{};
            reflectionEntry.name = member.name;
            reflectionEntry.type = member.type;
            reflectionEntry.location = static_cast<int>(record.reflectedUniforms.size());
            reflectionEntry.arraySize = member.arraySize;
            record.reflectedUniforms.push_back(std::move(reflectionEntry));
        }
    }
    for (const UniformMemberRef& member : record.pushBlock.members) {
        UniformReflection reflectionEntry{};
        reflectionEntry.name = member.name;
        reflectionEntry.type = member.type;
        reflectionEntry.location = static_cast<int>(record.reflectedUniforms.size());
        reflectionEntry.arraySize = member.arraySize;
        record.reflectedUniforms.push_back(std::move(reflectionEntry));
    }
    record.pipeline = graphicsPipeline;
    record.layout = pipelineLayout;
    record.descriptorSetLayouts = descriptorSetLayouts;
    record.descriptorSetLayoutCount = descriptorSetLayoutCount;
    record.descriptorSets = descriptorSets;
    record.graphicsDesc = desc;
    record.vertexEntryPoint = vertexFound->second.entryPoint;
    record.vertexSpirvBytes = vertexFound->second.spirvBytes;
    record.fragmentEntryPoint = fragmentFound->second.entryPoint;
    record.fragmentSpirvBytes = fragmentFound->second.spirvBytes;
    if (impl.useDynamicRendering) {
        Impl::PipelineRenderingKey initialKey{};
        initialKey.colorAttachmentCount = 1U;
        initialKey.colorFormats[0] = impl.swapchainFormat;
        initialKey.depthFormat = renderingCreateInfo.depthAttachmentFormat;
        initialKey.stencilFormat = renderingCreateInfo.stencilAttachmentFormat;
        record.pipelineVariants.emplace(initialKey, graphicsPipeline);
    }
    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.pipelines.emplace(handleValue, std::move(record));
    return PipelineHandle{handleValue};
}

VkPipeline VulkanRenderDevice::Impl::BuildGraphicsVkPipeline(
    const PipelineDesc& desc,
    const VkPipelineLayout pipelineLayout,
    const VkShaderModule vertexModule,
    const std::string& vertexEntry,
    const VkShaderModule fragmentModule,
    const std::string& fragmentEntry,
    const PipelineRenderingKey& renderingKey) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = vertexEntry.c_str();
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = fragmentEntry.c_str();

    std::vector<VkVertexInputAttributeDescription> attributes(desc.vertexLayout.size());
    for (std::size_t index = 0; index < desc.vertexLayout.size(); ++index) {
        VkFormat format = VK_FORMAT_UNDEFINED;
        switch (desc.vertexLayout[index].format) {
            case VertexAttributeFormat::Float2: format = VK_FORMAT_R32G32_SFLOAT; break;
            case VertexAttributeFormat::Float3: format = VK_FORMAT_R32G32B32_SFLOAT; break;
            case VertexAttributeFormat::Float4: format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
            case VertexAttributeFormat::UByte4Norm: format = VK_FORMAT_R8G8B8A8_UNORM; break;
            case VertexAttributeFormat::UShort4: format = VK_FORMAT_R16G16B16A16_UINT; break;
            case VertexAttributeFormat::UInt4: format = VK_FORMAT_R32G32B32A32_UINT; break;
            case VertexAttributeFormat::Short2Norm: format = VK_FORMAT_R16G16_SNORM; break;
            case VertexAttributeFormat::Half2: format = VK_FORMAT_R16G16_SFLOAT; break;
            case VertexAttributeFormat::Half4: format = VK_FORMAT_R16G16B16A16_SFLOAT; break;
        }
        attributes[index].location = static_cast<std::uint32_t>(index);
        attributes[index].binding = 0U;
        attributes[index].format = format;
        attributes[index].offset = desc.vertexLayout[index].offset;
    }
    VkVertexInputBindingDescription binding{};
    binding.binding = 0U;
    binding.stride = desc.vertexStride;
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1U;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    vertexInput.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    switch (desc.topology) {
        case PrimitiveTopology::Lines:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            break;
        case PrimitiveTopology::Points:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            break;
        case PrimitiveTopology::LineStrip:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
            break;
        case PrimitiveTopology::TriangleStrip:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            break;
        case PrimitiveTopology::Triangles:
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            break;
    }
    assembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1U;
    viewportState.scissorCount = 1U;
    constexpr VkDynamicState kDynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2U;
    dynamicState.pDynamicStates = kDynamicStates;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    if (desc.fillMode == FillMode::Wireframe && !fillModeNonSolidEnabled) {
        WarnOnce(kWarnedWireframeFallback,
                 "BuildGraphicsVkPipeline: physical device lacks fillModeNonSolid; "
                 "falling back to FillMode::Solid");
        rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    } else {
        rasterizer.polygonMode = ToVkFillMode(desc.fillMode);
    }
    rasterizer.cullMode = ToVkCullMode(desc.cullMode);
    rasterizer.frontFace = ToVkFrontFace(desc.frontFace);
    rasterizer.depthBiasEnable = desc.depthBiasEnabled ? VK_TRUE : VK_FALSE;
    rasterizer.depthBiasConstantFactor = desc.depthBiasConstantFactor;
    rasterizer.depthBiasSlopeFactor = desc.depthBiasSlopeFactor;
    rasterizer.depthBiasClamp = 0.0F;
    rasterizer.lineWidth = 1.0F;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = desc.depthTestEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthWriteEnabled ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = ToVkDepthCompare(desc.depthCompare);
    depthStencil.stencilTestEnable = desc.stencil.enabled ? VK_TRUE : VK_FALSE;
    depthStencil.front = ToVkStencilState(desc.stencil.front);
    depthStencil.back = ToVkStencilState(desc.stencil.back);

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    switch (desc.blendMode) {
        case PipelineBlendMode::Opaque:
            break;
        case PipelineBlendMode::SourceAlphaOver:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case PipelineBlendMode::Additive:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            break;
        case PipelineBlendMode::Multiply:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            break;
        case PipelineBlendMode::PremultipliedAlpha:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case PipelineBlendMode::Subtractive:
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
            break;
    }
    std::array<VkPipelineColorBlendAttachmentState, 1U + kExtraColorAttachmentCount> blendAttachments{};
    const std::uint32_t blendAttachmentCount = useDynamicRendering ? renderingKey.colorAttachmentCount : 1U;
    for (std::uint32_t i = 0U; i < blendAttachmentCount; ++i) {
        blendAttachments[i] = blendAttachment;
        if (useDynamicRendering && blendAttachments[i].blendEnable == VK_TRUE &&
            renderingKey.colorFormats[i] != VK_FORMAT_UNDEFINED) {
            VkFormatProperties formatProps{};
            vk.vkGetPhysicalDeviceFormatProperties(physicalDevice, renderingKey.colorFormats[i], &formatProps);
            if ((formatProps.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) == 0U) {
                blendAttachments[i].blendEnable = VK_FALSE;
            }
        }
    }
    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = blendAttachmentCount;
    colorBlend.pAttachments = blendAttachmentCount > 0U ? blendAttachments.data() : nullptr;

    VkPipelineRenderingCreateInfo renderingCreateInfo{};
    renderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    renderingCreateInfo.colorAttachmentCount = renderingKey.colorAttachmentCount;
    renderingCreateInfo.pColorAttachmentFormats =
        renderingKey.colorAttachmentCount > 0U ? renderingKey.colorFormats.data() : nullptr;
    renderingCreateInfo.depthAttachmentFormat = renderingKey.depthFormat;
    renderingCreateInfo.stencilAttachmentFormat = renderingKey.stencilFormat;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.pNext = useDynamicRendering ? &renderingCreateInfo : nullptr;
    pipelineInfo.stageCount = 2U;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &assembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass = useDynamicRendering ? VK_NULL_HANDLE : renderPass;
    pipelineInfo.subpass = 0U;

    VkPipeline graphicsPipeline = VK_NULL_HANDLE;
    if (vk.vkCreateGraphicsPipelines(device, pipelineCache, 1U, &pipelineInfo, nullptr,
                                     &graphicsPipeline) != VK_SUCCESS ||
        graphicsPipeline == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    return graphicsPipeline;
}

VkPipeline VulkanRenderDevice::Impl::GetOrCreateGraphicsPipelineVariant(
    PipelineRecord& record, const PipelineRenderingKey& renderingKey) {
    if (!useDynamicRendering || record.isCompute) {
        return record.pipeline;
    }
    const auto cached = record.pipelineVariants.find(renderingKey);
    if (cached != record.pipelineVariants.end()) {
        return cached->second;
    }
    VkShaderModule vertexModule = VK_NULL_HANDLE;
    VkShaderModule fragmentModule = VK_NULL_HANDLE;
    bool destroyVertexModule = false;
    bool destroyFragmentModule = false;
    const auto vertexFound = shaders.find(record.graphicsDesc.vertexShader.value);
    if (vertexFound != shaders.end() && vertexFound->second.module != VK_NULL_HANDLE) {
        vertexModule = vertexFound->second.module;
    } else if (!record.vertexSpirvBytes.empty()) {
        VkShaderModuleCreateInfo moduleInfo{};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = record.vertexSpirvBytes.size();
        moduleInfo.pCode = reinterpret_cast<const std::uint32_t*>(record.vertexSpirvBytes.data());
        if (vk.vkCreateShaderModule(device, &moduleInfo, nullptr, &vertexModule) == VK_SUCCESS &&
            vertexModule != VK_NULL_HANDLE) {
            destroyVertexModule = true;
        }
    }
    const auto fragmentFound = shaders.find(record.graphicsDesc.fragmentShader.value);
    if (fragmentFound != shaders.end() && fragmentFound->second.module != VK_NULL_HANDLE) {
        fragmentModule = fragmentFound->second.module;
    } else if (!record.fragmentSpirvBytes.empty()) {
        VkShaderModuleCreateInfo moduleInfo{};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = record.fragmentSpirvBytes.size();
        moduleInfo.pCode = reinterpret_cast<const std::uint32_t*>(record.fragmentSpirvBytes.data());
        if (vk.vkCreateShaderModule(device, &moduleInfo, nullptr, &fragmentModule) == VK_SUCCESS &&
            fragmentModule != VK_NULL_HANDLE) {
            destroyFragmentModule = true;
        }
    }
    VkPipeline variant = VK_NULL_HANDLE;
    if (vertexModule != VK_NULL_HANDLE && fragmentModule != VK_NULL_HANDLE) {
        variant = BuildGraphicsVkPipeline(record.graphicsDesc, record.layout,
                                             vertexModule, record.vertexEntryPoint,
                                             fragmentModule, record.fragmentEntryPoint,
                                             renderingKey);
    }
    if (destroyVertexModule) {
        vk.vkDestroyShaderModule(device, vertexModule, nullptr);
    }
    if (destroyFragmentModule) {
        vk.vkDestroyShaderModule(device, fragmentModule, nullptr);
    }
    if (variant == VK_NULL_HANDLE) {
        WarnOnce(kWarnedOffscreenUnsupported,
                    "replay: vkCreateGraphicsPipelines failed while compiling an attachment-format "
                    "pipeline variant; draws against this pass are skipped");
        return VK_NULL_HANDLE;
    }
    record.pipelineVariants.emplace(renderingKey, variant);
    return variant;
}

PipelineHandle VulkanRenderDevice::CreateComputePipeline(const ComputePipelineDesc& desc,
                                                                  std::string* outInfoLog) {
    Impl& impl = *m_impl;
    const auto fail = [outInfoLog](std::string reason) {
        AE_WARNING("VulkanRenderDevice::CreateComputePipeline: {}", reason);
        if (outInfoLog != nullptr) {
            *outInfoLog = std::move(reason);
        }
        return kInvalidPipelineHandle;
    };
    if (!impl.usable) {
        return fail("device is not usable");
    }
    const auto shaderFound = impl.shaders.find(desc.computeShader.value);
    if (shaderFound == impl.shaders.end()) {
        return fail("compute shader handle does not reference a live shader");
    }
    if (shaderFound->second.stage != ShaderStage::Compute) {
        return fail("shader handle is bound to the wrong stage (Compute required)");
    }

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = shaderFound->second.module;
    stage.pName = shaderFound->second.entryPoint.c_str();

    // --- M5a/M5b compute reflection ------------------------------------------------------
    // Single stage, set-0-only, and deliberately narrower than the graphics reflection:
    // uniform blocks (ring-dynamic), storage buffers (slot-bound), and — since M5b —
    // storage images (texture-slot-bound, VK_IMAGE_LAYOUT_GENERAL) are the descriptor forms
    // a compute slice honestly covers today. Sampled textures/samplers still refuse
    // (compute sampling lands when a real workload needs it).
    Impl::PipelineRecord record;
    record.isCompute = true;
    {
        SpvReflectShaderModule reflection{};
        if (spvReflectCreateShaderModule(shaderFound->second.spirvBytes.size(),
                                         shaderFound->second.spirvBytes.data(),
                                         &reflection) != SPV_REFLECT_RESULT_SUCCESS) {
            return fail("SPIRV-Reflect could not parse the compute shader module");
        }
        using SetBindingKey = std::pair<std::uint32_t, std::uint32_t>;
        std::map<SetBindingKey, UniformBlockRef> blocksByBinding;
        std::map<SetBindingKey, StorageSlotRef> storageSlotsByBinding;
        std::map<SetBindingKey, TextureSlotRef> textureSlotsByBinding;
        std::map<SetBindingKey, SamplerSlotRef> samplerSlotsByBinding;
        bool reflectionFailed = false;
        std::string reflectionError;
        std::uint32_t bindingCount = 0;
        spvReflectEnumerateDescriptorBindings(&reflection, &bindingCount, nullptr);
        std::vector<SpvReflectDescriptorBinding*> bindings(bindingCount);
        spvReflectEnumerateDescriptorBindings(&reflection, &bindingCount, bindings.data());
        for (const SpvReflectDescriptorBinding* binding : bindings) {
            if (binding->set >= kMaxDescriptorSets) {
                reflectionError = "SPIR-V uses descriptor set " + std::to_string(binding->set) +
                    " — exceeds the RHI's 4-set limit (sets 0..3)";
                reflectionFailed = true;
                break;
            }
            const SetBindingKey setBindingKey{binding->set, binding->binding};
            if (binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                StorageSlotRef& slot = storageSlotsByBinding[setBindingKey];
                slot.set = binding->set;
                slot.binding = binding->binding;
                slot.name = binding->name != nullptr ? binding->name : "";
                slot.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
                continue;
            }
            const bool isCombinedSampler =
                binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            const bool isSampledImage =
                binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            const bool isStorageImage =
                binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            if (isCombinedSampler || isSampledImage || isStorageImage) {
                const bool isCubemap = binding->image.dim == SpvDimCube;
                TextureSlotRef& slot = textureSlotsByBinding[setBindingKey];
                slot.set = binding->set;
                slot.binding = binding->binding;
                slot.name = binding->name != nullptr ? binding->name : "";
                slot.arrayCount = binding->count > 0U ? binding->count : 1U;
                slot.separateSampler = isSampledImage;
                slot.isStorageImage = isStorageImage;
                slot.isCubemap = isCubemap;
                slot.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
                continue;
            }
            if (binding->descriptor_type == SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER) {
                SamplerSlotRef& samplerSlot = samplerSlotsByBinding[setBindingKey];
                samplerSlot.set = binding->set;
                samplerSlot.binding = binding->binding;
                samplerSlot.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
                continue;
            }
            if (binding->descriptor_type != SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                binding->descriptor_type != SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
                reflectionError = std::string("SPIR-V binding [") +
                    (binding->name != nullptr ? binding->name : "?") +
                    "] is not a descriptor form this RHI's compute pipelines bind";
                reflectionFailed = true;
                break;
            }
            UniformBlockRef& block = blocksByBinding[setBindingKey];
            block.set = binding->set;
            block.binding = binding->binding;
            block.size = binding->block.padded_size;
            block.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
            // Single stage — no cross-stage merge checks needed; members are copied out
            // immediately (the reflection module dies at the end of this scope).
            CollectBlockMembers(binding->block, VK_SHADER_STAGE_COMPUTE_BIT, -1, block.members);
        }
        std::uint32_t pushCount = 0;
        if (!reflectionFailed) {
            spvReflectEnumeratePushConstantBlocks(&reflection, &pushCount, nullptr);
            std::vector<SpvReflectBlockVariable*> pushBlocks(pushCount);
            spvReflectEnumeratePushConstantBlocks(&reflection, &pushCount, pushBlocks.data());
            for (const SpvReflectBlockVariable* pushBlock : pushBlocks) {
                const std::uint32_t offset = pushBlock->offset;
                const std::uint32_t size =
                    pushBlock->padded_size != 0U ? pushBlock->padded_size : pushBlock->size;
                if (record.pushBlock.valid &&
                    (record.pushBlock.offset != offset || record.pushBlock.size != size)) {
                    reflectionError = "inconsistent push-constant ranges in the compute shader";
                    reflectionFailed = true;
                    break;
                }
                record.pushBlock.valid = true;
                record.pushBlock.offset = offset;
                record.pushBlock.size = size;
                record.pushBlock.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
                CollectBlockMembers(*pushBlock, VK_SHADER_STAGE_COMPUTE_BIT, -1,
                                       record.pushBlock.members);
            }
        }
        spvReflectDestroyShaderModule(&reflection);
        if (reflectionFailed) {
            return fail(reflectionError);
        }
        for (auto& [setBindingKey, block] : blocksByBinding) {
            (void)setBindingKey;
            UniformBlockRef finalBlock = std::move(block);
            const std::int32_t blockIndex = static_cast<std::int32_t>(record.uniformBlocks.size());
            for (UniformMemberRef& member : finalBlock.members) {
                member.blockIndex = blockIndex;
            }
            finalBlock.shadow.assign(finalBlock.size, std::byte{0});
            record.uniformBlocks.push_back(std::move(finalBlock));
        }
        for (auto& [setBindingKey, slot] : storageSlotsByBinding) {
            (void)setBindingKey;
            record.storageSlots.push_back(std::move(slot));
        }
        for (auto& [setBindingKey, slot] : textureSlotsByBinding) {
            (void)setBindingKey;
            record.textureSlots.push_back(std::move(slot));
        }
        for (auto& [setBindingKey, samplerSlot] : samplerSlotsByBinding) {
            (void)setBindingKey;
            record.samplerBindings.push_back(std::move(samplerSlot));
        }
        if (record.pushBlock.valid) {
            record.pushBlock.shadow.assign(record.pushBlock.size, std::byte{0});
        }
    }

    // WP5a: per-set VkDescriptorSetLayout (sets 0..maxSet, up to kMaxDescriptorSets = 4).
    std::array<VkDescriptorSetLayout, kMaxDescriptorSets> descriptorSetLayouts{
        VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    std::uint32_t descriptorSetLayoutCount = 0U;
    Impl::PipelineRecord::DescriptorSetArray descriptorSets{
        VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    const auto destroyCreatedSetLayouts = [&]() {
        for (VkDescriptorSetLayout& setLayout : descriptorSetLayouts) {
            if (setLayout != VK_NULL_HANDLE) {
                impl.vk.vkDestroyDescriptorSetLayout(impl.device, setLayout, nullptr);
                setLayout = VK_NULL_HANDLE;
            }
        }
    };
    if (!record.uniformBlocks.empty() || !record.storageSlots.empty() ||
        !record.textureSlots.empty() || !record.samplerBindings.empty()) {
        std::uint32_t maxSet = 0U;
        for (const UniformBlockRef& block : record.uniformBlocks) {
            maxSet = std::max(maxSet, block.set);
        }
        for (const StorageSlotRef& slot : record.storageSlots) {
            maxSet = std::max(maxSet, slot.set);
        }
        for (const TextureSlotRef& slot : record.textureSlots) {
            maxSet = std::max(maxSet, slot.set);
        }
        for (const SamplerSlotRef& slot : record.samplerBindings) {
            maxSet = std::max(maxSet, slot.set);
        }
        descriptorSetLayoutCount = maxSet + 1U;
        for (std::uint32_t setIndex = 0U; setIndex < descriptorSetLayoutCount; ++setIndex) {
            std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
            for (const UniformBlockRef& block : record.uniformBlocks) {
                if (block.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = block.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = block.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const StorageSlotRef& slot : record.storageSlots) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const TextureSlotRef& slot : record.textureSlots) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = slot.isStorageImage
                    ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                    : (slot.separateSampler ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                            : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
                layoutBinding.descriptorCount = slot.arrayCount;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            for (const SamplerSlotRef& slot : record.samplerBindings) {
                if (slot.set != setIndex) {
                    continue;
                }
                VkDescriptorSetLayoutBinding layoutBinding{};
                layoutBinding.binding = slot.binding;
                layoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                layoutBinding.descriptorCount = 1U;
                layoutBinding.stageFlags = slot.stageFlags;
                layoutBindings.push_back(layoutBinding);
            }
            VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
            setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            setLayoutInfo.bindingCount = static_cast<std::uint32_t>(layoutBindings.size());
            setLayoutInfo.pBindings = layoutBindings.empty() ? nullptr : layoutBindings.data();
            if (impl.vk.vkCreateDescriptorSetLayout(impl.device, &setLayoutInfo, nullptr,
                                                    &descriptorSetLayouts[setIndex]) != VK_SUCCESS ||
                descriptorSetLayouts[setIndex] == VK_NULL_HANDLE) {
                destroyCreatedSetLayouts();
                return fail("vkCreateDescriptorSetLayout failed");
            }
        }
        if (record.storageSlots.empty() && record.textureSlots.empty() &&
            record.samplerBindings.empty()) {
            VkDescriptorSetAllocateInfo setAllocateInfo{};
            setAllocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            setAllocateInfo.descriptorPool = impl.descriptorPool;
            setAllocateInfo.descriptorSetCount = descriptorSetLayoutCount;
            setAllocateInfo.pSetLayouts = descriptorSetLayouts.data();
            if (impl.vk.vkAllocateDescriptorSets(impl.device, &setAllocateInfo,
                                                 descriptorSets.data()) != VK_SUCCESS ||
                descriptorSets[0] == VK_NULL_HANDLE) {
                destroyCreatedSetLayouts();
                return fail("vkAllocateDescriptorSets failed (shared pool exhausted?)");
            }
            std::vector<VkWriteDescriptorSet> writes;
            std::vector<VkDescriptorBufferInfo> bufferInfos(record.uniformBlocks.size());
            writes.reserve(record.uniformBlocks.size());
            for (std::size_t index = 0; index < record.uniformBlocks.size(); ++index) {
                VkDescriptorBufferInfo& bufferInfo = bufferInfos[index];
                bufferInfo = {};
                bufferInfo.buffer = impl.frameUbo;
                bufferInfo.offset = 0U;
                bufferInfo.range = record.uniformBlocks[index].size;
                VkWriteDescriptorSet write{};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = descriptorSets[record.uniformBlocks[index].set];
                write.dstBinding = record.uniformBlocks[index].binding;
                write.dstArrayElement = 0U;
                write.descriptorCount = 1U;
                write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                write.pBufferInfo = &bufferInfo;
                writes.push_back(write);
            }
            if (!writes.empty()) {
                impl.vk.vkUpdateDescriptorSets(impl.device, static_cast<std::uint32_t>(writes.size()),
                                               writes.data(), 0U, nullptr);
            }
        }
    }

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (descriptorSetLayoutCount > 0U) {
        layoutInfo.setLayoutCount = descriptorSetLayoutCount;
        layoutInfo.pSetLayouts = descriptorSetLayouts.data();
    }
    VkPushConstantRange pushRange{};
    if (record.pushBlock.valid) {
        pushRange.stageFlags = record.pushBlock.stageFlags;
        pushRange.offset = record.pushBlock.offset;
        pushRange.size = record.pushBlock.size;
        layoutInfo.pushConstantRangeCount = 1U;
        layoutInfo.pPushConstantRanges = &pushRange;
    }
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    if (impl.vk.vkCreatePipelineLayout(impl.device, &layoutInfo, nullptr, &pipelineLayout) !=
            VK_SUCCESS ||
        pipelineLayout == VK_NULL_HANDLE) {
        destroyCreatedSetLayouts();
        return fail("vkCreatePipelineLayout failed");
    }

    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stage;
    pipelineInfo.layout = pipelineLayout;
    VkPipeline computePipeline = VK_NULL_HANDLE;
    const VkResult pipelineResult = impl.vk.vkCreateComputePipelines(
        impl.device, impl.pipelineCache, 1U, &pipelineInfo, nullptr, &computePipeline);
    if (pipelineResult != VK_SUCCESS || computePipeline == VK_NULL_HANDLE) {
        impl.vk.vkDestroyPipelineLayout(impl.device, pipelineLayout, nullptr);
        destroyCreatedSetLayouts();
        return fail("vkCreateComputePipelines failed (driver validation error)");
    }

    // Reflection table for GetPipelineUniforms() — same shape as the graphics side.
    for (const UniformBlockRef& block : record.uniformBlocks) {
        for (const UniformMemberRef& member : block.members) {
            UniformReflection reflectionEntry{};
            reflectionEntry.name = member.name;
            reflectionEntry.type = member.type;
            reflectionEntry.location = static_cast<int>(record.reflectedUniforms.size());
            reflectionEntry.arraySize = member.arraySize;
            record.reflectedUniforms.push_back(std::move(reflectionEntry));
        }
    }
    for (const UniformMemberRef& member : record.pushBlock.members) {
        UniformReflection reflectionEntry{};
        reflectionEntry.name = member.name;
        reflectionEntry.type = member.type;
        reflectionEntry.location = static_cast<int>(record.reflectedUniforms.size());
        reflectionEntry.arraySize = member.arraySize;
        record.reflectedUniforms.push_back(std::move(reflectionEntry));
    }
    record.pipeline = computePipeline;
    record.layout = pipelineLayout;
    record.descriptorSetLayouts = descriptorSetLayouts;
    record.descriptorSetLayoutCount = descriptorSetLayoutCount;
    record.descriptorSets = descriptorSets;
    const std::uint32_t handleValue = impl.nextHandleValue++;
    impl.pipelines.emplace(handleValue, std::move(record));
    return PipelineHandle{handleValue};
}

void VulkanRenderDevice::DestroyPipeline(const PipelineHandle pipeline) {
    Impl& impl = *m_impl;
    const auto found = impl.pipelines.find(pipeline.value);
    if (found == impl.pipelines.end()) {
        return; // safe no-op for invalid/already-destroyed handles, per interface contract
    }
    if (impl.AreAllFrameSlotsIdle()) {
        for (const auto& [variantKey, variantPipeline] : found->second.pipelineVariants) {
            (void)variantKey;
            if (variantPipeline != VK_NULL_HANDLE && variantPipeline != found->second.pipeline) {
                impl.vk.vkDestroyPipeline(impl.device, variantPipeline, nullptr);
            }
        }
        found->second.pipelineVariants.clear();
        impl.vk.vkDestroyPipeline(impl.device, found->second.pipeline, nullptr);
        impl.vk.vkDestroyPipelineLayout(impl.device, found->second.layout, nullptr);
        if (impl.descriptorPool != VK_NULL_HANDLE && impl.vk.vkFreeDescriptorSets != nullptr) {
            for (std::uint32_t s = 0U; s < found->second.descriptorSetLayoutCount; ++s) {
                if (found->second.descriptorSets[s] != VK_NULL_HANDLE) {
                    (void)impl.vk.vkFreeDescriptorSets(impl.device, impl.descriptorPool, 1U,
                                                       &found->second.descriptorSets[s]);
                    found->second.descriptorSets[s] = VK_NULL_HANDLE;
                }
            }
            for (auto& [cacheKey, cachedSets] : found->second.cachedTextureSets) {
                (void)cacheKey;
                for (std::uint32_t s = 0U; s < found->second.descriptorSetLayoutCount; ++s) {
                    if (cachedSets[s] != VK_NULL_HANDLE) {
                        (void)impl.vk.vkFreeDescriptorSets(impl.device, impl.descriptorPool, 1U,
                                                           &cachedSets[s]);
                    }
                }
            }
            found->second.cachedTextureSets.clear();
        }
        for (const VkDescriptorSetLayout setLayout : found->second.descriptorSetLayouts) {
            if (setLayout != VK_NULL_HANDLE) {
                impl.vk.vkDestroyDescriptorSetLayout(impl.device, setLayout, nullptr);
            }
        }
        impl.pipelines.erase(found);
        return;
    }

    Impl::RetiredPipeline retired{};
    retired.retireAfterEpoch = impl.ComputeSafeRetireEpoch();
    retired.pipeline = found->second.pipeline;
    retired.layout = found->second.layout;
    for (const auto& [variantKey, variantPipeline] : found->second.pipelineVariants) {
        (void)variantKey;
        if (variantPipeline != VK_NULL_HANDLE && variantPipeline != found->second.pipeline) {
            retired.pipelineVariants.push_back(variantPipeline);
        }
    }
    for (const VkDescriptorSetLayout setLayout : found->second.descriptorSetLayouts) {
        if (setLayout != VK_NULL_HANDLE) {
            retired.descriptorSetLayouts.push_back(setLayout);
        }
    }
    if (impl.descriptorPool != VK_NULL_HANDLE && impl.vk.vkFreeDescriptorSets != nullptr) {
        for (std::uint32_t s = 0U; s < found->second.descriptorSetLayoutCount; ++s) {
            if (found->second.descriptorSets[s] != VK_NULL_HANDLE) {
                retired.descriptorSets.push_back(found->second.descriptorSets[s]);
            }
        }
        for (auto& [cacheKey, cachedSets] : found->second.cachedTextureSets) {
            (void)cacheKey;
            for (std::uint32_t s = 0U; s < found->second.descriptorSetLayoutCount; ++s) {
                if (cachedSets[s] != VK_NULL_HANDLE) {
                    retired.descriptorSets.push_back(cachedSets[s]);
                }
            }
        }
    }
    impl.frameSlots[impl.currentFrameSlot].retiredPipelines.push_back(std::move(retired));
    impl.pipelines.erase(found);
}

std::vector<UniformReflection> VulkanRenderDevice::GetPipelineUniforms(
    const PipelineHandle pipeline) const {
    const Impl& impl = *m_impl;
    const auto found = impl.pipelines.find(pipeline.value);
    if (found == impl.pipelines.end()) {
        return {}; // invalid handle: empty reflection, per interface contract
    }
    return found->second.reflectedUniforms;
}

bool VulkanRenderDevice::GetPipelineBinary(PipelineHandle /*pipeline*/,
                                                 std::vector<std::byte>& /*outBinary*/,
                                                 std::uint32_t& /*outFormat*/) const {
    return false;
}

PipelineHandle VulkanRenderDevice::CreatePipelineFromBinary(std::span<const std::byte> /*binary*/,
                                                                     std::uint32_t /*format*/,
                                                                     const PipelineBinaryDesc& /*desc*/) {
    // Not logged as loudly as the other M1 gaps: the shader-cache caller treats a miss here as
    // an ordinary cache miss (documented in IRenderDevice) — log at info level for traces
    // but keep the warning channel reserved for truly unimplemented paths.
    AE_INFO("VulkanRenderDevice::CreatePipelineFromBinary: no Vulkan pipeline binaries yet (M1)");
    return kInvalidPipelineHandle;
}

std::unique_ptr<ICommandBuffer> VulkanRenderDevice::CreateCommandBuffer() {
    if (!m_impl->usable) {
        return nullptr;
    }
    Impl* const impl = m_impl.get();
    return std::make_unique<VulkanCommandBuffer>(
        impl->useDynamicRendering,
        [impl](const QueryHandle query) -> std::optional<RenderQueryKind> {
            const auto found = impl->userQueryKinds.find(query.value);
            if (found == impl->userQueryKinds.end())
                return std::nullopt;
            return found->second;
        });
}

void VulkanRenderDevice::Submit(std::unique_ptr<ICommandBuffer> commandBuffer) {
    if (commandBuffer == nullptr) {
        return; // null submissions are ignored, per interface contract
    }
    auto* vulkanCommands = dynamic_cast<VulkanCommandBuffer*>(commandBuffer.get());
    if (vulkanCommands == nullptr) {
        // A foreign implementation's recording would be dropped by GlRenderDevice the same
        // way (it static_casts its own type); warn rather than silently discard.
        AE_WARNING("VulkanRenderDevice::Submit: command buffer was not created by this "
                    "device; ignoring submission");
        return;
    }
    if (!m_impl->usable) {
        return;
    }
    {
        // M4: safe to call from any thread — the FIFO push is the only shared mutation and
        // it happens under the submission lock (Present drains under the same lock).
        const std::lock_guard<std::mutex> submissionLock(m_impl->submissionMutex);
        m_impl->frameSubmissions.push_back(Impl::Submission{
            vulkanCommands->TakeCommands(), vulkanCommands->TakeRetainedResources(), {}, {}});
    }
}


} // namespace AE::Render
