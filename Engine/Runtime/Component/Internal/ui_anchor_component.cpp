// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ui_anchor_component.h"

#include <algorithm>
#include <cmath>

namespace AE::Scene {

bool IsUIAnchorComponentValid(const UIAnchorComponent& value) noexcept {
    return std::isfinite(value.anchorMin.x) && std::isfinite(value.anchorMin.y) &&
           std::isfinite(value.anchorMax.x) && std::isfinite(value.anchorMax.y) &&
           std::isfinite(value.offsetMin.x) && std::isfinite(value.offsetMin.y) &&
           std::isfinite(value.offsetMax.x) && std::isfinite(value.offsetMax.y);
}

UIAnchorComponent SanitizeUIAnchorComponent(const UIAnchorComponent& value) noexcept {
    if (IsUIAnchorComponentValid(value)) {
        return value;
    }
    return UIAnchorComponent{
        .anchorMin = Math::IsFinite(value.anchorMin) ? value.anchorMin
                                                        : Math::Vector2{0.0F, 0.0F},
        .anchorMax = Math::IsFinite(value.anchorMax) ? value.anchorMax
                                                        : Math::Vector2{1.0F, 1.0F},
        .offsetMin = Math::IsFinite(value.offsetMin) ? value.offsetMin
                                                        : Math::Vector2{0.0F, 0.0F},
        .offsetMax = Math::IsFinite(value.offsetMax) ? value.offsetMax
                                                        : Math::Vector2{0.0F, 0.0F},
    };
}

bool IsUIAnchorStretching(const UIAnchorComponent& value) noexcept {
    return value.anchorMin.x != value.anchorMax.x || value.anchorMin.y != value.anchorMax.y;
}

Math::Rect ResolveUIAnchoredRect(const UIAnchorComponent& value,
                                       const Math::Rect& parentRect) noexcept {
    if (!IsUIAnchorComponentValid(value) || !Math::IsFinite(parentRect)) {
        return Math::Rect{};
    }
    const Math::Vector2 parentSize{
        std::max(0.0F, parentRect.size.x),
        std::max(0.0F, parentRect.size.y),
    };
    const Math::Vector2 resolvedMin{
        parentRect.position.x + value.anchorMin.x * parentSize.x + value.offsetMin.x,
        parentRect.position.y + value.anchorMin.y * parentSize.y + value.offsetMin.y,
    };
    const Math::Vector2 resolvedMax{
        parentRect.position.x + value.anchorMax.x * parentSize.x + value.offsetMax.x,
        parentRect.position.y + value.anchorMax.y * parentSize.y + value.offsetMax.y,
    };
    return Math::Rect{
        .position = resolvedMin,
        .size = Math::Vector2{
            std::max(0.0F, resolvedMax.x - resolvedMin.x),
            std::max(0.0F, resolvedMax.y - resolvedMin.y),
        },
    };
}

Math::Vector2 ResolveUIAnchoredPosition(const UIAnchorComponent& value,
                                              const Math::Rect& parentRect) noexcept {
    return ResolveUIAnchoredRect(value, parentRect).position;
}

UIAnchorComponent MakeUIAnchorForPreset(const UIAnchorPreset preset, const Math::Rect& rect, const Math::Rect& parentRect) noexcept {
    // Where each axis is pinned: 0 start, 0.5 middle, 1 end, or stretched from 0 to 1.
    struct Axis {
        float min;
        float max;
    };
    Axis horizontal{0.0F, 0.0F};
    Axis vertical{0.0F, 0.0F};
    switch (preset) {
        case UIAnchorPreset::TopLeft: horizontal = {0.0F, 0.0F}; vertical = {0.0F, 0.0F}; break;
        case UIAnchorPreset::Top: horizontal = {0.5F, 0.5F}; vertical = {0.0F, 0.0F}; break;
        case UIAnchorPreset::TopRight: horizontal = {1.0F, 1.0F}; vertical = {0.0F, 0.0F}; break;
        case UIAnchorPreset::Left: horizontal = {0.0F, 0.0F}; vertical = {0.5F, 0.5F}; break;
        case UIAnchorPreset::Centre: horizontal = {0.5F, 0.5F}; vertical = {0.5F, 0.5F}; break;
        case UIAnchorPreset::Right: horizontal = {1.0F, 1.0F}; vertical = {0.5F, 0.5F}; break;
        case UIAnchorPreset::BottomLeft: horizontal = {0.0F, 0.0F}; vertical = {1.0F, 1.0F}; break;
        case UIAnchorPreset::Bottom: horizontal = {0.5F, 0.5F}; vertical = {1.0F, 1.0F}; break;
        case UIAnchorPreset::BottomRight: horizontal = {1.0F, 1.0F}; vertical = {1.0F, 1.0F}; break;
        case UIAnchorPreset::StretchTop: horizontal = {0.0F, 1.0F}; vertical = {0.0F, 0.0F}; break;
        case UIAnchorPreset::StretchMiddle: horizontal = {0.0F, 1.0F}; vertical = {0.5F, 0.5F}; break;
        case UIAnchorPreset::StretchBottom: horizontal = {0.0F, 1.0F}; vertical = {1.0F, 1.0F}; break;
        case UIAnchorPreset::StretchLeft: horizontal = {0.0F, 0.0F}; vertical = {0.0F, 1.0F}; break;
        case UIAnchorPreset::StretchCentre: horizontal = {0.5F, 0.5F}; vertical = {0.0F, 1.0F}; break;
        case UIAnchorPreset::StretchRight: horizontal = {1.0F, 1.0F}; vertical = {0.0F, 1.0F}; break;
        case UIAnchorPreset::StretchAll: horizontal = {0.0F, 1.0F}; vertical = {0.0F, 1.0F}; break;
    }
    const Math::Vector2 parentSize{std::max(0.0F, parentRect.size.x), std::max(0.0F, parentRect.size.y)};
    UIAnchorComponent anchor;
    anchor.anchorMin = Math::Vector2{horizontal.min, vertical.min};
    anchor.anchorMax = Math::Vector2{horizontal.max, vertical.max};
    anchor.offsetMin = Math::Vector2{rect.position.x - (parentRect.position.x + horizontal.min * parentSize.x),
                                     rect.position.y - (parentRect.position.y + vertical.min * parentSize.y)};
    anchor.offsetMax = Math::Vector2{rect.position.x + rect.size.x - (parentRect.position.x + horizontal.max * parentSize.x),
                                     rect.position.y + rect.size.y - (parentRect.position.y + vertical.max * parentSize.y)};
    return anchor;
}

const char* UIAnchorPresetName(const UIAnchorPreset preset) noexcept {
    switch (preset) {
        case UIAnchorPreset::TopLeft: return "Top left";
        case UIAnchorPreset::Top: return "Top";
        case UIAnchorPreset::TopRight: return "Top right";
        case UIAnchorPreset::Left: return "Left";
        case UIAnchorPreset::Centre: return "Centre";
        case UIAnchorPreset::Right: return "Right";
        case UIAnchorPreset::BottomLeft: return "Bottom left";
        case UIAnchorPreset::Bottom: return "Bottom";
        case UIAnchorPreset::BottomRight: return "Bottom right";
        case UIAnchorPreset::StretchTop: return "Stretch across, top";
        case UIAnchorPreset::StretchMiddle: return "Stretch across, middle";
        case UIAnchorPreset::StretchBottom: return "Stretch across, bottom";
        case UIAnchorPreset::StretchLeft: return "Stretch down, left";
        case UIAnchorPreset::StretchCentre: return "Stretch down, centre";
        case UIAnchorPreset::StretchRight: return "Stretch down, right";
        case UIAnchorPreset::StretchAll: return "Stretch to fill";
    }
    return "";
}

} // namespace AE::Scene
