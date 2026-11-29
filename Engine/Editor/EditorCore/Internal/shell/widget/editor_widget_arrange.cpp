// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_arrange.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <vector>

namespace AE::Editor {

std::vector<prism::Vec2> AlignOffsets(const std::span<const prism::Rect> rects, const WidgetAlign align) {
    std::vector<prism::Vec2> offsets(rects.size());
    if (rects.size() < 2U) {
        return offsets;
    }
    float left = rects[0].x;
    float top = rects[0].y;
    float right = rects[0].right();
    float bottom = rects[0].bottom();
    for (const prism::Rect& r : rects) {
        left = std::min(left, r.x);
        top = std::min(top, r.y);
        right = std::max(right, r.right());
        bottom = std::max(bottom, r.bottom());
    }
    for (std::size_t i = 0U; i < rects.size(); ++i) {
        const prism::Rect& r = rects[i];
        switch (align) {
            case WidgetAlign::Left:
                offsets[i].x = left - r.x;
                break;
            case WidgetAlign::HorizontalCentre:
                offsets[i].x = std::round((left + right) * 0.5F - (r.x + r.w * 0.5F));
                break;
            case WidgetAlign::Right:
                offsets[i].x = right - r.right();
                break;
            case WidgetAlign::Top:
                offsets[i].y = top - r.y;
                break;
            case WidgetAlign::VerticalCentre:
                offsets[i].y = std::round((top + bottom) * 0.5F - (r.y + r.h * 0.5F));
                break;
            case WidgetAlign::Bottom:
                offsets[i].y = bottom - r.bottom();
                break;
        }
    }
    return offsets;
}

std::vector<prism::Vec2> DistributeOffsets(const std::span<const prism::Rect> rects, const bool horizontal) {
    std::vector<prism::Vec2> offsets(rects.size());
    if (rects.size() < 3U) {
        return offsets;
    }
    const auto start = [&](const prism::Rect& r) { return horizontal ? r.x : r.y; };
    const auto size = [&](const prism::Rect& r) { return horizontal ? r.w : r.h; };
    std::vector<std::size_t> order(rects.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) { return start(rects[a]) < start(rects[b]); });
    const prism::Rect& first = rects[order.front()];
    const prism::Rect& last = rects[order.back()];
    float occupied = 0.0F;
    for (const prism::Rect& r : rects) {
        occupied += size(r);
    }
    const float span = (start(last) + size(last)) - start(first);
    const int gaps = static_cast<int>(rects.size()) - 1;
    const int totalGap = static_cast<int>(std::lround(span - occupied));
    // Whole pixels: every gap gets the floor, the first `remainder` gaps one more.
    const int base = totalGap / gaps;
    const int remainder = totalGap - base * gaps;
    float cursor = start(first) + size(first);
    for (std::size_t k = 1U; k + 1U < order.size(); ++k) {
        const int gap = base + (static_cast<int>(k) - 1 < remainder ? 1 : 0);
        const prism::Rect& r = rects[order[k]];
        const float target = cursor + static_cast<float>(gap);
        (horizontal ? offsets[order[k]].x : offsets[order[k]].y) = target - start(r);
        cursor = target + size(r);
    }
    return offsets;
}

std::vector<prism::Rect> ScaleRectsAbout(const std::span<const prism::Rect> rects, const prism::Vec2 anchor, const float scaleX,
                                         const float scaleY, const float minimumSize) {
    std::vector<prism::Rect> scaled;
    scaled.reserve(rects.size());
    for (const prism::Rect& r : rects) {
        prism::Rect next{anchor.x + (r.x - anchor.x) * scaleX, anchor.y + (r.y - anchor.y) * scaleY, r.w * scaleX, r.h * scaleY};
        next = prism::Rect{std::round(next.x), std::round(next.y), std::max(minimumSize, std::round(next.w)), std::max(minimumSize, std::round(next.h))};
        scaled.push_back(next);
    }
    return scaled;
}

std::vector<std::size_t> RectsTouching(const std::span<const prism::Rect> rects, const prism::Rect& marquee) {
    std::vector<std::size_t> touched;
    for (std::size_t i = 0U; i < rects.size(); ++i) {
        const prism::Rect& r = rects[i];
        if (r.x < marquee.right() && r.right() > marquee.x && r.y < marquee.bottom() && r.bottom() > marquee.y) {
            touched.push_back(i);
        }
    }
    return touched;
}

} // namespace AE::Editor
