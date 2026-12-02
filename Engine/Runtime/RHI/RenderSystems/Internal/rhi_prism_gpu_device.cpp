// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "rhi_prism_gpu_device.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>

#include "built_in_shaders.h"
#include "i_command_buffer.h"
#include "i_render_device.h"
#include "render_resource_descs.h"
#include "shader_manager.h"
#include "shader_program.h"
#include "shader_program_desc.h"
#include "vector2.h"

namespace AE::Render {
namespace {

[[nodiscard]] std::vector<VertexAttribute> MakePrismVertexLayout() {
    return {
        VertexAttribute{"aPos", VertexAttributeFormat::Float2, 0U},
        VertexAttribute{"aUV", VertexAttributeFormat::Float2, 8U},
        VertexAttribute{"aColor", VertexAttributeFormat::UByte4Norm, 16U},
        VertexAttribute{"aS0", VertexAttributeFormat::Float4, 20U},
        VertexAttribute{"aS1", VertexAttributeFormat::Float4, 36U},
    };
}

} // namespace

RhiPrismGpuDevice::RhiPrismGpuDevice(IRenderDevice& renderDevice,
                                     Shader::ShaderManager& shaderManager,
                                     const TextureHandle externalColorTarget)
    : m_renderDevice(renderDevice),
      m_shaderManager(shaderManager),
      m_externalColorTarget(externalColorTarget) {}

RhiPrismGpuDevice::~RhiPrismGpuDevice() {
    for (const auto& [id, entry] : m_textures) {
        (void)id;
        if (entry.handle != kInvalidTextureHandle) {
            m_renderDevice.DestroyTexture(entry.handle);
        }
    }
    m_textures.clear();
    if (m_ownedColorTarget != kInvalidTextureHandle) {
        m_renderDevice.DestroyTexture(m_ownedColorTarget);
        m_ownedColorTarget = kInvalidTextureHandle;
    }
    if (m_fallbackTexture != kInvalidTextureHandle) {
        m_renderDevice.DestroyTexture(m_fallbackTexture);
        m_fallbackTexture = kInvalidTextureHandle;
    }
    if (m_sampler != kInvalidSamplerHandle) {
        m_renderDevice.DestroySampler(m_sampler);
        m_sampler = kInvalidSamplerHandle;
    }
    if (m_vertexBuffer != kInvalidBufferHandle) {
        m_renderDevice.DestroyBuffer(m_vertexBuffer);
        m_vertexBuffer = kInvalidBufferHandle;
    }
    if (m_indexBuffer != kInvalidBufferHandle) {
        m_renderDevice.DestroyBuffer(m_indexBuffer);
        m_indexBuffer = kInvalidBufferHandle;
    }
}

void RhiPrismGpuDevice::SetExternalColorTarget(const TextureHandle target) noexcept {
    m_externalColorTarget = target;
}

TextureHandle RhiPrismGpuDevice::GetColorTarget() const noexcept {
    return m_externalColorTarget != kInvalidTextureHandle ? m_externalColorTarget
                                                          : m_ownedColorTarget;
}

bool RhiPrismGpuDevice::AreProgramsReady() const noexcept {
    return m_alphaProgram != nullptr && m_alphaProgram->IsValid() &&
           m_opaqueProgram != nullptr && m_opaqueProgram->IsValid();
}

void RhiPrismGpuDevice::EnsureProgramsRequested() {
    if (m_programsRequested) {
        return;
    }
    m_programsRequested = true;
    const auto layout = MakePrismVertexLayout();

    Shader::ShaderProgramDesc alphaDesc;
    alphaDesc.virtualFilePath = std::string(Shader::BuiltIn::kPrismUiVirtualPath);
    alphaDesc.embeddedFallbackSourceCode = std::string(Shader::BuiltIn::kPrismUiSource);
    alphaDesc.vertexLayout = layout;
    alphaDesc.vertexStride = static_cast<std::uint32_t>(sizeof(prism::GpuVertex));
    alphaDesc.depthTestEnabled = false;
    alphaDesc.depthWriteEnabled = false;
    alphaDesc.cullMode = CullMode::None;
    alphaDesc.blendMode = PipelineBlendMode::SourceAlphaOver;
    m_alphaProgram = m_shaderManager.CreateProgram(alphaDesc);

    Shader::ShaderProgramDesc opaqueDesc = alphaDesc;
    opaqueDesc.blendMode = PipelineBlendMode::Opaque;
    m_opaqueProgram = m_shaderManager.CreateProgram(opaqueDesc);
}

void RhiPrismGpuDevice::EnsureSupportResources() {
    if (m_sampler == kInvalidSamplerHandle) {
        SamplerDesc samplerDesc;
        m_sampler = m_renderDevice.CreateSampler(samplerDesc);
    }
    if (m_fallbackTexture == kInvalidTextureHandle) {
        constexpr std::array<std::byte, 4U> kWhite{
            std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}};
        TextureDesc texDesc;
        texDesc.width = 1U;
        texDesc.height = 1U;
        texDesc.format = TextureFormat::RGBA8Unorm;
        texDesc.usage = TextureUsage::Sampled;
        m_fallbackTexture = m_renderDevice.CreateTexture(texDesc, kWhite);
    }
}

void RhiPrismGpuDevice::EnsureOwnedColorTarget(const int width, const int height) {
    if (m_externalColorTarget != kInvalidTextureHandle) {
        return;
    }
    const int safeW = std::max(1, width);
    const int safeH = std::max(1, height);
    if (m_ownedColorTarget != kInvalidTextureHandle &&
        m_ownedTargetWidth == safeW && m_ownedTargetHeight == safeH) {
        return;
    }
    if (m_ownedColorTarget != kInvalidTextureHandle) {
        m_renderDevice.DestroyTexture(m_ownedColorTarget);
        m_ownedColorTarget = kInvalidTextureHandle;
    }
    TextureDesc desc;
    desc.width = static_cast<std::uint32_t>(safeW);
    desc.height = static_cast<std::uint32_t>(safeH);
    desc.format = TextureFormat::RGBA8Unorm;
    desc.usage = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::TransferSrc;
    m_ownedColorTarget = m_renderDevice.CreateTexture(desc);
    m_ownedTargetWidth = safeW;
    m_ownedTargetHeight = safeH;
}

std::uint64_t RhiPrismGpuDevice::createTexture(const int w, const int h,
                                               const prism::GpuTextureFormat fmt) {
    const std::uint32_t safeW = static_cast<std::uint32_t>(std::max(1, w));
    const std::uint32_t safeH = static_cast<std::uint32_t>(std::max(1, h));
    TextureDesc desc;
    desc.width = safeW;
    desc.height = safeH;
    desc.format =
        fmt == prism::GpuTextureFormat::R8 ? TextureFormat::R8Unorm : TextureFormat::RGBA8Unorm;
    desc.usage = TextureUsage::Sampled;
    const TextureHandle handle = m_renderDevice.CreateTexture(desc);
    if (handle == kInvalidTextureHandle) {
        return 0ULL;
    }
    const std::uint64_t id = m_nextTextureId++;
    m_textures.emplace(id, TextureEntry{handle, static_cast<int>(safeW), static_cast<int>(safeH), fmt});
    return id;
}

void RhiPrismGpuDevice::updateTexture(const std::uint64_t tex, const int w, const int h,
                                      const prism::GpuTextureFormat fmt, const void* data) {
    if (tex == 0ULL || data == nullptr || w <= 0 || h <= 0) {
        return;
    }
    const auto it = m_textures.find(tex);
    if (it == m_textures.end()) {
        return;
    }
    if (it->second.handle != kInvalidTextureHandle) {
        m_renderDevice.DestroyTexture(it->second.handle);
        it->second.handle = kInvalidTextureHandle;
    }

    TextureDesc desc;
    desc.width = static_cast<std::uint32_t>(w);
    desc.height = static_cast<std::uint32_t>(h);
    desc.format =
        fmt == prism::GpuTextureFormat::R8 ? TextureFormat::R8Unorm : TextureFormat::RGBA8Unorm;
    desc.usage = TextureUsage::Sampled;

    const std::size_t pixelCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (fmt == prism::GpuTextureFormat::R8) {
        it->second.handle = m_renderDevice.CreateTexture(
            desc, std::span<const std::byte>(static_cast<const std::byte*>(data), pixelCount));
    } else {
        // Convert 0xAARRGGBB words to RGBA8 bytes for backend-agnostic sampling.
        m_scratchRgba.resize(pixelCount * 4U);
        const auto* src = static_cast<const std::uint32_t*>(data);
        for (std::size_t i = 0U; i < pixelCount; ++i) {
            const std::uint32_t argb = src[i];
            m_scratchRgba[i * 4U + 0U] = static_cast<std::byte>((argb >> 16U) & 0xFFU);
            m_scratchRgba[i * 4U + 1U] = static_cast<std::byte>((argb >> 8U) & 0xFFU);
            m_scratchRgba[i * 4U + 2U] = static_cast<std::byte>(argb & 0xFFU);
            m_scratchRgba[i * 4U + 3U] = static_cast<std::byte>((argb >> 24U) & 0xFFU);
        }
        it->second.handle = m_renderDevice.CreateTexture(desc, m_scratchRgba);
    }
    it->second.width = w;
    it->second.height = h;
    it->second.format = fmt;
}

void RhiPrismGpuDevice::destroyTexture(const std::uint64_t tex) {
    const auto it = m_textures.find(tex);
    if (it == m_textures.end()) {
        return;
    }
    if (it->second.handle != kInvalidTextureHandle) {
        m_renderDevice.DestroyTexture(it->second.handle);
    }
    m_textures.erase(it);
}

void RhiPrismGpuDevice::beginFrame(const int width, const int height) {
    m_frameWidth = std::max(1, width);
    m_frameHeight = std::max(1, height);
    m_lastDrawCount = 0U;
    m_inRenderPass = false;

    EnsureProgramsRequested();
    m_shaderManager.Update(0.0);
    EnsureSupportResources();
    EnsureOwnedColorTarget(m_frameWidth, m_frameHeight);

    m_commandBuffer = m_renderDevice.CreateCommandBuffer();
}

void RhiPrismGpuDevice::uploadGeometry(const prism::GpuVertex* v, const std::size_t vertexCount,
                                       const std::uint32_t* idx, const std::size_t indexCount) {
    if (v != nullptr && vertexCount > 0U) {
        const std::size_t bytesNeeded = vertexCount * sizeof(prism::GpuVertex);
        if (m_vertexBuffer == kInvalidBufferHandle || m_vertexCapacity < bytesNeeded) {
            if (m_vertexBuffer != kInvalidBufferHandle) {
                m_renderDevice.DestroyBuffer(m_vertexBuffer);
            }
            const std::size_t allocBytes = std::max<std::size_t>(bytesNeeded, 4096U);
            m_vertexBuffer = m_renderDevice.CreateBuffer(
                BufferDesc{allocBytes, BufferUsage::Vertex, BufferMemory::Auto,
                           BufferUpdateFrequency::Dynamic});
            m_vertexCapacity = m_vertexBuffer != kInvalidBufferHandle ? allocBytes : 0U;
        }
        if (m_vertexBuffer != kInvalidBufferHandle) {
            m_renderDevice.UpdateBuffer(
                m_vertexBuffer,
                std::span<const std::byte>(reinterpret_cast<const std::byte*>(v), bytesNeeded));
        }
    }

    if (idx != nullptr && indexCount > 0U) {
        const std::size_t bytesNeeded = indexCount * sizeof(std::uint32_t);
        if (m_indexBuffer == kInvalidBufferHandle || m_indexCapacity < bytesNeeded) {
            if (m_indexBuffer != kInvalidBufferHandle) {
                m_renderDevice.DestroyBuffer(m_indexBuffer);
            }
            const std::size_t allocBytes = std::max<std::size_t>(bytesNeeded, 4096U);
            m_indexBuffer = m_renderDevice.CreateBuffer(
                BufferDesc{allocBytes, BufferUsage::Index, BufferMemory::Auto,
                           BufferUpdateFrequency::Dynamic});
            m_indexCapacity = m_indexBuffer != kInvalidBufferHandle ? allocBytes : 0U;
        }
        if (m_indexBuffer != kInvalidBufferHandle) {
            m_renderDevice.UpdateBuffer(
                m_indexBuffer,
                std::span<const std::byte>(reinterpret_cast<const std::byte*>(idx), bytesNeeded));
        }
    }
}

void RhiPrismGpuDevice::BeginActivePassIfNeeded() {
    if (m_inRenderPass || m_commandBuffer == nullptr) {
        return;
    }
    const TextureHandle target = GetColorTarget();
    if (target == kInvalidTextureHandle) {
        return;
    }
    RenderPassDesc passDesc;
    passDesc.colorAttachment = target;
    passDesc.colorLoadOp = LoadOp::Load;
    passDesc.colorStoreOp = StoreOp::Store;
    m_commandBuffer->BeginRenderPass(passDesc);
    m_inRenderPass = true;
}

void RhiPrismGpuDevice::EndActivePassIfOpen() {
    if (m_inRenderPass && m_commandBuffer != nullptr) {
        m_commandBuffer->EndRenderPass();
        m_inRenderPass = false;
    }
}

void RhiPrismGpuDevice::clear(const prism::Color c, const int sx, const int sy,
                              const int sw, const int sh) {
    if (m_commandBuffer == nullptr) {
        return;
    }
    const TextureHandle target = GetColorTarget();
    if (target == kInvalidTextureHandle) {
        return;
    }
    EndActivePassIfOpen();

    RenderPassDesc passDesc;
    passDesc.colorAttachment = target;
    passDesc.colorLoadOp = LoadOp::Clear;
    passDesc.colorStoreOp = StoreOp::Store;
    passDesc.clearColor = {static_cast<float>(c.r) / 255.0F,
                           static_cast<float>(c.g) / 255.0F,
                           static_cast<float>(c.b) / 255.0F,
                           static_cast<float>(c.a) / 255.0F};
    if (sw > 0 && sh > 0) {
        const int x0 = std::clamp(sx, 0, m_frameWidth);
        const int y0 = std::clamp(sy, 0, m_frameHeight);
        const int x1 = std::clamp(sx + sw, 0, m_frameWidth);
        const int y1 = std::clamp(sy + sh, 0, m_frameHeight);
        if (x1 > x0 && y1 > y0 &&
            !(x0 == 0 && y0 == 0 && x1 == m_frameWidth && y1 == m_frameHeight)) {
            passDesc.viewportOverride = ViewportRect{x0, y0, x1 - x0, y1 - y0};
        }
    }
    m_commandBuffer->BeginRenderPass(passDesc);
    m_commandBuffer->EndRenderPass();
}

void RhiPrismGpuDevice::draw(const prism::GpuDrawCall& call) {
    if (m_commandBuffer == nullptr || call.indexCount == 0U ||
        m_vertexBuffer == kInvalidBufferHandle || m_indexBuffer == kInvalidBufferHandle) {
        return;
    }
    Shader::ShaderProgram* const prog =
        call.replace ? m_opaqueProgram.get() : m_alphaProgram.get();
    if (prog == nullptr || !prog->IsValid()) {
        return;
    }

    BeginActivePassIfNeeded();
    if (!m_inRenderPass) {
        return;
    }

    TextureHandle boundTex = m_fallbackTexture;
    if (call.texture != 0ULL) {
        const auto it = m_textures.find(call.texture);
        if (it != m_textures.end() && it->second.handle != kInvalidTextureHandle) {
            boundTex = it->second.handle;
        }
    }

    prog->SetVector2("uSize", Math::Vector2{static_cast<float>(m_frameWidth),
                                            static_cast<float>(m_frameHeight)});
    prog->SetFloat("uH", static_cast<float>(m_frameHeight));
    prog->SetInt("uTex", 0);
    prog->ApplyTo(*m_commandBuffer);

    if (boundTex != kInvalidTextureHandle) {
        m_commandBuffer->BindTexture(boundTex, 0U);
    }
    if (m_sampler != kInvalidSamplerHandle) {
        m_commandBuffer->BindSampler(m_sampler, 0U);
    }
    m_commandBuffer->BindVertexBuffer(m_vertexBuffer, 0U);
    m_commandBuffer->BindIndexBuffer(m_indexBuffer);
    m_commandBuffer->DrawIndexed(call.indexCount, 1U, call.firstIndex);
    ++m_lastDrawCount;
}

void RhiPrismGpuDevice::endFrame() {
    if (m_commandBuffer == nullptr) {
        return;
    }
    EndActivePassIfOpen();
    m_renderDevice.Submit(std::move(m_commandBuffer));
}

bool RhiPrismGpuDevice::readback(std::vector<std::uint32_t>& argbOut, int& w, int& h) {
    const TextureHandle target = GetColorTarget();
    if (target == kInvalidTextureHandle || m_frameWidth <= 0 || m_frameHeight <= 0) {
        return false;
    }
    const std::size_t pixelCount =
        static_cast<std::size_t>(m_frameWidth) * static_cast<std::size_t>(m_frameHeight);
    m_scratchRgba.resize(pixelCount * 4U);
    if (!m_renderDevice.ReadbackTextureRGBA8(target, 0U, 0U, m_scratchRgba)) {
        return false;
    }
    w = m_frameWidth;
    h = m_frameHeight;
    argbOut.resize(pixelCount);
    for (std::size_t i = 0U; i < pixelCount; ++i) {
        const std::uint32_t r = std::to_integer<std::uint32_t>(m_scratchRgba[i * 4U + 0U]);
        const std::uint32_t g = std::to_integer<std::uint32_t>(m_scratchRgba[i * 4U + 1U]);
        const std::uint32_t b = std::to_integer<std::uint32_t>(m_scratchRgba[i * 4U + 2U]);
        const std::uint32_t a = std::to_integer<std::uint32_t>(m_scratchRgba[i * 4U + 3U]);
        argbOut[i] = (a << 24U) | (r << 16U) | (g << 8U) | b;
    }
    return true;
}

} // namespace AE::Render
