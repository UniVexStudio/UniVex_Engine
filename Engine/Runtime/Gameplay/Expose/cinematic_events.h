// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "entity.h"

#include <string>

namespace AE::Gameplay {

/// Queued whenever a playing cinematic's playhead passes an event key: which shot, which key.
struct CinematicEventFired final {
    Scene::Entity cinematic = Scene::kInvalidEntity;
    std::string eventId;
    double timeSeconds = 0.0;

    [[nodiscard]] bool operator==(const CinematicEventFired&) const = default;
};

} // namespace AE::Gameplay
