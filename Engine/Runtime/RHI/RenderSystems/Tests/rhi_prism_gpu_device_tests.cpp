// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "rhi_prism_gpu_device.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "asset_bundle.h"
#include "event_system.h"
#include "file_system.h"
#include "null_render_device.h"
#include "prism/DrawList.h"
#include "prism/GpuDevice.h"
#include "shader_manager.h"
#include "thread_pool.h"
#include "vulkan_render_device.h"

namespace AE::Render::Tests {
namespace {

TEST(RhiPrismGpuDeviceTest, NullDevice_SubmitsClearAndDrawsViaDeviceBackend) {
    Events::EventSystem eventSystem;
    NullRenderDevice nullDevice;
    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Threading::ThreadPool threadPool(2U);
    Shader::ShaderManager shaderManager(threadPool, eventSystem, nullDevice, fileSystem,
                                        Shader::ShaderManagerConfig{});

    auto prismDev = std::make_shared<RhiPrismGpuDevice>(nullDevice, shaderManager);
    prism::DeviceBackend backend(prismDev);
    backend.resize(128, 128);

    prism::DrawList list;
    list.width = 128;
    list.height = 128;
    {
        prism::DrawCmd clr;
        clr.op = prism::DrawOp::Clear;
        clr.c = prism::Color{20, 24, 32, 255};
        list.cmds.push_back(clr);

        prism::DrawCmd box;
        box.op = prism::DrawOp::FillRoundRect;
        box.r = prism::Rect{16, 16, 64, 32};
        box.f0 = 4.0F;
        box.c = prism::Color{240, 120, 40, 255};
        list.cmds.push_back(box);
    }

    // Pump shader compilation until ready, then submit once more.
    for (int i = 0; i < 200; ++i) {
        backend.submit(list);
        if (prismDev->AreProgramsReady() && prismDev->GetLastDrawCount() > 0U) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_TRUE(prismDev->AreProgramsReady());
    EXPECT_NE(prismDev->GetColorTarget(), kInvalidTextureHandle);
    EXPECT_GT(prismDev->GetLastDrawCount(), 0U);
    EXPECT_GT(backend.lastFrame().draws, 0U);
    EXPECT_GT(backend.lastFrame().clears, 0U);
}

TEST(RhiPrismGpuDeviceTest, VulkanDevice_RendersPrismBoxAndBlitToNonBlackTarget) {
    auto vulkanDevice = VulkanRenderDevice::CreateHeadless();
    if (vulkanDevice == nullptr) {
        GTEST_SKIP() << "No headless Vulkan device on this host - skipping";
    }

    Events::EventSystem eventSystem;
    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Threading::ThreadPool threadPool(2U);
    Shader::ShaderManager shaderManager(threadPool, eventSystem, *vulkanDevice, fileSystem,
                                        Shader::ShaderManagerConfig{});

    auto prismDev = std::make_shared<RhiPrismGpuDevice>(*vulkanDevice, shaderManager);
    prism::DeviceBackend backend(prismDev);
    backend.resize(64, 64);

    prism::DrawList list;
    list.width = 64;
    list.height = 64;
    {
        prism::DrawCmd clr;
        clr.op = prism::DrawOp::Clear;
        clr.c = prism::Color{0, 0, 0, 255};
        list.cmds.push_back(clr);

        prism::DrawCmd box;
        box.op = prism::DrawOp::FillRect;
        box.r = prism::Rect{8, 8, 48, 48};
        box.c = prism::Color{220, 80, 40, 255};
        list.cmds.push_back(box);
    }

    for (int i = 0; i < 500; ++i) {
        backend.submit(list);
        if (prismDev->AreProgramsReady() && prismDev->GetLastDrawCount() > 0U) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(prismDev->AreProgramsReady());
    ASSERT_GT(prismDev->GetLastDrawCount(), 0U);
    vulkanDevice->Present();

    const prism::PixelView view = backend.readback();
    ASSERT_EQ(view.width, 64);
    ASSERT_EQ(view.height, 64);
    ASSERT_NE(view.data, nullptr);

    const std::uint32_t centerPixel = view.data[32 * view.stride + 32];
    const std::uint8_t r = static_cast<std::uint8_t>((centerPixel >> 16U) & 0xFFU);
    const std::uint8_t g = static_cast<std::uint8_t>((centerPixel >> 8U) & 0xFFU);
    const std::uint8_t b = static_cast<std::uint8_t>(centerPixel & 0xFFU);
    EXPECT_GT(r, 150U);
    EXPECT_GT(g, 40U);
    EXPECT_LT(b, 80U);
}

} // namespace
} // namespace AE::Render::Tests
