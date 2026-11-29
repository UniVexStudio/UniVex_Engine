// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_safe_zone.h"

#include <algorithm>
#include <cmath>

namespace AE::Editor {

prism::Rect SafeZoneRect(const WidgetSafeZone zone, const float width, const float height) {
    const float w = std::max(0.0F, width);
    const float h = std::max(0.0F, height);
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    switch (zone) {
        case WidgetSafeZone::Off:
            break;
        case WidgetSafeZone::Television:
            left = right = w * 0.05F;
            top = bottom = h * 0.05F;
            break;
        case WidgetSafeZone::PhoneLandscape:
            // The cut-out and the rounded corners sit on the short sides; the gesture bar at the bottom.
            left = right = std::min(w, h) * 0.085F;
            bottom = h * 0.04F;
            break;
        case WidgetSafeZone::PhonePortrait:
            top = h * 0.045F;
            bottom = h * 0.03F;
            break;
    }
    return prism::Rect{std::round(left), std::round(top), std::max(0.0F, w - std::round(left) - std::round(right)),
                       std::max(0.0F, h - std::round(top) - std::round(bottom))};
}

const char* SafeZoneName(const WidgetSafeZone zone) noexcept {
    switch (zone) {
        case WidgetSafeZone::Off: return "Off";
        case WidgetSafeZone::Television: return "Television (90%)";
        case WidgetSafeZone::PhoneLandscape: return "Phone, landscape (cut-out and corners)";
        case WidgetSafeZone::PhonePortrait: return "Phone, portrait (cut-out and gesture bar)";
    }
    return "";
}

} // namespace AE::Editor
