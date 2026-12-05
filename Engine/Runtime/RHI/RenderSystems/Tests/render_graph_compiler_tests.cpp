// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "render_graph.h"
#include "null_render_device.h"
#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <gtest/gtest.h>

namespace AE::Render::Tests {
namespace {
RenderGraphPassDesc Pass(std::string name, std::vector<RenderGraphResourceUse> uses,
                               bool sideEffects = true) {
    RenderGraphPassDesc pass;
    pass.debugName = std::move(name);
    pass.resources = std::move(uses);
    pass.sideEffects = sideEffects;
    pass.recordCallback = [](ICommandBuffer &) {};
    return pass;
}
TEST(RenderGraphCompilerTest, ExplicitDependenciesCanPlaceAProducerBeforeAnEarlierDeclaredConsumer) {
    RenderGraph graph;
    const auto texture = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "color");
    const auto reader = graph.AddPass(Pass("read", {{texture, RenderGraphResourceAccess::Read}}));
    const auto writer = graph.AddPass(Pass("write", {{texture, RenderGraphResourceAccess::Write}}));
    ASSERT_TRUE(graph.AddDependency(reader, writer));
    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.passOrder, (std::vector<std::uint32_t>{1U, 0U}));
    EXPECT_EQ(plan.barrierBeforePass, (std::vector<bool>{false, true}));
}
TEST(RenderGraphCompilerTest, RawWarWawHazardsAndDuplicateImportsAreExplicit) {
    NullRenderDevice device;
    const auto texture = device.CreateTexture({2U, 2U, TextureFormat::RGBA8Unorm});
    RenderGraph graph;
    const auto r = graph.ImportTexture(texture, "first");
    EXPECT_EQ(graph.ImportTexture(texture, "alias"), r);
    graph.AddPass(Pass("read external", {{r, RenderGraphResourceAccess::Read}}));
    graph.AddPass(Pass("write", {{r, RenderGraphResourceAccess::Write}}));
    graph.AddPass(Pass("read", {{r, RenderGraphResourceAccess::Read}}));
    graph.AddPass(Pass("overwrite", {{r, RenderGraphResourceAccess::Write}}));
    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.prerequisites[1], (std::vector<std::uint32_t>{0U}));
    EXPECT_EQ(plan.prerequisites[2], (std::vector<std::uint32_t>{1U}));
    EXPECT_EQ(plan.prerequisites[3], (std::vector<std::uint32_t>{1U, 2U}));
    EXPECT_EQ(plan.barrierBeforePass, (std::vector<bool>{false, true, true, true}));
}
TEST(RenderGraphCompilerTest, CyclesAndForeignHandlesFailBeforeRecordingAndPreservePlan) {
    NullRenderDevice device;
    RenderGraph graph;
    const auto a = graph.AddPass(Pass("a", {}));
    const auto b = graph.AddPass(Pass("b", {}));
    ASSERT_TRUE(graph.AddDependency(a, b));
    ASSERT_TRUE(graph.AddDependency(b, a));
    RenderGraphPlan plan;
    plan.passOrder = {42U};
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::Cycle);
    EXPECT_EQ(plan.passOrder, (std::vector<std::uint32_t>{42U}));
    auto commands = device.CreateCommandBuffer();
    EXPECT_FALSE(graph.Execute(*commands));
    graph.Clear();
    RenderGraph other;
    const auto native = device.CreateTexture({1U, 1U, TextureFormat::RGBA8Unorm});
    const auto foreign = other.ImportTexture(native, "foreign");
    graph.AddPass(Pass("wrong owner", {{foreign, RenderGraphResourceAccess::Read}}));
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::InvalidResource);
    EXPECT_EQ(plan.passOrder, (std::vector<std::uint32_t>{42U}));
}
TEST(RenderGraphCompilerTest, InvalidAccessDuplicatesAndUninitializedTransientReadsAreRejected) {
    RenderGraph graph;
    const auto r = graph.CreateTransientTexture({1U, 1U, TextureFormat::RGBA8Unorm}, "r");
    graph.AddPass(Pass("read", {{r, RenderGraphResourceAccess::Read}}));
    RenderGraphPlan plan;
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::UninitializedRead);
    graph.Clear();
    const auto live = graph.CreateTransientTexture({1U, 1U, TextureFormat::RGBA8Unorm}, "live");
    graph.AddPass(Pass("bad access", {{live, static_cast<RenderGraphResourceAccess>(255)}}));
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::InvalidResource);
    graph.Clear();
    const auto next = graph.CreateTransientTexture({1U, 1U, TextureFormat::RGBA8Unorm}, "next");
    graph.AddPass(Pass("duplicate", {{next, RenderGraphResourceAccess::Write},
                                           {next, RenderGraphResourceAccess::Read}}));
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::InvalidResource);
}
TEST(RenderGraphCompilerTest, UnusedPurePassesCullButOutputDependenciesAndSideEffectsRemain) {
    RenderGraph graph;
    const auto a = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "a");
    const auto b = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "b");
    const auto dead = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "unused");
    graph.AddPass(Pass("producer", {{a, RenderGraphResourceAccess::Write}}, false));
    graph.AddPass(
        Pass("output", {{a, RenderGraphResourceAccess::Read}, {b, RenderGraphResourceAccess::Write}},
                false));
    graph.AddPass(Pass("dead", {{dead, RenderGraphResourceAccess::Write}}, false));
    graph.AddPass(Pass("side effect", {}));
    ASSERT_TRUE(graph.MarkOutput(b));
    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.passOrder, (std::vector<std::uint32_t>{0U, 1U, 3U}));
    EXPECT_EQ(plan.lifetimes[dead.value].firstUse, UINT32_MAX);
    EXPECT_EQ(plan.lifetimes[b.value].lastUse, plan.passOrder.size());
    EXPECT_EQ(plan.transientTextures.size(), 2U);
}
TEST(RenderGraphCompilerTest, TransientReuseRequiresDisjointLifetimesAndExactShape) {
    RenderGraph graph;
    const auto a = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "a");
    const auto b = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "b");
    const auto c = graph.CreateTransientTexture({4U, 2U, TextureFormat::RGBA8Unorm}, "c");
    graph.AddPass(Pass("write a", {{a, RenderGraphResourceAccess::Write}}));
    graph.AddPass(Pass("read a", {{a, RenderGraphResourceAccess::Read}}));
    graph.AddPass(Pass("write b", {{b, RenderGraphResourceAccess::Write}}));
    graph.AddPass(Pass("write c", {{c, RenderGraphResourceAccess::Write}}));
    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.lifetimes[a.value].physicalSlot, plan.lifetimes[b.value].physicalSlot);
    EXPECT_NE(plan.lifetimes[b.value].physicalSlot, plan.lifetimes[c.value].physicalSlot);
    EXPECT_EQ(plan.transientTextures.size(), 2U);
    RenderGraphOptions options;
    options.aliasTransientTextures = false;
    ASSERT_EQ(graph.Compile(plan, options), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.transientTextures.size(), 3U);
}
TEST(RenderGraphCompilerTest, ActualTransientHandlesAliasAndSurviveGraphClearUntilCommandRetirement) {
    NullRenderDevice device;
    RenderGraph graph;
    const auto a = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "a");
    const auto b = graph.CreateTransientTexture({2U, 2U, TextureFormat::RGBA8Unorm}, "b");
    std::vector<TextureHandle> seen;
    const auto add = [&](const char *name, RenderGraphResourceHandle r,
                         RenderGraphResourceAccess access) {
        auto pass = Pass(name, {{r, access}});
        pass.recordCallback = {};
        pass.executeCallback = [&, r, access](auto &commands, const auto &context) {
            const auto native = context.GetTexture(r);
            EXPECT_NE(native, kInvalidTextureHandle);
            seen.push_back(native);
            if (access == RenderGraphResourceAccess::Write) {
                RenderPassDesc target;
                target.colorAttachment = native;
                commands.BeginRenderPass(target);
                commands.EndRenderPass();
            }
        };
        graph.AddPass(std::move(pass));
    };
    add("write a", a, RenderGraphResourceAccess::Write);
    add("read a", a, RenderGraphResourceAccess::Read);
    add("write b", b, RenderGraphResourceAccess::Write);
    add("read b", b, RenderGraphResourceAccess::Read);
    auto commands = device.CreateCommandBuffer();
    ASSERT_TRUE(graph.Execute(device, *commands).IsCompleted());
    ASSERT_EQ(seen.size(), 4U);
    EXPECT_EQ(seen.front(), seen.back());
    EXPECT_EQ(device.GetLiveResourceCount(), 1U);
    graph.Clear();
    EXPECT_EQ(device.GetLiveResourceCount(), 1U);
    device.Submit(std::move(commands));
    std::size_t barriers = 0U;
    for (const auto &operation : device.GetLastSubmittedCommands()) {
        if (const auto *barrier = std::get_if<MemoryBarrierCommand>(&operation)) {
            ++barriers;
            // The graph orders texture hazards only; wider masks flush scopes it never ordered.
            EXPECT_EQ(barrier->mask, MemoryBarrierMask::Framebuffer | MemoryBarrierMask::TextureFetch);
        }
    }
    EXPECT_EQ(barriers, 3U);
    EXPECT_EQ(device.GetLiveResourceCount(),
              1U); // deletion is owner-thread retirement, not a worker callback
    EXPECT_EQ(device.WaitIdle(), RenderOperationResult::Recorded);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
}
TEST(RenderGraphCompilerTest, LegacyRouteRefusesTransientAllocationWithoutADevice) {
    NullRenderDevice device;
    RenderGraph graph;
    const auto r = graph.CreateTransientTexture({1U, 1U, TextureFormat::RGBA8Unorm}, "r");
    bool called = false;
    auto pass = Pass("write", {{r, RenderGraphResourceAccess::Write}});
    pass.recordCallback = [&](auto &) { called = true; };
    graph.AddPass(std::move(pass));
    auto commands = device.CreateCommandBuffer();
    EXPECT_FALSE(graph.Execute(*commands));
    EXPECT_FALSE(called);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
}
TEST(RenderGraphCompilerTest, DestroyedImportFailsDeviceValidationBeforeCallbacks) {
    NullRenderDevice device;
    const auto native = device.CreateTexture({1U, 1U, TextureFormat::RGBA8Unorm});
    RenderGraph graph;
    const auto r = graph.ImportTexture(native, "borrowed");
    bool called = false;
    auto pass = Pass("read", {{r, RenderGraphResourceAccess::Read}});
    pass.recordCallback = [&](auto &) { called = true; };
    graph.AddPass(std::move(pass));
    device.DestroyTexture(native);
    auto commands = device.CreateCommandBuffer();
    EXPECT_EQ(graph.Execute(device, *commands).code, RenderGraphExecuteCode::InvalidGraph);
    EXPECT_FALSE(called);
}
TEST(RenderGraphCompilerTest, CallbackFailureAndMutationDoNotRunSubsequentPasses) {
    NullRenderDevice device;
    RenderGraph graph;
    int later = 0;
    auto bad = Pass("bad", {});
    bad.recordCallback = [](auto &) { throw std::runtime_error("record failed"); };
    graph.AddPass(std::move(bad));
    auto next = Pass("next", {});
    next.recordCallback = [&](auto &) { ++later; };
    graph.AddPass(next);
    auto commands = device.CreateCommandBuffer();
    EXPECT_EQ(graph.Execute(device, *commands).code, RenderGraphExecuteCode::CallbackFailed);
    EXPECT_EQ(later, 0);
    graph.Clear();
    auto mutate = Pass("mutate", {});
    mutate.recordCallback = [&](auto &) { graph.Clear(); };
    graph.AddPass(std::move(mutate));
    graph.AddPass(next);
    EXPECT_EQ(graph.Execute(device, *commands).code, RenderGraphExecuteCode::CallbackFailed);
    EXPECT_EQ(later, 0);
    EXPECT_EQ(graph.GetPassCount(), 2U);
}
TEST(RenderGraphCompilerTest, CapacityFailurePoisonsTheBuildRatherThanExecutingAPartialGraph) {
    RenderGraph graph;
    for (std::size_t i = 0U; i < RenderGraph::kMaximumPasses; ++i)
        ASSERT_TRUE(graph.AddPass(Pass("pass", {})).IsValid());
    EXPECT_FALSE(graph.AddPass(Pass("overflow", {})).IsValid());
    RenderGraphPlan plan;
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::CapacityExceeded);
    graph.Clear();
    EXPECT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_TRUE(plan.passOrder.empty());
}

TEST(RenderGraphCompilerTest, TransientBuffersAliasAcrossDisjointLifetimesAndRetire) {
    NullRenderDevice device;
    RenderGraph graph;
    const BufferDesc storageDesc{256U, BufferUsage::Storage};
    const BufferDesc indirectDesc{64U, BufferUsage::IndirectStorage};
    const auto bufA = graph.CreateTransientBuffer(storageDesc, "bufA");
    const auto bufB = graph.CreateTransientBuffer(storageDesc, "bufB");
    const auto bufC = graph.CreateTransientBuffer(indirectDesc, "bufC");

    std::vector<BufferHandle> seen;
    auto addBufferPass = [&](const char *name, RenderGraphResourceHandle handle,
                             RenderGraphResourceAccess access, RenderGraphQueue queue) {
        RenderGraphPassDesc pass;
        pass.debugName = name;
        pass.queue = queue;
        pass.resources = {{handle, access}};
        pass.executeCallback = [&, handle](ICommandBuffer &, const RenderGraphExecutionContext &ctx) {
            const BufferHandle b = ctx.GetBuffer(handle);
            EXPECT_NE(b, kInvalidBufferHandle);
            EXPECT_EQ(ctx.GetTexture(handle), kInvalidTextureHandle);
            seen.push_back(b);
        };
        graph.AddPass(std::move(pass));
    };

    addBufferPass("writeA", bufA, RenderGraphResourceAccess::ComputeWrite, RenderGraphQueue::Compute);
    addBufferPass("readA", bufA, RenderGraphResourceAccess::StorageRead, RenderGraphQueue::Compute);
    addBufferPass("writeB", bufB, RenderGraphResourceAccess::ComputeWrite, RenderGraphQueue::Compute);
    addBufferPass("writeC", bufC, RenderGraphResourceAccess::ComputeWrite, RenderGraphQueue::Compute);
    addBufferPass("readC", bufC, RenderGraphResourceAccess::IndirectRead, RenderGraphQueue::Graphics);

    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.lifetimes[bufA.value].kind, RenderGraphResourceKind::Buffer);
    EXPECT_EQ(plan.lifetimes[bufA.value].physicalSlot, plan.lifetimes[bufB.value].physicalSlot);
    EXPECT_NE(plan.lifetimes[bufB.value].physicalSlot, plan.lifetimes[bufC.value].physicalSlot);
    EXPECT_EQ(plan.transientBuffers.size(), 2U);
    EXPECT_EQ(plan.passQueues,
              (std::vector<RenderGraphQueue>{RenderGraphQueue::Compute, RenderGraphQueue::Compute,
                                             RenderGraphQueue::Compute, RenderGraphQueue::Compute,
                                             RenderGraphQueue::Graphics}));

    auto commands = device.CreateCommandBuffer();
    ASSERT_TRUE(graph.Execute(device, *commands).IsCompleted());
    ASSERT_EQ(seen.size(), 5U);
    EXPECT_EQ(seen[0], seen[2]);
    EXPECT_NE(seen[0], seen[3]);
    EXPECT_EQ(device.GetLiveResourceCount(), 2U);
    graph.Clear();
    device.Submit(std::move(commands));
    EXPECT_EQ(device.WaitIdle(), RenderOperationResult::Recorded);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);

    RenderGraphOptions noAlias;
    noAlias.aliasTransientBuffers = false;
    const auto b1 = graph.CreateTransientBuffer(storageDesc, "b1");
    const auto b2 = graph.CreateTransientBuffer(storageDesc, "b2");
    graph.AddPass(Pass("w1", {{b1, RenderGraphResourceAccess::ComputeWrite}}));
    graph.AddPass(Pass("w2", {{b2, RenderGraphResourceAccess::ComputeWrite}}));
    RenderGraphPlan noAliasPlan;
    ASSERT_EQ(graph.Compile(noAliasPlan, noAlias), RenderGraphCompileCode::Valid);
    EXPECT_EQ(noAliasPlan.transientBuffers.size(), 2U);
}

TEST(RenderGraphCompilerTest, MipmappedTransientTexturesTrackSubresourcesAndZeroInitialize) {
    NullRenderDevice device;
    RenderGraph graph;
    TextureDesc hizDesc{};
    hizDesc.width = 16U;
    hizDesc.height = 16U;
    hizDesc.mipLevels = 4U;
    hizDesc.format = TextureFormat::R32Float;
    const auto hiz = graph.CreateTransientTexture(hizDesc, "HiZ");
    ASSERT_TRUE(hiz.IsValid());

    // Writing mip 0 then reading mip 1 (not yet written) must be caught as UninitializedRead.
    graph.AddPass(Pass("writeMip0", {{hiz, RenderGraphResourceAccess::ComputeWrite, 0U, 1U}}));
    graph.AddPass(Pass("readMip1Bad", {{hiz, RenderGraphResourceAccess::StorageRead, 1U, 1U}}));
    RenderGraphPlan badPlan;
    EXPECT_EQ(graph.Compile(badPlan), RenderGraphCompileCode::UninitializedRead);
    graph.Clear();

    // Valid mip chain: write mip 0 -> downsample mip 0 into mip 1 -> downsample mip 1 into mip 2 -> read full chain.
    const auto pyramid = graph.CreateTransientTexture(hizDesc, "HiZValid");
    RenderGraphPassDesc gen0 = Pass("genMip0", {{pyramid, RenderGraphResourceAccess::Write, 0U, 1U}});
    gen0.recordCallback = {};
    gen0.executeCallback = [pyramid](ICommandBuffer &, const RenderGraphExecutionContext &ctx) {
        EXPECT_NE(ctx.GetTexture(pyramid), kInvalidTextureHandle);
    };
    RenderGraphPassDesc down1;
    down1.debugName = "downsampleMip1";
    down1.queue = RenderGraphQueue::Compute;
    down1.resources = {{pyramid, RenderGraphResourceAccess::StorageRead, 0U, 1U},
                       {pyramid, RenderGraphResourceAccess::ComputeWrite, 1U, 1U}};
    down1.recordCallback = [](ICommandBuffer &) {};

    RenderGraphPassDesc down2;
    down2.debugName = "downsampleMip2to3";
    down2.queue = RenderGraphQueue::Compute;
    down2.resources = {{pyramid, RenderGraphResourceAccess::StorageRead, 1U, 1U},
                       {pyramid, RenderGraphResourceAccess::ComputeWrite, 2U, 2U}};
    down2.recordCallback = [](ICommandBuffer &) {};

    RenderGraphPassDesc consumer = Pass("samplePyramid", {{pyramid, RenderGraphResourceAccess::Read}});
    consumer.recordCallback = [](ICommandBuffer &) {};

    graph.AddPass(std::move(gen0));
    graph.AddPass(std::move(down1));
    graph.AddPass(std::move(down2));
    graph.AddPass(std::move(consumer));

    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.transientTextures.size(), 1U);
    EXPECT_EQ(plan.transientTextures[0].mipLevels, 4U);
    auto commands = device.CreateCommandBuffer();
    ASSERT_TRUE(graph.Execute(device, *commands).IsCompleted());
    device.Submit(std::move(commands));
    EXPECT_EQ(device.WaitIdle(), RenderOperationResult::Recorded);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
}

TEST(RenderGraphCompilerTest, ConsecutiveCompatibleReadersMergeBarriersWhenEnabled) {
    NullRenderDevice device;
    const BufferHandle bufHandle = device.CreateBuffer({128U, BufferUsage::IndirectStorage});
    ASSERT_NE(bufHandle, kInvalidBufferHandle);

    RenderGraph graph;
    const auto buf = graph.ImportBuffer(bufHandle, "CullIndirect");
    EXPECT_EQ(graph.ImportBuffer(bufHandle, "Alias"), buf);

    RenderGraphPassDesc computeCull = Pass("cull", {{buf, RenderGraphResourceAccess::ComputeWrite}});
    computeCull.queue = RenderGraphQueue::Compute;
    RenderGraphPassDesc storageInspect = Pass("inspect", {{buf, RenderGraphResourceAccess::StorageRead}});
    storageInspect.queue = RenderGraphQueue::Compute;
    RenderGraphPassDesc drawIndirect = Pass("draw", {{buf, RenderGraphResourceAccess::IndirectRead}});
    drawIndirect.queue = RenderGraphQueue::Graphics;

    graph.AddPass(std::move(computeCull));
    graph.AddPass(std::move(storageInspect));
    graph.AddPass(std::move(drawIndirect));

    RenderGraphPlan mergedPlan;
    ASSERT_EQ(graph.Compile(mergedPlan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(mergedPlan.barrierBeforePass, (std::vector<bool>{false, true, false}));
    EXPECT_EQ(mergedPlan.barrierMasksBeforePass[1],
              MemoryBarrierMask::ShaderStorage | MemoryBarrierMask::IndirectCommands);

    RenderGraphOptions unmergedOpts;
    unmergedOpts.mergeCompatibleReaderBarriers = false;
    RenderGraphPlan unmergedPlan;
    ASSERT_EQ(graph.Compile(unmergedPlan, unmergedOpts), RenderGraphCompileCode::Valid);
    EXPECT_EQ(unmergedPlan.barrierBeforePass, (std::vector<bool>{false, true, true}));
    EXPECT_EQ(unmergedPlan.barrierMasksBeforePass[1], MemoryBarrierMask::ShaderStorage);
    EXPECT_EQ(unmergedPlan.barrierMasksBeforePass[2],
              MemoryBarrierMask::ShaderStorage | MemoryBarrierMask::IndirectCommands);

    auto commands = device.CreateCommandBuffer();
    ASSERT_TRUE(graph.Execute(device, *commands).IsCompleted());
    device.Submit(std::move(commands));
    std::size_t barrierCount = 0U;
    for (const auto &op : device.GetLastSubmittedCommands()) {
        if (const auto *b = std::get_if<MemoryBarrierCommand>(&op)) {
            ++barrierCount;
            EXPECT_EQ(b->mask, MemoryBarrierMask::ShaderStorage | MemoryBarrierMask::IndirectCommands);
        }
    }
    EXPECT_EQ(barrierCount, 1U);
    device.DestroyBuffer(bufHandle);
}

TEST(RenderGraphCompilerTest, TransferAndVertexAccessMasksEmitExactBarrierScopes) {
    NullRenderDevice device;
    const BufferHandle bufHandle = device.CreateBuffer({128U, BufferUsage::Vertex});
    RenderGraph graph;
    const auto vbuf = graph.ImportBuffer(bufHandle, "DynamicVB");

    RenderGraphPassDesc upload = Pass("upload", {{vbuf, RenderGraphResourceAccess::TransferWrite}});
    upload.queue = RenderGraphQueue::Transfer;
    RenderGraphPassDesc draw = Pass("draw", {{vbuf, RenderGraphResourceAccess::VertexRead}});
    draw.queue = RenderGraphQueue::Graphics;
    graph.AddPass(std::move(upload));
    graph.AddPass(std::move(draw));

    RenderGraphPlan plan;
    ASSERT_EQ(graph.Compile(plan), RenderGraphCompileCode::Valid);
    EXPECT_EQ(plan.passQueues,
              (std::vector<RenderGraphQueue>{RenderGraphQueue::Transfer, RenderGraphQueue::Graphics}));
    EXPECT_EQ(plan.barrierBeforePass, (std::vector<bool>{false, true}));
    EXPECT_EQ(plan.barrierMasksBeforePass[1],
              MemoryBarrierMask::Transfer | MemoryBarrierMask::VertexInput);

    device.DestroyBuffer(bufHandle);
}
} // namespace
} // namespace AE::Render::Tests
