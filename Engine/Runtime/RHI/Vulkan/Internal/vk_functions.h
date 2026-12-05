// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// VkFunctions — the Vulkan analogue of ae/rhi_opengl/gl_functions_ae.h: a deliberately
// minimal, hand-rolled function-pointer loader holding exactly the entry points the M1
// bootstrap device needs (see vulkan_render_device_ae.h for the milestone contract). No
// volk, no Vulkan-Hpp, no libvulkan link dependency: the Vulkan loader shared library
// (libvulkan.so.1 / the platform equivalent) is opened with dlopen() and the symbol
// vkGetInstanceProcAddr resolved from it — the one entry point guaranteed to be exported —
// and every other pointer is walked out of Vulkan's own dispatch chain. Why dlopen rather
// than a plain link, matching GlFunctions's resolution philosophy: the loader is a
// *deployment* dependency, not all hosts have it, and the engine's answer to "no loader" is
// the documented fallback to the next backend — never a process that fails to start because
// a linked shared object is absent.
//
// Instance-level and device-level entry points are split just as Vulkan itself splits them:
// vkGetInstanceProcAddr retrieves instance entry points (and vkGetDeviceProcAddr), and
// vkGetDeviceProcAddr retrieves device entry points — loading them from the correct level is
// what makes the pointers valid on loaders with actual dispatch layers.


#pragma once

#include <vulkan/vulkan_core.h>

namespace AE::Render {

/// Table of the Vulkan entry points the M1 bootstrap device uses, resolved lazily by
/// LoadGlobal()/LoadInstance()/LoadDevice() (every member must be non-null before
/// its level returns true — a partial table is never returned silently). Not copyable in
/// spirit but trivially copyable in fact; the device owns exactly one instance.
struct VkFunctions {
    // Global level (no VkInstance needed; resolvable from vkGetInstanceProcAddr directly).
    PFN_vkCreateInstance vkCreateInstance = nullptr;
    PFN_vkEnumerateInstanceVersion vkEnumerateInstanceVersion = nullptr; // optional (1.0 hosts)

    // Instance level.
    PFN_vkDestroyInstance vkDestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceFeatures vkGetPhysicalDeviceFeatures = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR vkGetPhysicalDeviceSurfacePresentModesKHR = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = nullptr;
    PFN_vkCreateDevice vkCreateDevice = nullptr;
    PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = nullptr;
    PFN_vkDestroySurfaceKHR vkDestroySurfaceKHR = nullptr;

    // Device level.
    PFN_vkDestroyDevice vkDestroyDevice = nullptr;
    PFN_vkGetDeviceQueue vkGetDeviceQueue = nullptr;
    PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR = nullptr;
    PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR = nullptr;
    PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR = nullptr;
    PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR = nullptr;
    PFN_vkCreateImageView vkCreateImageView = nullptr;
    PFN_vkDestroyImageView vkDestroyImageView = nullptr;
    PFN_vkCreateRenderPass vkCreateRenderPass = nullptr;
    PFN_vkDestroyRenderPass vkDestroyRenderPass = nullptr;
    PFN_vkCreateFramebuffer vkCreateFramebuffer = nullptr;
    PFN_vkDestroyFramebuffer vkDestroyFramebuffer = nullptr;
    PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool vkDestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
    PFN_vkFreeCommandBuffers vkFreeCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer vkResetCommandBuffer = nullptr;
    PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass = nullptr;
    PFN_vkCmdEndRenderPass vkCmdEndRenderPass = nullptr;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
    PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer = nullptr;
    PFN_vkCmdBlitImage vkCmdBlitImage = nullptr; // Tier 2.6 texture blit + mip chain (core 1.0)
    // Device-level timestamp queries (core 1.0): a transient reset+write submission makes the
    // result readable, which is what WriteTimestamp/GetQueryResult promise.
    PFN_vkCreateQueryPool vkCreateQueryPool = nullptr;
    PFN_vkDestroyQueryPool vkDestroyQueryPool = nullptr;
    PFN_vkGetQueryPoolResults vkGetQueryPoolResults = nullptr;
    PFN_vkCmdResetQueryPool vkCmdResetQueryPool = nullptr;
    PFN_vkCmdWriteTimestamp vkCmdWriteTimestamp = nullptr;
    // Recorded occlusion brackets (core 1.0): Foundation WP3 replays BeginQuery/EndQuery
    // command-buffer ops around the caller's own draws.
    PFN_vkCmdBeginQuery vkCmdBeginQuery = nullptr;
    PFN_vkCmdEndQuery vkCmdEndQuery = nullptr;
    PFN_vkCreateBuffer vkCreateBuffer = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory = nullptr;
    PFN_vkFreeMemory vkFreeMemory = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
    PFN_vkMapMemory vkMapMemory = nullptr;
    PFN_vkUnmapMemory vkUnmapMemory = nullptr;
    PFN_vkCreateSemaphore vkCreateSemaphore = nullptr;
    PFN_vkDestroySemaphore vkDestroySemaphore = nullptr;
    // Timeline semaphores are core 1.2: resolved optionally (a 1.0/1.1 host must still bring the
    // device up), and the capability stays Unsupported when any of them is missing.
    PFN_vkGetSemaphoreCounterValue vkGetSemaphoreCounterValue = nullptr;
    PFN_vkWaitSemaphores vkWaitSemaphores = nullptr;
    PFN_vkSignalSemaphore vkSignalSemaphore = nullptr;
    PFN_vkCreateFence vkCreateFence = nullptr;
    PFN_vkDestroyFence vkDestroyFence = nullptr;
    PFN_vkGetFenceStatus vkGetFenceStatus = nullptr;
    PFN_vkWaitForFences vkWaitForFences = nullptr;
    PFN_vkResetFences vkResetFences = nullptr;
    PFN_vkQueueSubmit vkQueueSubmit = nullptr;
    PFN_vkQueuePresentKHR vkQueuePresentKHR = nullptr;
    PFN_vkQueueWaitIdle vkQueueWaitIdle = nullptr;

    // M2a "draw slice" additions: shader/pipeline objects and per-draw commands.
    PFN_vkCreateShaderModule vkCreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule vkDestroyShaderModule = nullptr;
    // Pipeline-cache persistence (core since Vulkan 1.0). Resolved opportunistically so a minimal
    // ICD that lacks them still brings up the device; the cache simply stays disabled there.
    PFN_vkCreatePipelineCache vkCreatePipelineCache = nullptr;
    PFN_vkDestroyPipelineCache vkDestroyPipelineCache = nullptr;
    PFN_vkGetPipelineCacheData vkGetPipelineCacheData = nullptr;
    PFN_vkCreatePipelineLayout vkCreatePipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout = nullptr;
    PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines = nullptr;
    PFN_vkCreateComputePipelines vkCreateComputePipelines = nullptr; // M5a (core since Vulkan 1.0)
    PFN_vkDestroyPipeline vkDestroyPipeline = nullptr;
    PFN_vkCmdBindPipeline vkCmdBindPipeline = nullptr;
    PFN_vkCmdDispatch vkCmdDispatch = nullptr; // M5a (core since Vulkan 1.0)
    PFN_vkCmdBindVertexBuffers vkCmdBindVertexBuffers = nullptr;
    PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer = nullptr;
    PFN_vkCmdDraw vkCmdDraw = nullptr;
    PFN_vkCmdDrawIndexed vkCmdDrawIndexed = nullptr;
    // CS7: core since Vulkan 1.0, so it joins the required set rather than the optional probes.
    PFN_vkCmdDrawIndexedIndirect vkCmdDrawIndexedIndirect = nullptr;
    PFN_vkCmdSetViewport vkCmdSetViewport = nullptr;
    PFN_vkCmdSetScissor vkCmdSetScissor = nullptr;

    // M2b "uniforms+depth" additions: images (depth target), descriptor machinery (dynamic
    // uniform buffers), and per-draw pushes.
    PFN_vkCreateImage vkCreateImage = nullptr;
    PFN_vkDestroyImage vkDestroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
    PFN_vkBindImageMemory vkBindImageMemory = nullptr;
    PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout = nullptr;
    PFN_vkCreateDescriptorPool vkCreateDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets = nullptr;
    PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets = nullptr;
    PFN_vkCmdPushConstants vkCmdPushConstants = nullptr;

    // M2c "textures+staging" additions: samplers, staged image uploads, and per-set frees
    // (the texture binding cache invalidates sets when a texture is destroyed).
    PFN_vkCreateSampler vkCreateSampler = nullptr;
    PFN_vkDestroySampler vkDestroySampler = nullptr;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = nullptr;
    PFN_vkFreeDescriptorSets vkFreeDescriptorSets = nullptr;

    // M3 "device-local staging" addition: buffer→buffer copy for the one-shot staging
    // uploads that feed DEVICE_LOCAL vertex/index buffers (create-time initial data and
    // every UpdateBuffer re-stage).
    PFN_vkCmdCopyBuffer vkCmdCopyBuffer = nullptr;

    // M2d "offscreen RT" additions: core-1.3 dynamic rendering. The instance/device gate is
    // probed at bring-up; when unavailable the device stays fully classic (M2c behavior)
    // and offscreen passes degrade to a documented warning instead of failing creation.
    PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2 = nullptr;
    PFN_vkCmdBeginRendering vkCmdBeginRendering = nullptr;
    PFN_vkCmdEndRendering vkCmdEndRendering = nullptr;

    /// Opens the platform Vulkan loader library by its conventional sonames and resolves
    /// vkGetInstanceProcAddr plus the global-level entry points above. `lsan`-clean as well:
    /// the loader handle is intentionally leaked for the process lifetime (dlclose on a
    /// library Vulkan registers atexit hooks against is the classic crash recipe; this is the
    /// same policy GLFW documents for its own glfwWindowHint'd Vulkan path).
    /// Returns false — logging why — when no loader library had the entry point.
    [[nodiscard]] bool LoadGlobal();

    /// Resolves the instance-level entry points for `instance`. Must be called after the
    /// instance exists; LoadGlobal() must have succeeded first.
    [[nodiscard]] bool LoadInstance(VkInstance instance);

    /// Resolves the device-level entry points for `device`. LoadInstance() must have
    /// succeeded first (this uses its vkGetDeviceProcAddr).
    [[nodiscard]] bool LoadDevice(VkDevice device);

    /// True after LoadGlobal() succeeded — the device gates further work on this so a
    /// mid-cascade failure cannot leave partially-resolved entry points in use.
    [[nodiscard]] bool AreGlobalsLoaded() const noexcept { return m_getInstanceProcAddr != nullptr; }

    /// One-off instance-extension proc resolution *from this instance* (the canonical answer
    /// for entry points LoadInstance does not track — e.g. WSI creators like the VK_EXT_
    /// headless_surface one). Null when unsupported or before LoadGlobal() succeeded.
    [[nodiscard]] void* ResolveVkProc(VkInstance instance, const char* name) const noexcept {
        if (m_getInstanceProcAddr == nullptr) {
            return nullptr;
        }
        return reinterpret_cast<void*>(m_getInstanceProcAddr(instance, name));
    }

private:
    PFN_vkGetInstanceProcAddr m_getInstanceProcAddr = nullptr;
};

} // namespace AE::Render
