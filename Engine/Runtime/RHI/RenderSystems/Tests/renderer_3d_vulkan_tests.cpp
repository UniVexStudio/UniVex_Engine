// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "all_objects_3d.h"
#include "asset_bundle.h"
#include "asset_database.h"
#include "asset_manager.h"
#include "built_in_shaders.h"
#include "camera_component.h"
#include "camera_system.h"
#include "directional_light_3d.h"
#include "entity_manager.h"
#include "event_system.h"
#include "file_system.h"
#include "i_command_buffer.h"
#include "light_component.h"
#include "light_system.h"
#include "log_sink.h"
#include "logger.h"
#include "material_asset.h"
#include "memory_manager.h"
#include "mesh_asset.h"
#include "mesh_renderer.h"
#include "primitive_mesh_component.h"
#include "render_resource_descs.h"
#include "render_system.h"
#include "renderer_3d.h"
#include "scene_graph.h"
#include "shader_asset.h"
#include "shader_manager.h"
#include "shader_program.h"
#include "shader_program_desc.h"
#include "texture_asset.h"
#include "thread_pool.h"
#include "transform_component.h"
#include "vector3.h"
#include "vector4.h"
#include "vulkan_render_device.h"
#include "window_manager.h"

namespace AE::Render::Tests {
namespace {

constexpr int kMaxPollIterations = 200000;

[[nodiscard]] Window::WindowDesc MakeTestWindowDesc() {
    Window::WindowDesc desc;
    desc.title = "ae_renderer_3d_vulkan_tests";
    desc.width = 64;
    desc.height = 64;
    return desc;
}

[[nodiscard]] std::vector<VertexAttribute> MeshVertexLayout() {
    return {
        VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U},
        VertexAttribute{"NORMAL", VertexAttributeFormat::Float3, 12U},
        VertexAttribute{"TEXCOORD", VertexAttributeFormat::Float2, 24U},
        VertexAttribute{"TANGENT", VertexAttributeFormat::Float4, 32U},
    };
}

class Renderer3DVulkanTest : public ::testing::Test {
protected:
    void SetUp() override {
        windowManager = std::make_unique<Window::WindowManager>(eventSystem, MakeTestWindowDesc());
        const bool windowHasVulkanWsi =
            windowManager->IsValid() && !windowManager->GetRequiredVulkanInstanceExtensions().empty();
        if (windowHasVulkanWsi) {
            device = VulkanRenderDevice::Create(*windowManager);
        }
        if (device == nullptr) {
            windowManager.reset();
            device = VulkanRenderDevice::CreateHeadless();
        }
        if (device == nullptr) {
            GTEST_SKIP() << "No Vulkan device path on this host - skipping";
        }
        cacheDir = std::filesystem::temp_directory_path() / "ae_renderer_3d_vulkan_shader_cache";
        std::error_code ec;
        std::filesystem::remove_all(cacheDir, ec);
    }

    void TearDown() override {
        device.reset();
        windowManager.reset();
        if (!cacheDir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(cacheDir, ec);
        }
    }

    [[nodiscard]] bool WaitUntilReady(Shader::ShaderManager& shaderManager,
                                      const Shader::ShaderProgram& program) {
        for (int iteration = 0; iteration < kMaxPollIterations; ++iteration) {
            shaderManager.Update(0.0);
            if (program.IsReady()) {
                return true;
            }
            std::this_thread::yield();
        }
        return false;
    }

    [[nodiscard]] bool DrainShaderManager(Shader::ShaderManager& shaderManager) {
        for (int iteration = 0; iteration < kMaxPollIterations; ++iteration) {
            shaderManager.Update(0.0);
            if (shaderManager.GetPendingJobCount() == 0U) {
                return true;
            }
            std::this_thread::yield();
        }
        return false;
    }

    Events::EventSystem eventSystem;
    std::unique_ptr<Window::WindowManager> windowManager;
    std::unique_ptr<VulkanRenderDevice> device;
    std::filesystem::path cacheDir;
};

TEST_F(Renderer3DVulkanTest, ShaderManager_CompilesBuiltInAndCustomGlslToValidVulkanPipelines) {
    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Threading::ThreadPool threadPool{2};

    const auto runCompileSuite = [&](const bool compileSynchronously) {
        Shader::ShaderManagerConfig config;
        config.compileSynchronously = compileSynchronously;
        config.hotReloadEnabled = false;
        config.cachePath = cacheDir / (compileSynchronously ? "sync" : "async");
        Shader::ShaderManager shaderManager{threadPool, eventSystem, *device, fileSystem, config};

        struct BuiltInCase final {
            std::string name;
            std::string_view virtualPath;
            std::string_view fallbackSource;
            std::vector<VertexAttribute> vertexLayout;
            std::uint32_t vertexStride = 0U;
            std::vector<std::pair<std::string, std::string>> extraDefines;
        };

        std::vector<BuiltInCase> cases;
        cases.push_back({"Basic3D",
                         Shader::BuiltIn::kBasic3DVirtualPath,
                         Shader::BuiltIn::kBasic3DSource,
                         {VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U}},
                         12U,
                         {}});
        cases.push_back({"Basic3DTextured",
                         Shader::BuiltIn::kBasic3DTexturedVirtualPath,
                         Shader::BuiltIn::kBasic3DTexturedSource,
                         {VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U},
                          VertexAttribute{"TEXCOORD", VertexAttributeFormat::Float2, 12U}},
                         20U,
                         {}});
        cases.push_back({"ShadowDepth",
                         Shader::BuiltIn::kShadowDepthVirtualPath,
                         Shader::BuiltIn::kShadowDepthSource,
                         {VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U}},
                         12U,
                         {}});
        cases.push_back({"ShadowDepthAlphaCutout",
                         Shader::BuiltIn::kShadowDepthVirtualPath,
                         Shader::BuiltIn::kShadowDepthSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {{"AE_ALPHA_CUTOUT", "1"}}});
        cases.push_back({"LitShadowed3D",
                         Shader::BuiltIn::kLitShadowed3DVirtualPath,
                         Shader::BuiltIn::kLitShadowed3DSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {}});
        cases.push_back({"LitShadowed3DInstanced",
                         Shader::BuiltIn::kLitShadowed3DVirtualPath,
                         Shader::BuiltIn::kLitShadowed3DSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {{"AE_INSTANCED", "1"}}});
        cases.push_back({"LitShadowed3DWboit",
                         Shader::BuiltIn::kLitShadowed3DVirtualPath,
                         Shader::BuiltIn::kLitShadowed3DSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {{"AE_WBOIT", "1"}}});
        cases.push_back({"FullscreenQuad",
                         Shader::BuiltIn::kFullscreenQuadVirtualPath,
                         Shader::BuiltIn::kFullscreenQuadSource,
                         {},
                         0U,
                         {}});
        cases.push_back({"FullscreenQuadLean",
                         Shader::BuiltIn::kFullscreenQuadVirtualPath,
                         Shader::BuiltIn::kFullscreenQuadSource,
                         {},
                         0U,
                         {{"AE_TM_LEAN", "1"}}});
        cases.push_back({"ProceduralSky",
                         Shader::BuiltIn::kProceduralSkyVirtualPath,
                         Shader::BuiltIn::kProceduralSkySource,
                         {},
                         0U,
                         {}});
        cases.push_back({"Water",
                         Shader::BuiltIn::kWaterVirtualPath,
                         Shader::BuiltIn::kWaterSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {}});
        cases.push_back({"VfxSprite",
                         Shader::BuiltIn::kVfxSpriteVirtualPath,
                         Shader::BuiltIn::kVfxSpriteSource,
                         {},
                         0U,
                         {}});
        cases.push_back({"StudioFloorPbr",
                         Shader::BuiltIn::kStudioFloorPbrVirtualPath,
                         Shader::BuiltIn::kStudioFloorPbrSource,
                         MeshVertexLayout(),
                         static_cast<std::uint32_t>(sizeof(Asset::MeshVertex)),
                         {}});
        cases.push_back({"UIOverlay",
                         Shader::BuiltIn::kUIOverlayVirtualPath,
                         Shader::BuiltIn::kUIOverlaySource,
                         {VertexAttribute{"POSITION", VertexAttributeFormat::Float2, 0U},
                          VertexAttribute{"TEXCOORD", VertexAttributeFormat::Float2, 8U},
                          VertexAttribute{"COLOR", VertexAttributeFormat::Float4, 16U}},
                         32U,
                         {}});

        std::vector<std::pair<std::string, std::shared_ptr<Shader::ShaderProgram>>> programs;
        programs.reserve(cases.size() + 1U);
        for (const BuiltInCase& entry : cases) {
            Shader::ShaderProgramDesc desc;
            desc.virtualFilePath = std::string(entry.virtualPath);
            desc.embeddedFallbackSourceCode = std::string(entry.fallbackSource);
            desc.vertexLayout = entry.vertexLayout;
            desc.vertexStride = entry.vertexStride;
            desc.extraDefines = entry.extraDefines;
            desc.hotReloadEnabled = false;
            desc.debugName = entry.name;
            auto program = shaderManager.CreateProgram(desc);
            ASSERT_NE(program, nullptr) << entry.name;
            if (compileSynchronously) {
                EXPECT_TRUE(program->IsReady()) << entry.name;
                EXPECT_TRUE(program->IsValid())
                    << entry.name << ": " << program->GetDiagnostics().rawInfoLog;
            }
            programs.emplace_back(entry.name, std::move(program));
        }

        // Custom #version 330 core default-block GLSL shader (exercises Tier B C++ transpiler + glslang).
        Shader::ShaderProgramDesc customDesc;
        customDesc.embeddedFallbackSourceCode = R"GLSL(#version 330 core
#ifdef VERTEX_SHADER
layout(location = 0) in vec3 aPosition;
uniform mat4 uModel;
uniform mat4 uViewProjection;
void main() {
    gl_Position = uViewProjection * uModel * vec4(aPosition, 1.0);
}
#endif
#ifdef FRAGMENT_SHADER
out vec4 FragColor;
uniform vec4 uCustomTint;
void main() {
    FragColor = uCustomTint;
}
#endif
)GLSL";
        customDesc.vertexLayout = {VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U}};
        customDesc.vertexStride = 12U;
        customDesc.hotReloadEnabled = false;
        customDesc.debugName = "CustomDefaultBlock330";
        auto customProgram = shaderManager.CreateProgram(customDesc);
        ASSERT_NE(customProgram, nullptr);
        programs.emplace_back("CustomDefaultBlock330", std::move(customProgram));

        ASSERT_TRUE(DrainShaderManager(shaderManager));
        for (const auto& [name, program] : programs) {
            ASSERT_TRUE(WaitUntilReady(shaderManager, *program)) << name;
            EXPECT_TRUE(program->IsValid())
                << name << " failed on Vulkan (" << (compileSynchronously ? "sync" : "async")
                << "): " << program->GetDiagnostics().rawInfoLog;
        }
    };

    runCompileSuite(true);
    runCompileSuite(false);
}

TEST_F(Renderer3DVulkanTest, VulkanRenderDevice_SamplerArrayAndSetUniformIntIndirection_SamplesTargetedUnit) {
    if (device->GetCapabilities().memoryBarriers != RenderFeatureSupport::Native) {
        GTEST_SKIP() << "Offscreen render target readback test requires dynamic rendering";
    }

    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Threading::ThreadPool threadPool{2};
    Shader::ShaderManagerConfig config;
    config.compileSynchronously = true;
    config.hotReloadEnabled = false;
    config.cachePath = cacheDir / "sampler_array";
    Shader::ShaderManager shaderManager{threadPool, eventSystem, *device, fileSystem, config};

    Shader::ShaderProgramDesc programDesc;
    programDesc.embeddedFallbackSourceCode = R"GLSL(#version 450 core
#ifdef VERTEX_SHADER
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexCoord;
out vec2 vUv;
void main() {
    vUv = aTexCoord;
    gl_Position = vec4(aPosition, 1.0);
}
#endif
#ifdef FRAGMENT_SHADER
in vec2 vUv;
out vec4 FragColor;
uniform sampler2D uTextures[3];
uniform int uSelect;
void main() {
    if (uSelect == 1) {
        FragColor = texture(uTextures[1], vUv);
    } else if (uSelect == 2) {
        FragColor = texture(uTextures[2], vUv);
    } else {
        FragColor = texture(uTextures[0], vUv);
    }
}
#endif
)GLSL";
    programDesc.vertexLayout = {
        VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U},
        VertexAttribute{"TEXCOORD", VertexAttributeFormat::Float2, 12U},
    };
    programDesc.vertexStride = 20U;
    programDesc.depthTestEnabled = false;
    programDesc.depthWriteEnabled = false;
    programDesc.hotReloadEnabled = false;
    programDesc.debugName = "SamplerArrayIndirection";

    const auto program = shaderManager.CreateProgram(programDesc);
    ASSERT_NE(program, nullptr);
    ASSERT_TRUE(program->IsReady());
    ASSERT_TRUE(program->IsValid()) << program->GetDiagnostics().rawInfoLog;

    const auto makeSolidTexture = [this](const std::uint8_t r, const std::uint8_t g,
                                         const std::uint8_t b) {
        std::array<std::uint8_t, 2U * 2U * 4U> texels{};
        for (std::size_t i = 0U; i < 4U; ++i) {
            texels[i * 4U + 0U] = r;
            texels[i * 4U + 1U] = g;
            texels[i * 4U + 2U] = b;
            texels[i * 4U + 3U] = 255U;
        }
        TextureDesc desc{};
        desc.width = 2U;
        desc.height = 2U;
        desc.format = TextureFormat::RGBA8Unorm;
        return device->CreateTexture(
            desc, std::as_bytes(std::span<const std::uint8_t>{texels}));
    };

    const TextureHandle redTex = makeSolidTexture(255U, 0U, 0U);
    const TextureHandle blueTex = makeSolidTexture(0U, 0U, 255U);
    const TextureHandle greenTex = makeSolidTexture(0U, 255U, 0U);
    ASSERT_NE(redTex, kInvalidTextureHandle);
    ASSERT_NE(blueTex, kInvalidTextureHandle);
    ASSERT_NE(greenTex, kInvalidTextureHandle);

    TextureDesc targetDesc{};
    targetDesc.width = 16U;
    targetDesc.height = 16U;
    targetDesc.format = TextureFormat::RGBA8Unorm;
    const TextureHandle colorTarget = device->CreateTexture(targetDesc);
    ASSERT_NE(colorTarget, kInvalidTextureHandle);

    const float quadVertices[30] = {
        -1.0F, -1.0F, 0.0F,  0.0F, 0.0F,
         1.0F, -1.0F, 0.0F,  1.0F, 0.0F,
        -1.0F,  1.0F, 0.0F,  0.0F, 1.0F,
         1.0F, -1.0F, 0.0F,  1.0F, 0.0F,
         1.0F,  1.0F, 0.0F,  1.0F, 1.0F,
        -1.0F,  1.0F, 0.0F,  0.0F, 1.0F,
    };
    BufferDesc vbDesc{};
    vbDesc.sizeBytes = sizeof(quadVertices);
    vbDesc.usage = BufferUsage::Vertex;
    const BufferHandle quadBuffer = device->CreateBuffer(
        vbDesc, std::as_bytes(std::span<const float>{quadVertices}));
    ASSERT_NE(quadBuffer, kInvalidBufferHandle);

    program->SetInt("uSelect", 1);
    program->SetInt("uTextures[0]", 0);
    program->SetInt("uTextures[1]", 7);
    program->SetInt("uTextures[2]", 1);

    {
        auto cmd = device->CreateCommandBuffer();
        RenderPassDesc passDesc{};
        passDesc.colorAttachment = colorTarget;
        passDesc.colorLoadOp = LoadOp::Clear;
        passDesc.clearColor = {0.0F, 0.0F, 0.0F, 1.0F};
        cmd->BeginRenderPass(passDesc);
        program->ApplyTo(*cmd);
        cmd->BindTexture(redTex, 0U);
        cmd->BindTexture(blueTex, 1U);
        cmd->BindTexture(greenTex, 7U);
        cmd->BindVertexBuffer(quadBuffer);
        cmd->Draw(6U);
        cmd->EndRenderPass();
        device->Submit(std::move(cmd));
    }
    device->Present();

    std::vector<std::byte> pixels(16U * 16U * 4U);
    ASSERT_TRUE(device->ReadbackTextureRGBA8(colorTarget, 0U, 0U, pixels));
    const std::size_t centerOffset = (8U * 16U + 8U) * 4U;
    const auto r = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 0U]));
    const auto g = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 1U]));
    const auto b = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 2U]));
    const auto a = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 3U]));
    EXPECT_LT(r, 15) << "got (" << r << "," << g << "," << b << "," << a << ")";
    EXPECT_GT(g, 240) << "uTextures[1] mapped to unit 7 must sample green";
    EXPECT_LT(b, 15);
    EXPECT_GT(a, 240);

    device->DestroyBuffer(quadBuffer);
    device->DestroyTexture(colorTarget);
    device->DestroyTexture(greenTex);
    device->DestroyTexture(blueTex);
    device->DestroyTexture(redTex);
}

TEST_F(Renderer3DVulkanTest, VulkanRenderDevice_NestedStructArrayUniform_WritesExactStd140Member) {
    if (device->GetCapabilities().memoryBarriers != RenderFeatureSupport::Native) {
        GTEST_SKIP() << "Offscreen render target readback test requires dynamic rendering";
    }

    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Threading::ThreadPool threadPool{2};
    Shader::ShaderManagerConfig config;
    config.compileSynchronously = true;
    config.hotReloadEnabled = false;
    config.cachePath = cacheDir / "struct_array";
    Shader::ShaderManager shaderManager{threadPool, eventSystem, *device, fileSystem, config};

    Shader::ShaderProgramDesc programDesc;
    programDesc.embeddedFallbackSourceCode = R"GLSL(#version 330 core
#ifdef VERTEX_SHADER
layout(location = 0) in vec3 aPosition;
void main() {
    gl_Position = vec4(aPosition, 1.0);
}
#endif
#ifdef FRAGMENT_SHADER
struct Entry {
    vec4 color;
    float gain;
};
uniform Entry uEntries[4];
uniform float uWeights[4];
out vec4 FragColor;
void main() {
    FragColor = vec4(uEntries[2].color.rgb * uEntries[2].gain * uWeights[3], 1.0);
}
#endif
)GLSL";
    programDesc.vertexLayout = {VertexAttribute{"POSITION", VertexAttributeFormat::Float3, 0U}};
    programDesc.vertexStride = 12U;
    programDesc.depthTestEnabled = false;
    programDesc.depthWriteEnabled = false;
    programDesc.hotReloadEnabled = false;
    programDesc.debugName = "NestedStructArrayStd140";

    const auto program = shaderManager.CreateProgram(programDesc);
    ASSERT_NE(program, nullptr);
    ASSERT_TRUE(program->IsReady());
    ASSERT_TRUE(program->IsValid()) << program->GetDiagnostics().rawInfoLog;

    TextureDesc targetDesc{};
    targetDesc.width = 16U;
    targetDesc.height = 16U;
    targetDesc.format = TextureFormat::RGBA8Unorm;
    const TextureHandle colorTarget = device->CreateTexture(targetDesc);
    ASSERT_NE(colorTarget, kInvalidTextureHandle);

    const float quadVertices[18] = {
        -1.0F, -1.0F, 0.0F,
         1.0F, -1.0F, 0.0F,
        -1.0F,  1.0F, 0.0F,
         1.0F, -1.0F, 0.0F,
         1.0F,  1.0F, 0.0F,
        -1.0F,  1.0F, 0.0F,
    };
    BufferDesc vbDesc{};
    vbDesc.sizeBytes = sizeof(quadVertices);
    vbDesc.usage = BufferUsage::Vertex;
    const BufferHandle quadBuffer = device->CreateBuffer(
        vbDesc, std::as_bytes(std::span<const float>{quadVertices}));
    ASSERT_NE(quadBuffer, kInvalidBufferHandle);

    program->SetVector4("uEntries[2].color", Math::Vector4{0.5F, 1.0F, 0.25F, 1.0F});
    program->SetFloat("uEntries[2].gain", 2.0F);
    program->SetFloat("uWeights[3]", 0.5F);

    {
        auto cmd = device->CreateCommandBuffer();
        RenderPassDesc passDesc{};
        passDesc.colorAttachment = colorTarget;
        passDesc.colorLoadOp = LoadOp::Clear;
        passDesc.clearColor = {0.0F, 0.0F, 0.0F, 1.0F};
        cmd->BeginRenderPass(passDesc);
        program->ApplyTo(*cmd);
        cmd->BindVertexBuffer(quadBuffer);
        cmd->Draw(6U);
        cmd->EndRenderPass();
        device->Submit(std::move(cmd));
    }
    device->Present();

    std::vector<std::byte> pixels(16U * 16U * 4U);
    ASSERT_TRUE(device->ReadbackTextureRGBA8(colorTarget, 0U, 0U, pixels));
    const std::size_t centerOffset = (8U * 16U + 8U) * 4U;
    const auto r = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 0U]));
    const auto g = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 1U]));
    const auto b = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 2U]));
    const auto a = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerOffset + 3U]));
    EXPECT_NEAR(r, 128, 12);
    EXPECT_NEAR(g, 255, 8);
    EXPECT_NEAR(b, 64, 12);
    EXPECT_NEAR(a, 255, 4);

    device->DestroyBuffer(quadBuffer);
    device->DestroyTexture(colorTarget);
}

TEST_F(Renderer3DVulkanTest, Renderer3D_RenderFrameToTargetOnVulkan_DrawsLitSceneAndEmitsNonBlackPixels) {
    if (device->GetCapabilities().memoryBarriers != RenderFeatureSupport::Native) {
        GTEST_SKIP() << "Renderer3D offscreen target test requires dynamic rendering";
    }

    struct ScopedLoggerGuard final {
        Debug::Logger logger;
        bool owned = false;
        ScopedLoggerGuard() {
            if (Debug::Logger::GetActiveInstance() == nullptr) {
                logger.Init(Debug::LogLevel::Warning);
                logger.AddSink(std::make_unique<Debug::ConsoleSink>());
                owned = true;
            }
        }
        ~ScopedLoggerGuard() {
            if (owned) {
                logger.Shutdown();
            }
        }
    } loggerGuard;

    constexpr std::uint32_t kWidth = 64U;
    constexpr std::uint32_t kHeight = 64U;

    Memory::MemoryManager memoryManager;
    Threading::ThreadPool threadPool{2};
    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Asset::AssetDatabase assetDatabase;
    Asset::AssetManager assetManager{threadPool, eventSystem};

    assetManager.RegisterLoader<Asset::ShaderAsset>(
        [](const std::filesystem::path&, Asset::ShaderAsset&) { return true; });
    assetManager.RegisterLoader<Asset::TextureAsset>(
        [](const std::filesystem::path&, Asset::TextureAsset&) { return true; });
    assetManager.RegisterLoader<Asset::MaterialAsset>(
        [](const std::filesystem::path&, Asset::MaterialAsset&) { return true; });
    assetManager.RegisterLoader<Asset::MeshAsset>(
        [](const std::filesystem::path&, Asset::MeshAsset&) { return true; });

    Shader::ShaderManagerConfig shaderConfig;
    shaderConfig.compileSynchronously = true;
    shaderConfig.hotReloadEnabled = false;
    shaderConfig.cachePath = cacheDir / "renderer3d";
    Shader::ShaderManager shaderManager{threadPool, eventSystem, *device, fileSystem, shaderConfig};

    RenderSystem renderSystem{*device};
    CameraSystem cameraSystem;
    MeshRenderer meshRenderer;
    LightSystem lightSystem;
    Scene::EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    Scene::SceneGraph sceneGraph;

    Renderer3D renderer{
        *device, renderSystem, meshRenderer, cameraSystem, lightSystem,
        shaderManager, assetManager, assetDatabase, eventSystem,
        kWidth, kHeight, Math::Vector3{0.25F, 0.25F, 0.30F},
        256U, 20.0F, 0.1F, 100.0F, 1.0F, 0.5F, 0.1F, 1U};
    renderer.SetSceneClearColor({0.0F, 0.0F, 0.0F, 1.0F});

    const Scene::Entity camera = entityManager.CreateEntity();
    Scene::TransformComponent cameraTransform{};
    cameraTransform.localPosition = Math::Vector3{0.0F, 0.0F, 3.0F};
    sceneGraph.AttachTransform(entityManager, camera, cameraTransform);
    Scene::CameraComponent cameraComponent{};
    cameraComponent.current = true;
    entityManager.AddComponent<Scene::CameraComponent>(camera, cameraComponent);

    const Scene::Entity sun = entityManager.CreateEntity();
    Scene::TransformComponent sunTransform{};
    sceneGraph.AttachTransform(entityManager, sun, sunTransform);
    Scene::DirectionalLight3DObjectDefinition lightDef{};
    lightDef.emitter.color = Math::Color{1.0F, 0.95F, 0.9F};
    lightDef.emitter.energy = 4.0F;
    lightDef.emitter.shadowEnabled = true;
    Scene::ApplyDirectionalLight3DObjectDefinition(entityManager, sun, lightDef);

    const Scene::Entity box = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, box, Scene::TransformComponent{});
    Scene::PrimitiveMeshComponent primitive{Scene::PrimitiveMeshKind::Cube, Math::Vector3{0.9F, 0.25F, 0.2F}};
    entityManager.AddComponent<Scene::PrimitiveMeshComponent>(box, primitive);

    // Place a smaller green cube in the upper world (+Y) half so the test verifies upright
    // Vulkan orientation alongside unculled front-face lighting.
    const Scene::Entity upperBox = entityManager.CreateEntity();
    Scene::TransformComponent upperTransform{};
    upperTransform.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    upperTransform.localScale = Math::Vector3{0.5F, 0.5F, 0.5F};
    sceneGraph.AttachTransform(entityManager, upperBox, upperTransform);
    Scene::PrimitiveMeshComponent upperPrimitive{Scene::PrimitiveMeshKind::Cube, Math::Vector3{0.2F, 0.9F, 0.25F}};
    entityManager.AddComponent<Scene::PrimitiveMeshComponent>(upperBox, upperPrimitive);

    sceneGraph.Update(entityManager);

    TextureDesc colorDesc{};
    colorDesc.width = kWidth;
    colorDesc.height = kHeight;
    colorDesc.format = TextureFormat::RGBA8Unorm;
    const TextureHandle colorTarget = device->CreateTexture(colorDesc);
    ASSERT_NE(colorTarget, kInvalidTextureHandle);

    TextureDesc depthDesc{};
    depthDesc.width = kWidth;
    depthDesc.height = kHeight;
    depthDesc.format = TextureFormat::Depth32Float;
    const TextureHandle depthTarget = device->CreateTexture(depthDesc);
    ASSERT_NE(depthTarget, kInvalidTextureHandle);

    ASSERT_TRUE(DrainShaderManager(shaderManager));

    renderer.RenderFrameToTarget(entityManager, camera, colorTarget, depthTarget, kWidth, kHeight);
    ASSERT_TRUE(DrainShaderManager(shaderManager));
    // Render a second frame in case lazy programs finished on the first frame.
    renderer.RenderFrameToTarget(entityManager, camera, colorTarget, depthTarget, kWidth, kHeight);
    device->Present();

    const Renderer3DFrameDiagnostics diagnostics = renderer.GetLastFrameDiagnostics();
    EXPECT_TRUE(diagnostics.mainPassRecorded);
    EXPECT_TRUE(diagnostics.primitiveProgramReady);
    EXPECT_GT(diagnostics.primitiveDrawCallsRecorded, 0U);

    std::vector<std::byte> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4U);
    ASSERT_TRUE(device->ReadbackTextureRGBA8(colorTarget, 0U, 0U, pixels));

    std::size_t nonBlackPixels = 0U;
    for (std::size_t idx = 0U; idx < static_cast<std::size_t>(kWidth) * kHeight; ++idx) {
        const std::uint8_t r = std::to_integer<std::uint8_t>(pixels[idx * 4U + 0U]);
        const std::uint8_t g = std::to_integer<std::uint8_t>(pixels[idx * 4U + 1U]);
        const std::uint8_t b = std::to_integer<std::uint8_t>(pixels[idx * 4U + 2U]);
        if (r > 5U || g > 5U || b > 5U) {
            ++nonBlackPixels;
        }
    }
    const std::size_t centerIdx = (static_cast<std::size_t>(kHeight / 2U) * kWidth + (kWidth / 2U)) * 4U;
    const auto centerR = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerIdx + 0U]));
    const auto centerG = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerIdx + 1U]));
    const auto centerB = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerIdx + 2U]));
    const auto centerA = static_cast<int>(std::to_integer<std::uint8_t>(pixels[centerIdx + 3U]));
    const std::size_t upperRow = static_cast<std::size_t>(kHeight * 21U) / 100U;
    const std::size_t lowerRow = static_cast<std::size_t>(kHeight * 79U) / 100U;
    const std::size_t upperIdx = (upperRow * kWidth + (kWidth / 2U)) * 4U;
    const std::size_t lowerIdx = (lowerRow * kWidth + (kWidth / 2U)) * 4U;
    const auto upperR = static_cast<int>(std::to_integer<std::uint8_t>(pixels[upperIdx + 0U]));
    const auto upperG = static_cast<int>(std::to_integer<std::uint8_t>(pixels[upperIdx + 1U]));
    const auto upperB = static_cast<int>(std::to_integer<std::uint8_t>(pixels[upperIdx + 2U]));
    const auto lowerG = static_cast<int>(std::to_integer<std::uint8_t>(pixels[lowerIdx + 1U]));
    std::ostringstream diagStream;
    diagStream << "target=" << diagnostics.renderTargetWidth << "x" << diagnostics.renderTargetHeight
               << " tmReady=" << diagnostics.toneMappingProgramReady
               << " tmPass=" << diagnostics.toneMappingPassRecorded
               << " ssaoPass=" << diagnostics.ssaoPassRecorded
               << " bloomPass=" << diagnostics.bloomPassRecorded
               << " primCand=" << diagnostics.primitiveCandidates
               << " primItems=" << diagnostics.primitiveItemsExtracted
               << " primDraws=" << diagnostics.primitiveDrawCallsRecorded
               << " primTris=" << diagnostics.primitiveTrianglesRecorded
               << " center=(" << centerR << "," << centerG << "," << centerB << "," << centerA
               << ") upper=(" << upperR << "," << upperG << "," << upperB
               << ") lowerG=" << lowerG;
    EXPECT_GT(nonBlackPixels, 0U)
        << "Renderer3D on Vulkan must produce visible lit pixels in colorTarget: "
        << diagStream.str();
    EXPECT_GT(centerR, centerG) << "Center pixel should be red-tinted cube surface: " << diagStream.str();
    EXPECT_GT(centerR, centerB) << "Center pixel should be red-tinted cube surface: " << diagStream.str();
    EXPECT_GT(centerR, 180) << "Center pixel must be bright front-lit (not culled back-face ambient): " << diagStream.str();
    EXPECT_EQ(centerA, 255) << diagStream.str();
    EXPECT_GT(upperG, upperR) << "Upper green cube (+Y world) must project into the top half of Vulkan target: " << diagStream.str();
    EXPECT_GT(upperG, 180) << "Upper green cube must be bright front-lit in the top half: " << diagStream.str();
    EXPECT_LT(lowerG, 20) << "Lower empty half must stay unlit black when orientation is upright: " << diagStream.str();

    device->DestroyTexture(depthTarget);
    device->DestroyTexture(colorTarget);
}

TEST_F(Renderer3DVulkanTest, Renderer3D_Phase4CPart2FeaturesOnVulkan_RenderAndComputeCleanly) {
    if (device->GetCapabilities().memoryBarriers != RenderFeatureSupport::Native) {
        GTEST_SKIP() << "Renderer3D Phase 4C Vulkan compute test requires dynamic rendering";
    }

    constexpr std::uint32_t kWidth = 64U;
    constexpr std::uint32_t kHeight = 64U;
    const std::filesystem::path cacheDir =
        std::filesystem::temp_directory_path() / "ae_vulkan_phase4c_part2_cache";
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);

    Memory::MemoryManager memoryManager;
    Threading::ThreadPool threadPool{2};
    Asset::AssetBundle assetBundle;
    Asset::FileSystem fileSystem{assetBundle};
    Asset::AssetDatabase assetDatabase;
    Asset::AssetManager assetManager{threadPool, eventSystem};
    assetManager.RegisterLoader<Asset::ShaderAsset>(
        [](const std::filesystem::path&, Asset::ShaderAsset& shader) {
            shader.sourceCode = "void main() {}";
            return true;
        });
    assetManager.RegisterLoader<Asset::TextureAsset>(
        [](const std::filesystem::path&, Asset::TextureAsset& texture) {
            texture.width = 2;
            texture.height = 2;
            texture.format = Asset::TextureAssetFormat::RGBA8Unorm;
            texture.pixels.assign(16U, std::byte{255});
            return true;
        });
    assetManager.RegisterLoader<Asset::MaterialAsset>(
        [](const std::filesystem::path&, Asset::MaterialAsset& material) {
            material.albedoColor = Math::Color{0.8F, 0.4F, 0.2F};
            material.roughness = 0.25F;
            material.clearcoatAmount = 0.8F;
            return true;
        });
    assetManager.RegisterLoader<Asset::MeshAsset>(
        [](const std::filesystem::path&, Asset::MeshAsset&) { return true; });

    Shader::ShaderManagerConfig shaderConfig;
    shaderConfig.compileSynchronously = true;
    shaderConfig.hotReloadEnabled = false;
    shaderConfig.cachePath = cacheDir / "shaders";
    Shader::ShaderManager shaderManager{threadPool, eventSystem, *device, fileSystem, shaderConfig};
    RenderSystem renderSystem{*device};
    CameraSystem cameraSystem;
    MeshRenderer meshRenderer;
    LightSystem lightSystem;
    Scene::EntityManager entityManager{memoryManager.GetDefaultAllocator(), eventSystem};
    Scene::SceneGraph sceneGraph;

    Renderer3D renderer{
        *device, renderSystem, meshRenderer, cameraSystem, lightSystem,
        shaderManager, assetManager, assetDatabase, eventSystem,
        kWidth, kHeight, Math::Vector3{0.2F, 0.22F, 0.28F},
        256U, 20.0F, 0.1F, 100.0F, 1.0F, 0.5F, 0.1F, 1U};
    renderer.SetSceneClearColor({0.0F, 0.0F, 0.0F, 1.0F});

    PostProcessSettings post = renderer.GetPostProcessSettings();
    post.ssrEnabled = true;
    post.computeSsrEnabled = true;
    post.gBufferEnabled = true;
    post.froxelFogEnabled = true;
    renderer.SetPostProcessSettings(post);

    const Scene::Entity camera = entityManager.CreateEntity();
    Scene::TransformComponent camTransform{};
    camTransform.localPosition = Math::Vector3{0.0F, 0.0F, 3.0F};
    sceneGraph.AttachTransform(entityManager, camera, camTransform);
    Scene::CameraComponent camComponent{};
    camComponent.physicalExposureEnabled = true;
    camComponent.apertureFStop = 2.0F;
    camComponent.shutterSpeedSeconds = 1.0F / 60.0F;
    camComponent.iso = 200.0F;
    entityManager.AddComponent<Scene::CameraComponent>(camera, camComponent);

    const Scene::Entity sun = entityManager.CreateEntity();
    Scene::TransformComponent sunTransform{};
    sunTransform.localPosition = Math::Vector3{0.0F, 4.0F, 4.0F};
    sceneGraph.AttachTransform(entityManager, sun, sunTransform);
    Scene::DirectionalLight3DObjectDefinition lightDef{};
    lightDef.emitter.color = Math::Color{1.0F, 0.96F, 0.9F};
    lightDef.emitter.energy = 12.0F;
    lightDef.emitter.shadowEnabled = true;
    Scene::ApplyDirectionalLight3DObjectDefinition(entityManager, sun, lightDef);

    const Scene::Entity areaLight = entityManager.CreateEntity();
    Scene::TransformComponent areaTransform{};
    areaTransform.localPosition = Math::Vector3{1.5F, 1.5F, 1.0F};
    sceneGraph.AttachTransform(entityManager, areaLight, areaTransform);
    Scene::LightComponent areaComp{};
    areaComp.type = Scene::LightType::AreaRect;
    areaComp.color = Math::Color{0.9F, 0.85F, 1.0F};
    areaComp.intensity = 10.0F;
    areaComp.range = 20.0F;
    areaComp.areaWidth = 2.5F;
    areaComp.areaHeight = 1.5F;
    entityManager.AddComponent<Scene::LightComponent>(areaLight, areaComp);

    const Scene::Entity probeEntity = entityManager.CreateEntity();
    sceneGraph.AttachTransform(entityManager, probeEntity, Scene::TransformComponent{});
    Scene::ReflectionProbe3DComponent probe{};
    probe.size = Math::Vector3{20.0F, 20.0F, 20.0F};
    probe.resolution = Scene::ReflectionProbeResolution::Medium;
    probe.capturedOnce = true;
    probe.captureGeneration = 1U;
    entityManager.AddComponent<Scene::ReflectionProbe3DComponent>(probeEntity, probe);

    const Scene::Entity envEntity = entityManager.CreateEntity();
    Scene::WorldEnvironment3DComponent env{};
    env.postProcessingEnabled = true;
    env.fogEnabled = true;
    env.fogDensity = 0.025F;
    env.fogEnd = 100.0F;
    entityManager.AddComponent<Scene::WorldEnvironment3DComponent>(envEntity, env);

    const Scene::Entity box = entityManager.CreateEntity();
    Scene::TransformComponent boxTransform{};
    boxTransform.localPosition = Math::Vector3{0.0F, 0.0F, 0.0F};
    sceneGraph.AttachTransform(entityManager, box, boxTransform);
    Scene::PrimitiveMeshComponent primitive{Scene::PrimitiveMeshKind::Cube,
                                            Math::Vector3{0.85F, 0.35F, 0.25F}};
    entityManager.AddComponent<Scene::PrimitiveMeshComponent>(box, primitive);

    sceneGraph.Update(entityManager);

    TextureDesc colorDesc{};
    colorDesc.width = kWidth;
    colorDesc.height = kHeight;
    colorDesc.format = TextureFormat::RGBA8Unorm;
    const TextureHandle colorTarget = device->CreateTexture(colorDesc);
    ASSERT_NE(colorTarget, kInvalidTextureHandle);

    TextureDesc depthDesc{};
    depthDesc.width = kWidth;
    depthDesc.height = kHeight;
    depthDesc.format = TextureFormat::Depth32Float;
    const TextureHandle depthTarget = device->CreateTexture(depthDesc);
    ASSERT_NE(depthTarget, kInvalidTextureHandle);

    ASSERT_TRUE(DrainShaderManager(shaderManager));
    renderer.RenderFrameToTarget(entityManager, camera, colorTarget, depthTarget, kWidth, kHeight);
    ASSERT_TRUE(DrainShaderManager(shaderManager));
    renderer.RenderFrameToTarget(entityManager, camera, colorTarget, depthTarget, kWidth, kHeight);
    device->Present();

    const Renderer3DFrameDiagnostics diagnostics = renderer.GetLastFrameDiagnostics();
    EXPECT_TRUE(diagnostics.mainPassRecorded);
    EXPECT_TRUE(diagnostics.toneMappingPassRecorded);
    EXPECT_TRUE(diagnostics.gBufferPassRecorded);
    EXPECT_TRUE(diagnostics.motionVectorsPassRecorded);
    EXPECT_TRUE(diagnostics.froxelFogPassRecorded);
    EXPECT_TRUE(diagnostics.ssrPassRecorded);
    EXPECT_TRUE(diagnostics.computeSsrUsed);
    EXPECT_TRUE(diagnostics.brdfLutReady);
    EXPECT_TRUE(diagnostics.giShL2Uploaded);
    EXPECT_GT(diagnostics.pmremProbeMipLevels, 1U);
    EXPECT_EQ(diagnostics.areaLightsUploaded, 1U);
    EXPECT_NEAR(diagnostics.physicalExposureScale,
                Scene::ComputePhysicalCameraExposure(camComponent), 1.0e-6F);

    std::vector<std::byte> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4U);
    ASSERT_TRUE(device->ReadbackTextureRGBA8(colorTarget, 0U, 0U, pixels));
    std::size_t nonBlackPixels = 0U;
    for (std::size_t idx = 0U; idx < static_cast<std::size_t>(kWidth) * kHeight; ++idx) {
        if (std::to_integer<std::uint8_t>(pixels[idx * 4U + 0U]) > 2U ||
            std::to_integer<std::uint8_t>(pixels[idx * 4U + 1U]) > 2U ||
            std::to_integer<std::uint8_t>(pixels[idx * 4U + 2U]) > 2U) {
            ++nonBlackPixels;
        }
    }
    EXPECT_GT(nonBlackPixels, 0U);

    device->DestroyTexture(depthTarget);
    device->DestroyTexture(colorTarget);
    std::filesystem::remove_all(cacheDir, ec);
}

} // namespace
} // namespace AE::Render::Tests
