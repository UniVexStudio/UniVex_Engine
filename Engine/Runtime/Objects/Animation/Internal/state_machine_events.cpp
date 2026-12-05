// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "state_machine_events.h"

#include <algorithm>

namespace AE::Scene {

const AnimationStateSettings& AnimationStateSettingsOf(const AnimationGraphNode& machine,
                                                         const std::uint32_t state) noexcept {
    static const AnimationStateSettings plain{};
    return state < machine.stateSettings.size() ? machine.stateSettings[state] : plain;
}

std::size_t RunAnimationStateEvents(const AnimationGraphNode& machine, const std::uint32_t state,
                                    const AnimationStateEventWhen when, std::vector<AnimationParameter>& parameters) {
    std::size_t applied = 0U;
    for (const AnimationStateEvent& event : AnimationStateSettingsOf(machine, state).events) {
        if (event.when != when || event.parameter.empty()) {
            continue;
        }
        const auto found = std::ranges::find(parameters, event.parameter, &AnimationParameter::name);
        if (found == parameters.end() || found->type == AnimationParameterType::Vector3) {
            continue;
        }
        switch (event.action) {
            case AnimationStateEventAction::SetFloat:
                found->value = event.value;
                break;
            case AnimationStateEventAction::SetBool:
                found->value = event.value >= 0.5F ? 1.0F : 0.0F;
                break;
            case AnimationStateEventAction::Fire:
                found->value = 1.0F;
                break;
        }
        ++applied;
    }
    return applied;
}

} // namespace AE::Scene
