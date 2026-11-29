// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "render_system.h"

#include <exception>
#include <utility>

#include "engine_assert.h"
#include "logging_macros.h"

namespace AE::Render {

struct RenderSystem::Impl {
    IRenderDevice& renderDevice;
    std::unique_ptr<ICommandBuffer> currentFrameCommandBuffer;
    std::unique_ptr<ICommandBuffer> invalidAccessCommandBuffer;
    std::uint64_t frameIndex = 0;
    bool frameActive = false;
};

RenderSystem::RenderSystem(IRenderDevice& renderDevice) : m_impl(std::make_unique<Impl>(renderDevice)) {}

RenderSystem::~RenderSystem() = default;

void RenderSystem::BeginFrame() {
    AE_ASSERT(!m_impl->frameActive);
    if (m_impl->frameActive) {
        AE_ERROR("RenderSystem: BeginFrame called while a frame is already active");
        return;
    }
    std::unique_ptr<ICommandBuffer> commandBuffer = m_impl->renderDevice.CreateCommandBuffer();
    if (commandBuffer == nullptr) {
        AE_ERROR("RenderSystem: CreateCommandBuffer returned null");
        return;
    }
    m_impl->currentFrameCommandBuffer = std::move(commandBuffer);
    m_impl->frameActive = true;
}

ICommandBuffer& RenderSystem::GetFrameCommandBuffer() {
    AE_ASSERT(m_impl->frameActive);
    if (m_impl->frameActive && m_impl->currentFrameCommandBuffer != nullptr) {
        return *m_impl->currentFrameCommandBuffer;
    }
    AE_ERROR("RenderSystem: GetFrameCommandBuffer called without an active frame");
    if (m_impl->invalidAccessCommandBuffer == nullptr) {
        m_impl->invalidAccessCommandBuffer = m_impl->renderDevice.CreateCommandBuffer();
    }
    AE_ASSERT(m_impl->invalidAccessCommandBuffer != nullptr);
    if (m_impl->invalidAccessCommandBuffer == nullptr) {
        AE_FATAL("RenderSystem: unable to create a safe invalid-access command buffer");
        std::terminate();
    }
    return *m_impl->invalidAccessCommandBuffer;
}

void RenderSystem::EndFrame() {
    AE_ASSERT(m_impl->frameActive);
    if (!m_impl->frameActive || m_impl->currentFrameCommandBuffer == nullptr) {
        AE_ERROR("RenderSystem: EndFrame called without an active frame");
        return;
    }
    m_impl->renderDevice.Submit(std::move(m_impl->currentFrameCommandBuffer));
    ++m_impl->frameIndex;
    m_impl->frameActive = false;
}

std::uint64_t RenderSystem::GetFrameIndex() const noexcept {
    return m_impl->frameIndex;
}

} // namespace AE::Render
