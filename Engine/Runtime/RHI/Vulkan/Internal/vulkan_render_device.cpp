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
namespace {

// The M1 engineering clear colour: muted blue-grey, linear-space shortcuts acceptable here
// because the surface format is sRGB and the values are literal displays of "the device works".
constexpr float kBootstrapClearRed = 0.05F;
constexpr float kBootstrapClearGreen = 0.07F;
constexpr float kBootstrapClearBlue = 0.12F;
constexpr float kBootstrapClearAlpha = 1.0F;

[[nodiscard]] VkSurfaceKHR ToVkSurface(const std::uintptr_t bits) noexcept {
    // The bridge contract: 0 = failure/unavailable; otherwise the exact VkSurfaceKHR bits or
    // pointer bytes. Vulkan's headers define non-dispatchable handles two ways — an opaque
    // struct pointer when VK_USE_64_BIT_PTR_DEFINES == 1 (the default on 64-bit builds) or a
    // plain uint64_t when 0 — and the bridge is ABI-safe either way, since both fit uintptr_t.
    return std::bit_cast<VkSurfaceKHR>(bits); // both forms are exactly pointer-sized/uint64-sized
}

[[nodiscard]] bool HasInstanceLayer(PFN_vkEnumerateInstanceLayerProperties enumerateLayers,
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

[[nodiscard]] bool HasInstanceExtension(PFN_vkEnumerateInstanceExtensionProperties enumerateExtensions,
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

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanValidationMessageCallback(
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

} // namespace

namespace {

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

} // namespace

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

namespace {

/// The unsigned-normalized sibling of an sRGB-typed (or already-unorm) 8-bit RGBA swapchain
/// format, used for the SAMPLED view when a texture requests linear sampling. RGBA8 textures
/// remain allocated in the swapchain's exact format so pipelines and dynamic-rendering instances
/// match. UNDEFINED for anything outside the 4x8 family.
[[nodiscard]] VkFormat UnormSiblingFormat(VkFormat format) noexcept {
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
[[nodiscard]] VkFormat SrgbSiblingFormat(VkFormat format) noexcept {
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
[[nodiscard]] VkFormat NativeColorFormat(const TextureFormat format) noexcept {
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
[[nodiscard]] ShaderDataType ToRhiUniformType(const SpvReflectBlockVariable& member) {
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

void CollectBlockMembersImpl(const SpvReflectBlockVariable& block, const std::uint32_t baseOffset,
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
void CollectBlockMembers(const SpvReflectBlockVariable& block, const VkShaderStageFlags stageFlags,
                            const std::int32_t blockIndex, std::vector<UniformMemberRef>& outMembers) {
    CollectBlockMembersImpl(block, 0U, {}, stageFlags, blockIndex, outMembers);
}

} // namespace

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

// ---------------------------------------------------------------------------
// M2a "draw slice" resource methods: buffers, shaders, and pipelines are real
// implementations; textures, uniform/descriptor bindings, reflection, and
// pipeline binaries remain documented later-milestone stubs.
// ---------------------------------------------------------------------------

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
