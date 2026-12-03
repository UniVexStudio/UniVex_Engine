// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//
// VulkanRenderDevice implementation — the M1 bootstrap bring-up pipeline:
//
//   1. LoadGlobal()          (dlopen loader, global entry points)
//   2. vkCreateInstance         (with the window's required WSI extensions)
//   3. Physical device pickup   (first discrete-or-integrated GPU with a graphics+present queue)
//   4. vkCreateDevice           (single queue family, VK_KHR_swapchain enabled)
//   5. Window surface           (through the Window::IVulkanWindowSurface capability bridge;
//                                opaque handles at the boundary, real VkSurfaceKHR here)
//   6. Swapchain + image views  (FIFO present mode, 8-bit RGBA/BGRA sRGB surface pick)
//   7. Render pass / framebuffers / per-frame sync (one frame in flight — header documents why)
//
// Every step's failure path is a logged bail returning nullptr from Create(); the destructor
// destroys strictly in reverse construction order, so a partially-completed bring-up is torn
// down by precisely the members that finished.
//
// Clear-colour provenance: the M1 device presents an engineering "visible life" clear — a
// muted blue-grey — as its only frame content. Deterministic, self-documenting in a screenshot,
// and impossible to confuse with real scene output; successive milestones replace it once the
// pipeline graph exists.


#include "vulkan_render_device.h"
#include "bindless_texture_table.h"
#include "vulkan_composite_alpha_policy.h"
#include "vulkan_present_mode_policy.h"
#include "vulkan_validation_policy.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "vulkan_pipeline_cache_blob.h"

#include "spirv_reflect.h"

#include "logging_macros.h"
#include "i_command_buffer.h"
#include "recorded_command.h"
#include "i_vulkan_window_surface.h"
#include "vk_functions.h"

namespace AE::Render {

// The M1 engineering clear colour: muted blue-grey, linear-space shortcuts acceptable here
// because the surface format is sRGB and the values are literal displays of "the device works".
constexpr float kBootstrapClearRed = 0.05F;
constexpr float kBootstrapClearGreen = 0.07F;
constexpr float kBootstrapClearBlue = 0.12F;
constexpr float kBootstrapClearAlpha = 1.0F;

[[nodiscard]] inline VkSurfaceKHR ToVkSurface(const std::uintptr_t bits) noexcept {
    // The bridge contract: 0 = failure/unavailable; otherwise the exact VkSurfaceKHR bits or
    // pointer bytes. Vulkan's headers define non-dispatchable handles two ways — an opaque
    // struct pointer when VK_USE_64_BIT_PTR_DEFINES == 1 (the default on 64-bit builds) or a
    // plain uint64_t when 0 — and the bridge is ABI-safe either way, since both fit uintptr_t.
    return std::bit_cast<VkSurfaceKHR>(bits); // both forms are exactly pointer-sized/uint64-sized
}

[[nodiscard]] inline bool HasInstanceLayer(PFN_vkEnumerateInstanceLayerProperties enumerateLayers,
                                       const char* requestedName) {
    if (enumerateLayers == nullptr) {
        return false;
    }
    std::uint32_t count = 0U;
    if (enumerateLayers(&count, nullptr) != VK_SUCCESS || count == 0U) {
        return false;
    }
    std::vector<VkLayerProperties> properties(count);
    if (enumerateLayers(&count, properties.data()) != VK_SUCCESS) {
        return false;
    }
    return std::any_of(properties.begin(), properties.begin() + count, [requestedName](const auto& property) {
        return std::strcmp(property.layerName, requestedName) == 0;
    });
}

[[nodiscard]] inline bool HasInstanceExtension(PFN_vkEnumerateInstanceExtensionProperties enumerateExtensions,
                                           const char* requestedName) {
    if (enumerateExtensions == nullptr) {
        return false;
    }
    std::uint32_t count = 0U;
    if (enumerateExtensions(nullptr, &count, nullptr) != VK_SUCCESS || count == 0U) {
        return false;
    }
    std::vector<VkExtensionProperties> properties(count);
    if (enumerateExtensions(nullptr, &count, properties.data()) != VK_SUCCESS) {
        return false;
    }
    return std::any_of(properties.begin(), properties.begin() + count, [requestedName](const auto& property) {
        return std::strcmp(property.extensionName, requestedName) == 0;
    });
}

inline VKAPI_ATTR VkBool32 VKAPI_CALL VulkanValidationMessageCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData, void*) {
    const char* const message = callbackData != nullptr && callbackData->pMessage != nullptr
                                    ? callbackData->pMessage
                                    : "(validation layer supplied no message)";
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0U) {
        AE_ERROR("Vulkan validation: {}", message);
    } else {
        AE_WARNING("Vulkan validation: {}", message);
    }
    return VK_FALSE;
}

/// M2e: RHI load-op contract → attachment load op. The swapchain's full-frame-clear policy
/// stays its own thing (see Present); these route the offscreen/pass-level request.
[[nodiscard]] constexpr VkAttachmentLoadOp ToVkLoadOp(const LoadOp loadOp) noexcept {
    switch (loadOp) {
        case LoadOp::Clear:    return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case LoadOp::Load:     return VK_ATTACHMENT_LOAD_OP_LOAD;
        case LoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    }
    return VK_ATTACHMENT_LOAD_OP_CLEAR; // unreachable; constexpr-safe default
}

/// Tier 2.5: LoadOp's store twin. Same contract — invalid enums fall back to the safe
/// value (STORE keeps content; a discard default could lose a pass silently).
[[nodiscard]] constexpr VkAttachmentStoreOp ToVkStoreOp(const StoreOp storeOp) noexcept {
    switch (storeOp) {
        case StoreOp::Store:   return VK_ATTACHMENT_STORE_OP_STORE;
        case StoreOp::DontCare: return VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    return VK_ATTACHMENT_STORE_OP_STORE; // unreachable; constexpr-safe default
}

/// Tier 2.1: explicit RHI → Vulkan rasterizer mappings. Every switch covers all enumerators and
/// ends in a constexpr-safe default reproducing the pre-2.1 hardcoded value — an invalid enum
/// can never produce an undefined `Vk*` value.
[[nodiscard]] constexpr VkCullModeFlags ToVkCullMode(const CullMode mode) noexcept {
    switch (mode) {
        case CullMode::None:         return VK_CULL_MODE_NONE;
        case CullMode::Front:        return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back:         return VK_CULL_MODE_BACK_BIT;
        case CullMode::FrontAndBack: return VK_CULL_MODE_FRONT_AND_BACK;
    }
    return VK_CULL_MODE_NONE; // unreachable; constexpr-safe default
}

[[nodiscard]] constexpr VkFrontFace ToVkFrontFace(const FrontFace face) noexcept {
    switch (face) {
        case FrontFace::CounterClockwise: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
        case FrontFace::Clockwise:        return VK_FRONT_FACE_CLOCKWISE;
    }
    return VK_FRONT_FACE_COUNTER_CLOCKWISE; // unreachable; constexpr-safe default
}

[[nodiscard]] constexpr VkPolygonMode ToVkFillMode(const FillMode mode) noexcept {
    switch (mode) {
        case FillMode::Fill:      return VK_POLYGON_MODE_FILL;
        case FillMode::Wireframe: return VK_POLYGON_MODE_LINE;
    }
    return VK_POLYGON_MODE_FILL; // unreachable; constexpr-safe default
}

[[nodiscard]] constexpr VkCompareOp ToVkDepthCompare(const DepthCompare compare) noexcept {
    switch (compare) {
        case DepthCompare::Never:          return VK_COMPARE_OP_NEVER;
        case DepthCompare::Less:           return VK_COMPARE_OP_LESS;
        case DepthCompare::Equal:          return VK_COMPARE_OP_EQUAL;
        case DepthCompare::LessOrEqual:    return VK_COMPARE_OP_LESS_OR_EQUAL;
        case DepthCompare::Greater:        return VK_COMPARE_OP_GREATER;
        case DepthCompare::NotEqual:       return VK_COMPARE_OP_NOT_EQUAL;
        case DepthCompare::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case DepthCompare::Always:         return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_LESS; // unreachable; constexpr-safe default (the unified RHI default)
}

[[nodiscard]] constexpr VkStencilOp ToVkStencilOp(const StencilOp op) noexcept {
    switch (op) {
        case StencilOp::Keep: return VK_STENCIL_OP_KEEP;
        case StencilOp::Zero: return VK_STENCIL_OP_ZERO;
        case StencilOp::Replace: return VK_STENCIL_OP_REPLACE;
        case StencilOp::IncrementClamp: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case StencilOp::DecrementClamp: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case StencilOp::Invert: return VK_STENCIL_OP_INVERT;
        case StencilOp::IncrementWrap: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case StencilOp::DecrementWrap: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    }
    return VK_STENCIL_OP_KEEP;
}

[[nodiscard]] constexpr VkImageAspectFlags DepthAspect(const TextureFormat format) noexcept {
    return IsDepthStencilFormat(format)
               ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                 VK_IMAGE_ASPECT_STENCIL_BIT)
               : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT);
}

[[nodiscard]] constexpr VkStencilOpState ToVkStencilState(const StencilFaceState& state) noexcept {
    VkStencilOpState result{};
    result.failOp = ToVkStencilOp(state.stencilFail);
    result.passOp = ToVkStencilOp(state.depthPass);
    result.depthFailOp = ToVkStencilOp(state.depthFail);
    result.compareOp = ToVkDepthCompare(state.compare);
    result.compareMask = state.compareMask;
    result.writeMask = state.writeMask;
    result.reference = state.reference;
    return result;
}



// --- M2b uniform reflection support types (module-internal) --------------------------------

/// One named uniform inside a uniform block or the push-constant block (M2b resolution unit
/// for SetUniform*): flat top-level members only — nested struct flattening is documented
/// outside this slice.
struct UniformMemberRef {
    std::string name;
    ShaderDataType type = ShaderDataType::Float;
    std::uint32_t offset = 0U;    // byte offset inside its block
    std::uint32_t size = 0U;      // byte size (GL-style write bounds)
    std::int32_t blockIndex = -1; // index into uniformBlocks; -1 == push-constant member
    std::uint32_t arraySize = 1U;
    std::uint32_t arrayStride = 0U;
};
/// Vulkan guarantees maxBoundDescriptorSets >= 4 on every conformant device. WP5a builds one
/// VkDescriptorSetLayout per descriptor set up to the highest set index reflected by the shader
/// (sets 0..3), and orders reflected resource slots by (set, binding) ascending.
constexpr std::uint32_t kMaxDescriptorSets = 4U;

/// One reflected uniform block (descriptor sets 0..3; one (set, binding) == one block).
struct UniformBlockRef {
    std::uint32_t set = 0U;
    std::uint32_t binding = 0U;
    std::uint32_t size = 0U;
    VkShaderStageFlags stageFlags = 0U;
    std::vector<std::byte> shadow; // CPU-side live copy written by SetUniform* replay
    std::vector<UniformMemberRef> members;
};
struct PushConstantBlockRef {
    std::uint32_t offset = 0U;
    std::uint32_t size = 0U;
    VkShaderStageFlags stageFlags = 0U;
    std::vector<std::byte> shadow;
    std::vector<UniformMemberRef> members;
    bool valid = false;
};

/// One reflected texture-family binding (M2c combined-image-sampler; M2f the separate
/// SAMPLED_IMAGE form; M5b STORAGE_IMAGE): RHI texture "slots" mirror GL texture units — the
/// pipeline's i-th texture-family binding (sorted ascending by (set, binding), sampled and
/// storage forms sharing ONE slot space) is fed from global BindTexture slot i.
struct TextureSlotRef {
    std::uint32_t set = 0U;
    std::uint32_t binding = 0U;
    std::string name; // reflected sampler/image name (diagnostics or SetUniformInt mapping)
    VkShaderStageFlags stageFlags = 0U;
    std::uint32_t arrayCount = 1U;
    bool separateSampler = false; // M2f: SAMPLED_IMAGE form (pairs with the fixed device sampler)
    // M5b: STORAGE_IMAGE form (imageLoad/imageStore). Such slots write a STORAGE_IMAGE
    // descriptor with VK_IMAGE_LAYOUT_GENERAL and permanently transition their texture to
    // GENERAL (a valid — if unoptimal — sampling layout, so cached sampled descriptors of
    // the same texture get invalidated and rewritten with the GENERAL layout too).
    bool isStorageImage = false;
    bool isCubemap = false;
};

/// One reflected STORAGE_BUFFER binding (M2f): slot semantics mirror the texture slots — the
/// i-th storage binding (sorted ascending by (set, binding)) is fed from BindStorageBuffer
/// slot i.
struct StorageSlotRef {
    std::uint32_t set = 0U;
    std::uint32_t binding = 0U;
    std::string name; // reflected block name (diagnostics only; binding is by slot)
    VkShaderStageFlags stageFlags = 0U;
};

/// One reflected standalone SAMPLER binding (M2f): always written with the device's single
/// fixed sampler — the RHI exposes one linear/trilinear, clamp-to-edge sampling shape; the
/// sampled image view itself bounds the available mip range.
struct SamplerSlotRef {
    std::uint32_t set = 0U;
    std::uint32_t binding = 0U;
    VkShaderStageFlags stageFlags = 0U;
};


struct VulkanRenderDevice::Impl {
    Impl(Window::IWindowManager* windowManagerIn, Window::IVulkanWindowSurface* bridgeIn,
            bool enableValidationLayersIn)
        : windowManager(windowManagerIn), bridge(bridgeIn),
          validationLayersRequested(enableValidationLayersIn) {}

    Window::IWindowManager* windowManager; // nullable: bridge-direct ("headless") construction
    Window::IVulkanWindowSurface* bridge = nullptr;
    bool validationLayersRequested = false;

    VkFunctions vk;

    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT validationMessenger = VK_NULL_HANDLE;
    PFN_vkDestroyDebugUtilsMessengerEXT destroyValidationMessenger = nullptr;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    /// Persistent pipeline cache (core Vulkan 1.0). Empty path or a missing driver entry point
    /// leaves this VK_NULL_HANDLE, and every pipeline is then compiled fresh, as before.
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    std::filesystem::path pipelineCachePath;
    std::uint32_t queueFamilyIndex = 0;
    VkQueue presentQueue = VK_NULL_HANDLE; // graphics-capable family also used for present
    VkSurfaceKHR surface = VK_NULL_HANDLE;

    // Vulkan compression capabilities are optional VkPhysicalDeviceFeatures, not implied by
    // VkFormatProperties. Record the exact feature bits enabled on the logical device so the
    // RHI only advertises compressed targets that it may legally create and sample.
    bool textureCompressionBCEnabled = false;
    // Tier 2.2: standalone sampler state. maxSamplerAnisotropy is the physical device limit
    // (queried once at init); samplerAnisotropyEnabled mirrors the optional device feature.
    float maxSamplerAnisotropy = 1.0F;
    bool samplerAnisotropyEnabled = false;
    // Tier 2.3: array/cubemap caps, queried once at init; CreateTexture rejects above them.
    std::uint32_t maxTextureArrayLayers = 1U;
    std::uint32_t maxCubemapSize = 0U;
    std::uint32_t maxTexture3DSize = 0U;
    BindlessTextureTable bindlessTable{};
    std::uint32_t maxColorAttachments = 1U; // Tier 2.4: limits.maxColorAttachments
    bool textureCompressionETC2Enabled = false;
    bool textureCompressionASTCLdrEnabled = false;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;

    // M2d: core-1.3 dynamic rendering is the offscreen-pass foundation (probed at bring-up,
    // enabled at device creation when present). When unsupported, the device keeps its full
    // classic M2c shape and offscreen passes degrade to a one-shot warning + skip. All goes-
    // through-dynamic-rendering decisions branch on useDynamicRendering, never on the probe.
    bool dynamicRenderingSupported = false;
    /// Timeline semaphores: queried from VkPhysicalDeviceVulkan12Features and, when supported,
    /// requested at device creation. The three entry points are device-level, so they cannot be
    /// resolved before vkCreateDevice: the probe only decides what to request, and the
    /// capability may only be advertised once the entries actually resolved after bring-up
    /// (see timelineSemaphoresEnabled below) — a loader without them never claims the feature.
    bool timelineSemaphoresRequested = false;
    /// True only when the feature was requested AND its three device-level entries resolved.
    /// Capability reporting and the semaphore calls themselves gate on this, never on the probe.
    bool timelineSemaphoresEnabled = false;
    bool useDynamicRendering = false;
    bool fillModeNonSolidEnabled = false;
    bool bindlessIndexingEnabled = false;

    // M2d scratch depth for color-only offscreen passes: one DEVICE_LOCAL depth image per
    // encountered extent (same 1-frame-in-flight argument that licenses the single swapchain
    // depth target). Layout is always DEPTH_STENCIL_ATTACHMENT_OPTIMAL between uses; entry
    // barriers discard content with oldLayout=UNDEFINED.
    struct DepthScratch {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    std::map<std::uint64_t, DepthScratch> offscreenDepthScratch; // key: w<<32 | h

    // WP5 5b/5e: attachment format signature for dynamic-rendering VkPipeline variants.
    // colorAttachmentCount == 0 represents a depth-only offscreen pass (e.g., shadow pre-pass).
    struct PipelineRenderingKey {
        std::uint32_t colorAttachmentCount = 0U;
        std::array<VkFormat, 1U + kExtraColorAttachmentCount> colorFormats{};
        VkFormat depthFormat = VK_FORMAT_UNDEFINED;
        VkFormat stencilFormat = VK_FORMAT_UNDEFINED;

        bool operator<(const PipelineRenderingKey& other) const noexcept {
            if (colorAttachmentCount != other.colorAttachmentCount) {
                return colorAttachmentCount < other.colorAttachmentCount;
            }
            for (std::uint32_t i = 0U; i < colorAttachmentCount; ++i) {
                if (colorFormats[i] != other.colorFormats[i]) {
                    return colorFormats[i] < other.colorFormats[i];
                }
            }
            if (depthFormat != other.depthFormat) {
                return depthFormat < other.depthFormat;
            }
            return stencilFormat < other.stencilFormat;
        }

        bool operator==(const PipelineRenderingKey& other) const noexcept {
            if (colorAttachmentCount != other.colorAttachmentCount ||
                depthFormat != other.depthFormat ||
                stencilFormat != other.stencilFormat) {
                return false;
            }
            for (std::uint32_t i = 0U; i < colorAttachmentCount; ++i) {
                if (colorFormats[i] != other.colorFormats[i]) {
                    return false;
                }
            }
            return true;
        }
    };

    // Current-frame pass state for the dynamic-rendering flow. Present resets it; the
    // replay lazily opens the needed rendering instance at the first BeginRenderPass op
    // and closes on pass switches or at frame end. Classic mode ignores all of this (its
    // single swapchain render pass is begun upfront exactly as before M2d).
    struct TextureRecord; // fwd: FramePassState carries a pointer to it (M2e)
    struct FramePassState {
        VkClearValue clearValues[2]{}; // 0: color, 1: depth — swapchain load-CLEAR contents
        // WP5c: the load ops the frame's first swapchain pass asked for (dynamic arm only).
        VkAttachmentLoadOp swapchainColorLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        VkAttachmentLoadOp swapchainDepthLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        std::uint32_t swapchainImageIndex = 0U;
        bool barrierDoneForSwapchain = false;   // per-frame image/depth entry transitions
        bool swapchainPassBegunThisFrame = false;
        bool passOpen = false;
        bool openPassIsSwapchain = true;
        VkImage openOffscreenColorImage = VK_NULL_HANDLE; // restored to SHADER_READ at close
        // M5b: the color RECORD of the open offscreen pass (null while swapchain/scratch).
        // A mid-pass storage-image layout transition has to close the instance, barrier, and
        // REOPEN the same pass with Load semantics — the record pointer is what makes the
        // reopen possible from inside the flush (the VkImage handle alone cannot).
        TextureRecord* openOffscreenColorRecord = nullptr;
        std::uint32_t openColorLayer = 0U; // Tier 2.3: layer the open offscreen pass renders
        std::uint32_t openDepthLayer = 0U; // (replayed by the storage-transition reopen below)
        // M2e: the caller depth attached to the open offscreen pass (nullptr for scratch depth
        // — scratch content is never kept, so no tracked restore is needed). Restored to
        // SHADER_READ_ONLY at CloseCurrentPassDynamic() alongside the color image so the
        // depth texture's rest invariant stays "sampleable between passes".
        TextureRecord* openOffscreenDepthRecord = nullptr;
        // Tier 2.4: locations 1..3 of the open offscreen pass (count-validated prefix, no
        // gaps — remembered alongside location 0 so the storage-transition reopen replays
        // the same attachments with Load/Store semantics).
        std::array<TextureRecord*, kExtraColorAttachmentCount> openExtraColorRecords{};
        std::array<std::uint32_t, kExtraColorAttachmentCount> openExtraColorLayers{};
        std::uint32_t openExtraColorCount = 0U;
        // WP5 5b/5e: active rendering instance's attachment format signature.
        PipelineRenderingKey openRenderingKey{};
    };
    FramePassState framePassState;

    // Headless construction (CreateHeadless): no window manager and no external bridge —
    // the device created its own VK_EXT_headless_surface during bring-up and reports a fixed
    // 1280x720 framebuffer wherever a windowed device would consult its bridge.
    bool headless = false;
    static constexpr std::uint32_t kHeadlessFramebufferWidth = 1280U;
    static constexpr std::uint32_t kHeadlessFramebufferHeight = 720U;

    VkExtent2D swapchainExtent{0U, 0U};
    std::vector<VkImage> swapchainImages;
    std::vector<VkImageView> swapchainImageViews;
    struct PooledMemoryAllocation {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize offset = 0U;
        VkDeviceSize size = 0U;
        std::size_t slabIndex = SIZE_MAX;
        bool dedicated = false;
        void* mapped = nullptr;
    };
    struct MemorySlab {
        struct Range {
            std::uint64_t offset = 0U;
            std::uint64_t size = 0U;
        };
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::uint64_t size = 0U;
        std::uint32_t memoryTypeIndex = 0U;
        bool hostVisible = false;
        bool isImage = false;
        void* mapped = nullptr;
        std::vector<Range> freeRanges;
    };
    static constexpr std::uint64_t kMemorySlabSize = 4ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t kPooledMaxAllocationSize = 4ULL * 1024ULL * 1024ULL;
    std::vector<MemorySlab> slabs;

    struct SwapchainDepthTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        bool holdsFrame = false;
    };
    std::vector<std::uint8_t> swapchainImagePresented;
    std::vector<SwapchainDepthTarget> swapchainDepths;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> renderFinishedSemaphores;

    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    static constexpr std::uint32_t kFramesInFlight = 2U;

    struct RetiredBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        PooledMemoryAllocation allocation{};
        std::vector<VkDescriptorSet> descriptorSets;
        std::uint64_t retireAfterEpoch = 0U;
    };
    struct RetiredTexture {
        VkSampler sampler = VK_NULL_HANDLE;
        VkImageView storageView = VK_NULL_HANDLE;
        VkImageView attachmentView = VK_NULL_HANDLE;
        std::vector<VkImageView> extraViews;
        VkImageView view = VK_NULL_HANDLE;
        VkImage image = VK_NULL_HANDLE;
        PooledMemoryAllocation allocation{};
        std::vector<VkDescriptorSet> descriptorSets;
        std::uint64_t retireAfterEpoch = 0U;
    };
    struct RetiredSampler {
        VkSampler sampler = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> descriptorSets;
        std::uint64_t retireAfterEpoch = 0U;
    };
    struct RetiredPipeline {
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::vector<VkPipeline> pipelineVariants;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        std::vector<VkDescriptorSetLayout> descriptorSetLayouts;
        std::vector<VkDescriptorSet> descriptorSets;
        std::uint64_t retireAfterEpoch = 0U;
    };
    struct FrameSyncSlot {
        VkCommandPool commandPool = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkSemaphore imageAvailableSemaphore = VK_NULL_HANDLE;
        VkFence inFlightFence = VK_NULL_HANDLE;
        bool submitted = false;
        std::vector<std::pair<VkSemaphore, std::uint64_t>> inFlightWaits;
        std::vector<std::shared_ptr<void>> inFlightResources;
        std::vector<VkDescriptorSet> deferredDescriptorSetFrees;
        std::vector<RetiredBuffer> retiredBuffers;
        std::vector<RetiredTexture> retiredTextures;
        std::vector<RetiredSampler> retiredSamplers;
        std::vector<RetiredPipeline> retiredPipelines;
    };
    std::array<FrameSyncSlot, kFramesInFlight> frameSlots{};
    std::uint32_t currentFrameSlot = 0U;

    std::unordered_map<std::uint32_t, VkFence> userFences;
    std::uint32_t nextUserFence = 1U;
    // Timeline semaphores, when the device enabled the 1.2 feature and resolved its entries.
    std::unordered_map<std::uint32_t, VkSemaphore> userSemaphores;
    std::uint32_t nextUserSemaphore = 1U;
    // Timestamp queries: one single-sample pool per handle (created by CreateQuery) plus the
    // device's tick length, so results can be reported in nanoseconds like every other backend.
    std::unordered_map<std::uint32_t, VkQueryPool> userQueries;
    std::unordered_map<std::uint32_t, RenderQueryKind> userQueryKinds;
    std::unordered_map<std::uint32_t, bool> userQueryIssued;
    std::uint32_t replayOpenQuery = 0U;
    VkQueryPool replayOpenQueryPool = VK_NULL_HANDLE;
    std::uint32_t nextUserQuery = 1U;
    double timestampPeriodNs = 1.0;
    bool timestampQueriesSupported = false;

    bool usable = false; // signed-off only by the very last bring-up step
    std::uint32_t lastPresentedImageIndex = UINT32_MAX; // UINT32_MAX = no frame presented yet

    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkFormat depthStencilFormat = VK_FORMAT_UNDEFINED;

    // Frame uniform ring: partitioned across kFramesInFlight slots.
    static constexpr std::uint64_t kFrameUboCapacity = 8U * 1024U * 1024U; // 8 MiB per frame
    static constexpr std::uint64_t kFrameUboTotalCapacity = kFrameUboCapacity * kFramesInFlight;
    VkBuffer frameUbo = VK_NULL_HANDLE;
    VkDeviceMemory frameUboMemory = VK_NULL_HANDLE;
    void* frameUboMapped = nullptr;
    std::uint64_t frameUboBaseOffset = 0U;
    std::uint64_t frameUboCursor = 0U;
    std::uint64_t frameUboAlignment = 256U; // device-reported in init; 256 is the spec's max

    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorPool bindlessDescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout bindlessSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet bindlessDescriptorSet = VK_NULL_HANDLE;
    static constexpr std::uint32_t kDescriptorPoolSetCapacity = 4096U;
    static constexpr std::uint32_t kDescriptorPoolUboCapacity = 4096U;
    static constexpr std::uint32_t kDescriptorPoolSamplerCapacity = 16384U;
    // M2f pool types: storage buffers, split sampled images, and standalone samplers.
    static constexpr std::uint32_t kDescriptorPoolStorageCapacity = 4096U;
    static constexpr std::uint32_t kDescriptorPoolSampledImageCapacity = 16384U;
    static constexpr std::uint32_t kDescriptorPoolFixedSamplerCapacity = 4096U;
    // M5b pool type: storage images (imageLoad/imageStore slots, GENERAL layout).
    static constexpr std::uint32_t kDescriptorPoolStorageImageCapacity = 4096U;

    // M2f device-owned descriptor resources: one FIXED sampler (standalone SAMPLER bindings use
    // the shared linear/trilinear, clamp-to-edge shape; each sampled image view bounds its levels)
    // and one zero-filled fallback storage buffer (an unbound or destroyed-after-bind SSBO slot
    // reads deterministic zeros instead of undefined memory — the buffer analogue of the M2c
    // 1x1-white fallback texture; sized for the small metadata-style SSBOs the RHI contract
    // anticipates, never for bulk data).
    VkSampler fixedSampler = VK_NULL_HANDLE;
    VkBuffer fallbackStorageBuffer = VK_NULL_HANDLE;
    VkDeviceMemory fallbackStorageMemory = VK_NULL_HANDLE;
    static constexpr std::uint64_t kFallbackStorageBytes = 256U;
    // M5b: device-owned 1x1 RGBA8 sink for unbound/destroyed/depth storage-image slots —
    // imageStore into the SHARED 1x1-white sampling fallback would corrupt its invariant,
    // so storage gets its own throwaway image (created as a regular texture entry; teardown
    // reaps it with the rest of the textures map). 0 = not yet created.
    std::uint32_t fallbackStorageImageValue = 0U;

    // Finds a memory type index satisfying `typeBits` and ALL `requiredPropertyFlags`;
    // UINT32_MAX when none exists. Extracted from the M2a buffer creation path (now shared by
    // depth images and the frame UBO as well).
    [[nodiscard]] std::uint32_t FindMemoryType(std::uint32_t typeBits,
                                                  VkMemoryPropertyFlags requiredPropertyFlags) const {
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        vk.vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);
        for (std::uint32_t index = 0; index < memoryProperties.memoryTypeCount; ++index) {
            if ((typeBits & (1U << index)) != 0U &&
                (memoryProperties.memoryTypes[index].propertyFlags & requiredPropertyFlags) == requiredPropertyFlags) {
                return index;
            }
        }
        return UINT32_MAX;
    }

    // --- M2a resource tables ---------------------------------------------------------------
    struct BufferRecord {
        VkBuffer buffer = VK_NULL_HANDLE;
        PooledMemoryAllocation allocation{};
        std::uint64_t sizeBytes = 0;
        BufferUsage usage = BufferUsage::Vertex;
        void* mapped = nullptr; // persistently mapped HOST_VISIBLE buffers; nullptr = DEVICE_LOCAL (M3)
        BufferMemory memoryHint = BufferMemory::Auto;            // as requested, for GetBufferDesc
        BufferUpdateFrequency updateFrequency = BufferUpdateFrequency::Static;
    };
    /// The access/stage pair the buffer's consumers use, for the barriers around staging copies
    /// into and out of device-local placements. No geometry stage: the device never enables it.
    struct BufferConsumerSync {
        VkAccessFlags access = 0U;
        VkPipelineStageFlags stages = 0U;
    };
    [[nodiscard]] static BufferConsumerSync ConsumerSyncFor(const BufferUsage usage) noexcept {
        constexpr VkPipelineStageFlags kShaderStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        switch (usage) {
            case BufferUsage::Vertex:
                return {VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT};
            case BufferUsage::Index:
                return {VK_ACCESS_INDEX_READ_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT};
            case BufferUsage::Uniform:
                return {VK_ACCESS_UNIFORM_READ_BIT, kShaderStages};
            case BufferUsage::Storage:
                return {VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, kShaderStages};
            case BufferUsage::IndirectStorage:
                return {VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                            VK_ACCESS_SHADER_WRITE_BIT,
                        kShaderStages | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT};
        }
        return {VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    }

    // M3: one-shot staging upload into a DEVICE_LOCAL buffer (vertex/index). Mirrors the M2c
    // texture-staging discipline exactly: a transient HOST_VISIBLE|COHERENT TRANSFER_SRC
    // buffer, a one-time command buffer on the present queue (graphics queues accept transfer
    // commands; the texture path already proved this on both software stacks), buffer
    // barriers around the copy, and a full-idle wait before anything is torn down — so the
    // caller-visible update contract ("what you wrote is what the GPU reads next") is
    // identical to the host-visible path; only placement/traffic differs.
    [[nodiscard]] bool UploadToDeviceLocalBuffer(const BufferRecord& record,
                                                    std::span<const std::byte> data,
                                                    std::size_t offset) {
        if (data.empty()) {
            return true;
        }
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        const auto freeStaging = [&]() {
            if (stagingBuffer != VK_NULL_HANDLE) {
                vk.vkDestroyBuffer(device, stagingBuffer, nullptr);
            }
            if (stagingMemory != VK_NULL_HANDLE) {
                vk.vkFreeMemory(device, stagingMemory, nullptr);
            }
        };
        VkBufferCreateInfo stagingInfo{};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = data.size();
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.vkCreateBuffer(device, &stagingInfo, nullptr, &stagingBuffer) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements stagingRequirements{};
        vk.vkGetBufferMemoryRequirements(device, stagingBuffer, &stagingRequirements);
        const std::uint32_t stagingMemoryType = FindMemoryType(
            stagingRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo stagingAllocateInfo{};
        stagingAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAllocateInfo.allocationSize = stagingRequirements.size;
        stagingAllocateInfo.memoryTypeIndex = stagingMemoryType;
        void* stagingMapped = nullptr;
        if (stagingMemoryType == UINT32_MAX ||
            vk.vkAllocateMemory(device, &stagingAllocateInfo, nullptr, &stagingMemory) != VK_SUCCESS ||
            vk.vkBindBufferMemory(device, stagingBuffer, stagingMemory, 0U) != VK_SUCCESS ||
            vk.vkMapMemory(device, stagingMemory, 0U, data.size(), 0U, &stagingMapped) != VK_SUCCESS ||
            stagingMapped == nullptr) {
            freeStaging();
            return false;
        }
        std::memcpy(stagingMapped, data.data(), data.size());
        vk.vkUnmapMemory(device, stagingMemory);

        VkCommandBufferAllocateInfo commandAllocateInfo{};
        commandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandAllocateInfo.commandPool = commandPool;
        commandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandAllocateInfo.commandBufferCount = 1U;
        VkCommandBuffer transferCommands = VK_NULL_HANDLE;
        if (vk.vkAllocateCommandBuffers(device, &commandAllocateInfo, &transferCommands) != VK_SUCCESS ||
            transferCommands == VK_NULL_HANDLE) {
            freeStaging();
            return false;
        }
        const auto freeCommands = [&]() {
            vk.vkFreeCommandBuffers(device, commandPool, 1U, &transferCommands);
        };
        VkCommandBufferBeginInfo transferBegin{};
        transferBegin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        transferBegin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.vkBeginCommandBuffer(transferCommands, &transferBegin) != VK_SUCCESS) {
            freeCommands();
            freeStaging();
            return false;
        }
        // Buffer memory hints: any usage may be device-local now, so the barriers name the
        // usage's own consumers (vertex input, shader stages, indirect draw) instead of assuming
        // a vertex/index buffer.
        const BufferConsumerSync consumer = ConsumerSyncFor(record.usage);
        VkBufferMemoryBarrier acquireDst{};
        acquireDst.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        acquireDst.srcAccessMask = consumer.access;
        acquireDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        acquireDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        acquireDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        acquireDst.buffer = record.buffer;
        acquireDst.offset = static_cast<VkDeviceSize>(offset);
        acquireDst.size = data.size();
        vk.vkCmdPipelineBarrier(transferCommands, consumer.stages,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 1U, &acquireDst,
                                0U, nullptr);
        VkBufferCopy copyRegion{};
        copyRegion.srcOffset = 0U;
        copyRegion.dstOffset = offset;
        copyRegion.size = data.size();
        vk.vkCmdCopyBuffer(transferCommands, stagingBuffer, record.buffer, 1U, &copyRegion);
        VkBufferMemoryBarrier publishCopy{};
        publishCopy.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        publishCopy.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        publishCopy.dstAccessMask = consumer.access;
        publishCopy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        publishCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        publishCopy.buffer = record.buffer;
        publishCopy.offset = static_cast<VkDeviceSize>(offset);
        publishCopy.size = data.size();
        vk.vkCmdPipelineBarrier(transferCommands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                consumer.stages, 0U, 0U, nullptr, 1U,
                                &publishCopy, 0U, nullptr);
        if (vk.vkEndCommandBuffer(transferCommands) != VK_SUCCESS) {
            freeCommands();
            freeStaging();
            return false;
        }
        VkSubmitInfo transferSubmit{};
        transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        transferSubmit.commandBufferCount = 1U;
        transferSubmit.pCommandBuffers = &transferCommands;
        if (vk.vkQueueSubmit(presentQueue, 1U, &transferSubmit, VK_NULL_HANDLE) != VK_SUCCESS ||
            vk.vkQueueWaitIdle(presentQueue) != VK_SUCCESS) {
            freeCommands();
            freeStaging();
            return false;
        }
        freeCommands();
        freeStaging();
        return true;
    }
    /// The mirror of UploadToDeviceLocalBuffer: a one-shot copy out of a device-local buffer
    /// into a transient host-visible staging buffer, drained before the host reads it. Every
    /// buffer carries TRANSFER_SRC usage, so any placement can be read back this way; the
    /// visibility barrier names the usage's own writers so a compute-written storage buffer is
    /// complete before the copy. Same cold-path cost class as the mapped readback's queue drain.
    [[nodiscard]] bool ReadbackFromDeviceLocalBuffer(const BufferRecord& record,
                                                        std::span<std::byte> outData,
                                                        std::uint64_t offset) {
        if (outData.empty()) {
            return true;
        }
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        const auto freeStaging = [&]() {
            if (stagingBuffer != VK_NULL_HANDLE) {
                vk.vkDestroyBuffer(device, stagingBuffer, nullptr);
            }
            if (stagingMemory != VK_NULL_HANDLE) {
                vk.vkFreeMemory(device, stagingMemory, nullptr);
            }
        };
        VkBufferCreateInfo stagingInfo{};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = outData.size();
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.vkCreateBuffer(device, &stagingInfo, nullptr, &stagingBuffer) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements stagingRequirements{};
        vk.vkGetBufferMemoryRequirements(device, stagingBuffer, &stagingRequirements);
        const std::uint32_t stagingMemoryType = FindMemoryType(
            stagingRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo stagingAllocateInfo{};
        stagingAllocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAllocateInfo.allocationSize = stagingRequirements.size;
        stagingAllocateInfo.memoryTypeIndex = stagingMemoryType;
        if (stagingMemoryType == UINT32_MAX ||
            vk.vkAllocateMemory(device, &stagingAllocateInfo, nullptr, &stagingMemory) != VK_SUCCESS ||
            vk.vkBindBufferMemory(device, stagingBuffer, stagingMemory, 0U) != VK_SUCCESS) {
            freeStaging();
            return false;
        }
        VkCommandBufferAllocateInfo commandAllocateInfo{};
        commandAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandAllocateInfo.commandPool = commandPool;
        commandAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandAllocateInfo.commandBufferCount = 1U;
        VkCommandBuffer transferCommands = VK_NULL_HANDLE;
        if (vk.vkAllocateCommandBuffers(device, &commandAllocateInfo, &transferCommands) != VK_SUCCESS ||
            transferCommands == VK_NULL_HANDLE) {
            freeStaging();
            return false;
        }
        const auto freeCommands = [&]() {
            vk.vkFreeCommandBuffers(device, commandPool, 1U, &transferCommands);
        };
        VkCommandBufferBeginInfo transferBegin{};
        transferBegin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        transferBegin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.vkBeginCommandBuffer(transferCommands, &transferBegin) != VK_SUCCESS) {
            freeCommands();
            freeStaging();
            return false;
        }
        const BufferConsumerSync consumer = ConsumerSyncFor(record.usage);
        VkBufferMemoryBarrier acquireSrc{};
        acquireSrc.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        acquireSrc.srcAccessMask = consumer.access | VK_ACCESS_TRANSFER_WRITE_BIT;
        acquireSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        acquireSrc.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        acquireSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        acquireSrc.buffer = record.buffer;
        acquireSrc.offset = static_cast<VkDeviceSize>(offset);
        acquireSrc.size = outData.size();
        vk.vkCmdPipelineBarrier(transferCommands, consumer.stages | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 1U, &acquireSrc,
                                0U, nullptr);
        VkBufferCopy copyRegion{};
        copyRegion.srcOffset = static_cast<VkDeviceSize>(offset);
        copyRegion.dstOffset = 0U;
        copyRegion.size = outData.size();
        vk.vkCmdCopyBuffer(transferCommands, record.buffer, stagingBuffer, 1U, &copyRegion);
        VkBufferMemoryBarrier publishToHost{};
        publishToHost.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        publishToHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        publishToHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        publishToHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        publishToHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        publishToHost.buffer = stagingBuffer;
        publishToHost.offset = 0U;
        publishToHost.size = outData.size();
        vk.vkCmdPipelineBarrier(transferCommands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, nullptr, 1U, &publishToHost,
                                0U, nullptr);
        if (vk.vkEndCommandBuffer(transferCommands) != VK_SUCCESS) {
            freeCommands();
            freeStaging();
            return false;
        }
        VkSubmitInfo transferSubmit{};
        transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        transferSubmit.commandBufferCount = 1U;
        transferSubmit.pCommandBuffers = &transferCommands;
        void* stagingMapped = nullptr;
        if (vk.vkQueueSubmit(presentQueue, 1U, &transferSubmit, VK_NULL_HANDLE) != VK_SUCCESS ||
            vk.vkQueueWaitIdle(presentQueue) != VK_SUCCESS ||
            vk.vkMapMemory(device, stagingMemory, 0U, outData.size(), 0U, &stagingMapped) != VK_SUCCESS ||
            stagingMapped == nullptr) {
            freeCommands();
            freeStaging();
            return false;
        }
        std::memcpy(outData.data(), stagingMapped, outData.size());
        vk.vkUnmapMemory(device, stagingMemory);
        freeCommands();
        freeStaging();
        return true;
    }

    struct ShaderRecord {
        VkShaderModule module = VK_NULL_HANDLE;
        ShaderStage stage = ShaderStage::Vertex;
        std::string entryPoint = "main";
        std::string spirvBytes; // retained for SPIRV-Reflect at pipeline-creation time
    };
    struct PipelineRecord {
        using DescriptorSetArray = std::array<VkDescriptorSet, kMaxDescriptorSets>;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        std::array<VkDescriptorSetLayout, kMaxDescriptorSets> descriptorSetLayouts{
            VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
        std::uint32_t descriptorSetLayoutCount = 0U;
        DescriptorSetArray descriptorSets{
            VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE}; // static sets
        std::vector<UniformBlockRef> uniformBlocks;
        PushConstantBlockRef pushBlock;
        std::vector<TextureSlotRef> textureSlots; // sorted by (set, binding)
        std::vector<StorageSlotRef> storageSlots;  // M2f SSBOs, same slot rule
        std::vector<SamplerSlotRef> samplerBindings; // M2f standalone samplers (fixed sampler)
        std::vector<UniformReflection> reflectedUniforms; // served by GetPipelineUniforms()
        // Maps shader sampler/image names (including "arr[i]") to the RHI BindTexture unit set via SetUniformInt.
        std::unordered_map<std::string, std::uint32_t> samplerUnitOverrides;
        bool uniformsDirty = true; // first bind of any frame flushes everything
        // M5a: true for pipelines from CreateComputePipeline(). Chooses the
        // VK_PIPELINE_BIND_POINT_COMPUTE side at bind/flush time; texture/sampler slots stay
        // empty (the compute reflection accepts uniform + storage buffers only until M5b).
        bool isCompute = false;
        // M2c + WP5a: one descriptor-set array (sets 0..descriptorSetLayoutCount-1) per
        // bound-resource tuple. Values are pool-owned; entries are freed explicitly when a
        // tuple resource is destroyed.
        std::map<std::string, DescriptorSetArray> cachedTextureSets;
        std::map<std::string, std::vector<std::uint32_t>> cachedTextureTextures;
        std::map<std::string, std::vector<std::uint32_t>> cachedStorageBuffers;
        std::map<std::string, std::vector<std::uint32_t>> cachedUniformBuffers;
        // Tier 2.2: the tuple's per-slot sampler values (0 = device default) — DestroySampler
        // searches this exactly like DestroyTexture searches cachedTextureTextures.
        std::map<std::string, std::vector<std::uint32_t>> cachedTextureSamplers;
        // WP5 5b/5e: graphics pipeline desc + SPIR-V bytes retained for lazy per-attachment
        // VkPipeline variant compilation on the dynamic-rendering arm.
        PipelineDesc graphicsDesc{};
        std::string vertexEntryPoint = "main";
        std::string vertexSpirvBytes;
        std::string fragmentEntryPoint = "main";
        std::string fragmentSpirvBytes;
        std::map<PipelineRenderingKey, VkPipeline> pipelineVariants;
    };
    // M2c: texture records live in DEVICE_LOCAL images, uploaded through a HOST_VISIBLE
    // staging buffer + one-shot transfer submission (upload-time queueWaitIdle keeps every
    // transition trivially race-free under the documented 1-frame-in-flight policy).
    // `currentLayout` is tracked so a later milestone (offscreen render targets) can add
    // transitions without re-deriving state; M2c itself never re-transitions after upload.
    struct TextureRecord {
        VkImage image = VK_NULL_HANDLE;
        PooledMemoryAllocation allocation{};
        VkImageView view = VK_NULL_HANDLE;           // the SAMPLING view (unorm-aliased)
        VkImageView attachmentView = VK_NULL_HANDLE; // the image-native-format view (RT use)
        // M5b fix: the STORAGE_IMAGE descriptor view. A storage descriptor's imageView must
        // have a format matching the SPIR-V image-format qualifier (rgba8 ⇒ R8G8B8A8_UNORM)
        // with VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT support — and SPIR-V has NO B,G,R,A storage
        // format at all. On devices whose swapchain-format aliasing (M2d policy) made the
        // image B8G8R8A8-family or sRGB, this is a dedicated R8G8B8A8_UNORM alias view (legal:
        // the image is mutable-format and every 4x8 format shares one compatibility class). It
        // also narrows multi-mip textures to level 0; VK_NULL_HANDLE only when `view` is already
        // a single-level R8G8B8A8_UNORM view (descriptor writes use `view`).
        VkImageView storageView = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkFormat vkFormat = VK_FORMAT_UNDEFINED; // the IMAGE's format: what transfers/blits operate on
        // The format `attachmentView` (and the per-layer attachment views) are created with — the
        // one dynamic-rendering pipelines declare. For the 4x8 RGBA family this is the swapchain
        // format; the image itself stays in the colour space the descriptor asked for, so blits
        // and mip generation filter linear data linearly instead of through an sRGB transfer.
        VkFormat attachmentFormat = VK_FORMAT_UNDEFINED;
        TextureDesc desc{};
        VkImageLayout currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        // M5b: set once the texture has been transitioned to GENERAL for storage-image use.
        // GENERAL is a permanent rest state from then on (legal — if unoptimal — for sampling
        // and attachment entry too), cached descriptor sets referring to it are invalidated at
        // the transition, and CloseCurrentPassDynamic restores pinned textures to GENERAL
        // instead of SHADER_READ_ONLY so tracked-layout barriers stay truthful.
        bool pinnedGeneral = false;
        // Tier 2.3: lazily-created per-layer 2D attachment views for array/cube textures
        // (layers >= 1 only — layer 0 attaches through `attachmentView`). Created on first
        // attach of that layer, destroyed with the texture.
        std::map<std::uint32_t, VkImageView> layerAttachmentViews;
    };
    std::unordered_map<std::uint32_t, TextureRecord> textures;
    std::uint32_t fallbackTextureValue = 0U; // 1x1 opaque-white; used for unbound/destroyed slots
    std::uint32_t fallbackCubemapValue = 0U; // 1x1x6 opaque-white cube; used for unbound samplerCube slots

    /// Tier 2.2: standalone sampler objects bound per texture slot (BindSampler). Shares the
    /// one nextHandleValue domain with every other kind (0 stays never-live, like textures).
    struct SamplerRecord {
        VkSampler sampler = VK_NULL_HANDLE;
        SamplerDesc desc{};
    };
    std::unordered_map<std::uint32_t, SamplerRecord> samplers;

    // Tier 2.4: one resolved extra color attachment (locations 1..3) for
    // BeginOffscreenPassDynamic. Validation resolves handles to records; the pass replays
    // from records exactly like location 0.
    struct ExtraColorAttachment {
        TextureRecord* record = nullptr;
        std::uint32_t layer = 0U;
        LoadOp loadOp = LoadOp::Clear;
        StoreOp storeOp = StoreOp::Store;
        std::array<float, 4> clearColor{0.0F, 0.0F, 0.0F, 1.0F};
    };
    using ExtraColorAttachmentArray =
        std::array<ExtraColorAttachment, kExtraColorAttachmentCount>;
    // --- M2d dynamic-rendering pass helpers (used only when useDynamicRendering) ---------
    // Opens the swapchain rendering instance for the frame's acquired image; the very first
    // open of a frame runs the UNDEFINED-entry barriers, every reopened instance resumes
    // with LOAD (content preserved, matching GL's interleaved FBO semantics).
    [[nodiscard]] bool BeginSwapchainPassDynamic();
    // Opens an offscreen rendering instance against `color` (nullable for depth-only passes)
    // and caller `depth` (or the scratch target of matching extent when `color != nullptr`).
    // Entry barriers run here; the restore barriers back to SHADER_READ_ONLY for the color
    // (and caller-depth) images run at CloseCurrentPassDynamic(). M2e: `colorLoadOp`/
    // `depthLoadOp` are the real attachment load ops now (Clear/Load/DontCare — GL's FBO
    // clear-once-vs-accumulate semantics).
    [[nodiscard]] bool BeginOffscreenPassDynamic(TextureRecord* color,
                                                    TextureRecord* depth,
                                                    VkExtent2D extent,
                                                    const std::array<float, 4>& clearColor,
                                                    float clearDepth,
                                                    std::uint32_t clearStencil,
                                                    LoadOp colorLoadOp,
                                                    LoadOp depthLoadOp,
                                                    std::uint32_t colorLayer,
                                                    std::uint32_t depthLayer,
                                                    StoreOp colorStoreOp,
                                                    StoreOp depthStoreOp,
                                                    const ExtraColorAttachmentArray& extras,
                                                    std::uint32_t extraCount);
    // Tier 2.4: true when `record` feeds locations 1..3 of the open offscreen pass (the
    // feedback guard compares location 0/depth inline; extras ride this helper so the
    // condition stays readable).
    [[nodiscard]] bool IsRecordAnOpenExtraColor(const TextureRecord* record) const;
    // Closes whichever rendering instance is open (if any) and restores offscreen layouts.
    void CloseCurrentPassDynamic();
    // Scratch depth lookup-or-allocate for one extent. Null on failure (logged once).
    [[nodiscard]] DepthScratch* GetDepthScratch(std::uint32_t width, std::uint32_t height);
    // Tier 2.3: layer-N 2D attachment view for `record` (layer 0 returns attachmentView).
    // Lazily created and cached in the record; null on failure (logged once).
    [[nodiscard]] VkImageView GetOrCreateLayerAttachmentView(TextureRecord& record,
                                                                std::uint32_t layer);
    // WP5 5b/5e: build or look up a graphics VkPipeline matching `renderingKey`.
    [[nodiscard]] VkPipeline BuildGraphicsVkPipeline(
        const PipelineDesc& desc,
        VkPipelineLayout pipelineLayout,
        VkShaderModule vertexModule,
        const std::string& vertexEntry,
        VkShaderModule fragmentModule,
        const std::string& fragmentEntry,
        const PipelineRenderingKey& renderingKey);
    [[nodiscard]] VkPipeline GetOrCreateGraphicsPipelineVariant(
        PipelineRecord& record,
        const PipelineRenderingKey& renderingKey);

    std::unordered_map<std::uint32_t, BufferRecord> buffers;
    std::unordered_map<std::uint32_t, ShaderRecord> shaders;
    std::unordered_map<std::uint32_t, PipelineRecord> pipelines;
    std::uint32_t nextHandleValue = 1; // one monotonically-increasing domain per kind is fine

    // Frame submissions: engine records command buffers between presents; Submit() moves
    // each one into this FIFO, and Present() replays the whole queue inside the frame's
    // single swapchain render pass (see the documented M2a integration contract in the same
    // method). Bounded by consumption: Present() drains it every frame.
    // M4: this FIFO is the ONLY state shared between recording threads and the present
    // thread — submissionMutex guards every access. Recording itself is per-command-buffer
    // (VulkanCommandBuffer objects carry no device state at all), so N threads may create,
    // record, and submit concurrently; Present() drains the FIFO into a local snapshot
    // under the lock and replays strictly main-thread.
    struct Submission {
        std::vector<RecordedCommand> commands;
        std::vector<std::shared_ptr<void>> resources;
        // WP4: queue sync requested for this submission (handle values; resolved to VkSemaphore
        // at Present so a semaphore destroyed in between is dropped, not dereferenced).
        std::vector<SemaphoreWait> waits;
        std::vector<SemaphoreSignal> signals;
    };
    static constexpr std::uint64_t kInFlightFenceTimeoutNs = 30'000'000'000ULL;
    std::mutex submissionMutex;
    std::deque<Submission> frameSubmissions;

    // One-shot warning bits so replay-time discoveries (not-yet-implemented paths) log exactly
    // once per process instead of flooding every frame.
    static constexpr std::uint32_t kWarnedUniformNoop = 1U << 0U;
    static constexpr std::uint32_t kWarnedTextureNoop = 1U << 1U;
    static constexpr std::uint32_t kWarnedOffscreenPass = 1U << 2U;
    static constexpr std::uint32_t kWarnedUnknownHandle = 1U << 3U;
    static constexpr std::uint32_t kWarnedDepthIgnored = 1U << 4U;
    static constexpr std::uint32_t kWarnedDroppedSubmissions = 1U << 5U;
    static constexpr std::uint32_t kWarnedLoadOpUnhonored = 1U << 6U;
    static constexpr std::uint32_t kWarnedUboExhausted = 1U << 7U;
    static constexpr std::uint32_t kWarnedUniformNameMiss = 1U << 8U;
    static constexpr std::uint32_t kWarnedUniformTypeMiss = 1U << 9U;
    static constexpr std::uint32_t kWarnedUnknownTexture = 1U << 10U;
    static constexpr std::uint32_t kWarnedTextureSlotOob = 1U << 11U;
    static constexpr std::uint32_t kWarnedTextureSetExhausted = 1U << 12U;
    static constexpr std::uint32_t kWarnedOffscreenUnsupported = 1U << 13U;
    static constexpr std::uint32_t kWarnedOffscreenDepthIncompatible = 1U << 14U;
    static constexpr std::uint32_t kWarnedDepthTextureSampled = 1U << 15U;
    static constexpr std::uint32_t kWarnedOffscreenFeedback = 1U << 16U;
    static constexpr std::uint32_t kWarnedUnknownStorage = 1U << 17U;
    static constexpr std::uint32_t kWarnedStorageSlotOob = 1U << 18U;
    static constexpr std::uint32_t kWarnedDispatchClassic = 1U << 19U; // M5a
    static constexpr std::uint32_t kWarnedDrawWithCompute = 1U << 20U; // M5a
    static constexpr std::uint32_t kWarnedStorageImageDepth = 1U << 21U; // M5b
    static constexpr std::uint32_t kWarnedStorageImageTransition = 1U << 22U; // M5b
    static constexpr std::uint32_t kWarnedIndirectBuffer = 1U << 23U; // CS7
    static constexpr std::uint32_t kWarnedStorageImageCompressed = 1U << 24U; // texture compression
    static constexpr std::uint32_t kWarnedUnknownSampler = 1U << 25U; // Tier 2.2
    static constexpr std::uint32_t kWarnedSamplerSlotOob = 1U << 26U; // Tier 2.2
    static constexpr std::uint32_t kWarnedSamplerAnisoClamped = 1U << 27U; // Tier 2.2
    static constexpr std::uint32_t kWarnedStorageImageLayered = 1U << 28U; // Tier 2.3
    static constexpr std::uint64_t kWarnedTextureUsageSampled = 1ULL << 29U; // usage flags
    static constexpr std::uint64_t kWarnedTextureUsageStorage = 1ULL << 30U; // usage flags
    static constexpr std::uint64_t kWarnedQueryReplay = 1ULL << 31U;         // WP3 brackets
    static constexpr std::uint64_t kWarnedUniformBufferSlotOob = 1ULL << 32U; // WP5d UBO binds
    static constexpr std::uint64_t kWarnedWireframeFallback = 1ULL << 33U;
    std::uint64_t replayWarningsEmitted = 0U;

    // Replay-local pipeline binding state (valid only inside Present()'s record window).
    std::uint32_t activePipelineValue = 0U; // 0 = none bound this replay
    VkPipeline boundGraphicsVkPipeline = VK_NULL_HANDLE; // WP5 5b/5e: bound variant in open pass

    void WarnOnce(const std::uint64_t bit, const char* message) {
        if ((replayWarningsEmitted & bit) == 0U) {
            replayWarningsEmitted |= bit;
            AE_WARNING("VulkanRenderDevice: {}", message);
        }
    }

    [[nodiscard]] bool AreAllFrameSlotsIdle() const noexcept;
    [[nodiscard]] bool AllFencesSignaled() const noexcept;
    [[nodiscard]] std::uint64_t ComputeSafeRetireEpoch() const noexcept { return 1ULL; }
    void FlushFrameSlotRetirements(FrameSyncSlot& slot, bool forceDrain = false);
    void WriteBindlessDescriptorSlot(std::uint32_t slotIndex, const TextureRecord* texture);
    [[nodiscard]] bool AllocatePooledMemory(std::uint64_t size, std::uint64_t alignment,
                                            std::uint32_t memoryTypeIndex, bool hostVisible,
                                            bool isImage, PooledMemoryAllocation& outAllocation);
    void FreePooledMemory(PooledMemoryAllocation& allocation);
    void DestroyMemorySlabs();
    void DestroyAllResources();

    [[nodiscard]] bool LogBail(const char* reason) {
        AE_WARNING("VulkanRenderDevice: {}", reason);
        return false;
    }

    void DestroySwapchainResources();
    [[nodiscard]] bool CreateSwapchainResources();
    [[nodiscard]] bool Initialize();
};



/// The unsigned-normalized sibling of an sRGB-typed (or already-unorm) 8-bit RGBA swapchain
/// format, used for the SAMPLED view when a texture requests linear sampling. RGBA8 textures
/// remain allocated in the swapchain's exact format so pipelines and dynamic-rendering instances
/// match. UNDEFINED for anything outside the 4x8 family.
[[nodiscard]] inline VkFormat UnormSiblingFormat(VkFormat format) noexcept {
    switch (format) {
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        default: return VK_FORMAT_UNDEFINED;
    }
}

/// The sRGB sibling used for a sampled view when the image storage format belongs to the
/// compatible 8-bit RGBA family. UNDEFINED for formats outside that family.
[[nodiscard]] inline VkFormat SrgbSiblingFormat(VkFormat format) noexcept {
    switch (format) {
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
        case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
        default: return VK_FORMAT_UNDEFINED;
    }
}

/// The one VkFormat an RHI one/two-channel or 32-bit float colour format maps to. These formats
/// are linear-only and never alias the swapchain, so image, sampled view and attachment view
/// all share it. UNDEFINED for every other TextureFormat.
[[nodiscard]] inline VkFormat NativeColorFormat(const TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::R8Unorm: return VK_FORMAT_R8_UNORM;
        case TextureFormat::RG8Unorm: return VK_FORMAT_R8G8_UNORM;
        case TextureFormat::R16Float: return VK_FORMAT_R16_SFLOAT;
        case TextureFormat::RG16Float: return VK_FORMAT_R16G16_SFLOAT;
        case TextureFormat::R32Float: return VK_FORMAT_R32_SFLOAT;
        case TextureFormat::RG32Float: return VK_FORMAT_R32G32_SFLOAT;
        case TextureFormat::RGBA32Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case TextureFormat::RGBA8Unorm:
        case TextureFormat::RGBA16Float:
        case TextureFormat::Depth32Float:
        case TextureFormat::Depth24Stencil8:
        case TextureFormat::BC1RGB:
        case TextureFormat::BC3RGBA:
        case TextureFormat::BC7RGBA:
        case TextureFormat::ETC2RGB8:
        case TextureFormat::ETC2RGBA8:
        case TextureFormat::ASTC4x4RGBA:
            return VK_FORMAT_UNDEFINED;
    }
    return VK_FORMAT_UNDEFINED;
}

/// Optimal-tiling features every native colour format (NativeColorFormat) must advertise
/// before a texture of it is created or reported as supported: sampled + linear-filtered (the
/// device's samplers filter linearly), a transfer destination for the staging upload and a
/// colour attachment so the format is render-target ready once pipelines carry per-target
/// formats. Storage-image use is opt-in per device, not required (the spec guarantees it only
/// for the 32-bit float members).
constexpr VkFormatFeatureFlags kNativeColorFormatFeatures =
    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
    VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;

/// Maps one reflected block member to the RHI's public ShaderDataType; unsupported types
/// return Unsupported and are skipped by the builder below (a shader boolean is 4 bytes in
/// SPIR-V blocks, a Mat3 stride rule is honored by the reflected offset metadata, so the
/// common GL-era shapes — float/int/bool/vec/mat — translate one-to-one).
[[nodiscard]] inline ShaderDataType ToRhiUniformType(const SpvReflectBlockVariable& member) {
    const SpvReflectTypeDescription* type = member.type_description;
    if (type == nullptr) {
        return ShaderDataType::Unsupported;
    }
    const SpvReflectNumericTraits& numeric = member.numeric;
    const std::uint32_t rows = numeric.matrix.row_count;
    const std::uint32_t columns = numeric.matrix.column_count;
    const std::uint32_t vectorWidth = numeric.vector.component_count;
    if (rows > 0U && columns > 0U) {
        if (rows == 3U && columns == 3U) { return ShaderDataType::Mat3; }
        if (rows == 4U && columns == 4U) { return ShaderDataType::Mat4; }
        return ShaderDataType::Unsupported;
    }
    // Scalars report vector component_count = 0 in SPIRV-Reflect (only true vectors carry
    // 2-4) — every scalar check must accept 0 OR 1, or plain float/int/bool members silently
    // map to Unsupported (this bug dropped scalar uniforms from the table entirely).
    if (numeric.scalar.signedness == 0U && numeric.scalar.width == 32U && vectorWidth <= 1U &&
        (type->type_flags & SPV_REFLECT_TYPE_FLAG_BOOL) != 0U) {
        return ShaderDataType::Bool;
    }
    if (numeric.scalar.width == 32U && numeric.scalar.signedness == 1U && vectorWidth <= 1U &&
        (type->type_flags & SPV_REFLECT_TYPE_FLAG_INT) != 0U) {
        return ShaderDataType::Int;
    }
    if ((type->type_flags & SPV_REFLECT_TYPE_FLAG_FLOAT) != 0U) {
        switch (vectorWidth) {
            case 0U: // scalar
            case 1U: return ShaderDataType::Float;
            case 2U: return ShaderDataType::Vec2;
            case 3U: return ShaderDataType::Vec3;
            case 4U: return ShaderDataType::Vec4;
            default: break;
        }
    }
    return ShaderDataType::Unsupported;
}

inline void CollectBlockMembersImpl(const SpvReflectBlockVariable& block, const std::uint32_t baseOffset,
                             const std::string& namePrefix, const VkShaderStageFlags stageFlags,
                             const std::int32_t blockIndex, std::vector<UniformMemberRef>& outMembers) {
    for (std::uint32_t index = 0; index < block.member_count; ++index) {
        const SpvReflectBlockVariable& member = block.members[index];
        const char* memberName = member.name != nullptr ? member.name
            : (member.type_description != nullptr && member.type_description->struct_member_name != nullptr
                   ? member.type_description->struct_member_name : nullptr);
        if (memberName == nullptr || memberName[0] == '\0') {
            continue;
        }
        const std::uint32_t memberBaseOffset = baseOffset + member.offset;
        if (member.member_count != 0U) {
            if (member.array.dims_count != 0U) {
                const std::uint32_t elemCount = member.array.dims[0];
                const std::uint32_t elemStride = member.array.stride != 0U
                    ? member.array.stride
                    : (member.padded_size != 0U ? member.padded_size / std::max(elemCount, 1U)
                                                : member.size / std::max(elemCount, 1U));
                for (std::uint32_t elem = 0U; elem < elemCount; ++elem) {
                    const std::string childPrefix =
                        namePrefix + memberName + "[" + std::to_string(elem) + "].";
                    CollectBlockMembersImpl(member, memberBaseOffset + elem * elemStride, childPrefix,
                                            stageFlags, blockIndex, outMembers);
                }
            } else {
                const std::string childPrefix = namePrefix + memberName + ".";
                CollectBlockMembersImpl(member, memberBaseOffset, childPrefix, stageFlags, blockIndex,
                                        outMembers);
            }
            continue;
        }
        const ShaderDataType type = ToRhiUniformType(member);
        if (type == ShaderDataType::Unsupported) {
            continue;
        }
        UniformMemberRef ref;
        ref.name = namePrefix + memberName;
        ref.type = type;
        ref.offset = memberBaseOffset;
        ref.size = member.padded_size != 0U ? member.padded_size : member.size;
        ref.blockIndex = blockIndex;
        ref.arraySize = member.array.dims_count != 0U ? member.array.dims[0] : 1U;
        ref.arrayStride = member.array.dims_count != 0U ? member.array.stride : 0U;
        outMembers.push_back(std::move(ref));
    }
    (void)stageFlags;
}

/// Gathers reflected UBO/push-constant members (including nested structs and arrays of structs)
/// into `outMembers`.
inline void CollectBlockMembers(const SpvReflectBlockVariable& block, const VkShaderStageFlags stageFlags,
                            const std::int32_t blockIndex, std::vector<UniformMemberRef>& outMembers) {
    CollectBlockMembersImpl(block, 0U, {}, stageFlags, blockIndex, outMembers);
}



// VulkanCommandBuffer — the M2a recorded command buffer. Exactly the GL/Null
// pattern: every ICommandBuffer call is recorded as a RecordedCommand
// variant (the shared RHI type), and Submit() moves the list into the
// device's per-frame FIFO; the actual VkCommandBuffer translation happens once,
// at Present() time, inside the swapchain render pass. Nothing touches
// Vulkan from this class's methods — matching both the null model and the
// documented interface thread-safety ("recording" is a CPU-only act here).
// ---------------------------------------------------------------------------
class VulkanCommandBuffer final : public ICommandBuffer {
public:
  /// Resolves a query handle to its kind (nullopt = unknown/destroyed); supplied by the device
  /// so recorded brackets validate against the real query table at record time.
  using QueryKindLookup = std::function<std::optional<RenderQueryKind>(QueryHandle)>;

  explicit VulkanCommandBuffer(bool supportsBarriers, QueryKindLookup queryKindLookup = {})
      : m_supportsBarriers(supportsBarriers), m_queryKindLookup(std::move(queryKindLookup)) {}

  // ---- Foundation WP3: recorded query brackets -------------------------------------------
  [[nodiscard]] RenderOperationResult BeginQuery(const QueryHandle query) override {
      if (query.value == 0U)
          return RenderOperationResult::InvalidHandle;
      const auto kind = m_queryKindLookup ? m_queryKindLookup(query) : std::nullopt;
      if (!kind.has_value())
          return RenderOperationResult::InvalidHandle;
      if (*kind != RenderQueryKind::AnySamplesPassed)
          return RenderOperationResult::InvalidArgument;
      if (m_activeQuery != 0U)
          return RenderOperationResult::InvalidState;
      m_activeQuery = query.value;
      m_activeQueryPassEpoch = m_passEpoch;
      m_commands.emplace_back(BeginQueryCommand{query});
      return RenderOperationResult::Recorded;
  }
  [[nodiscard]] RenderOperationResult EndQuery(const QueryHandle query) override {
      if (query.value == 0U)
          return RenderOperationResult::InvalidHandle;
      if (m_activeQuery != query.value || m_activeQueryPassEpoch != m_passEpoch)
          return RenderOperationResult::InvalidState;
      m_activeQuery = 0U;
      m_commands.emplace_back(EndQueryCommand{query});
      return RenderOperationResult::Recorded;
  }
  [[nodiscard]] RenderOperationResult WriteTimestamp(const QueryHandle query) override {
      if (query.value == 0U)
          return RenderOperationResult::InvalidHandle;
      const auto kind = m_queryKindLookup ? m_queryKindLookup(query) : std::nullopt;
      if (!kind.has_value())
          return RenderOperationResult::InvalidHandle;
      if (*kind != RenderQueryKind::Timestamp)
          return RenderOperationResult::InvalidArgument;
      m_commands.emplace_back(WriteTimestampCommand{query});
      return RenderOperationResult::Recorded;
  }
  RenderFeatureSupport GetMemoryBarrierSupport() const noexcept override {
      return m_supportsBarriers ? RenderFeatureSupport::Native : RenderFeatureSupport::Unsupported;
  }
  RenderOperationResult MemoryBarrier(MemoryBarrierMask mask) override {
      if (!IsMemoryBarrierMaskValid(mask))
          return RenderOperationResult::InvalidArgument;
      if (m_insidePass)
          return RenderOperationResult::InvalidState;
      if (!m_supportsBarriers)
          return RenderOperationResult::Unsupported;
      m_commands.emplace_back(MemoryBarrierCommand{mask});
      return RenderOperationResult::Recorded;
  }
    void BeginRenderPass(const RenderPassDesc& renderPassDesc) override {
        m_insidePass = true;
        ++m_passEpoch;
        m_commands.emplace_back(BeginRenderPassCommand{renderPassDesc});
    }
    void EndRenderPass() override {
        if (m_activeQuery != 0U) {
            // A bracket may not span the pass boundary (Vulkan: begin and end in the same
            // rendering instance). Close it loudly; the caller's late EndQuery reports
            // InvalidState.
            AE_ERROR("VulkanCommandBuffer: EndRenderPass closed an occlusion query that was still open");
            m_commands.emplace_back(EndQueryCommand{QueryHandle{m_activeQuery}});
            m_activeQuery = 0U;
        }
        m_insidePass = false;
        ++m_passEpoch;
        m_commands.emplace_back(EndRenderPassCommand{});
    }
    void BindPipeline(const PipelineHandle pipeline) override {
        m_commands.emplace_back(BindPipelineCommand{pipeline});
    }
    void BindVertexBuffer(const BufferHandle buffer, const std::uint32_t slot) override {
        m_commands.emplace_back(BindVertexBufferCommand{buffer, slot});
    }
    void BindIndexBuffer(const BufferHandle buffer) override {
        m_commands.emplace_back(BindIndexBufferCommand{buffer});
    }
    void BindTexture(const TextureHandle texture, const std::uint32_t slot) override {
        m_commands.emplace_back(BindTextureCommand{texture, slot});
    }
    void BindSampler(const SamplerHandle sampler, const std::uint32_t slot) override {
        m_commands.emplace_back(BindSamplerCommand{sampler, slot});
    }
    void BindUniformBuffer(const BufferHandle buffer, const std::uint32_t slot) override {
        m_commands.emplace_back(BindUniformBufferCommand{buffer, slot});
    }
    void BindStorageBuffer(const BufferHandle buffer, const std::uint32_t slot) override {
        m_commands.emplace_back(BindStorageBufferCommand{buffer, slot});
    }
    void SetUniformFloat(std::string_view name, const float value) override {
        m_commands.emplace_back(SetUniformFloatCommand{std::string(name), value});
    }
    void SetUniformInt(std::string_view name, const std::int32_t value) override {
        m_commands.emplace_back(SetUniformIntCommand{std::string(name), value});
    }
    void SetUniformBool(std::string_view name, const bool value) override {
        m_commands.emplace_back(SetUniformBoolCommand{std::string(name), value});
    }
    void SetUniformVector2(std::string_view name, const Math::Vector2& value) override {
        m_commands.emplace_back(SetUniformVector2Command{std::string(name), value});
    }
    void SetUniformVector3(std::string_view name, const Math::Vector3& value) override {
        m_commands.emplace_back(SetUniformVector3Command{std::string(name), value});
    }
    void SetUniformVector4(std::string_view name, const Math::Vector4& value) override {
        m_commands.emplace_back(SetUniformVector4Command{std::string(name), value});
    }
    void SetUniformMatrix4x4(std::string_view name, const Math::Matrix4x4& value) override {
        m_commands.emplace_back(SetUniformMatrix4x4Command{std::string(name), value});
    }
    void DrawIndexed(const std::uint32_t indexCount, const std::uint32_t instanceCount,
                        const std::uint32_t firstIndex) override {
        m_commands.emplace_back(DrawIndexedCommand{indexCount, instanceCount, firstIndex});
    }
    void Draw(const std::uint32_t vertexCount, const std::uint32_t instanceCount) override {
        DrawRange(vertexCount, instanceCount, 0U);
    }
    void DrawRange(const std::uint32_t vertexCount, const std::uint32_t instanceCount,
                   const std::uint32_t firstVertex) override {
        m_commands.emplace_back(DrawCommand{vertexCount, instanceCount, firstVertex});
    }
    void DrawIndexedIndirect(const BufferHandle buffer, const std::uint64_t offsetBytes) override {
        m_commands.emplace_back(DrawIndexedIndirectCommandRecord{buffer, offsetBytes});
    }
    // M5a: recorded ungated like every other Vulkan-side command — this backend has no
    // record-time pass state; the replay decides (closing any lazily-open rendering instance
    // before dispatching, since compute inside a pass instance is illegal).
    void Dispatch(const std::uint32_t groupCountX, const std::uint32_t groupCountY,
                     const std::uint32_t groupCountZ) override {
        m_commands.emplace_back(DispatchCommand{groupCountX, groupCountY, groupCountZ});
    }

    [[nodiscard]] const std::vector<RecordedCommand>& GetCommands() const noexcept {
        return m_commands;
    }

    /// Moves the recorded list out (Submit's entire job — the buffer is empty afterwards,
    /// exactly per the interface's "submitted buffers are consumed" contract).
    [[nodiscard]] std::vector<RecordedCommand> TakeCommands() { return std::move(m_commands); }

private:
  bool m_supportsBarriers = false;
  bool m_insidePass = false;
  std::vector<RecordedCommand> m_commands;
  QueryKindLookup m_queryKindLookup;
  std::uint32_t m_activeQuery = 0U;
  std::uint64_t m_activeQueryPassEpoch = 0U;
  std::uint64_t m_passEpoch = 0U;
};

} // namespace AE::Render
