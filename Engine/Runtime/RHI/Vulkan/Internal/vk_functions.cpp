// Copyright (c) 2026 Westward Studio. All Rights Reserved.



#include "vk_functions.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "logging_macros.h"

namespace AE::Render {
namespace {

void* g_vulkanLibraryHandle = nullptr;

template <typename T>
[[nodiscard]] bool ResolveGlobal(T& outPointer, const PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                                 const char* name) {
    // Vulkan entry points are resolved via vkGetInstanceProcAddr from the very start (never
    // dlsym directly — only vkGetInstanceProcAddr and the "base" globals are guaranteed to be
    // exported symbols at all on all loaders), passing VK_NULL_HANDLE for the instance per the
    // VK_EXT_debug_utils-era specification for instance-checking queries.
    void* proc = reinterpret_cast<void*>(getInstanceProcAddr(nullptr, name));
    outPointer = reinterpret_cast<T>(proc);
    if (proc == nullptr) {
        AE_WARNING("VkFunctions: required Vulkan entry point '{}' is unavailable", name);
        return false;
    }
    return true;
}

template <typename T>
[[nodiscard]] bool ResolveInstance(T& outPointer, const PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                                   const VkInstance instance, const char* name) {
    void* proc = reinterpret_cast<void*>(getInstanceProcAddr(instance, name));
    outPointer = reinterpret_cast<T>(proc);
    if (proc == nullptr) {
        AE_WARNING("VkFunctions: instance entry point '{}' is unavailable", name);
        return false;
    }
    return true;
}

template <typename T>
[[nodiscard]] bool ResolveDevice(T& outPointer, const PFN_vkGetDeviceProcAddr getDeviceProcAddr,
                                 const VkDevice device, const char* name) {
    void* proc = reinterpret_cast<void*>(getDeviceProcAddr(device, name));
    outPointer = reinterpret_cast<T>(proc);
    if (proc == nullptr) {
        AE_WARNING("VkFunctions: device entry point '{}' is unavailable", name);
        return false;
    }
    return true;
}

} // namespace

bool VkFunctions::LoadGlobal() {
    // Conventional Vulkan loader sonames, most-specific first. The try-list duplicates exactly
    // what GLFW itself probes in its own Vulkan path, so hosts GLFW can already enumerate for
    // glfwVulkanSupported() are by construction hosts this loader covers. The handle is
    // deliberately never dlclose'd — see the header for the documented leak rationale.
    static constexpr const char* kLoaderNames[] = {
        "libvulkan.so.1",
        "libvulkan.so",
        "vulkan-1.dll",
        "libvulkan.1.dylib",  // MoltenVK-era macOS, same future-port rationale.
    };
    for (const char* loaderName : kLoaderNames) {
#if defined(_WIN32)
        g_vulkanLibraryHandle = static_cast<void*>(LoadLibraryExA(loaderName, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
#else
        g_vulkanLibraryHandle = dlopen(loaderName, RTLD_NOW | RTLD_LOCAL);
#endif
        if (g_vulkanLibraryHandle != nullptr) {
            break;
        }
    }
    if (g_vulkanLibraryHandle == nullptr) {
        AE_WARNING("VkFunctions: no Vulkan loader library found (tried libvulkan.so.1 et al.) — "
                    "is an ICD such as mesa-vulkan-drivers installed?");
        return false;
    }
#if defined(_WIN32)
    void* gipaRaw = reinterpret_cast<void*>(
        GetProcAddress(static_cast<HMODULE>(g_vulkanLibraryHandle), "vkGetInstanceProcAddr"));
#else
    void* gipaRaw = dlsym(g_vulkanLibraryHandle, "vkGetInstanceProcAddr");
#endif
    if (gipaRaw == nullptr) {
        AE_WARNING("VkFunctions: Vulkan loader exports no vkGetInstanceProcAddr — unusable loader");
        return false;
    }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipaRaw);
    m_getInstanceProcAddr = gipa;

    bool allResolved = true;
    allResolved &= ResolveGlobal(vkCreateInstance, gipa, "vkCreateInstance");
    // vkEnumerateInstanceVersion is OPTIONAL: introduced in Vulkan 1.1 — a legacy 1.0 loader
    // correctly lacks it, and the caller then assumes API version 1.0. Resolve, but a null
    // here must not fail the table.
    void* enumerateVersion = reinterpret_cast<void*>(gipa(nullptr, "vkEnumerateInstanceVersion"));
    vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(enumerateVersion);
    return allResolved;
}

bool VkFunctions::LoadInstance(const VkInstance instance) {
    const PFN_vkGetInstanceProcAddr gipa = m_getInstanceProcAddr;
    bool allResolved = true;
    allResolved &= ResolveInstance(vkDestroyInstance, gipa, instance, "vkDestroyInstance");
    allResolved &= ResolveInstance(vkEnumeratePhysicalDevices, gipa, instance, "vkEnumeratePhysicalDevices");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceProperties, gipa, instance, "vkGetPhysicalDeviceProperties");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceFeatures, gipa, instance, "vkGetPhysicalDeviceFeatures");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceQueueFamilyProperties, gipa, instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    allResolved &= ResolveInstance(vkEnumerateDeviceExtensionProperties, gipa, instance, "vkEnumerateDeviceExtensionProperties");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceSurfaceSupportKHR, gipa, instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    // OPTIONAL M2d probe entry: core in 1.1+. A 1.0-only loader must still bring the device
    // up (the dynamic-rendering gate then stays OFF and the M2c classic behavior persists),
    // so its absence is NOT a bring-up failure.
    (void)ResolveInstance(vkGetPhysicalDeviceFeatures2, gipa, instance,
                          "vkGetPhysicalDeviceFeatures2");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, gipa, instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceSurfaceFormatsKHR, gipa, instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceSurfacePresentModesKHR, gipa, instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceMemoryProperties, gipa, instance, "vkGetPhysicalDeviceMemoryProperties");
    allResolved &= ResolveInstance(vkGetPhysicalDeviceFormatProperties, gipa, instance, "vkGetPhysicalDeviceFormatProperties");
    allResolved &= ResolveInstance(vkCreateDevice, gipa, instance, "vkCreateDevice");
    allResolved &= ResolveInstance(vkGetDeviceProcAddr, gipa, instance, "vkGetDeviceProcAddr");
    allResolved &= ResolveInstance(vkDestroySurfaceKHR, gipa, instance, "vkDestroySurfaceKHR");
    return allResolved;
}

bool VkFunctions::LoadDevice(const VkDevice device) {
    if (vkGetDeviceProcAddr == nullptr) {
        return false;
    }
    const PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    bool allResolved = true;
    allResolved &= ResolveDevice(vkDestroyDevice, gdpa, device, "vkDestroyDevice");
    allResolved &= ResolveDevice(vkGetDeviceQueue, gdpa, device, "vkGetDeviceQueue");
    allResolved &= ResolveDevice(vkCreateSwapchainKHR, gdpa, device, "vkCreateSwapchainKHR");
    allResolved &= ResolveDevice(vkDestroySwapchainKHR, gdpa, device, "vkDestroySwapchainKHR");
    allResolved &= ResolveDevice(vkGetSwapchainImagesKHR, gdpa, device, "vkGetSwapchainImagesKHR");
    allResolved &= ResolveDevice(vkAcquireNextImageKHR, gdpa, device, "vkAcquireNextImageKHR");
    allResolved &= ResolveDevice(vkCreateImageView, gdpa, device, "vkCreateImageView");
    allResolved &= ResolveDevice(vkDestroyImageView, gdpa, device, "vkDestroyImageView");
    allResolved &= ResolveDevice(vkCreateRenderPass, gdpa, device, "vkCreateRenderPass");
    allResolved &= ResolveDevice(vkDestroyRenderPass, gdpa, device, "vkDestroyRenderPass");
    allResolved &= ResolveDevice(vkCreateFramebuffer, gdpa, device, "vkCreateFramebuffer");
    allResolved &= ResolveDevice(vkDestroyFramebuffer, gdpa, device, "vkDestroyFramebuffer");
    allResolved &= ResolveDevice(vkCreateCommandPool, gdpa, device, "vkCreateCommandPool");
    allResolved &= ResolveDevice(vkDestroyCommandPool, gdpa, device, "vkDestroyCommandPool");
    allResolved &= ResolveDevice(vkAllocateCommandBuffers, gdpa, device, "vkAllocateCommandBuffers");
    allResolved &= ResolveDevice(vkFreeCommandBuffers, gdpa, device, "vkFreeCommandBuffers");
    allResolved &= ResolveDevice(vkBeginCommandBuffer, gdpa, device, "vkBeginCommandBuffer");
    allResolved &= ResolveDevice(vkEndCommandBuffer, gdpa, device, "vkEndCommandBuffer");
    allResolved &= ResolveDevice(vkResetCommandBuffer, gdpa, device, "vkResetCommandBuffer");
    allResolved &= ResolveDevice(vkCmdPipelineBarrier, gdpa, device, "vkCmdPipelineBarrier");
    allResolved &= ResolveDevice(vkCmdCopyImageToBuffer, gdpa, device, "vkCmdCopyImageToBuffer");
    allResolved &= ResolveDevice(vkCmdBlitImage, gdpa, device, "vkCmdBlitImage");
    allResolved &= ResolveDevice(vkCreateQueryPool, gdpa, device, "vkCreateQueryPool");
    allResolved &= ResolveDevice(vkDestroyQueryPool, gdpa, device, "vkDestroyQueryPool");
    allResolved &= ResolveDevice(vkGetQueryPoolResults, gdpa, device, "vkGetQueryPoolResults");
    allResolved &= ResolveDevice(vkCmdResetQueryPool, gdpa, device, "vkCmdResetQueryPool");
    allResolved &= ResolveDevice(vkCmdWriteTimestamp, gdpa, device, "vkCmdWriteTimestamp");
    allResolved &= ResolveDevice(vkCmdBeginQuery, gdpa, device, "vkCmdBeginQuery");
    allResolved &= ResolveDevice(vkCmdEndQuery, gdpa, device, "vkCmdEndQuery");
    allResolved &= ResolveDevice(vkCreateBuffer, gdpa, device, "vkCreateBuffer");
    allResolved &= ResolveDevice(vkDestroyBuffer, gdpa, device, "vkDestroyBuffer");
    allResolved &= ResolveDevice(vkGetBufferMemoryRequirements, gdpa, device, "vkGetBufferMemoryRequirements");
    allResolved &= ResolveDevice(vkAllocateMemory, gdpa, device, "vkAllocateMemory");
    allResolved &= ResolveDevice(vkFreeMemory, gdpa, device, "vkFreeMemory");
    allResolved &= ResolveDevice(vkBindBufferMemory, gdpa, device, "vkBindBufferMemory");
    allResolved &= ResolveDevice(vkMapMemory, gdpa, device, "vkMapMemory");
    allResolved &= ResolveDevice(vkUnmapMemory, gdpa, device, "vkUnmapMemory");
    allResolved &= ResolveDevice(vkCmdBeginRenderPass, gdpa, device, "vkCmdBeginRenderPass");
    allResolved &= ResolveDevice(vkCmdEndRenderPass, gdpa, device, "vkCmdEndRenderPass");
    allResolved &= ResolveDevice(vkCreateSemaphore, gdpa, device, "vkCreateSemaphore");
    allResolved &= ResolveDevice(vkDestroySemaphore, gdpa, device, "vkDestroySemaphore");
    // OPTIONAL timeline-semaphore entries (core 1.2, additive): absence only disables the
    // timelineSemaphores capability, never the device.
    (void)ResolveDevice(vkGetSemaphoreCounterValue, gdpa, device, "vkGetSemaphoreCounterValue");
    (void)ResolveDevice(vkWaitSemaphores, gdpa, device, "vkWaitSemaphores");
    (void)ResolveDevice(vkSignalSemaphore, gdpa, device, "vkSignalSemaphore");
    allResolved &= ResolveDevice(vkCreateFence, gdpa, device, "vkCreateFence");
    allResolved &= ResolveDevice(vkDestroyFence, gdpa, device, "vkDestroyFence");
    allResolved &= ResolveDevice(vkGetFenceStatus, gdpa, device, "vkGetFenceStatus");
    allResolved &= ResolveDevice(vkWaitForFences, gdpa, device, "vkWaitForFences");
    allResolved &= ResolveDevice(vkResetFences, gdpa, device, "vkResetFences");
    allResolved &= ResolveDevice(vkQueueSubmit, gdpa, device, "vkQueueSubmit");
    allResolved &= ResolveDevice(vkQueuePresentKHR, gdpa, device, "vkQueuePresentKHR");
    allResolved &= ResolveDevice(vkQueueWaitIdle, gdpa, device, "vkQueueWaitIdle");
    allResolved &= ResolveDevice(vkCreateShaderModule, gdpa, device, "vkCreateShaderModule");
    allResolved &= ResolveDevice(vkDestroyShaderModule, gdpa, device, "vkDestroyShaderModule");
    // Core Vulkan 1.0, but resolved without contributing to allResolved: a device that cannot
    // provide them still initialises, running with per-launch pipeline compilation as before.
    (void)ResolveDevice(vkCreatePipelineCache, gdpa, device, "vkCreatePipelineCache");
    (void)ResolveDevice(vkDestroyPipelineCache, gdpa, device, "vkDestroyPipelineCache");
    (void)ResolveDevice(vkGetPipelineCacheData, gdpa, device, "vkGetPipelineCacheData");
    allResolved &= ResolveDevice(vkCreatePipelineLayout, gdpa, device, "vkCreatePipelineLayout");
    allResolved &= ResolveDevice(vkDestroyPipelineLayout, gdpa, device, "vkDestroyPipelineLayout");
    allResolved &= ResolveDevice(vkCreateGraphicsPipelines, gdpa, device, "vkCreateGraphicsPipelines");
    allResolved &= ResolveDevice(vkCreateComputePipelines, gdpa, device, "vkCreateComputePipelines");
    allResolved &= ResolveDevice(vkDestroyPipeline, gdpa, device, "vkDestroyPipeline");
    allResolved &= ResolveDevice(vkCmdBindPipeline, gdpa, device, "vkCmdBindPipeline");
    allResolved &= ResolveDevice(vkCmdDispatch, gdpa, device, "vkCmdDispatch");
    allResolved &= ResolveDevice(vkCmdBindVertexBuffers, gdpa, device, "vkCmdBindVertexBuffers");
    allResolved &= ResolveDevice(vkCmdBindIndexBuffer, gdpa, device, "vkCmdBindIndexBuffer");
    allResolved &= ResolveDevice(vkCmdDraw, gdpa, device, "vkCmdDraw");
    allResolved &= ResolveDevice(vkCmdDrawIndexed, gdpa, device, "vkCmdDrawIndexed");
    allResolved &= ResolveDevice(vkCmdDrawIndexedIndirect, gdpa, device, "vkCmdDrawIndexedIndirect");
    allResolved &= ResolveDevice(vkCmdSetViewport, gdpa, device, "vkCmdSetViewport");
    allResolved &= ResolveDevice(vkCmdSetScissor, gdpa, device, "vkCmdSetScissor");
    allResolved &= ResolveDevice(vkCreateImage, gdpa, device, "vkCreateImage");
    allResolved &= ResolveDevice(vkDestroyImage, gdpa, device, "vkDestroyImage");
    allResolved &= ResolveDevice(vkGetImageMemoryRequirements, gdpa, device, "vkGetImageMemoryRequirements");
    allResolved &= ResolveDevice(vkBindImageMemory, gdpa, device, "vkBindImageMemory");
    allResolved &= ResolveDevice(vkCreateDescriptorSetLayout, gdpa, device, "vkCreateDescriptorSetLayout");
    allResolved &= ResolveDevice(vkDestroyDescriptorSetLayout, gdpa, device, "vkDestroyDescriptorSetLayout");
    allResolved &= ResolveDevice(vkCreateDescriptorPool, gdpa, device, "vkCreateDescriptorPool");
    allResolved &= ResolveDevice(vkDestroyDescriptorPool, gdpa, device, "vkDestroyDescriptorPool");
    allResolved &= ResolveDevice(vkAllocateDescriptorSets, gdpa, device, "vkAllocateDescriptorSets");
    allResolved &= ResolveDevice(vkUpdateDescriptorSets, gdpa, device, "vkUpdateDescriptorSets");
    allResolved &= ResolveDevice(vkCmdBindDescriptorSets, gdpa, device, "vkCmdBindDescriptorSets");
    allResolved &= ResolveDevice(vkCmdPushConstants, gdpa, device, "vkCmdPushConstants");
    allResolved &= ResolveDevice(vkCreateSampler, gdpa, device, "vkCreateSampler");
    allResolved &= ResolveDevice(vkDestroySampler, gdpa, device, "vkDestroySampler");
    allResolved &= ResolveDevice(vkCmdCopyBufferToImage, gdpa, device, "vkCmdCopyBufferToImage");
    allResolved &= ResolveDevice(vkFreeDescriptorSets, gdpa, device, "vkFreeDescriptorSets");
    allResolved &= ResolveDevice(vkCmdCopyBuffer, gdpa, device, "vkCmdCopyBuffer");
    // Dynamic rendering is OPTIONAL (M2d gate): resolve without failing — the device probes
    // support/enables the feature independently and falls back to the classic render-pass
    // path when these are absent.
    (void)ResolveDevice(vkCmdBeginRendering, gdpa, device, "vkCmdBeginRendering");
    (void)ResolveDevice(vkCmdEndRendering, gdpa, device, "vkCmdEndRendering");
    return allResolved;
}

} // namespace AE::Render
