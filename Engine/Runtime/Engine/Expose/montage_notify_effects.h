// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "entity.h"
#include "motion_montage.h"
#include "motion_montage_asset.h"

namespace AE::Core {

/// Carries out what the notifies of a playing montage do - the effect a hit notify plays on a hand,
/// the sound a footstep makes, the shake of a landing - from the events the montage raised.
///
/// A notify (an instant) acts once when it is passed. A notify state acts over its window: an effect
/// starts at its begin and is stopped at its end, and also when the montage stops, starts blending
/// out, is replaced by another, or its object goes away, so an effect tied to a pose never outlives
/// the pose. The other kinds act once, at the state's begin.
///
/// What the actions need from the engine (starting an effect on the right bone, playing a sound,
/// shaking the view) comes in through `Host`, which keeps this a plain, testable piece with no
/// engine behind it.
class MontageNotifyEffects final {
public:
    struct Host final {
        /// Starts the effect of a Vfx action; the id it answers, 0 when it could not start.
        std::function<std::int64_t(const Asset::MontageNotifyAction& action)> startEffect;
        /// Stops an effect started above emitting (what is in the air finishes).
        std::function<void(std::int64_t effect)> stopEffect;
        std::function<void(const Asset::MontageNotifyAction& action)> playSound;
        std::function<void(const Asset::MontageNotifyAction& action)> shakeCamera;
    };

    /// Carries out the actions of the events `player`'s montage raised this frame, in order.
    void Run(Scene::Entity player, std::span<const Scene::MontageEvent> events, const Host& host);

    /// Stops every effect a notify state of `player` still holds.
    void StopStates(Scene::Entity player, const Host& host);

    /// Drops `player`'s bookkeeping without stopping anything (its object is gone, and with it the
    /// effects that rode it).
    void Forget(Scene::Entity player) { m_held.erase(player); }

    /// Forgets the players for which `isAlive` answers false.
    void Prune(const std::function<bool(Scene::Entity)>& isAlive);

    void Clear() noexcept { m_held.clear(); }

    /// How many effects `player`'s notify states hold now.
    [[nodiscard]] std::size_t HeldCount(Scene::Entity player) const noexcept;

private:
    /// Per player: (notify state index, effect id).
    std::unordered_map<Scene::Entity, std::vector<std::pair<std::int32_t, std::int64_t>>> m_held;
};

} // namespace AE::Core
