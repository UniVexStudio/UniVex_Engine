// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "entity.h"
#include "quaternion.h"
#include "rect.h"
#include "vector2.h"
#include "vector3.h"

namespace AE::Scene {

inline constexpr float kMinimumUIView3DSizePixels = 8.0F;
inline constexpr float kMaximumUIView3DSizePixels = 4096.0F;

/// A 3D View: a widget that shows the widget's own Stage live in 3D, lit, inside the UI - the hero
/// on a main menu, the item in an inventory. The Stage (floor, lights, props, a StageCamera and a
/// ModelSpot) is made in the Widget Editor's Stage tab, which exists once a 3D View is in the
/// widget. The runtime moves a copy of the Stage far from the level and renders it through its
/// StageCamera into this widget's rect; where nothing is drawn the background (or what is behind
/// the widget, at `backgroundAlpha` 0) shows through. The Stage is the view: what it holds is what
/// is shown. A widget with a 3D View but no Stage shows nothing.
/// Thread-safety: value type; trivially safe to copy/move.
struct UIView3DComponent final {
    Math::Rect rect{Math::Vector2{0.0F, 0.0F}, Math::Vector2{360.0F, 480.0F}};
    /// An entity asset (`.aeentity` or `.aeprefab`, as the project reads it) stood on the Stage's
    /// ModelSpot: a character, a weapon, a car ... Empty: the Stage alone.
    std::string assetPath;
    /// How the asset on the ModelSpot is turned, and how fast it keeps turning (0: still).
    float yawDegrees = 20.0F;
    float spinDegreesPerSecond = 20.0F;
    Math::Vector3 backgroundColor{0.05F, 0.06F, 0.08F};
    /// 0: nothing behind the asset (the UI and the game show through); 1: the background colour.
    float backgroundAlpha = 0.0F;
    /// No sky behind the stage: where nothing is drawn the UI and the game show through.
    bool transparentBackground = true;

    // ---- runtime, never saved: the stage the runtime made for it
    Entity stageRoot = kInvalidEntity;
    std::string stagedAssetPath;
    float spinYawDegrees = 0.0F;
    std::uint32_t stageSlot = 0U;
    /// The widget's Stage, moved onto this view's stage, and its StageCamera's view.
    Entity widgetStage = kInvalidEntity;
    bool stageCameraValid = false;
    Math::Vector3 stageCameraPosition{};
    Math::Quaternion stageCameraRotation{};
    float stageCameraFieldOfViewDegrees = 32.0F;
    /// The missing-Stage warning was given once for this view.
    bool missingStageReported = false;
    Math::Vector3 stageCameraLocalPosition{};
    Math::Quaternion stageCameraLocalRotation{};
};

/// The names a widget's Stage is found by: its root (a child of the widget's Canvas), the camera
/// a 3D View looks through, and the spot its asset stands on.
inline constexpr std::string_view kWidgetStageName = "Stage";
inline constexpr std::string_view kWidgetStageCameraName = "StageCamera";
inline constexpr std::string_view kWidgetModelSpotName = "ModelSpot";

[[nodiscard]] bool IsUIView3DComponentValid(const UIView3DComponent& component) noexcept;

/// Where stage `slot` stands: far below the level, out of every game camera's reach.
[[nodiscard]] Math::Vector3 UIView3DStagePosition(std::uint32_t slot) noexcept;

} // namespace AE::Scene
