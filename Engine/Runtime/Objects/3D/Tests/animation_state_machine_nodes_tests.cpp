// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <vector>

#include <gtest/gtest.h>

#include "animation_graph_component.h"
#include "state_machine_conduit.h"
#include "state_machine_events.h"

namespace AE::Scene {
namespace {

[[nodiscard]] AnimationGraphNode Machine(const std::size_t states) {
    AnimationGraphNode machine;
    machine.id = 2U;
    machine.kind = AnimationGraphNodeKind::StateMachine;
    machine.inputs.assign(states, 0U);
    return machine;
}

[[nodiscard]] AnimationGraphTransition Move(const std::uint32_t from, const std::uint32_t to) {
    AnimationGraphTransition transition;
    transition.fromState = from;
    transition.toState = to;
    return transition;
}

TEST(StateMachineEventsTest, EventsRunOnlyForTheirMomentAndInOrder) {
    AnimationGraphNode machine = Machine(2U);
    machine.stateSettings.resize(2U);
    machine.stateSettings[1].events = {
        AnimationStateEvent{AnimationStateEventWhen::OnEnter, AnimationStateEventAction::SetFloat, "power", 3.0F},
        AnimationStateEvent{AnimationStateEventWhen::OnExit, AnimationStateEventAction::SetFloat, "power", 9.0F},
        AnimationStateEvent{AnimationStateEventWhen::OnEnter, AnimationStateEventAction::SetFloat, "power", 4.0F}};
    std::vector<AnimationParameter> parameters{AnimationParameter{"power", AnimationParameterType::Float, 0.0F}};
    EXPECT_EQ(RunAnimationStateEvents(machine, 1U, AnimationStateEventWhen::OnEnter, parameters), 2U);
    EXPECT_EQ(parameters[0].value, 4.0F) << "the later one wins";
    EXPECT_EQ(RunAnimationStateEvents(machine, 1U, AnimationStateEventWhen::OnExit, parameters), 1U);
    EXPECT_EQ(parameters[0].value, 9.0F);
    EXPECT_EQ(RunAnimationStateEvents(machine, 0U, AnimationStateEventWhen::OnEnter, parameters), 0U)
        << "a state with no settings does nothing";
}

TEST(StateMachineEventsTest, ActionsFitTheParameterTypeAndUnknownNamesAreSkipped) {
    AnimationGraphNode machine = Machine(1U);
    machine.stateSettings.resize(1U);
    machine.stateSettings[0].events = {
        AnimationStateEvent{AnimationStateEventWhen::OnUpdate, AnimationStateEventAction::SetBool, "armed", 0.7F},
        AnimationStateEvent{AnimationStateEventWhen::OnUpdate, AnimationStateEventAction::Fire, "alarm", 0.0F},
        AnimationStateEvent{AnimationStateEventWhen::OnUpdate, AnimationStateEventAction::SetFloat, "missing", 1.0F},
        AnimationStateEvent{AnimationStateEventWhen::OnUpdate, AnimationStateEventAction::SetFloat, "aim", 1.0F}};
    std::vector<AnimationParameter> parameters{AnimationParameter{"armed", AnimationParameterType::Bool, 0.0F},
                                               AnimationParameter{"alarm", AnimationParameterType::Trigger, 0.0F},
                                               AnimationParameter{"aim", AnimationParameterType::Vector3, 0.0F}};
    EXPECT_EQ(RunAnimationStateEvents(machine, 0U, AnimationStateEventWhen::OnUpdate, parameters), 2U);
    EXPECT_EQ(parameters[0].value, 1.0F);
    EXPECT_EQ(parameters[1].value, 1.0F);
    EXPECT_EQ(parameters[2].value, 0.0F) << "a vector parameter is not written as a number";
}

TEST(StateMachineConduitTest, AMovePassesThroughTheConduitToTheState) {
    AnimationGraphNode machine = Machine(4U); // 0 Idle, 1 Conduit, 2 Walk, 3 Run
    machine.stateSettings.resize(4U);
    machine.stateSettings[1].kind = AnimationStateKind::Conduit;
    machine.transitions = {Move(0U, 1U), Move(1U, 2U), Move(1U, 3U)};
    // Only the way to Run is open.
    const auto route = ResolveAnimationConduitRoute(
        machine, 0U, 0U, [&machine](const AnimationGraphTransition& onward) { return &onward == &machine.transitions[2]; });
    ASSERT_TRUE(route.has_value());
    EXPECT_EQ(route->toState, 3U);
    EXPECT_EQ(route->transitions, (std::vector<std::size_t>{0U, 2U}));
}

TEST(StateMachineConduitTest, NoOpenWayOutMeansTheMoveIsNotTaken) {
    AnimationGraphNode machine = Machine(3U);
    machine.stateSettings.resize(3U);
    machine.stateSettings[1].kind = AnimationStateKind::Conduit;
    machine.transitions = {Move(0U, 1U), Move(1U, 2U)};
    EXPECT_FALSE(ResolveAnimationConduitRoute(machine, 0U, 0U, [](const AnimationGraphTransition&) { return false; })
                     .has_value());
    machine.transitions[1].enabled = false;
    EXPECT_FALSE(ResolveAnimationConduitRoute(machine, 0U, 0U, [](const AnimationGraphTransition&) { return true; })
                     .has_value())
        << "an off transition is not a way out";
}

TEST(StateMachineConduitTest, ChainsWorkAndARingEndsInsteadOfHanging) {
    AnimationGraphNode machine = Machine(4U);
    machine.stateSettings.resize(4U);
    machine.stateSettings[1].kind = AnimationStateKind::Conduit;
    machine.stateSettings[2].kind = AnimationStateKind::Conduit;
    machine.transitions = {Move(0U, 1U), Move(1U, 2U), Move(2U, 3U)};
    const auto all = [](const AnimationGraphTransition&) { return true; };
    const auto chain = ResolveAnimationConduitRoute(machine, 0U, 0U, all);
    ASSERT_TRUE(chain.has_value());
    EXPECT_EQ(chain->toState, 3U);
    EXPECT_EQ(chain->transitions.size(), 3U);
    machine.transitions[2] = Move(2U, 1U); // the two conduits lead to each other
    EXPECT_FALSE(ResolveAnimationConduitRoute(machine, 0U, 0U, all).has_value());
}

TEST(StateMachineConduitTest, AMoveBackToTheActiveStateIsIgnored) {
    AnimationGraphNode machine = Machine(2U);
    machine.stateSettings.resize(2U);
    machine.stateSettings[1].kind = AnimationStateKind::Conduit;
    machine.transitions = {Move(0U, 1U), Move(1U, 0U)};
    EXPECT_FALSE(ResolveAnimationConduitRoute(machine, 0U, 0U, [](const AnimationGraphTransition&) { return true; })
                     .has_value());
}

TEST(StateMachineSettingsTest, ValidationRejectsBadSettingsAndAConduitEntry) {
    AnimationGraphComponent tree;
    AnimationGraphNode machine = Machine(2U);
    machine.id = 2U;
    tree.nodes = {AnimationGraphNode{.id = 1U, .kind = AnimationGraphNodeKind::Output, .inputs = {2U}}, machine};
    tree.nodes[1].inputs = {0U, 0U};
    EXPECT_TRUE(IsAnimationGraphComponentValid(tree)) << DescribeAnimationGraphProblem(tree);
    tree.nodes[1].stateSettings.resize(2U);
    tree.nodes[1].stateSettings[1].kind = AnimationStateKind::Conduit;
    EXPECT_TRUE(IsAnimationGraphComponentValid(tree)) << DescribeAnimationGraphProblem(tree);
    tree.nodes[1].stateSettings[0].kind = AnimationStateKind::Conduit; // the entry state
    EXPECT_FALSE(IsAnimationGraphComponentValid(tree));
    tree.nodes[1].stateSettings[0].kind = AnimationStateKind::State;
    tree.nodes[1].stateSettings[0].speed = -1.0F;
    EXPECT_FALSE(IsAnimationGraphComponentValid(tree));
    tree.nodes[1].stateSettings[0].speed = 1.0F;
    tree.nodes[1].stateSettings[0].events = {
        AnimationStateEvent{AnimationStateEventWhen::OnEnter, AnimationStateEventAction::Fire, "", 0.0F}};
    EXPECT_FALSE(IsAnimationGraphComponentValid(tree)) << "an event with no parameter";
    tree.nodes[1].stateSettings[0].events.clear();
    tree.nodes[1].stateSettings.resize(3U);
    EXPECT_FALSE(IsAnimationGraphComponentValid(tree)) << "more settings than states";
}

} // namespace
} // namespace AE::Scene
