// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ability_system.h"

#include <gtest/gtest.h>

namespace AE::Scene::Tests {
namespace {

TEST(AbilitySystemTest, HierarchicalTagGatingCostsAndCooldownsWork) {
    GameplayTagComponent tags;
    ASSERT_TRUE(AddGameplayTag(tags, "Status.Buff.Haste"));
    EXPECT_TRUE(HasGameplayTag(tags, "Status.Buff"));
    EXPECT_TRUE(HasGameplayTag(tags, "Status"));

    AbilitySystemComponent gas;
    gas.resource = 50.0F;
    gas.abilities.push_back(GameplayAbilityDef{
        "Dash",
        20.0F,
        2.0F,
        0.5F,
        {"Status.Buff"},
        {"Status.Debuff"},
        {"State.Dashing"},
    });

    ASSERT_TRUE(TryActivateAbility(gas, tags, "Dash"));
    EXPECT_FLOAT_EQ(gas.resource, 30.0F);
    EXPECT_TRUE(HasGameplayTag(tags, "State.Dashing"));
    // Cooldown + active blocks immediate re-cast.
    EXPECT_FALSE(TryActivateAbility(gas, tags, "Dash"));

    // After 0.6s: duration expires (tag removed), cooldown still active (1.4s left).
    TickAbilitySystem(gas, tags, 0.6F);
    EXPECT_FALSE(HasGameplayTag(tags, "State.Dashing"));
    EXPECT_FALSE(TryActivateAbility(gas, tags, "Dash"));

    // After another 1.5s: cooldown finished, re-cast succeeds.
    TickAbilitySystem(gas, tags, 1.5F);
    EXPECT_TRUE(TryActivateAbility(gas, tags, "Dash"));
    EXPECT_FLOAT_EQ(gas.resource, 10.0F);

    // Adding a hierarchical debuff blocks activation via "Status.Debuff".
    TickAbilitySystem(gas, tags, 3.0F);
    ASSERT_TRUE(AddGameplayTag(tags, "Status.Debuff.Stun"));
    EXPECT_FALSE(TryActivateAbility(gas, tags, "Dash"));
}

} // namespace
} // namespace AE::Scene::Tests
