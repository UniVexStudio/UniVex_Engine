// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "animation_graph_editing.h"
#include "state_machine_conduit.h"
#include "state_machine_alias.h"
#include "state_machine_events.h"
#include "state_machine_transition_rule.h"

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

TEST(AnimationGraphStateNodesTest, ASharedRuleFollowsEveryTransitionUsingItAndCanBeLetGo) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value());
    ASSERT_TRUE(AddAnimationTransition(nodes, machine, 0U, 1U).has_value());
    ASSERT_TRUE(AddAnimationTransition(nodes, machine, 1U, 0U).has_value());
    NodeOf(nodes, machine).transitions[0].fadeSeconds = 0.5F;
    const auto rule = MakeSharedAnimationTransitionRule(nodes, machine, 0U);
    ASSERT_TRUE(rule.has_value());
    ASSERT_TRUE(SetAnimationTransitionRule(nodes, machine, 1U, *rule));
    // Editing through the second arrow changes the rule, so the first arrow plays the new fade too.
    ASSERT_TRUE(EditAnimationTransitionSettings(NodeOf(nodes, machine), 1U,
                                                [](Scene::AnimationGraphTransition& x) { x.fadeSeconds = 0.9F; x.enabled = false; }));
    const Scene::AnimationGraphNode& made = NodeOf(nodes, machine);
    EXPECT_FLOAT_EQ(made.transitionRules[0].fadeSeconds, 0.9F);
    EXPECT_TRUE(made.transitions[0].enabled) << "On/Off stays the arrow's own";
    EXPECT_FALSE(made.transitions[1].enabled);
    std::optional<Scene::AnimationGraphTransition> storage;
    EXPECT_FLOAT_EQ(Scene::ResolveAnimationTransition(made, made.transitions[0], storage).fadeSeconds, 0.9F);
    Scene::AnimationGraphComponent graph;
    graph.nodes = nodes;
    EXPECT_TRUE(Scene::IsAnimationGraphComponentValid(graph)) << Scene::DescribeAnimationGraphProblem(graph);
    // Letting go keeps what it plays now; deleting the rule does the same for the others.
    ASSERT_TRUE(SetAnimationTransitionRule(nodes, machine, 1U, 0U));
    EXPECT_EQ(NodeOf(nodes, machine).transitions[1].rule, 0U);
    EXPECT_FLOAT_EQ(NodeOf(nodes, machine).transitions[1].fadeSeconds, 0.9F);
    ASSERT_TRUE(RemoveAnimationTransitionRule(nodes, machine, *rule));
    EXPECT_TRUE(NodeOf(nodes, machine).transitionRules.empty());
    EXPECT_EQ(NodeOf(nodes, machine).transitions[0].rule, 0U);
    EXPECT_FLOAT_EQ(NodeOf(nodes, machine).transitions[0].fadeSeconds, 0.9F);
    EXPECT_FALSE(SetAnimationTransitionRule(nodes, machine, 0U, 3U)) << "no such rule";
}

TEST(AnimationGraphStateNodesTest, AnAliasStandsForPlainStatesAndFollowsTheirRemoval) {
    auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
    const std::uint32_t machine = AddAnimationGraphNode(nodes, Kind::StateMachine, {});
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value()); // 0
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value()); // 1
    ASSERT_TRUE(AddAnimationState(nodes, machine, {}).has_value()); // 2
    const auto conduit = AddAnimationConduit(nodes, machine, {});   // 3
    const auto alias = AddAnimationAlias(nodes, machine, {});       // 4
    ASSERT_TRUE(conduit.has_value() && alias.has_value());
    EXPECT_FALSE(SetAnimationAliasMember(nodes, machine, 0U, 1U, true)) << "state 0 is not an alias";
    EXPECT_FALSE(SetAnimationAliasMember(nodes, machine, *alias, static_cast<std::uint32_t>(*conduit), true))
        << "a conduit is not a plain state";
    ASSERT_TRUE(SetAnimationAliasMember(nodes, machine, *alias, 1U, true));
    ASSERT_TRUE(SetAnimationAliasMember(nodes, machine, *alias, 2U, true));
    ASSERT_TRUE(SetAnimationAliasMember(nodes, machine, *alias, 2U, true)) << "twice is the same";
    EXPECT_EQ(NodeOf(nodes, machine).stateSettings[*alias].aliasOf, (std::vector<std::uint32_t>{1U, 2U}));
    EXPECT_FALSE(AddAnimationTransition(nodes, machine, 0U, static_cast<std::uint32_t>(*alias)).has_value())
        << "nothing moves into an alias";
    EXPECT_TRUE(AddAnimationTransition(nodes, machine, static_cast<std::uint32_t>(*alias), 0U).has_value());
    // State 0 goes: the alias now stands for what were states 1 and 2, now 0 and 1.
    ASSERT_TRUE(RemoveAnimationGraphInputSlot(nodes, machine, 0U));
    EXPECT_EQ(NodeOf(nodes, machine).stateSettings[3].aliasOf, (std::vector<std::uint32_t>{0U, 1U}));
    Scene::AnimationGraphComponent graph;
    graph.nodes = nodes;
    EXPECT_TRUE(Scene::IsAnimationGraphComponentValid(graph)) << Scene::DescribeAnimationGraphProblem(graph);
    // And when one of the states it stands for goes, it stops standing for it.
    ASSERT_TRUE(RemoveAnimationGraphInputSlot(nodes, machine, 0U));
    EXPECT_EQ(NodeOf(nodes, machine).stateSettings[2].aliasOf, (std::vector<std::uint32_t>{0U}));
}

TEST(AnimationGraphStateNodesTest, EveryKindStartsWithSettingsThatPassValidationAndHasAHelpLine) {
    for (auto value = static_cast<std::uint8_t>(Kind::Clip); value <= static_cast<std::uint8_t>(Kind::UsePose); ++value) {
        const auto kind = static_cast<Kind>(value);
        auto nodes = Scene::AnimationGraphComponent::MakeDefaultAnimationGraph();
        const std::uint32_t added = AddAnimationGraphNode(nodes, kind, {});
        ASSERT_NE(added, 0U) << AnimationGraphKindLabel(kind);
        Scene::AnimationGraphComponent graph;
        graph.nodes = nodes;
        EXPECT_TRUE(Scene::IsAnimationGraphComponentValid(graph))
            << AnimationGraphKindLabel(kind) << ": " << Scene::DescribeAnimationGraphProblem(graph);
        EXPECT_STRNE(AnimationGraphKindLabel(kind), "?");
        EXPECT_STRNE(AnimationGraphKindHelp(kind), "") << AnimationGraphKindLabel(kind) << " has no help line";
    }
}

} // namespace
} // namespace AE::Editor
