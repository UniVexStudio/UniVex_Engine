// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ability_system.h"

#include <algorithm>
#include <utility>

namespace AE::Scene {
namespace {

[[nodiscard]] const GameplayAbilityDef* FindAbilityDef(const AbilitySystemComponent& system,
                                                       const std::string_view id) noexcept {
    for (const GameplayAbilityDef& def : system.abilities) {
        if (def.abilityId == id) {
            return &def;
        }
    }
    return nullptr;
}

[[nodiscard]] ActiveAbilityState& FindOrCreateState(AbilitySystemComponent& system,
                                                    const std::string_view id) {
    for (ActiveAbilityState& s : system.states) {
        if (s.abilityId == id) {
            return s;
        }
    }
    system.states.push_back(ActiveAbilityState{std::string(id), 0.0F, 0.0F});
    return system.states.back();
}

} // namespace

bool TryActivateAbility(AbilitySystemComponent& system,
                        GameplayTagComponent& tags,
                        const std::string_view abilityId) {
    const GameplayAbilityDef* const def = FindAbilityDef(system, abilityId);
    if (def == nullptr) {
        return false;
    }
    ActiveAbilityState& state = FindOrCreateState(system, abilityId);
    if (state.remainingCooldown > 0.0F || state.remainingDuration > 0.0F) {
        return false;
    }
    if (system.resource < def->resourceCost) {
        return false;
    }
    for (const std::string& req : def->requiredTags) {
        if (!HasGameplayTag(tags, req)) {
            return false;
        }
    }
    for (const std::string& blk : def->blockedTags) {
        if (HasGameplayTag(tags, blk)) {
            return false;
        }
    }

    system.resource = std::max(0.0F, system.resource - def->resourceCost);
    state.remainingCooldown = std::max(0.0F, def->cooldownSeconds);
    state.remainingDuration = std::max(0.0F, def->activeDurationSeconds);
    if (state.remainingDuration > 0.0F) {
        for (const std::string& granted : def->grantedWhileActiveTags) {
            static_cast<void>(AddGameplayTag(tags, granted));
        }
    }
    return true;
}

void TickAbilitySystem(AbilitySystemComponent& system,
                       GameplayTagComponent& tags,
                       const float deltaTimeSeconds) {
    if (deltaTimeSeconds <= 0.0F) {
        return;
    }
    for (ActiveAbilityState& state : system.states) {
        if (state.remainingCooldown > 0.0F) {
            state.remainingCooldown = std::max(0.0F, state.remainingCooldown - deltaTimeSeconds);
        }
        if (state.remainingDuration > 0.0F) {
            state.remainingDuration = std::max(0.0F, state.remainingDuration - deltaTimeSeconds);
            if (state.remainingDuration == 0.0F) {
                if (const GameplayAbilityDef* const def = FindAbilityDef(system, state.abilityId)) {
                    for (const std::string& granted : def->grantedWhileActiveTags) {
                        static_cast<void>(RemoveGameplayTag(tags, granted));
                    }
                }
            }
        }
    }
}

} // namespace AE::Scene
