// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "state_machine_transition_rule.h"

#include <utility>

namespace AE::Scene {

const AnimationGraphTransition& ResolveAnimationTransition(const AnimationGraphNode& machine,
                                                           const AnimationGraphTransition& transition,
                                                           std::optional<AnimationGraphTransition>& storage) {
    if (transition.rule == 0U || transition.rule > machine.transitionRules.size()) {
        return transition;
    }
    const AnimationTransitionRule& rule = machine.transitionRules[transition.rule - 1U];
    storage = transition;
    storage->conditions = rule.conditions;
    storage->exitPhase = rule.exitPhase;
    storage->start = rule.start;
    storage->fadeSeconds = rule.fadeSeconds;
    storage->curve = rule.curve;
    storage->interruptible = rule.interruptible;
    return *storage;
}

AnimationTransitionRule MakeAnimationTransitionRule(const AnimationGraphTransition& transition, std::string name) {
    AnimationTransitionRule rule;
    rule.name = std::move(name);
    StoreAnimationTransitionInRule(transition, rule);
    return rule;
}

void StoreAnimationTransitionInRule(const AnimationGraphTransition& transition, AnimationTransitionRule& rule) {
    rule.conditions = transition.conditions;
    rule.exitPhase = transition.exitPhase;
    rule.start = transition.start;
    rule.fadeSeconds = transition.fadeSeconds;
    rule.curve = transition.curve;
    rule.interruptible = transition.interruptible;
}

} // namespace AE::Scene
