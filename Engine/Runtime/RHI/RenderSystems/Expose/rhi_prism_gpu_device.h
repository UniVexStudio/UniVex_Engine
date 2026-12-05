// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "buffer_handle.h"
#include "prism/GpuDevice.h"
#include "render_resource_descs.h"
#include "sampler_handle.h"
#include "texture_handle.h"

namespace AE::Render {

class ICommandBuffer;
class IRenderDevice;

namespace Shader {
class ShaderManager;
class ShaderProgram;
} // namespace Shader

/// RHI-backed implementation of `prism::GpuDevice` supporting Vulkan, OpenGL, and Null backends.
/// Renders PRISM UI batches into an RHI `TextureHandle` using the built-in `prism_ui.glsl` shader.
class RhiPrismGpuDevice final : public prism::GpuDevice {
public:
    RhiPrismGpuDevice(IRenderDevice& renderDevice, Shader::ShaderManager& shaderManager,
                      TextureHandle externalColorTarget = kInvalidTextureHandle);
    ~RhiPrismGpuDevice() override;

    RhiPrismGpuDevice(const RhiPrismGpuDevice&) = delete;
    RhiPrismGpuDevice& operator=(const RhiPrismGpuDevice&) = delete;

    void SetExternalColorTarget(TextureHandle target) noexcept;
    [[nodiscard]] TextureHandle GetColorTarget() const noexcept;
    [[nodiscard]] bool AreProgramsReady() const noexcept;
    [[nodiscard]] std::size_t GetLastDrawCount() const noexcept { return m_lastDrawCount; }

    std::uint64_t createTexture(int w, int h, prism::GpuTextureFormat fmt) override;
    void updateTexture(std::uint64_t tex, int w, int h, prism::GpuTextureFormat fmt,
                       const void* data) override;
    void destroyTexture(std::uint64_t tex) override;
    void beginFrame(int width, int height) override;
    void uploadGeometry(const prism::GpuVertex* v, std::size_t vertexCount,
                        const std::uint32_t* idx, std::size_t indexCount) override;
    void clear(prism::Color c, int sx, int sy, int sw, int sh) override;
    void draw(const prism::GpuDrawCall& call) override;
    void endFrame() override;
    bool readback(std::vector<std::uint32_t>& argbOut, int& w, int& h) override;

private:
    struct TextureEntry final {
        TextureHandle handle = kInvalidTextureHandle;
        int width = 0;
        int height = 0;
        prism::GpuTextureFormat format = prism::GpuTextureFormat::ARGB8;
    };

    void EnsureProgramsRequested();
    void EnsureSupportResources();
    void EnsureOwnedColorTarget(int width, int height);
    void BeginActivePassIfNeeded();
    void EndActivePassIfOpen();

    IRenderDevice& m_renderDevice;
    Shader::ShaderManager& m_shaderManager;
    TextureHandle m_externalColorTarget = kInvalidTextureHandle;
    TextureHandle m_ownedColorTarget = kInvalidTextureHandle;
    int m_ownedTargetWidth = 0;
    int m_ownedTargetHeight = 0;

    std::shared_ptr<Shader::ShaderProgram> m_alphaProgram;
    std::shared_ptr<Shader::ShaderProgram> m_opaqueProgram;
    bool m_programsRequested = false;

    SamplerHandle m_sampler = kInvalidSamplerHandle;
    TextureHandle m_fallbackTexture = kInvalidTextureHandle;
    BufferHandle m_vertexBuffer = kInvalidBufferHandle;
    std::size_t m_vertexCapacity = 0U;
    BufferHandle m_indexBuffer = kInvalidBufferHandle;
    std::size_t m_indexCapacity = 0U;

    std::unique_ptr<ICommandBuffer> m_commandBuffer;
    bool m_inRenderPass = false;
    int m_frameWidth = 0;
    int m_frameHeight = 0;
    std::size_t m_lastDrawCount = 0U;

    std::uint64_t m_nextTextureId = 1ULL;
    std::unordered_map<std::uint64_t, TextureEntry> m_textures;
    std::vector<std::byte> m_scratchRgba;
};

} // namespace AE::Render
