// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>

#include "rect.h"
#include "vector2.h"

namespace AE::Scene {

/// Pins a widget's rect to its parent: each frame, before the stack/grid pass, the anchor pass
/// resolves `rect` from normalized `anchorMin`/`anchorMax` within the parent rect plus pixel
/// `offsetMin`/`offsetMax` margins (resolvedMin = parentMin + anchorMin * parentSize + offsetMin,
/// likewise for max; negative sizes clamp to zero per axis). Texts take the resolved minimum as
/// positionPixels and ignore the maximum - they have no size to stretch.
///
/// The parent rect comes from a hierarchy parent carrying a container, button, or image rect (in
/// that priority); anything else - no parent, a dead parent, a text or bare-entity parent -
/// anchors against the viewport itself. Anchor values outside [0, 1] are deliberate overflow,
/// not an error: (1, 1)-(1, 1) with negative offsets is how a fixed-size widget pins to the
/// bottom-right corner and follows resizes.
///
/// Adding this component re-resolves the rect: the default is full-stretch (min (0, 0), max
/// (1, 1), zero margins), so a fresh anchor fills its parent. Container children resolve their
/// anchors too, but the stack/grid pass then overwrites their positions - for those widgets the
/// anchors contribute size and the container contributes position. Persistence rides the
/// metadata-driven serializer alongside the layout container.
struct UIAnchorComponent final {
    Math::Vector2 anchorMin{0.0F, 0.0F};
    Math::Vector2 anchorMax{1.0F, 1.0F};
    Math::Vector2 offsetMin{0.0F, 0.0F};
    Math::Vector2 offsetMax{0.0F, 0.0F};

    [[nodiscard]] bool operator==(const UIAnchorComponent&) const = default;
};

/// All four corners finite. Out-of-range anchors validate: overflow is a feature.
[[nodiscard]] bool IsUIAnchorComponentValid(const UIAnchorComponent& value) noexcept;

/// Replaces non-finite anchor/offset fields with default full-stretch `(0,0)->(1,1)` values.
[[nodiscard]] UIAnchorComponent SanitizeUIAnchorComponent(
    const UIAnchorComponent& value) noexcept;

/// True when `anchorMin != anchorMax` along either X or Y (stretches with parent resize).
[[nodiscard]] bool IsUIAnchorStretching(const UIAnchorComponent& value) noexcept;

/// Resolves the anchored rectangle inside `parentRect` using `anchorMin/Max` and `offsetMin/Max`.
[[nodiscard]] Math::Rect ResolveUIAnchoredRect(const UIAnchorComponent& value,
                                                     const Math::Rect& parentRect) noexcept;

/// Resolves the top-left anchored position (used by point-anchored widgets such as `UITextComponent`).
[[nodiscard]] Math::Vector2 ResolveUIAnchoredPosition(
    const UIAnchorComponent& value, const Math::Rect& parentRect) noexcept;

/// The usual places a widget is pinned to its parent, as a layout tool lists them: a corner, an
/// edge, the middle, a stretch along one side, or the whole parent.
enum class UIAnchorPreset : std::uint8_t {
    TopLeft,
    Top,
    TopRight,
    Left,
    Centre,
    Right,
    BottomLeft,
    Bottom,
    BottomRight,
    /// Stretched across the parent's width, pinned to the top, middle or bottom.
    StretchTop,
    StretchMiddle,
    StretchBottom,
    /// Stretched down the parent's height, pinned to the left, middle or right.
    StretchLeft,
    StretchCentre,
    StretchRight,
    /// The whole parent, with the margins the widget has now.
    StretchAll,
};

/// The anchor for `preset` that leaves a widget at `rect` (so choosing a preset does not move it):
/// `ResolveUIAnchoredRect(MakeUIAnchorForPreset(p, rect, parent), parent)` is `rect` again. The
/// anchors are the preset's; the offsets are what is left between them and `rect`.
[[nodiscard]] UIAnchorComponent MakeUIAnchorForPreset(UIAnchorPreset preset, const Math::Rect& rect,
                                                      const Math::Rect& parentRect) noexcept;

/// A short name for a preset ("Top left", "Stretch across, middle" ...), for menus and tooltips.
[[nodiscard]] const char* UIAnchorPresetName(UIAnchorPreset preset) noexcept;

} // namespace AE::Scene
