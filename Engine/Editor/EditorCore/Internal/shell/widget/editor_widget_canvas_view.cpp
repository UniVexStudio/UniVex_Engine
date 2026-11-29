// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_canvas_view.h"

#include <algorithm>
#include <cmath>

namespace AE::Editor {

float WidgetCanvasView::FitZoom(const prism::Rect& viewport, const float designW, const float designH) {
    if (designW <= 0.0F || designH <= 0.0F) {
        return 1.0F;
    }
    const float fit = std::min((viewport.w - 2.0F * kFitMargin) / designW, (viewport.h - 2.0F * kFitMargin) / designH);
    return std::clamp(fit, kMinZoom, kMaxZoom);
}

float WidgetCanvasView::Zoom(const prism::Rect& viewport, const float designW, const float designH) const {
    return m_fit ? FitZoom(viewport, designW, designH) : m_zoom;
}

prism::Rect WidgetCanvasView::Canvas(const prism::Rect& viewport, const float designW, const float designH) const {
    const float zoom = Zoom(viewport, designW, designH);
    const float w = std::floor(designW * zoom);
    const float h = std::floor(designH * zoom);
    const prism::Vec2 centre = viewport.center() + (m_fit ? prism::Vec2{} : m_pan);
    return prism::Rect{std::floor(centre.x - w * 0.5F), std::floor(centre.y - h * 0.5F), w, h};
}

void WidgetCanvasView::Fit() noexcept {
    m_fit = true;
    m_pan = prism::Vec2{};
}

void WidgetCanvasView::ActualSize() noexcept {
    m_fit = false;
    m_zoom = 1.0F;
    m_pan = prism::Vec2{};
}

prism::Vec2 WidgetCanvasView::ToDesign(const prism::Rect& viewport, const float designW, const float designH,
                                       const prism::Vec2 window) const {
    const float zoom = Zoom(viewport, designW, designH);
    const prism::Vec2 centre = viewport.center() + (m_fit ? prism::Vec2{} : m_pan);
    return prism::Vec2{(window.x - centre.x) / zoom + designW * 0.5F, (window.y - centre.y) / zoom + designH * 0.5F};
}

prism::Vec2 WidgetCanvasView::ToWindow(const prism::Rect& viewport, const float designW, const float designH,
                                       const prism::Vec2 design) const {
    const float zoom = Zoom(viewport, designW, designH);
    const prism::Vec2 centre = viewport.center() + (m_fit ? prism::Vec2{} : m_pan);
    return prism::Vec2{centre.x + (design.x - designW * 0.5F) * zoom, centre.y + (design.y - designH * 0.5F) * zoom};
}

void WidgetCanvasView::ZoomAround(const prism::Rect& viewport, const float designW, const float designH, const prism::Vec2 cursor,
                                  const float factor) {
    if (!(factor > 0.0F)) {
        return;
    }
    const prism::Vec2 anchor = ToDesign(viewport, designW, designH, cursor);
    const float next = std::clamp(Zoom(viewport, designW, designH) * factor, kMinZoom, kMaxZoom);
    m_fit = false;
    m_zoom = next;
    // The centre that keeps `anchor` under the cursor.
    const prism::Vec2 centre{cursor.x - (anchor.x - designW * 0.5F) * next, cursor.y - (anchor.y - designH * 0.5F) * next};
    m_pan = centre - viewport.center();
    ClampPan(viewport, designW, designH);
}

void WidgetCanvasView::PanBy(const prism::Rect& viewport, const float designW, const float designH, const prism::Vec2 delta) {
    if (delta.x == 0.0F && delta.y == 0.0F) {
        return;
    }
    if (m_fit) {
        m_zoom = FitZoom(viewport, designW, designH);
        m_fit = false;
    }
    m_pan = m_pan + delta;
    ClampPan(viewport, designW, designH);
}

void WidgetCanvasView::ClampPan(const prism::Rect& viewport, const float designW, const float designH) {
    const auto clampAxis = [](const float pan, const float viewStart, const float viewSize, const float canvasSize) {
        const float centre = viewStart + viewSize * 0.5F;
        const float low = viewStart + kKeepVisible - canvasSize * 0.5F - centre;
        const float high = viewStart + viewSize - kKeepVisible + canvasSize * 0.5F - centre;
        return low > high ? 0.0F : std::clamp(pan, low, high);
    };
    m_pan.x = clampAxis(m_pan.x, viewport.x, viewport.w, designW * m_zoom);
    m_pan.y = clampAxis(m_pan.y, viewport.y, viewport.h, designH * m_zoom);
}

} // namespace AE::Editor
