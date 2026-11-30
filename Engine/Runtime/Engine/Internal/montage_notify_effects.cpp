// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "montage_notify_effects.h"

#include <algorithm>

namespace AE::Core {

namespace {

/// An action acting once: an instant notify's, or a notify state's at its begin for the kinds that
/// do not last.
void ActOnce(const Asset::MontageNotifyAction& action, const MontageNotifyEffects::Host& host) {
    switch (action.kind) {
        case Asset::MontageNotifyKind::Vfx:
            if (host.startEffect) {
                static_cast<void>(host.startEffect(action));
            }
            break;
        case Asset::MontageNotifyKind::Sound:
            if (host.playSound) {
                host.playSound(action);
            }
            break;
        case Asset::MontageNotifyKind::CameraShake:
            if (host.shakeCamera) {
                host.shakeCamera(action);
            }
            break;
        case Asset::MontageNotifyKind::Event:
            break;
    }
}

} // namespace

void MontageNotifyEffects::Run(const Scene::Entity player, const std::span<const Scene::MontageEvent> events,
                               const Host& host) {
    for (const Scene::MontageEvent& event : events) {
        switch (event.kind) {
            case Scene::MontageEvent::Kind::Notify:
                ActOnce(event.action, host);
                break;
            case Scene::MontageEvent::Kind::NotifyBegin:
                if (event.action.kind == Asset::MontageNotifyKind::Vfx) {
                    // Held until the state ends; a begin without its end (a restart) never leaks one.
                    if (host.startEffect) {
                        const std::int64_t effect = host.startEffect(event.action);
                        if (effect != 0) {
                            m_held[player].emplace_back(event.stateIndex, effect);
                        }
                    }
                } else {
                    ActOnce(event.action, host);
                }
                break;
            case Scene::MontageEvent::Kind::NotifyEnd: {
                const auto held = m_held.find(player);
                if (held == m_held.end()) {
                    break;
                }
                auto& entries = held->second;
                const auto it = std::find_if(entries.begin(), entries.end(), [&event](const auto& entry) {
                    return entry.first == event.stateIndex;
                });
                if (it != entries.end()) {
                    if (host.stopEffect) {
                        host.stopEffect(it->second);
                    }
                    entries.erase(it);
                }
                if (entries.empty()) {
                    m_held.erase(held);
                }
                break;
            }
            case Scene::MontageEvent::Kind::Ended:
                StopStates(player, host);
                break;
        }
    }
}

void MontageNotifyEffects::StopStates(const Scene::Entity player, const Host& host) {
    const auto held = m_held.find(player);
    if (held == m_held.end()) {
        return;
    }
    if (host.stopEffect) {
        for (const auto& entry : held->second) {
            host.stopEffect(entry.second);
        }
    }
    m_held.erase(held);
}

void MontageNotifyEffects::Prune(const std::function<bool(Scene::Entity)>& isAlive) {
    for (auto it = m_held.begin(); it != m_held.end();) {
        it = isAlive(it->first) ? std::next(it) : m_held.erase(it);
    }
}

std::size_t MontageNotifyEffects::HeldCount(const Scene::Entity player) const noexcept {
    const auto held = m_held.find(player);
    return held == m_held.end() ? 0U : held->second.size();
}

} // namespace AE::Core
