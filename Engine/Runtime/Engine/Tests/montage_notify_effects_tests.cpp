// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "montage_notify_effects.h"

namespace AE::Core::Tests {
namespace {

using Asset::MontageNotifyAction;
using Asset::MontageNotifyKind;
using Scene::MontageEvent;

constexpr Scene::Entity kPlayer{1U, 1U};
constexpr Scene::Entity kOther{2U, 1U};

/// A host that records what it was asked and hands out effect ids 100, 101, ...
struct FakeHost final {
    std::vector<std::string> started;
    std::vector<std::int64_t> stopped;
    std::vector<std::string> sounds;
    std::vector<float> shakes;
    std::int64_t next = 100;
    bool canStart = true;

    [[nodiscard]] MontageNotifyEffects::Host Host() {
        MontageNotifyEffects::Host host;
        host.startEffect = [this](const MontageNotifyAction& action) -> std::int64_t {
            if (!canStart) {
                return 0;
            }
            started.push_back(action.asset);
            return next++;
        };
        host.stopEffect = [this](const std::int64_t effect) { stopped.push_back(effect); };
        host.playSound = [this](const MontageNotifyAction& action) { sounds.push_back(action.asset); };
        host.shakeCamera = [this](const MontageNotifyAction& action) { shakes.push_back(action.shakeStrength); };
        return host;
    }
};

[[nodiscard]] MontageNotifyAction Effect(const std::string& asset) {
    MontageNotifyAction action;
    action.kind = MontageNotifyKind::Vfx;
    action.asset = asset;
    return action;
}

[[nodiscard]] MontageEvent Instant(const MontageNotifyAction& action) {
    return MontageEvent{MontageEvent::Kind::Notify, "n", action, -1};
}
[[nodiscard]] MontageEvent Begin(const std::int32_t state, const MontageNotifyAction& action) {
    return MontageEvent{MontageEvent::Kind::NotifyBegin, "s", action, state};
}
[[nodiscard]] MontageEvent End(const std::int32_t state, const MontageNotifyAction& action) {
    return MontageEvent{MontageEvent::Kind::NotifyEnd, "s", action, state};
}

TEST(MontageNotifyEffectsTest, AnInstantNotifyActsOnceAndAnEventDoesNothing) {
    MontageNotifyEffects effects;
    FakeHost fake;
    MontageNotifyAction sound;
    sound.kind = MontageNotifyKind::Sound;
    sound.asset = "Sounds/Step.wav";
    MontageNotifyAction shake;
    shake.kind = MontageNotifyKind::CameraShake;
    shake.shakeStrength = 0.9F;
    const std::vector<MontageEvent> events = {Instant(Effect("Effects/Spark.aefx")), Instant(sound), Instant(shake),
                                              Instant(MontageNotifyAction{})};
    effects.Run(kPlayer, events, fake.Host());
    EXPECT_EQ(fake.started, std::vector<std::string>{"Effects/Spark.aefx"});
    EXPECT_EQ(fake.sounds, std::vector<std::string>{"Sounds/Step.wav"});
    ASSERT_EQ(fake.shakes.size(), 1U);
    EXPECT_FLOAT_EQ(fake.shakes[0], 0.9F);
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U) << "an instant's effect is not held: it plays out by itself";
    EXPECT_TRUE(fake.stopped.empty());
}

TEST(MontageNotifyEffectsTest, AnEffectStateStartsAtItsBeginAndStopsAtItsEnd) {
    MontageNotifyEffects effects;
    FakeHost fake;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    EXPECT_EQ(fake.started.size(), 1U);
    EXPECT_EQ(effects.HeldCount(kPlayer), 1U);
    EXPECT_TRUE(fake.stopped.empty()) << "still inside the window";

    effects.Run(kPlayer, std::vector<MontageEvent>{End(0, trail)}, fake.Host());
    EXPECT_EQ(fake.stopped, std::vector<std::int64_t>{100});
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
}

TEST(MontageNotifyEffectsTest, TwoStatesOfOneNameAreToldApartByTheirIndex) {
    MontageNotifyEffects effects;
    FakeHost fake;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail), Begin(1, Effect("Effects/Glow.aefx"))}, fake.Host());
    ASSERT_EQ(effects.HeldCount(kPlayer), 2U);
    effects.Run(kPlayer, std::vector<MontageEvent>{End(1, trail)}, fake.Host());
    EXPECT_EQ(fake.stopped, std::vector<std::int64_t>{101}) << "the second state's effect, not the first's";
    EXPECT_EQ(effects.HeldCount(kPlayer), 1U);
    effects.Run(kPlayer, std::vector<MontageEvent>{End(0, trail)}, fake.Host());
    EXPECT_EQ(fake.stopped, (std::vector<std::int64_t>{101, 100}));
}

TEST(MontageNotifyEffectsTest, AnEffectThatCouldNotStartIsNotHeldAndItsEndIsHarmless) {
    MontageNotifyEffects effects;
    FakeHost fake;
    fake.canStart = false;
    const MontageNotifyAction trail = Effect("Effects/Missing.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
    effects.Run(kPlayer, std::vector<MontageEvent>{End(0, trail), End(7, trail)}, fake.Host());
    EXPECT_TRUE(fake.stopped.empty());
}

TEST(MontageNotifyEffectsTest, TheOtherKindsOfAStateActOnceAtItsBegin) {
    MontageNotifyEffects effects;
    FakeHost fake;
    MontageNotifyAction sound;
    sound.kind = MontageNotifyKind::Sound;
    sound.asset = "Sounds/Whoosh.wav";
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, sound)}, fake.Host());
    effects.Run(kPlayer, std::vector<MontageEvent>{End(0, sound)}, fake.Host());
    EXPECT_EQ(fake.sounds, std::vector<std::string>{"Sounds/Whoosh.wav"}) << "once, at the begin, not again at the end";
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
}

TEST(MontageNotifyEffectsTest, TheMontageEndingStopsWhatItsStatesStillHold) {
    MontageNotifyEffects effects;
    FakeHost fake;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail), Begin(1, trail)}, fake.Host());
    effects.Run(kPlayer, std::vector<MontageEvent>{MontageEvent{MontageEvent::Kind::Ended, {}, {}, -1}}, fake.Host());
    EXPECT_EQ(fake.stopped, (std::vector<std::int64_t>{100, 101}));
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
}

TEST(MontageNotifyEffectsTest, StopStatesStopsOnePlayersEffectsOnly) {
    MontageNotifyEffects effects;
    FakeHost fake;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    effects.Run(kOther, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    effects.StopStates(kPlayer, fake.Host());
    EXPECT_EQ(fake.stopped, std::vector<std::int64_t>{100});
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
    EXPECT_EQ(effects.HeldCount(kOther), 1U);
    effects.StopStates(kPlayer, fake.Host());   // nothing held: nothing happens
    EXPECT_EQ(fake.stopped.size(), 1U);
}

TEST(MontageNotifyEffectsTest, APlayerThatIsGoneIsPrunedWithoutStoppingAnything) {
    MontageNotifyEffects effects;
    FakeHost fake;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    effects.Run(kPlayer, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    effects.Run(kOther, std::vector<MontageEvent>{Begin(0, trail)}, fake.Host());
    effects.Prune([](const Scene::Entity entity) { return entity == kOther; });
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
    EXPECT_EQ(effects.HeldCount(kOther), 1U);
    EXPECT_TRUE(fake.stopped.empty()) << "the effects rode the gone object: the engine stops them with it";
    effects.Clear();
    EXPECT_EQ(effects.HeldCount(kOther), 0U);
}

TEST(MontageNotifyEffectsTest, AnEmptyHostIsSkippedNotCrashed) {
    MontageNotifyEffects effects;
    const MontageNotifyAction trail = Effect("Effects/Trail.aefx");
    MontageNotifyAction sound;
    sound.kind = MontageNotifyKind::Sound;
    sound.asset = "Sounds/Step.wav";
    effects.Run(kPlayer, std::vector<MontageEvent>{Instant(trail), Begin(0, trail), Instant(sound), End(0, trail)},
                MontageNotifyEffects::Host{});
    EXPECT_EQ(effects.HeldCount(kPlayer), 0U);
}

} // namespace
} // namespace AE::Core::Tests
