// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_snap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace AE::Editor {
namespace {

struct Candidate {
    bool found = false;
    float distance = 0.0F;
    /// What to add to the moving value, and the line it lands on.
    float offset = 0.0F;
    float line = 0.0F;
    /// The target's extent on the other axis, for the guide.
    float otherFrom = 0.0F;
    float otherTo = 0.0F;
};

/// The three lines of a span: start, middle, end.
[[nodiscard]] std::array<float, 3> Lines(const float start, const float size) {
    return {start, start + size * 0.5F, start + size};
}

void Consider(Candidate& best, const float movingLine, const float targetLine, const float threshold, const float otherFrom,
              const float otherTo) {
    const float distance = std::fabs(targetLine - movingLine);
    if (distance > threshold || (best.found && distance >= best.distance)) {
        return;
    }
    best.found = true;
    best.distance = distance;
    best.offset = targetLine - movingLine;
    best.line = targetLine;
    best.otherFrom = otherFrom;
    best.otherTo = otherTo;
}

/// The nearest line of `targets` and `canvas` to any of `movingLines` on one axis (x when
/// `horizontal`, else y).
[[nodiscard]] Candidate Nearest(const std::array<float, 3>& movingLines, const bool xAxis, std::span<const prism::Rect> targets,
                                const prism::Rect& canvas, const float threshold) {
    Candidate best;
    const auto scan = [&](const prism::Rect& target) {
        const std::array<float, 3> lines = xAxis ? Lines(target.x, target.w) : Lines(target.y, target.h);
        const float from = xAxis ? target.y : target.x;
        const float to = xAxis ? target.bottom() : target.right();
        for (const float moving : movingLines) {
            for (const float line : lines) {
                Consider(best, moving, line, threshold, from, to);
            }
        }
    };
    for (const prism::Rect& target : targets) {
        scan(target);
    }
    scan(canvas);
    return best;
}

[[nodiscard]] float SnapToGrid(const float value, const float grid) {
    return std::round(value / grid) * grid;
}

} // namespace

WidgetSnapResult SnapMove(const prism::Rect& moving, const std::span<const prism::Rect> targets, const prism::Rect& canvas,
                          const WidgetSnapOptions& options) {
    WidgetSnapResult result;
    const bool widgets = options.threshold > 0.0F;
    const Candidate x = widgets ? Nearest(Lines(moving.x, moving.w), true, targets, canvas, options.threshold) : Candidate{};
    const Candidate y = widgets ? Nearest(Lines(moving.y, moving.h), false, targets, canvas, options.threshold) : Candidate{};
    if (x.found) {
        result.offset.x = x.offset;
        result.snappedX = true;
    } else if (options.grid > 0.0F) {
        result.offset.x = SnapToGrid(moving.x, options.grid) - moving.x;
    }
    if (y.found) {
        result.offset.y = y.offset;
        result.snappedY = true;
    } else if (options.grid > 0.0F) {
        result.offset.y = SnapToGrid(moving.y, options.grid) - moving.y;
    }
    const prism::Rect landed{moving.x + result.offset.x, moving.y + result.offset.y, moving.w, moving.h};
    if (x.found) {
        result.guides.push_back(WidgetSnapGuide{true, x.line, std::min(x.otherFrom, landed.y), std::max(x.otherTo, landed.bottom())});
    }
    if (y.found) {
        result.guides.push_back(WidgetSnapGuide{false, y.line, std::min(y.otherFrom, landed.x), std::max(y.otherTo, landed.right())});
    }
    return result;
}

prism::Rect SnapResize(const prism::Rect& rect, const unsigned edges, const std::span<const prism::Rect> targets,
                       const prism::Rect& canvas, const WidgetSnapOptions& options, std::vector<WidgetSnapGuide>* guides) {
    float left = rect.x;
    float top = rect.y;
    float right = rect.right();
    float bottom = rect.bottom();
    const bool widgets = options.threshold > 0.0F;
    // One edge: the nearest target line within the threshold, else the grid.
    const auto pull = [&](float& edge, const bool xAxis) {
        const Candidate near = widgets ? Nearest({edge, edge, edge}, xAxis, targets, canvas, options.threshold) : Candidate{};
        if (near.found) {
            edge += near.offset;
            if (guides != nullptr) {
                guides->push_back(WidgetSnapGuide{xAxis, near.line, near.otherFrom, near.otherTo});
            }
        } else if (options.grid > 0.0F) {
            edge = SnapToGrid(edge, options.grid);
        }
    };
    if ((edges & kEdgeLeft) != 0U) {
        pull(left, true);
    }
    if ((edges & kEdgeRight) != 0U) {
        pull(right, true);
    }
    if ((edges & kEdgeTop) != 0U) {
        pull(top, false);
    }
    if ((edges & kEdgeBottom) != 0U) {
        pull(bottom, false);
    }
    return prism::Rect{left, top, right - left, bottom - top};
}

} // namespace AE::Editor
