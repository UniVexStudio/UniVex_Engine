// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "animation_graph_editing.h"

namespace AE::Editor {
namespace {

using Kind = Scene::AnimationGraphNodeKind;

Scene::AnimationGraphNode& NodeOf(std::vector<Scene::AnimationGraphNode>& nodes, const std::uint32_t id) {
    return *std::ranges::find(nodes, id, &Scene::AnimationGraphNode::id);
}

TEST(AnimationGraphWireTest, ANewClipCanFeedAStatesOutputPose) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    const std::uint32_t added = AddAnimationGraphNode(nodes, Kind::Clip, {});
    NodeOf(nodes, added).owner = machine;
    NodeOf(nodes, added).ownerState = 0U;
    // The Output Pose of a state has no node of its own (target 0): the new Clip may feed it.
    EXPECT_EQ(AnimationGraphWireProblem(nodes, added, 0U, 0U), "");
    // ...and a Blend inside the state takes the new Clip into a free input.
    const std::uint32_t blend = AddAnimationGraphNode(nodes, Kind::Blend2, {});
    EXPECT_EQ(AnimationGraphWireProblem(nodes, added, blend, 1U), "");
}

TEST(AnimationGraphWireTest, WireProblemsSayWhyInPlainWords) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t a = AddAnimationGraphNode(nodes, Kind::Clip, {});
    const std::uint32_t b = AddAnimationGraphNode(nodes, Kind::Blend2, {});
    const std::uint32_t c = AddAnimationGraphNode(nodes, Kind::Blend2, {});
    ASSERT_TRUE(ConnectAnimationGraphNodes(nodes, b, 0U, a));
    EXPECT_FALSE(AnimationGraphWireProblem(nodes, a, c, 0U).empty()) << "a pose feeds one input only";
    EXPECT_EQ(AnimationGraphWireProblem(nodes, a, b, 0U), "") << "the wire it already has is fine";
    ASSERT_TRUE(ConnectAnimationGraphNodes(nodes, c, 0U, b));
    EXPECT_FALSE(AnimationGraphWireProblem(nodes, c, b, 1U).empty()) << "a loop";
    EXPECT_FALSE(AnimationGraphWireProblem(nodes, 1U, b, 1U).empty()) << "the Output feeds nothing";
    EXPECT_FALSE(AnimationGraphWireProblem(nodes, 999U, b, 1U).empty()) << "no such node";
}

} // namespace
} // namespace AE::Editor
