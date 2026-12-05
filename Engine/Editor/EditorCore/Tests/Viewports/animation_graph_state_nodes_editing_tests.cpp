// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "animation_graph_editing.h"
#include "state_machine_conduit.h"
#include "state_machine_events.h"

namespace AE::Editor {
namespace {

using Kind = Scene::AnimationGraphNodeKind;

Scene::AnimationGraphNode& NodeOf(std::vector<Scene::AnimationGraphNode>& nodes, const std::uint32_t id) {
    return *std::ranges::find(nodes, id, &Scene::AnimationGraphNode::id);
}

TEST(AnimationGraphStateNodesTest, AConduitIsASlotThatPlaysNothingAndKeepsTheGraphValid) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    const auto conduit = AddAnimationConduit(nodes, machine, {});
    ASSERT_TRUE(conduit.has_value());
    const Scene::AnimationGraphNode& made = NodeOf(nodes, machine);
    EXPECT_EQ(made.inputs[*conduit], 0U) << "nothing is wired into a conduit";
    EXPECT_TRUE(Scene::IsAnimationConduit(made, static_cast<std::uint32_t>(*conduit)));
    EXPECT_FALSE(Scene::IsAnimationConduit(made, 0U));
    EXPECT_EQ(made.stateNames[*conduit], "Conduit 1");
    const auto second = AddAnimationConduit(nodes, machine, {});
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(NodeOf(nodes, machine).stateNames[*second], "Conduit 2");
    Scene::AnimationGraphComponent graph;
    graph.nodes = nodes;
    EXPECT_TRUE(Scene::IsAnimationGraphComponentValid(graph)) << Scene::DescribeAnimationGraphProblem(graph);
}

TEST(AnimationGraphStateNodesTest, DeletingAStateKeepsTheOthersSettingsInPlace) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    ASSERT_TRUE(AddAnimationConduit(nodes, machine, {}).has_value()); // slot 2
    ASSERT_TRUE(SetAnimationStateSpeed(nodes, machine, 1U, 2.0F));
    ASSERT_TRUE(RemoveAnimationGraphInputSlot(nodes, machine, 0U));
    const Scene::AnimationGraphNode& after = NodeOf(nodes, machine);
    EXPECT_EQ(Scene::AnimationStateSettingsOf(after, 0U).speed, 2.0F) << "the state that was second is first now";
    EXPECT_TRUE(Scene::IsAnimationConduit(after, 1U)) << "and the conduit follows it";
}

TEST(AnimationGraphStateNodesTest, SpeedAndEventsAreCheckedAndAddedAndRemoved) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    EXPECT_FALSE(SetAnimationStateSpeed(nodes, machine, 0U, -1.0F));
    EXPECT_FALSE(SetAnimationStateSpeed(nodes, machine, 5U, 1.0F)) << "no such state";
    EXPECT_FALSE(SetAnimationStateSpeed(nodes, machine, 0U, Scene::kMaximumAnimationStateSpeed + 1.0F));
    EXPECT_TRUE(SetAnimationStateSpeed(nodes, machine, 0U, 0.0F)) << "0 freezes the state";
    Scene::AnimationStateEvent event;
    event.parameter = "";
    EXPECT_FALSE(AddAnimationStateEvent(nodes, machine, 0U, event)) << "an event needs a parameter";
    event.parameter = "power";
    for (std::size_t added = 0U; added < Scene::kMaximumAnimationStateEvents; ++added) {
        EXPECT_TRUE(AddAnimationStateEvent(nodes, machine, 0U, event));
    }
    EXPECT_FALSE(AddAnimationStateEvent(nodes, machine, 0U, event)) << "the most a state may carry";
    EXPECT_TRUE(RemoveAnimationStateEvent(nodes, machine, 0U, 0U));
    EXPECT_FALSE(RemoveAnimationStateEvent(nodes, machine, 0U, 99U));
    EXPECT_EQ(NodeOf(nodes, machine).stateSettings[0].events.size(), Scene::kMaximumAnimationStateEvents - 1U);
}

} // namespace
} // namespace AE::Editor
