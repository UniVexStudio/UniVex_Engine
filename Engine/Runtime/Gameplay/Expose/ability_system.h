// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "gameplay_tags.h"

namespace AE::Scene {

struct GameplayAbilityDef final {
    std::string abilityId;
    float resourceCost = 0.0F;
    float cooldownSeconds = 0.0F;
    float activeDurationSeconds = 0.0F;
    std::vector<std::string> requiredTags;
    std::vector<std::string> blockedTags;
    std::vector<std::string> grantedWhileActiveTags;
};

struct ActiveAbilityState final {
    std::string abilityId;
    float remainingDuration = 0.0F;
    float remainingCooldown = 0.0F;
};

struct AbilitySystemComponent final {
    float resource = 100.0F;
    float maxResource = 100.0F;
    std::vector<GameplayAbilityDef> abilities;
    std::vector<ActiveAbilityState> states;
};

/// Attempts to activate `abilityId` on `system` with tag gating (`tags`), resource cost,
/// and cooldown checks. Grants active tags while the ability is running.
[[nodiscard]] bool TryActivateAbility(AbilitySystemComponent& system,
                                      GameplayTagComponent& tags,
                                      std::string_view abilityId);

/// Advances active ability durations and cooldown timers, revoking granted tags on completion.
void TickAbilitySystem(AbilitySystemComponent& system,
                       GameplayTagComponent& tags,
                       float deltaTimeSeconds);

} // namespace AE::Scene
