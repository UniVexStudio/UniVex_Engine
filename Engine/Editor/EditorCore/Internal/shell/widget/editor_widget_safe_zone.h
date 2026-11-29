// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Core.h"

namespace AE::Editor {

/// An area of the screen a screen may cover but important widgets should stay inside: a TV's
/// overscan, a phone's notch and rounded corners, the system gesture bar. A guide for the author,
/// shown over the Designer's canvas; it changes nothing in the widget.
enum class WidgetSafeZone {
    Off,
    /// 90% of the width and height, centred: the "title safe" area of a TV.
    Television,
    /// Landscape phone with a camera cut-out and rounded corners: room kept on the left and right.
    PhoneLandscape,
    /// Portrait phone: room kept at the top (cut-out, status) and the bottom (gesture bar).
    PhonePortrait,
};

/// The safe rectangle inside a `width` x `height` screen (design pixels); the whole screen for Off.
[[nodiscard]] prism::Rect SafeZoneRect(WidgetSafeZone zone, float width, float height);

[[nodiscard]] const char* SafeZoneName(WidgetSafeZone zone) noexcept;

} // namespace AE::Editor
