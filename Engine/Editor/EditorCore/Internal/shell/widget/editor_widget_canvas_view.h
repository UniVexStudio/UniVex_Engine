// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Core.h"

namespace AE::Editor {

/// Where the Widget Designer's design canvas sits inside its view, and how big it is drawn.
///
/// The canvas is the widget's screen at its design resolution. In Fit mode it is scaled to fill the
/// view and centred. The first zoom or pan switches to Free mode: the zoom is the author's, and the
/// canvas is moved by `pan` (window pixels from the centred place). All the maths is here, apart
/// from the drawing, so the Designer's hit tests, handles and paint share one answer and it can be
/// tested without a window.
class WidgetCanvasView {
public:
    static constexpr float kMinZoom = 0.05F;
    static constexpr float kMaxZoom = 8.0F;
    /// Free space kept around the canvas in Fit mode, in window pixels.
    static constexpr float kFitMargin = 36.0F;
    /// How much of the canvas must stay inside the view when it is panned, in window pixels.
    static constexpr float kKeepVisible = 64.0F;

    /// The scale (window pixels per design pixel) that fits the whole canvas in `viewport`.
    [[nodiscard]] static float FitZoom(const prism::Rect& viewport, float designW, float designH);

    [[nodiscard]] bool IsFit() const noexcept { return m_fit; }
    /// The scale the canvas is drawn at in `viewport`.
    [[nodiscard]] float Zoom(const prism::Rect& viewport, float designW, float designH) const;
    /// The canvas rectangle in window pixels (whole pixels, so its edge is crisp).
    [[nodiscard]] prism::Rect Canvas(const prism::Rect& viewport, float designW, float designH) const;

    /// Back to Fit: the whole canvas, centred.
    void Fit() noexcept;
    /// One design pixel per window pixel, centred.
    void ActualSize() noexcept;
    /// Zooms by `factor` keeping the design point under `cursor` where it is. The result is kept
    /// between kMinZoom and kMaxZoom.
    void ZoomAround(const prism::Rect& viewport, float designW, float designH, prism::Vec2 cursor, float factor);
    /// Moves the canvas by `delta` window pixels (always leaves part of it in view).
    void PanBy(const prism::Rect& viewport, float designW, float designH, prism::Vec2 delta);
    /// The design point at a window point, and the other way.
    [[nodiscard]] prism::Vec2 ToDesign(const prism::Rect& viewport, float designW, float designH, prism::Vec2 window) const;
    [[nodiscard]] prism::Vec2 ToWindow(const prism::Rect& viewport, float designW, float designH, prism::Vec2 design) const;

private:
    void ClampPan(const prism::Rect& viewport, float designW, float designH);

    bool m_fit = true;
    float m_zoom = 1.0F;
    prism::Vec2 m_pan{};
};

} // namespace AE::Editor
