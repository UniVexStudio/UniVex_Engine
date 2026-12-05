// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "render_graph.h"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <utility>
#include "logging_macros.h"
#include "i_command_buffer.h"
#include "i_render_device.h"
#include "scope_guard.h"
#include "topological_order.h"

namespace AE::Render {
namespace {
constexpr std::uint32_t kMaxTrackedMips = 32U;
constexpr std::uint64_t kMaxTransientTextureBytes = 256ULL * 1024ULL * 1024ULL;

bool IsAccessValid(RenderGraphResourceAccess access) {
    switch (access) {
        case RenderGraphResourceAccess::Read:
        case RenderGraphResourceAccess::Write:
        case RenderGraphResourceAccess::ReadWrite:
        case RenderGraphResourceAccess::ComputeWrite:
        case RenderGraphResourceAccess::StorageRead:
        case RenderGraphResourceAccess::StorageWrite:
        case RenderGraphResourceAccess::TransferRead:
        case RenderGraphResourceAccess::TransferWrite:
        case RenderGraphResourceAccess::IndirectRead:
        case RenderGraphResourceAccess::VertexRead:
            return true;
    }
    return false;
}

bool IsQueueValid(RenderGraphQueue queue) {
    switch (queue) {
        case RenderGraphQueue::Graphics:
        case RenderGraphQueue::Compute:
        case RenderGraphQueue::Transfer:
            return true;
    }
    return false;
}

bool Writes(RenderGraphResourceAccess access) {
    switch (access) {
        case RenderGraphResourceAccess::Write:
        case RenderGraphResourceAccess::ReadWrite:
        case RenderGraphResourceAccess::ComputeWrite:
        case RenderGraphResourceAccess::StorageWrite:
        case RenderGraphResourceAccess::TransferWrite:
            return true;
        default:
            return false;
    }
}

bool Reads(RenderGraphResourceAccess access) {
    switch (access) {
        case RenderGraphResourceAccess::Read:
        case RenderGraphResourceAccess::ReadWrite:
        case RenderGraphResourceAccess::StorageRead:
        case RenderGraphResourceAccess::TransferRead:
        case RenderGraphResourceAccess::IndirectRead:
        case RenderGraphResourceAccess::VertexRead:
            return true;
        default:
            return false;
    }
}

std::uint32_t ScopeMaskForAccess(RenderGraphResourceKind kind, RenderGraphQueue queue,
                                 RenderGraphResourceAccess access, bool writeRole) {
    switch (access) {
        case RenderGraphResourceAccess::Read:
            return static_cast<std::uint32_t>(kind == RenderGraphResourceKind::Texture
                                                  ? MemoryBarrierMask::TextureFetch
                                                  : MemoryBarrierMask::ShaderStorage);
        case RenderGraphResourceAccess::Write:
            if (kind == RenderGraphResourceKind::Texture && queue == RenderGraphQueue::Graphics) {
                return static_cast<std::uint32_t>(MemoryBarrierMask::Framebuffer);
            }
            if (queue == RenderGraphQueue::Transfer) {
                return static_cast<std::uint32_t>(MemoryBarrierMask::Transfer);
            }
            return static_cast<std::uint32_t>(MemoryBarrierMask::ShaderStorage);
        case RenderGraphResourceAccess::ReadWrite:
            if (kind == RenderGraphResourceKind::Texture && queue == RenderGraphQueue::Graphics) {
                return static_cast<std::uint32_t>(
                    writeRole ? MemoryBarrierMask::Framebuffer
                              : (MemoryBarrierMask::Framebuffer | MemoryBarrierMask::TextureFetch));
            }
            return static_cast<std::uint32_t>(MemoryBarrierMask::ShaderStorage);
        case RenderGraphResourceAccess::ComputeWrite:
        case RenderGraphResourceAccess::StorageRead:
        case RenderGraphResourceAccess::StorageWrite:
            return static_cast<std::uint32_t>(MemoryBarrierMask::ShaderStorage);
        case RenderGraphResourceAccess::TransferRead:
        case RenderGraphResourceAccess::TransferWrite:
            return static_cast<std::uint32_t>(MemoryBarrierMask::Transfer);
        case RenderGraphResourceAccess::IndirectRead:
            return static_cast<std::uint32_t>(MemoryBarrierMask::IndirectCommands);
        case RenderGraphResourceAccess::VertexRead:
            return static_cast<std::uint32_t>(MemoryBarrierMask::VertexInput);
    }
    return static_cast<std::uint32_t>(MemoryBarrierMask::All);
}

bool SameTextureShape(const TextureDesc &a, const TextureDesc &b) {
    return a.width == b.width && a.height == b.height && a.format == b.format &&
           a.mipLevels == b.mipLevels && a.colorSpace == b.colorSpace && a.type == b.type &&
           a.arrayLayers == b.arrayLayers && a.usage == b.usage && a.depth == b.depth;
}

bool SameBufferShape(const BufferDesc &a, const BufferDesc &b) {
    return a.sizeBytes == b.sizeBytes && a.usage == b.usage && a.memory == b.memory &&
           a.updateFrequency == b.updateFrequency;
}

bool ValidateTransientTextureDesc(const TextureDesc &desc) {
    if (desc.width == 0U || desc.height == 0U || desc.depth == 0U || desc.mipLevels == 0U ||
        desc.mipLevels > kMaxTrackedMips) {
        return false;
    }
    switch (desc.colorSpace) {
        case TextureColorSpace::Linear:
            break;
        case TextureColorSpace::Srgb:
            if (!IsTextureFormatSrgbCapable(desc.format)) {
                return false;
            }
            break;
        default:
            return false;
    }
    if (!IsTextureUsageSupported(desc) || IsTextureFormatCompressed(desc.format)) {
        return false;
    }
    if (IsDepthFormat(desc.format) && desc.mipLevels > 1U) {
        return false;
    }
    std::uint64_t expectedBytes = 0U;
    return CalculateTextureUploadByteCount(desc, expectedBytes) &&
           expectedBytes <= kMaxTransientTextureBytes;
}

std::uint32_t MipRangeBitmask(std::uint32_t beginMip, std::uint32_t endMip) {
    if (beginMip >= kMaxTrackedMips || beginMip >= endMip) {
        return 0U;
    }
    const std::uint32_t clampedEnd = std::min(endMip, kMaxTrackedMips);
    const std::uint32_t count = clampedEnd - beginMip;
    if (count >= 32U) {
        return UINT32_MAX;
    }
    return ((1U << count) - 1U) << beginMip;
}
} // namespace

TextureHandle
RenderGraphExecutionContext::GetTexture(RenderGraphResourceHandle resource) const noexcept {
    if (!resource.IsValid() || resource.owner != m_owner || resource.generation != m_generation ||
        resource.value >= m_textures.size())
        return {};
    return m_textures[resource.value];
}

BufferHandle RenderGraphExecutionContext::GetBuffer(RenderGraphResourceHandle resource) const noexcept {
    if (!resource.IsValid() || resource.owner != m_owner || resource.generation != m_generation ||
        resource.value >= m_buffers.size())
        return {};
    return m_buffers[resource.value];
}

RenderGraph::RenderGraph() {
    Core::ObjectHandle identity;
    if (!m_identityRegistry.Register(m_identity, identity))
        throw std::logic_error("render graph identity registration failed");
    m_owner = identity.registry;
}

bool RenderGraph::Contains(RenderGraphResourceHandle handle) const noexcept {
    return handle.IsValid() && handle.owner == m_owner && handle.generation == m_generation &&
           handle.value < m_resourceCount;
}

bool RenderGraph::Contains(RenderGraphPassHandle handle) const noexcept {
    return handle.IsValid() && handle.owner == m_owner && handle.generation == m_generation &&
           handle.value < m_passCount;
}

RenderGraphResourceHandle RenderGraph::ImportTexture(TextureHandle texture,
                                                              std::string_view name) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return {};
    }
    if (m_buildError != RenderGraphCompileCode::Valid)
        return {};
    if (texture == kInvalidTextureHandle) {
        m_buildError = RenderGraphCompileCode::InvalidResource;
        return {};
    }
    for (std::size_t i = 0U; i < m_resourceCount; ++i)
        if (m_resources[i].kind == RenderGraphResourceKind::Texture && !m_resources[i].transient &&
            m_resources[i].texture == texture)
            return {static_cast<std::uint32_t>(i), m_generation, m_owner};
    if (m_resourceCount >= kMaximumResources) {
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
        return {};
    }
    if (m_resourceCount == m_resources.size())
        m_resources.emplace_back();
    auto &resource = m_resources[m_resourceCount];
    resource.kind = RenderGraphResourceKind::Texture;
    resource.texture = texture;
    resource.buffer = kInvalidBufferHandle;
    resource.name = name;
    resource.textureDesc = {};
    resource.bufferDesc = {};
    resource.transient = resource.output = false;
    return {static_cast<std::uint32_t>(m_resourceCount++), m_generation, m_owner};
}

RenderGraphResourceHandle RenderGraph::CreateTransientTexture(const TextureDesc &desc,
                                                                       std::string_view name) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return {};
    }
    if (m_buildError != RenderGraphCompileCode::Valid)
        return {};
    if (!ValidateTransientTextureDesc(desc)) {
        m_buildError = RenderGraphCompileCode::InvalidResource;
        return {};
    }
    if (m_resourceCount >= kMaximumResources) {
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
        return {};
    }
    if (m_resourceCount == m_resources.size())
        m_resources.emplace_back();
    auto &resource = m_resources[m_resourceCount];
    resource.kind = RenderGraphResourceKind::Texture;
    resource.texture = {};
    resource.buffer = kInvalidBufferHandle;
    resource.name = name;
    resource.textureDesc = desc;
    resource.bufferDesc = {};
    resource.transient = true;
    resource.output = false;
    return {static_cast<std::uint32_t>(m_resourceCount++), m_generation, m_owner};
}

RenderGraphResourceHandle RenderGraph::ImportBuffer(BufferHandle buffer, std::string_view name) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return {};
    }
    if (m_buildError != RenderGraphCompileCode::Valid)
        return {};
    if (buffer == kInvalidBufferHandle) {
        m_buildError = RenderGraphCompileCode::InvalidResource;
        return {};
    }
    for (std::size_t i = 0U; i < m_resourceCount; ++i)
        if (m_resources[i].kind == RenderGraphResourceKind::Buffer && !m_resources[i].transient &&
            m_resources[i].buffer == buffer)
            return {static_cast<std::uint32_t>(i), m_generation, m_owner};
    if (m_resourceCount >= kMaximumResources) {
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
        return {};
    }
    if (m_resourceCount == m_resources.size())
        m_resources.emplace_back();
    auto &resource = m_resources[m_resourceCount];
    resource.kind = RenderGraphResourceKind::Buffer;
    resource.texture = {};
    resource.buffer = buffer;
    resource.name = name;
    resource.textureDesc = {};
    resource.bufferDesc = {};
    resource.transient = resource.output = false;
    return {static_cast<std::uint32_t>(m_resourceCount++), m_generation, m_owner};
}

RenderGraphResourceHandle RenderGraph::CreateTransientBuffer(const BufferDesc &desc,
                                                                      std::string_view name) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return {};
    }
    if (m_buildError != RenderGraphCompileCode::Valid)
        return {};
    if (desc.sizeBytes == 0U || !IsBufferDescValid(desc)) {
        m_buildError = RenderGraphCompileCode::InvalidResource;
        return {};
    }
    if (m_resourceCount >= kMaximumResources) {
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
        return {};
    }
    if (m_resourceCount == m_resources.size())
        m_resources.emplace_back();
    auto &resource = m_resources[m_resourceCount];
    resource.kind = RenderGraphResourceKind::Buffer;
    resource.texture = {};
    resource.buffer = kInvalidBufferHandle;
    resource.name = name;
    resource.textureDesc = {};
    resource.bufferDesc = desc;
    resource.transient = true;
    resource.output = false;
    return {static_cast<std::uint32_t>(m_resourceCount++), m_generation, m_owner};
}

bool RenderGraph::MarkOutput(RenderGraphResourceHandle resource) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return false;
    }
    if (!Contains(resource)) {
        m_buildError = RenderGraphCompileCode::InvalidResource;
        return false;
    }
    m_resources[resource.value].output = true;
    return true;
}

RenderGraphPassHandle RenderGraph::AddPass(RenderGraphPassDesc desc) {
    const auto handle = AddPass(desc.debugName, desc.resources, std::move(desc.recordCallback));
    if (handle.IsValid()) {
        auto &pass = m_passes[handle.value];
        try {
            pass.after.assign(desc.after.begin(), desc.after.end());
            pass.sideEffects = desc.sideEffects;
            pass.executeCallback = std::move(desc.executeCallback);
            pass.queue = desc.queue;
        } catch (...) {
            --m_passCount;
            m_buildError = RenderGraphCompileCode::InvalidPass;
            throw;
        }
    }
    return handle;
}

RenderGraphPassHandle RenderGraph::AddPass(std::string_view name,
                                                    std::span<const RenderGraphResourceUse> resources,
                                                    std::function<void(ICommandBuffer &)> callback) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return {};
    }
    if (m_buildError != RenderGraphCompileCode::Valid)
        return {};
    if (m_passCount >= kMaximumPasses) {
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
        return {};
    }
    if (m_passCount == m_passes.size())
        m_passes.emplace_back();
    auto &pass = m_passes[m_passCount];
    pass.debugName = name;
    pass.resources.assign(resources.begin(), resources.end());
    pass.after.clear();
    pass.sideEffects = true;
    pass.recordCallback = std::move(callback);
    pass.executeCallback = {};
    pass.queue = RenderGraphQueue::Graphics;
    return {static_cast<std::uint32_t>(m_passCount++), m_generation, m_owner};
}

bool RenderGraph::AddDependency(RenderGraphPassHandle pass, RenderGraphPassHandle prerequisite) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return false;
    }
    if (!Contains(pass) || !Contains(prerequisite)) {
        m_buildError = RenderGraphCompileCode::InvalidDependency;
        return false;
    }
    auto &after = m_passes[pass.value].after;
    if (std::find(after.begin(), after.end(), prerequisite) == after.end())
        after.push_back(prerequisite);
    return true;
}

void RenderGraph::Reserve(std::size_t resources, std::size_t passes) {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return;
    }
    m_resources.reserve(std::min(resources, kMaximumResources));
    m_passes.reserve(std::min(passes, kMaximumPasses));
}

RenderGraphCompileCode RenderGraph::Compile(RenderGraphPlan &out,
                                                     const RenderGraphOptions &options) const {
    if (m_executing)
        return RenderGraphCompileCode::Busy;
    if (m_buildError != RenderGraphCompileCode::Valid)
        return m_buildError;

    const auto resolveRangeMask = [&](const Resource &resource, const RenderGraphResourceUse &use,
                                      std::uint32_t &outBegin, std::uint32_t &outEnd) -> bool {
        if (resource.kind == RenderGraphResourceKind::Buffer) {
            if (use.baseMip != 0U || (use.mipCount != UINT32_MAX && use.mipCount != 1U)) {
                return false;
            }
            outBegin = 0U;
            outEnd = 1U;
            return true;
        }
        if (resource.transient) {
            const std::uint32_t totalMips = resource.textureDesc.mipLevels;
            if (use.baseMip >= totalMips || use.mipCount == 0U) {
                return false;
            }
            const std::uint32_t count =
                use.mipCount == UINT32_MAX ? (totalMips - use.baseMip) : use.mipCount;
            if (count > totalMips - use.baseMip) {
                return false;
            }
            outBegin = use.baseMip;
            outEnd = use.baseMip + count;
            return outEnd <= kMaxTrackedMips;
        }
        if (use.baseMip >= kMaxTrackedMips || use.mipCount == 0U) {
            return false;
        }
        if (use.mipCount == UINT32_MAX) {
            outBegin = use.baseMip;
            outEnd = kMaxTrackedMips;
            return true;
        }
        if (use.mipCount > kMaxTrackedMips - use.baseMip) {
            return false;
        }
        outBegin = use.baseMip;
        outEnd = use.baseMip + use.mipCount;
        return true;
    };

    RenderGraphPlan plan;
    plan.prerequisites.resize(m_passCount);
    std::vector<std::uint32_t> passMipMasks(m_resourceCount, 0U);
    std::size_t uses = 0U;
    for (std::size_t p = 0U; p < m_passCount; ++p) {
        const auto &pass = m_passes[p];
        if (pass.debugName.empty() || !IsQueueValid(pass.queue) ||
            static_cast<bool>(pass.recordCallback) == static_cast<bool>(pass.executeCallback))
            return RenderGraphCompileCode::InvalidPass;
        if (pass.resources.size() > 65536U - uses)
            return RenderGraphCompileCode::CapacityExceeded;
        uses += pass.resources.size();
        for (auto dependency : pass.after) {
            if (!Contains(dependency))
                return RenderGraphCompileCode::InvalidDependency;
            plan.prerequisites[p].push_back(dependency.value);
        }
        std::vector<std::uint32_t> touchedInPass;
        touchedInPass.reserve(pass.resources.size());
        for (const auto &use : pass.resources) {
            if (!Contains(use.resource) || !IsAccessValid(use.access))
                return RenderGraphCompileCode::InvalidResource;
            const auto r = use.resource.value;
            std::uint32_t beginMip = 0U;
            std::uint32_t endMip = 0U;
            if (!resolveRangeMask(m_resources[r], use, beginMip, endMip))
                return RenderGraphCompileCode::InvalidResource;
            const std::uint32_t mask = MipRangeBitmask(beginMip, endMip);
            if ((passMipMasks[r] & mask) != 0U)
                return RenderGraphCompileCode::InvalidResource;
            if (passMipMasks[r] == 0U)
                touchedInPass.push_back(r);
            passMipMasks[r] |= mask;
        }
        for (const std::uint32_t r : touchedInPass)
            passMipMasks[r] = 0U;
    }

    std::vector<std::uint32_t> order;
    if (Utilities::BuildTopologicalOrder(plan.prerequisites, order) !=
        Utilities::TopologicalOrderCode::Ordered)
        return RenderGraphCompileCode::Cycle;

    struct MipAccessInterval {
        std::uint32_t pass = UINT32_MAX;
        std::uint32_t mask = 0U;
    };
    std::vector<std::vector<MipAccessInterval>> writers(m_resourceCount);
    std::vector<std::vector<MipAccessInterval>> readers(m_resourceCount);
    std::vector<std::uint32_t> initializedMips(m_resourceCount, 0U);
    const auto edge = [&](std::uint32_t pass, std::uint32_t prerequisite) {
        if (prerequisite != UINT32_MAX && prerequisite != pass)
            plan.prerequisites[pass].push_back(prerequisite);
    };
    for (auto p : order) {
        for (const auto &use : m_passes[p].resources) {
            const auto r = use.resource.value;
            std::uint32_t beginMip = 0U;
            std::uint32_t endMip = 0U;
            if (!resolveRangeMask(m_resources[r], use, beginMip, endMip))
                return RenderGraphCompileCode::InvalidResource;
            const std::uint32_t rangeMask = MipRangeBitmask(beginMip, endMip);
            if (Reads(use.access)) {
                if (m_resources[r].transient && (initializedMips[r] & rangeMask) != rangeMask)
                    return RenderGraphCompileCode::UninitializedRead;
                for (const auto &w : writers[r]) {
                    if ((w.mask & rangeMask) != 0U)
                        edge(p, w.pass);
                }
                readers[r].push_back({p, rangeMask});
            }
            if (Writes(use.access)) {
                for (auto &w : writers[r]) {
                    if ((w.mask & rangeMask) != 0U) {
                        edge(p, w.pass);
                        w.mask &= ~rangeMask;
                    }
                }
                writers[r].erase(
                    std::remove_if(writers[r].begin(), writers[r].end(),
                                   [](const MipAccessInterval &entry) { return entry.mask == 0U; }),
                    writers[r].end());
                for (auto &rd : readers[r]) {
                    if ((rd.mask & rangeMask) != 0U) {
                        edge(p, rd.pass);
                        rd.mask &= ~rangeMask;
                    }
                }
                readers[r].erase(
                    std::remove_if(readers[r].begin(), readers[r].end(),
                                   [](const MipAccessInterval &entry) { return entry.mask == 0U; }),
                    readers[r].end());
                writers[r].push_back({p, rangeMask});
                initializedMips[r] |= rangeMask;
            }
        }
    }

    for (auto &dependencies : plan.prerequisites) {
        std::sort(dependencies.begin(), dependencies.end());
        dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
    }

    std::vector<bool> needed(m_passCount, !options.cullUnusedPasses);
    std::vector<std::uint32_t> pending;
    for (std::size_t p = 0U; p < m_passCount; ++p)
        if (m_passes[p].sideEffects)
            pending.push_back(static_cast<std::uint32_t>(p));
    for (std::size_t r = 0U; r < m_resourceCount; ++r) {
        if (m_resources[r].output) {
            if (m_resources[r].transient && initializedMips[r] == 0U)
                return RenderGraphCompileCode::UninitializedRead;
            for (const auto &w : writers[r])
                pending.push_back(w.pass);
        }
    }
    while (!pending.empty()) {
        const auto p = pending.back();
        pending.pop_back();
        if (needed[p])
            continue;
        needed[p] = true;
        pending.insert(pending.end(), plan.prerequisites[p].begin(), plan.prerequisites[p].end());
    }

    for (auto p : order) {
        if (needed[p]) {
            plan.passOrder.push_back(p);
            plan.passQueues.push_back(m_passes[p].queue);
        }
    }

    plan.lifetimes.resize(m_resourceCount);
    for (std::size_t r = 0U; r < m_resourceCount; ++r)
        plan.lifetimes[r].kind = m_resources[r].kind;
    for (std::size_t position = 0U; position < plan.passOrder.size(); ++position) {
        for (const auto &use : m_passes[plan.passOrder[position]].resources) {
            auto &life = plan.lifetimes[use.resource.value];
            if (life.firstUse == UINT32_MAX)
                life.firstUse = static_cast<std::uint32_t>(position);
            life.lastUse = static_cast<std::uint32_t>(position);
        }
    }

    std::vector<std::uint32_t> textureAllocOrder;
    std::vector<std::uint32_t> bufferAllocOrder;
    for (std::size_t r = 0U; r < m_resourceCount; ++r) {
        if (m_resources[r].output && plan.lifetimes[r].firstUse != UINT32_MAX)
            plan.lifetimes[r].lastUse = static_cast<std::uint32_t>(plan.passOrder.size());
        if (m_resources[r].transient && plan.lifetimes[r].firstUse != UINT32_MAX) {
            if (m_resources[r].kind == RenderGraphResourceKind::Texture)
                textureAllocOrder.push_back(static_cast<std::uint32_t>(r));
            else
                bufferAllocOrder.push_back(static_cast<std::uint32_t>(r));
        }
    }

    const auto byFirstUse = [&](auto a, auto b) {
        return plan.lifetimes[a].firstUse < plan.lifetimes[b].firstUse;
    };
    std::stable_sort(textureAllocOrder.begin(), textureAllocOrder.end(), byFirstUse);
    std::stable_sort(bufferAllocOrder.begin(), bufferAllocOrder.end(), byFirstUse);

    std::vector<std::uint32_t> texSlotEnd;
    for (auto r : textureAllocOrder) {
        auto &life = plan.lifetimes[r];
        std::size_t slot = 0U;
        for (; slot < plan.transientTextures.size(); ++slot) {
            if (options.aliasTransientTextures && texSlotEnd[slot] < life.firstUse &&
                SameTextureShape(plan.transientTextures[slot], m_resources[r].textureDesc))
                break;
        }
        if (slot == plan.transientTextures.size()) {
            plan.transientTextures.push_back(m_resources[r].textureDesc);
            texSlotEnd.push_back(0U);
        }
        texSlotEnd[slot] = life.lastUse;
        life.physicalSlot = static_cast<std::uint32_t>(slot);
    }

    std::vector<std::uint32_t> bufSlotEnd;
    for (auto r : bufferAllocOrder) {
        auto &life = plan.lifetimes[r];
        std::size_t slot = 0U;
        for (; slot < plan.transientBuffers.size(); ++slot) {
            if (options.aliasTransientBuffers && bufSlotEnd[slot] < life.firstUse &&
                SameBufferShape(plan.transientBuffers[slot], m_resources[r].bufferDesc))
                break;
        }
        if (slot == plan.transientBuffers.size()) {
            plan.transientBuffers.push_back(m_resources[r].bufferDesc);
            bufSlotEnd.push_back(0U);
        }
        bufSlotEnd[slot] = life.lastUse;
        life.physicalSlot = static_cast<std::uint32_t>(slot);
    }

    const std::size_t physicalTexCount = plan.transientTextures.size();
    const std::size_t physicalBufCount = plan.transientBuffers.size();
    const std::size_t physicalCount = physicalTexCount + physicalBufCount + m_resourceCount;
    const auto physicalKeyFor = [&](std::uint32_t r) -> std::size_t {
        if (!m_resources[r].transient)
            return physicalTexCount + physicalBufCount + r;
        if (m_resources[r].kind == RenderGraphResourceKind::Texture)
            return plan.lifetimes[r].physicalSlot;
        return physicalTexCount + plan.lifetimes[r].physicalSlot;
    };

    struct PhysicalSlotState {
        std::uint32_t lastLogical = UINT32_MAX;
        std::array<std::uint32_t, kMaxTrackedMips> dirtyWrite{};
        std::array<std::uint32_t, kMaxTrackedMips> lastFlushedWrite{};
        std::array<std::uint32_t, kMaxTrackedMips> coveredReads{};
        std::uint32_t allDirtyOrFlushed = 0U;
        std::uint32_t allCoveredReads = 0U;
    };
    std::vector<PhysicalSlotState> slotStates(physicalCount);

    for (std::size_t pos = 0U; pos < plan.passOrder.size(); ++pos) {
        const std::uint32_t p = plan.passOrder[pos];
        const auto &pass = m_passes[p];
        std::uint32_t passBarrierMask = 0U;

        for (const auto &use : pass.resources) {
            const auto r = use.resource.value;
            const std::size_t key = physicalKeyFor(r);
            auto &slot = slotStates[key];
            const bool isWrite = Writes(use.access);
            const std::uint32_t dstScope =
                ScopeMaskForAccess(m_resources[r].kind, pass.queue, use.access, isWrite);
            const std::uint32_t writeScope =
                isWrite ? ScopeMaskForAccess(m_resources[r].kind, pass.queue, use.access, true) : 0U;

            std::uint32_t beginMip = 0U;
            std::uint32_t endMip = 0U;
            (void)resolveRangeMask(m_resources[r], use, beginMip, endMip);
            const std::uint32_t limitMip = std::min(endMip, kMaxTrackedMips);

            if (slot.lastLogical != UINT32_MAX && slot.lastLogical != r) {
                passBarrierMask |= slot.allDirtyOrFlushed | slot.allCoveredReads | dstScope;
                slot = PhysicalSlotState{};
            }
            slot.lastLogical = r;

            for (std::uint32_t mip = beginMip; mip < limitMip; ++mip) {
                if (slot.dirtyWrite[mip] != 0U) {
                    std::uint32_t mergedFutureReads = 0U;
                    if (!isWrite && options.mergeCompatibleReaderBarriers) {
                        for (std::size_t nextPos = pos + 1U; nextPos < plan.passOrder.size();
                             ++nextPos) {
                            const std::uint32_t np = plan.passOrder[nextPos];
                            const auto &nextPass = m_passes[np];
                            bool writerStopped = false;
                            for (const auto &nextUse : nextPass.resources) {
                                const auto nr = nextUse.resource.value;
                                if (physicalKeyFor(nr) != key)
                                    continue;
                                if (nr != r) {
                                    writerStopped = true;
                                    break;
                                }
                                std::uint32_t nb = 0U;
                                std::uint32_t ne = 0U;
                                (void)resolveRangeMask(m_resources[nr], nextUse, nb, ne);
                                if (mip >= nb && mip < ne) {
                                    if (Writes(nextUse.access)) {
                                        writerStopped = true;
                                        break;
                                    }
                                    mergedFutureReads |= ScopeMaskForAccess(
                                        m_resources[nr].kind, nextPass.queue, nextUse.access, false);
                                }
                            }
                            if (writerStopped)
                                break;
                        }
                    }
                    passBarrierMask |= slot.dirtyWrite[mip] | dstScope | mergedFutureReads;
                    slot.allDirtyOrFlushed |= slot.dirtyWrite[mip];
                    if (isWrite) {
                        slot.dirtyWrite[mip] = writeScope;
                        slot.lastFlushedWrite[mip] = 0U;
                        slot.coveredReads[mip] = 0U;
                        slot.allDirtyOrFlushed |= writeScope;
                    } else {
                        slot.lastFlushedWrite[mip] = slot.dirtyWrite[mip];
                        slot.dirtyWrite[mip] = 0U;
                        slot.coveredReads[mip] |= dstScope | mergedFutureReads;
                        slot.allCoveredReads |= dstScope | mergedFutureReads;
                    }
                } else if (isWrite) {
                    if (slot.coveredReads[mip] != 0U) {
                        passBarrierMask |= slot.coveredReads[mip] | writeScope;
                    }
                    slot.dirtyWrite[mip] = writeScope;
                    slot.lastFlushedWrite[mip] = 0U;
                    slot.coveredReads[mip] = 0U;
                    slot.allDirtyOrFlushed |= writeScope;
                } else {
                    if (slot.lastFlushedWrite[mip] != 0U &&
                        (slot.coveredReads[mip] & dstScope) != dstScope) {
                        passBarrierMask |= slot.lastFlushedWrite[mip] | dstScope;
                    }
                    slot.coveredReads[mip] |= dstScope;
                    slot.allCoveredReads |= dstScope;
                }
            }
        }

        plan.barrierMasksBeforePass.push_back(static_cast<MemoryBarrierMask>(passBarrierMask));
        plan.barrierBeforePass.push_back(passBarrierMask != 0U);
    }

    out = std::move(plan);
    return RenderGraphCompileCode::Valid;
}

bool RenderGraph::Execute(ICommandBuffer &commands) const {
    RenderGraphOptions options;
    options.emitBarriers = false;
    return ExecuteInternal(nullptr, commands, options).IsCompleted();
}

RenderGraphExecuteResult RenderGraph::Execute(ICommandBuffer &commands,
                                                       const RenderGraphOptions &options) const {
    return ExecuteInternal(nullptr, commands, options);
}

RenderGraphExecuteResult RenderGraph::Execute(IRenderDevice &device, ICommandBuffer &commands,
                                                       const RenderGraphOptions &options) const {
    return ExecuteInternal(&device, commands, options);
}

RenderGraphExecuteResult RenderGraph::ExecuteInternal(IRenderDevice *device,
                                                               ICommandBuffer &commands,
                                                               const RenderGraphOptions &options) const {
    if (m_executing)
        return {RenderGraphExecuteCode::Busy, 0U};
    RenderGraphPlan plan;
    if (Compile(plan, options) != RenderGraphCompileCode::Valid)
        return {};
    if (device && !device->IsUsable())
        return {RenderGraphExecuteCode::DeviceUnavailable, 0U};

    const bool needsBarriers = std::find(plan.barrierBeforePass.begin(), plan.barrierBeforePass.end(),
                                         true) != plan.barrierBeforePass.end();
    const bool hasTransients = !plan.transientTextures.empty() || !plan.transientBuffers.empty();
    if ((options.emitBarriers && needsBarriers &&
         commands.GetMemoryBarrierSupport() == RenderFeatureSupport::Unsupported) ||
        (hasTransients &&
         (!device || !options.emitBarriers ||
          commands.GetMemoryBarrierSupport() == RenderFeatureSupport::Unsupported ||
          device->GetCapabilities().retainedTextures == RenderFeatureSupport::Unsupported)))
        return {RenderGraphExecuteCode::Unsupported, 0U};

    if (device) {
        for (std::size_t r = 0U; r < m_resourceCount; ++r) {
            if (m_resources[r].transient || plan.lifetimes[r].firstUse == UINT32_MAX)
                continue;
            if (m_resources[r].kind == RenderGraphResourceKind::Texture) {
                TextureDesc description;
                const auto described = device->GetTextureDesc(m_resources[r].texture, description);
                if (described == RenderOperationResult::Unsupported)
                    return {RenderGraphExecuteCode::Unsupported, 0U};
                if (described != RenderOperationResult::Success)
                    return {RenderGraphExecuteCode::InvalidGraph, 0U};
            } else {
                BufferDesc description;
                const auto described = device->GetBufferDesc(m_resources[r].buffer, description);
                if (described == RenderOperationResult::Unsupported)
                    return {RenderGraphExecuteCode::Unsupported, 0U};
                if (described != RenderOperationResult::Success)
                    return {RenderGraphExecuteCode::InvalidGraph, 0U};
            }
        }
    }

    std::vector<TextureHandle> textures(m_resourceCount);
    std::vector<BufferHandle> buffers(m_resourceCount, kInvalidBufferHandle);
    std::vector<TextureHandle> allocatedTextures;
    std::vector<BufferHandle> allocatedBuffers;
    allocatedTextures.reserve(plan.transientTextures.size());
    allocatedBuffers.reserve(plan.transientBuffers.size());

    Utilities::ScopeGuard rollback{[&] {
        if (device) {
            for (auto texture : allocatedTextures)
                device->DestroyTexture(texture);
            for (auto buffer : allocatedBuffers)
                device->DestroyBuffer(buffer);
        }
    }};

    for (const auto &desc : plan.transientTextures) {
        TextureHandle texture = kInvalidTextureHandle;
        if (desc.mipLevels > 1U) {
            std::uint64_t uploadBytes = 0U;
            if (!CalculateTextureUploadByteCount(desc, uploadBytes) ||
                uploadBytes > kMaxTransientTextureBytes)
                return {RenderGraphExecuteCode::AllocationFailed, 0U};
            std::vector<std::byte> zeroUpload(static_cast<std::size_t>(uploadBytes), std::byte{0});
            texture = device->CreateTexture(desc, zeroUpload);
        } else {
            texture = device->CreateTexture(desc);
        }
        if (texture == kInvalidTextureHandle)
            return {RenderGraphExecuteCode::AllocationFailed, 0U};
        allocatedTextures.push_back(texture);
    }

    for (const auto &desc : plan.transientBuffers) {
        const BufferHandle buffer = device->CreateBuffer(desc);
        if (buffer == kInvalidBufferHandle)
            return {RenderGraphExecuteCode::AllocationFailed, 0U};
        allocatedBuffers.push_back(buffer);
    }

    for (std::size_t r = 0U; r < m_resourceCount; ++r) {
        if (m_resources[r].kind == RenderGraphResourceKind::Texture) {
            if (!m_resources[r].transient)
                textures[r] = m_resources[r].texture;
            else if (plan.lifetimes[r].physicalSlot != UINT32_MAX)
                textures[r] = allocatedTextures[plan.lifetimes[r].physicalSlot];
        } else {
            if (!m_resources[r].transient)
                buffers[r] = m_resources[r].buffer;
            else if (plan.lifetimes[r].physicalSlot != UINT32_MAX)
                buffers[r] = allocatedBuffers[plan.lifetimes[r].physicalSlot];
        }
    }

    if (!allocatedTextures.empty()) {
        auto lease = device->AdoptTransientTextures(std::move(allocatedTextures));
        if (!lease)
            return {RenderGraphExecuteCode::AllocationFailed, 0U};
        commands.RetainResources(std::move(lease));
    }
    if (!allocatedBuffers.empty()) {
        auto lease = device->AdoptTransientBuffers(std::move(allocatedBuffers));
        if (!lease)
            return {RenderGraphExecuteCode::AllocationFailed, 0U};
        commands.RetainResources(std::move(lease));
    }

    RenderGraphExecutionContext context;
    context.m_textures = textures;
    context.m_buffers = buffers;
    context.m_owner = m_owner;
    context.m_generation = m_generation;
    m_executing = true;
    Utilities::ScopeGuard done{[&] { m_executing = false; }};
    std::size_t completed = 0U;
    try {
        for (std::size_t position = 0U; position < plan.passOrder.size(); ++position) {
            if (options.emitBarriers && plan.barrierBeforePass[position]) {
                const auto result = commands.MemoryBarrier(plan.barrierMasksBeforePass[position]);
                if (result != RenderOperationResult::Success &&
                    result != RenderOperationResult::Recorded)
                    return {RenderGraphExecuteCode::BarrierFailed, completed};
            }
            const auto &pass = m_passes[plan.passOrder[position]];
            if (options.onPassBegin)
                options.onPassBegin(commands, position, pass.debugName);
            if (pass.recordCallback)
                pass.recordCallback(commands);
            else
                pass.executeCallback(commands, context);
            if (options.onPassEnd)
                options.onPassEnd(commands, position, pass.debugName);
            ++completed;
            if (m_buildError != RenderGraphCompileCode::Valid)
                return {RenderGraphExecuteCode::CallbackFailed, completed};
        }
    } catch (...) {
        return {RenderGraphExecuteCode::CallbackFailed, completed};
    }
    return {RenderGraphExecuteCode::Completed, completed};
}

void RenderGraph::Clear() noexcept {
    if (m_executing) {
        m_buildError = RenderGraphCompileCode::Busy;
        return;
    }
    for (std::size_t p = 0U; p < m_passCount; ++p) {
        auto &pass = m_passes[p];
        pass.debugName.clear();
        pass.resources.clear();
        pass.after.clear();
        pass.recordCallback = nullptr;
        pass.executeCallback = nullptr;
        pass.queue = RenderGraphQueue::Graphics;
    }
    for (std::size_t r = 0U; r < m_resourceCount; ++r) {
        m_resources[r].name.clear();
        m_resources[r].texture = {};
        m_resources[r].buffer = kInvalidBufferHandle;
    }
    m_passCount = m_resourceCount = 0U;
    if (m_generation == std::numeric_limits<std::uint64_t>::max())
        m_buildError = RenderGraphCompileCode::CapacityExceeded;
    else {
        ++m_generation;
        m_buildError = RenderGraphCompileCode::Valid;
    }
}
} // namespace AE::Render
