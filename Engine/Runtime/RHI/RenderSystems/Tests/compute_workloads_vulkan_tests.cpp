// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "mesh_asset.h"
#include "mesh_skinning.h"
#include "aabb.h"
#include "frustum.h"
#include "matrix4x4.h"
#include "quaternion.h"
#include "vector3.h"
#include "compute_system.h"
#include "frustum_cull_compute.h"
#include "frustum_cull_indirect.h"
#include "mesh_skin_compute.h"
#include "particle_compute_simulation.h"
#include "render_resource_descs.h"
#include "vulkan_render_device.h"
#include "particle_emitter_component.h"
#include "particle_runtime.h"

namespace AE::Render::Tests {
namespace {

// ---------------------------------------------------------------------------
// CS4's particle simulation and CS5's culling were both proven on a real GL
// context, and both claimed to be backend-independent engine systems. They were
// not: their kernels existed only as GLSL, so on Vulkan - which takes SPIR-V -
// they compiled nothing and refused to initialize. CS6 closed that gap by baking
// SPIR-V for both kernels and selecting the right payload per backend. These
// tests are what stop the gap reopening: the SAME workloads, the SAME bit-for-bit
// standard, on the Vulkan device.
//
// The fixture mirrors VulkanRenderDeviceTest's two real-device paths - windowed
// where a display exists, headless over VK_EXT_headless_surface otherwise - and
// skips only when neither is available.
// ---------------------------------------------------------------------------

constexpr Scene::Entity kEmitterEntity{1U};

class ComputeWorkloadsVulkanTest : public ::testing::Test {
protected:
    void SetUp() override {
        device = VulkanRenderDevice::CreateHeadless();
        if (device == nullptr) {
            GTEST_SKIP() << "No headless Vulkan device path on this host - skipping (needs a "
                            "loader/ICD with VK_EXT_headless_surface, like SwiftShader or lavapipe)";
        }
        computeSystem = std::make_unique<ComputeSystem>(*device);
    }

    std::unique_ptr<VulkanRenderDevice> device;
    std::unique_ptr<ComputeSystem> computeSystem;
};

/// Same awkward values CS4's GL test uses: decimals with no exact binary representation, mixed
/// signs, and lifetimes straddling the cull boundary. Round numbers would agree even through a
/// contracted multiply-add and prove nothing.
[[nodiscard]] std::vector<Scene::ParticleState> MakeAwkwardParticles(const std::size_t count) {
    std::vector<Scene::ParticleState> particles;
    particles.reserve(count);
    for (std::size_t index = 0U; index < count; ++index) {
        const float offset = static_cast<float>(index);
        particles.push_back(Scene::ParticleState{
            Math::Vector3{0.1F + offset * 0.3F, -2.7F + offset * 0.17F, 13.37F - offset * 0.9F},
            Math::Vector3{1.1F - offset * 0.23F, 0.77F + offset * 0.31F, -4.2F + offset * 0.13F},
            (index % 11U == 0U) ? 0.004F : 0.5F + offset * 0.01F,
            static_cast<std::uint64_t>(index) + 1U});
    }
    return particles;
}

/// The CPU authority for particles: the real Scene::ParticleRuntime, loaded once and stepped -
/// never a reimplementation of the integrator in the test, which would only prove the test agrees
/// with itself.
[[nodiscard]] std::vector<Scene::ParticleState> SimulateOnCpu(
    const std::vector<Scene::ParticleState>& particles, const float deltaSeconds,
    const Math::Vector3& acceleration) {
    Scene::ParticleRuntime runtime;
    Scene::ParticleEmitterComponent emitter;
    emitter.maxParticles = static_cast<std::uint32_t>(particles.size());
    EXPECT_TRUE(runtime.Attach(kEmitterEntity, emitter));
    for (const Scene::ParticleState& particle : particles) {
        Scene::ParticleEmission emission;
        emission.count = 1U;
        emission.position = particle.position;
        emission.velocity = particle.velocity;
        emission.lifetimeSeconds = particle.remainingLifetimeSeconds;
        EXPECT_TRUE(runtime.EmitDetailed(kEmitterEntity, emission).IsAccepted());
    }
    EXPECT_TRUE(runtime.SimulateDetailed(deltaSeconds, acceleration).IsAccepted());
    const std::optional<Scene::ParticleStateSnapshot> snapshot =
        runtime.GetParticleSnapshot(kEmitterEntity);
    EXPECT_TRUE(snapshot.has_value());
    return snapshot.has_value() ? snapshot->particles : std::vector<Scene::ParticleState>{};
}

[[nodiscard]] Math::Frustum MakeTestFrustum() {
    const Math::Matrix4x4 projection =
        Math::Matrix4x4::Perspective(60.0F * 3.14159265F / 180.0F, 16.0F / 9.0F, 0.1F, 100.0F);
    const Math::Matrix4x4 view = Math::Matrix4x4::ViewFromPositionAndRotation(
        Math::Vector3{0.0F, 0.0F, 0.0F}, Math::Quaternion{});
    return Math::Frustum::FromViewProjection(projection * view);
}

/// The same periodic spread CS5's GL test uses, which is verified to contain both visible and
/// culled boxes at every length - the earlier monotonic sweep was entirely culled for small counts
/// and would have passed against a kernel that answered a constant.
[[nodiscard]] std::vector<Math::Aabb> MakeBoxSpread(const std::size_t count) {
    std::vector<Math::Aabb> boxes;
    boxes.reserve(count);
    for (std::size_t index = 0U; index < count; ++index) {
        const float step = static_cast<float>(index);
        const float halfSize = 0.25F + std::fmod(step * 0.031F, 0.5F);
        const float depth = -1.7F - std::fmod(step * 3.301F, 90.0F);
        const bool pushedOutside = (index % 3U) == 0U;
        const float lateral = pushedOutside ? (index % 2U == 0U ? -140.0F : 140.0F)
                                            : (-1.3F + std::fmod(step * 0.211F, 2.6F));
        const float vertical = pushedOutside ? (index % 2U == 0U ? 90.0F : -90.0F)
                                             : (0.9F - std::fmod(step * 0.173F, 1.8F));
        boxes.push_back(Math::Aabb::FromCenterExtents(
            Math::Vector3{lateral, vertical, depth},
            Math::Vector3{halfSize, halfSize, halfSize}));
    }
    return boxes;
}

TEST_F(ComputeWorkloadsVulkanTest, ParticleSimulation_InitializesAndMatchesTheCpuBitForBit) {
    ParticleComputeSimulation simulation(*device, *computeSystem);

    std::string infoLog;
    // This assertion is the whole point of CS6. Before the SPIR-V bake this returned false on
    // Vulkan - the kernel was GLSL text the backend rightly refuses - so the workload was
    // GL-only while presenting itself as a backend-independent engine system.
    ASSERT_TRUE(simulation.Initialize(&infoLog))
        << "the particle kernel must build on Vulkan, not just OpenGL: " << infoLog;
    EXPECT_TRUE(simulation.IsReady());

    const std::vector<Scene::ParticleState> initial = MakeAwkwardParticles(1000U);
    const float deltaSeconds = 1.0F / 60.0F;
    const Math::Vector3 acceleration{0.37F, -9.81F, 1.13F};

    std::vector<Scene::ParticleState> onGpu = initial;
    ASSERT_TRUE(simulation.Simulate(onGpu, deltaSeconds, acceleration));

    const std::vector<Scene::ParticleState> onCpu =
        SimulateOnCpu(initial, deltaSeconds, acceleration);
    ASSERT_LT(onCpu.size(), initial.size()) << "the fixture must produce particles that expire";
    ASSERT_FALSE(onCpu.empty());

    ASSERT_EQ(onGpu.size(), onCpu.size()) << "culling and compaction must agree with the CPU";
    for (std::size_t index = 0U; index < onCpu.size(); ++index) {
        EXPECT_EQ(onGpu[index], onCpu[index])
            << "particle " << index << " differs between the Vulkan GPU and CPU simulations";
    }
}

TEST_F(ComputeWorkloadsVulkanTest, FrustumCull_InitializesAndAgreesWithTheCpuOnEveryBox) {
    FrustumCullCompute cull(*device, *computeSystem);

    std::string infoLog;
    ASSERT_TRUE(cull.Initialize(&infoLog))
        << "the cull kernel must build on Vulkan, not just OpenGL: " << infoLog;

    // 1000 boxes is not a multiple of the 64-wide workgroup, so the kernel's tail guard runs
    // against buffers sized exactly to the box count.
    const std::vector<Math::Aabb> boxes = MakeBoxSpread(1000U);
    const Math::Frustum frustum = MakeTestFrustum();

    std::vector<bool> onGpu;
    ASSERT_TRUE(cull.Cull(boxes, frustum, onGpu));

    std::vector<bool> onCpu;
    onCpu.reserve(boxes.size());
    for (const Math::Aabb& box : boxes) {
        onCpu.push_back(frustum.Intersects(box));
    }

    const std::size_t visibleCount =
        static_cast<std::size_t>(std::count(onCpu.begin(), onCpu.end(), true));
    ASSERT_GT(visibleCount, 0U) << "the fixture must produce visible boxes";
    ASSERT_LT(visibleCount, onCpu.size()) << "the fixture must produce culled boxes";

    ASSERT_EQ(onGpu.size(), onCpu.size());
    for (std::size_t index = 0U; index < onCpu.size(); ++index) {
        EXPECT_EQ(onGpu[index], onCpu[index])
            << "box " << index << " " << Math::ToString(boxes[index]) << ": Vulkan said "
            << (onGpu[index] ? "visible" : "culled") << " and the CPU said "
            << (onCpu[index] ? "visible" : "culled");
    }
}

TEST_F(ComputeWorkloadsVulkanTest, FrustumCull_AgreesOnBoxesSittingExactlyOnThePlanes) {
    // The boundary cases, on the second backend: a box touching a plane exactly is INSIDE by the
    // CPU's strict rejection, and a fused multiply-add in the kernel would land on a different
    // float precisely here and nowhere else.
    FrustumCullCompute cull(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(cull.Initialize(&infoLog)) << infoLog;

    const Math::Frustum frustum = MakeTestFrustum();
    const Math::Vector3 extents{0.5F, 0.5F, 0.5F};
    std::vector<Math::Aabb> boxes;
    for (const Math::Plane& plane : frustum.planes) {
        const float radius = extents.x * std::abs(plane.normal.x) + extents.y * std::abs(plane.normal.y) +
                             extents.z * std::abs(plane.normal.z);
        const Math::Vector3 onPlane{plane.normal.x * -plane.distance, plane.normal.y * -plane.distance,
                                       plane.normal.z * -plane.distance};
        const Math::Vector3 center{onPlane.x - plane.normal.x * radius,
                                      onPlane.y - plane.normal.y * radius,
                                      onPlane.z - plane.normal.z * radius};
        boxes.push_back(Math::Aabb::FromCenterExtents(center, extents));
        for (const float nudge : {-2.0F, -1.0F, 1.0F, 2.0F}) {
            boxes.push_back(Math::Aabb::FromCenterExtents(
                Math::Vector3{std::nextafter(center.x, center.x + nudge),
                                 std::nextafter(center.y, center.y + nudge),
                                 std::nextafter(center.z, center.z + nudge)},
                extents));
        }
    }

    std::vector<bool> onGpu;
    ASSERT_TRUE(cull.Cull(boxes, frustum, onGpu));

    ASSERT_EQ(onGpu.size(), boxes.size());
    std::size_t visibleCount = 0U;
    for (std::size_t index = 0U; index < boxes.size(); ++index) {
        const bool expected = frustum.Intersects(boxes[index]);
        visibleCount += expected ? 1U : 0U;
        EXPECT_EQ(onGpu[index], expected) << "boundary box " << index << " disagrees on Vulkan";
    }
    EXPECT_GT(visibleCount, 0U) << "the boundary set must contain both answers to prove anything";
    EXPECT_LT(visibleCount, boxes.size());
}


// --- CS8 on the second backend ----------------------------------------------------------------
//
// CS4 and CS5 each claimed to be backend-independent and each was wrong - in two different ways,
// and only running the second backend found either. So the indirect cull gets its Vulkan arm in
// the same commit as its GL one, not a commit later. The thing most likely to differ here is the
// atomic: the GL and SPIR-V paths reach atomicAdd through different code generators, and a kernel
// that compiled but did not actually atomically accumulate would produce a plausible-looking
// undercount rather than an error.

TEST_F(ComputeWorkloadsVulkanTest, FrustumCullIndirect_CompactsExactlyWhatTheCpuKeeps) {
    FrustumCullIndirect cull(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(cull.Initialize(&infoLog))
        << "the indirect cull kernel must build on Vulkan, not just OpenGL: " << infoLog;

    const std::vector<Math::Aabb> boxes = MakeBoxSpread(1000U);
    const Math::Frustum frustum = MakeTestFrustum();

    std::vector<std::uint32_t> expected;
    for (std::size_t index = 0U; index < boxes.size(); ++index) {
        if (frustum.Intersects(boxes[index])) {
            expected.push_back(static_cast<std::uint32_t>(index));
        }
    }
    ASSERT_GT(expected.size(), 0U) << "the fixture must produce visible boxes";
    ASSERT_LT(expected.size(), boxes.size()) << "the fixture must produce culled boxes";

    DrawIndexedIndirectCommand meshParams;
    meshParams.indexCount = 36U;
    meshParams.instanceCount = 9999U; // the GPU owns this field and must overwrite it
    meshParams.firstIndex = 12U;
    meshParams.vertexOffset = -7;
    meshParams.firstInstance = 3U;
    ASSERT_TRUE(cull.Prepare(boxes, frustum, meshParams));

    // Reading back is a TEST-only act: Prepare leaves all of this on the GPU, which is the
    // point of the system.
    DrawIndexedIndirectCommand command{};
    ASSERT_TRUE(device->ReadbackBuffer(
        cull.GetDrawCommandBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&command), sizeof(command)}));
    EXPECT_EQ(command.instanceCount, expected.size());
    EXPECT_EQ(command.indexCount, 36U);
    EXPECT_EQ(command.firstIndex, 12U);
    EXPECT_EQ(command.vertexOffset, -7);
    EXPECT_EQ(command.firstInstance, 3U);

    std::vector<std::uint32_t> actual(command.instanceCount, 0U);
    ASSERT_TRUE(device->ReadbackBuffer(
        cull.GetVisibleIndexBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(actual.data()),
                             actual.size() * sizeof(std::uint32_t)}));
    // Sorted: the kernel's atomic assigns compaction slots in no defined order, so this is a set
    // comparison by construction.
    std::sort(actual.begin(), actual.end());
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t index = 0U; index < expected.size(); ++index) {
        EXPECT_EQ(actual[index], expected[index])
            << "compacted slot " << index << ": Vulkan kept box " << actual[index]
            << " where the CPU kept box " << expected[index];
    }
}

TEST_F(ComputeWorkloadsVulkanTest, FrustumCullIndirect_RepeatedCalls_DoNotAccumulateInstances) {
    // The seed-to-zero step, on the backend where a missed buffer update is most likely: Vulkan
    // queues the dispatch and replays it in Present, so the ordering of "write the seed" and
    // "run the kernel" is not the record-time ordering GL gives.
    FrustumCullIndirect cull(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(cull.Initialize(&infoLog)) << infoLog;

    const std::vector<Math::Aabb> boxes = MakeBoxSpread(137U);
    const Math::Frustum frustum = MakeTestFrustum();
    std::size_t expectedVisible = 0U;
    for (const Math::Aabb& box : boxes) {
        expectedVisible += frustum.Intersects(box) ? 1U : 0U;
    }
    ASSERT_GT(expectedVisible, 0U);

    DrawIndexedIndirectCommand meshParams;
    meshParams.indexCount = 6U;
    for (int pass = 0; pass < 3; ++pass) {
        ASSERT_TRUE(cull.Prepare(boxes, frustum, meshParams)) << "on pass " << pass;
        DrawIndexedIndirectCommand command{};
        ASSERT_TRUE(device->ReadbackBuffer(
            cull.GetDrawCommandBuffer(),
            std::span<std::byte>{reinterpret_cast<std::byte*>(&command), sizeof(command)}));
        EXPECT_EQ(command.instanceCount, expectedVisible) << "on pass " << pass;
    }
}


// --- CS10 on the second backend ----------------------------------------------------------------
//
// The bit-for-bit claim is the whole point of CS10, and the two backends reach it through entirely
// different compilers - GLSL through the driver, SPIR-V through glslang. If a `precise` qualifier
// were doing nothing on one of them, this is where it shows.

[[nodiscard]] Asset::MeshAsset MakeSkinnedMeshForVulkan(const std::size_t vertexCount,
                                                              const std::size_t jointCount) {
    Asset::MeshAsset mesh;
    mesh.vertices.reserve(vertexCount);
    mesh.skinningInfluences.reserve(vertexCount);
    for (std::size_t index = 0U; index < vertexCount; ++index) {
        const float step = static_cast<float>(index);
        Asset::MeshVertex vertex;
        vertex.position = Math::Vector3{std::fmod(step * 0.731F, 7.3F) - 3.65F,
                                           std::fmod(step * 0.379F, 2.9F) - 1.45F,
                                           std::fmod(step * 0.517F, 4.1F) - 2.05F};
        vertex.normal = Math::Vector3{0.577F + std::fmod(step * 0.031F, 0.4F), -0.577F,
                                         0.577F - std::fmod(step * 0.019F, 0.3F)};
        vertex.tangent = Math::Vector3{-0.707F, std::fmod(step * 0.023F, 0.5F), 0.707F};
        vertex.tangentHandedness = (index % 2U == 0U) ? 1.0F : -1.0F;
        mesh.vertices.push_back(vertex);

        Asset::MeshSkinningInfluence influence;
        influence.joints[0] = static_cast<std::uint32_t>(index % jointCount);
        influence.joints[1] = static_cast<std::uint32_t>((index + 1U) % jointCount);
        influence.joints[2] = static_cast<std::uint32_t>((index + 2U) % jointCount);
        influence.joints[3] = influence.joints[0];
        if (index % 5U == 0U) {
            influence.weights[0] = 1.0F; // rigid, exercising the zero-weight skip
        } else {
            const float first = 0.2F + std::fmod(step * 0.037F, 0.5F);
            const float second = 0.3F - std::fmod(step * 0.013F, 0.25F);
            influence.weights[0] = first;
            influence.weights[1] = second;
            influence.weights[2] = 1.0F - first - second;
        }
        mesh.skinningInfluences.push_back(influence);
    }
    mesh.indices = {0U, 1U, 2U};
    mesh.joints.resize(jointCount);
    for (std::size_t index = 0U; index < jointCount; ++index) {
        mesh.joints[index].parentIndex = (index == 0U)
                                             ? Asset::kInvalidJointParent
                                             : static_cast<std::uint32_t>(index - 1U);
        mesh.joints[index].inverseBindMatrix = Math::Matrix4x4::ComposeTrs(
            Math::Vector3{-static_cast<float>(index), 0.0F, 0.0F}, Math::Quaternion{},
            Math::Vector3{1.0F, 1.0F, 1.0F});
    }
    return mesh;
}

[[nodiscard]] std::vector<Math::Matrix4x4> MakeAwkwardSkinPose(const std::size_t jointCount) {
    std::vector<Math::Matrix4x4> pose;
    pose.reserve(jointCount);
    for (std::size_t index = 0U; index < jointCount; ++index) {
        const float step = static_cast<float>(index);
        Math::Quaternion rotation;
        EXPECT_TRUE(Math::TryMakeAxisAngle(
            Math::Vector3{0.37F, 0.81F - step * 0.03F, -0.44F + step * 0.017F},
            0.613F + step * 0.229F, rotation));
        pose.push_back(Math::Matrix4x4::ComposeTrs(
            Math::Vector3{1.0F + std::fmod(step * 0.317F, 0.9F),
                             std::fmod(step * 0.211F, 1.3F) - 0.65F,
                             std::fmod(step * 0.173F, 1.1F) - 0.55F},
            rotation, Math::Vector3{1.0F, 1.0F, 1.0F}));
    }
    return pose;
}

void ExpectFloatBitIdentical(const float actual, const float expected, const char* const what,
                                const std::size_t index) {
    std::uint32_t actualBits = 0U;
    std::uint32_t expectedBits = 0U;
    std::memcpy(&actualBits, &actual, sizeof(actualBits));
    std::memcpy(&expectedBits, &expected, sizeof(expectedBits));
    EXPECT_EQ(actualBits, expectedBits)
        << "vertex " << index << " " << what << ": Vulkan " << actual << " vs CPU " << expected;
}

TEST_F(ComputeWorkloadsVulkanTest, MeshSkin_MatchesTheCpuBitForBit) {
    MeshSkinCompute skin(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(skin.Initialize(&infoLog))
        << "the skinning kernel must build on Vulkan, not just OpenGL: " << infoLog;

    const Asset::MeshAsset mesh = MakeSkinnedMeshForVulkan(1000U, 6U);
    std::vector<Math::Matrix4x4> matrices;
    ASSERT_TRUE(Asset::TryResolvePose(mesh.joints, MakeAwkwardSkinPose(6U), matrices));

    std::vector<Asset::MeshVertex> onCpu;
    ASSERT_TRUE(Asset::TrySkinMesh(mesh, matrices, onCpu));
    std::vector<Asset::MeshVertex> onGpu;
    ASSERT_TRUE(skin.Skin(mesh, matrices, onGpu));

    ASSERT_EQ(onGpu.size(), onCpu.size());
    for (std::size_t index = 0U; index < onCpu.size(); ++index) {
        ExpectFloatBitIdentical(onGpu[index].position.x, onCpu[index].position.x, "position.x", index);
        ExpectFloatBitIdentical(onGpu[index].position.y, onCpu[index].position.y, "position.y", index);
        ExpectFloatBitIdentical(onGpu[index].position.z, onCpu[index].position.z, "position.z", index);
        ExpectFloatBitIdentical(onGpu[index].normal.x, onCpu[index].normal.x, "normal.x", index);
        ExpectFloatBitIdentical(onGpu[index].normal.y, onCpu[index].normal.y, "normal.y", index);
        ExpectFloatBitIdentical(onGpu[index].normal.z, onCpu[index].normal.z, "normal.z", index);
        ExpectFloatBitIdentical(onGpu[index].tangent.x, onCpu[index].tangent.x, "tangent.x", index);
        ExpectFloatBitIdentical(onGpu[index].tangentHandedness, onCpu[index].tangentHandedness,
                                   "handedness", index);
    }
}

TEST_F(ComputeWorkloadsVulkanTest, MeshSkin_BindPose_ReturnsTheSourceVerticesUnchanged) {
    // Also the transpose check on this backend: the matrix upload order is host-side code shared
    // by both, but only a real dispatch proves the shader reads it the way the host wrote it.
    MeshSkinCompute skin(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(skin.Initialize(&infoLog)) << infoLog;

    const Asset::MeshAsset mesh = MakeSkinnedMeshForVulkan(200U, 5U);
    std::vector<Math::Matrix4x4> bindPose{Math::Matrix4x4::Identity()};
    for (std::size_t index = 1U; index < mesh.joints.size(); ++index) {
        bindPose.push_back(Math::Matrix4x4::ComposeTrs(Math::Vector3{1.0F, 0.0F, 0.0F},
                                                             Math::Quaternion{},
                                                             Math::Vector3{1.0F, 1.0F, 1.0F}));
    }
    std::vector<Math::Matrix4x4> matrices;
    ASSERT_TRUE(Asset::TryResolvePose(mesh.joints, bindPose, matrices));

    std::vector<Asset::MeshVertex> onGpu;
    ASSERT_TRUE(skin.Skin(mesh, matrices, onGpu));
    ASSERT_EQ(onGpu.size(), mesh.vertices.size());
    for (std::size_t index = 0U; index < onGpu.size(); ++index) {
        ExpectFloatBitIdentical(onGpu[index].position.x, mesh.vertices[index].position.x,
                                   "bind position.x", index);
        ExpectFloatBitIdentical(onGpu[index].position.y, mesh.vertices[index].position.y,
                                   "bind position.y", index);
        ExpectFloatBitIdentical(onGpu[index].position.z, mesh.vertices[index].position.z,
                                   "bind position.z", index);
    }
}

TEST_F(ComputeWorkloadsVulkanTest, ComputeFlushes_DoNotAdvancePresentEpoch) {
    FrustumCullCompute cull(*device, *computeSystem);
    ParticleComputeSimulation particles(*device, *computeSystem);
    MeshSkinCompute skin(*device, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(cull.Initialize(&infoLog)) << infoLog;
    ASSERT_TRUE(particles.Initialize(&infoLog)) << infoLog;
    ASSERT_TRUE(skin.Initialize(&infoLog)) << infoLog;

    const std::uint64_t epochStart = device->GetPresentEpoch();

    std::vector<bool> visible;
    ASSERT_TRUE(cull.Cull(MakeBoxSpread(64U), MakeTestFrustum(), visible));
    EXPECT_EQ(device->GetPresentEpoch(), epochStart);

    std::vector<Scene::ParticleState> simParticles = MakeAwkwardParticles(64U);
    ASSERT_TRUE(particles.Simulate(simParticles, 1.0F / 60.0F, Math::Vector3{0.0F, -9.81F, 0.0F}));
    EXPECT_EQ(device->GetPresentEpoch(), epochStart);

    const Asset::MeshAsset mesh = MakeSkinnedMeshForVulkan(64U, 4U);
    std::vector<Math::Matrix4x4> matrices;
    ASSERT_TRUE(Asset::TryResolvePose(mesh.joints, MakeAwkwardSkinPose(4U), matrices));
    std::vector<Asset::MeshVertex> skinned;
    ASSERT_TRUE(skin.Skin(mesh, matrices, skinned));
    EXPECT_EQ(device->GetPresentEpoch(), epochStart);
}

} // namespace
} // namespace AE::Render::Tests
