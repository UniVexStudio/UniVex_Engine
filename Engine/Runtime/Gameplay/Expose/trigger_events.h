// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>

#include "entity.h"

namespace AE::Gameplay {

struct TriggerFiredEvent final {
    Scene::Entity trigger = Scene::kInvalidEntity;
    Scene::Entity interactor = Scene::kInvalidEntity;
    std::uint32_t firedCount = 0U;

    [[nodiscard]] bool operator==(const TriggerFiredEvent&) const noexcept = default;
};

} // namespace AE::Gameplay
