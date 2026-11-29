// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Core.h"

#include <span>
#include <vector>

namespace AE::Editor {

enum class WidgetAlign {
    Left,
    HorizontalCentre,
    Right,
    Top,
    VerticalCentre,
    Bottom,
};

/// How far each rectangle moves (design pixels, same order) to line up with the edge or centre of
/// the box that holds them all. Only the aligned axis moves. Fewer than two rectangles: no move.
[[nodiscard]] std::vector<prism::Vec2> AlignOffsets(std::span<const prism::Rect> rects, WidgetAlign align);

/// How far each rectangle moves to spread them with equal gaps between neighbours, the first and
/// last (by position on the axis) staying where they are. Fewer than three: no move. The gaps are
/// whole pixels, so the remainder of an odd total goes one pixel at a time to the first gaps.
[[nodiscard]] std::vector<prism::Vec2> DistributeOffsets(std::span<const prism::Rect> rects, bool horizontal);

/// The rectangles scaled about `anchor` (design pixels): each position moves away from or towards
/// it by `scaleX` / `scaleY`, and each size grows or shrinks by the same. No size goes below
/// `minimumSize`. What resizing a group of widgets by its outer handle does to each of them.
[[nodiscard]] std::vector<prism::Rect> ScaleRectsAbout(std::span<const prism::Rect> rects, prism::Vec2 anchor, float scaleX, float scaleY,
                                                       float minimumSize);

/// The indices of the rectangles a marquee touches (any overlap), in order.
[[nodiscard]] std::vector<std::size_t> RectsTouching(std::span<const prism::Rect> rects, const prism::Rect& marquee);

} // namespace AE::Editor
