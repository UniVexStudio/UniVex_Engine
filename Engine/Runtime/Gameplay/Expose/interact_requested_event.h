// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "entity.h"

namespace AE::Gameplay {

struct InteractRequestedEvent final {
    Scene::Entity interactor = Scene::kInvalidEntity;
    Scene::Entity area = Scene::kInvalidEntity;

    [[nodiscard]] bool operator==(const InteractRequestedEvent&) const noexcept = default;
};

} // namespace AE::Gameplay
