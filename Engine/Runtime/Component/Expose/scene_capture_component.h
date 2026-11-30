// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <string>

namespace AE::Scene {

inline constexpr std::uint32_t kMinimumSceneCaptureSize = 16U;
inline constexpr std::uint32_t kMaximumSceneCaptureSize = 2048U;

/// Makes the entity's camera draw the scene into a picture of its own, which a material can show: a
/// scope's view, a mirror, a security monitor. The entity needs a Camera (lens, near and far planes) and sits
/// where the view is taken from; it is never the game's camera. A material graph's Texture Sample whose
/// texture slot is named `slotName` shows this picture.
/// Thread-safety: value type; trivially safe to copy/move.
struct SceneCaptureComponent final {
    bool enabled = true;
    /// The texture slot of a material graph this picture is shown in ("Scope", "Monitor" ...).
    std::string slotName = "Scope";
    std::uint32_t width = 512U;
    std::uint32_t height = 512U;
    /// No sky: where nothing is drawn the picture is see-through.
    bool transparentBackground = false;
};

[[nodiscard]] bool IsSceneCaptureComponentValid(const SceneCaptureComponent& component) noexcept;

} // namespace AE::Scene
