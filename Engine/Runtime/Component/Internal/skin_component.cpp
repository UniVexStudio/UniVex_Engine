// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "skin_component.h"

namespace AE::Scene {

[[nodiscard]] bool IsSkinComponentValid(const SkinComponent& skin) noexcept {
    return skin.bindCount == static_cast<std::uint32_t>(skin.boneBinds.size());
}

} // namespace AE::Scene
