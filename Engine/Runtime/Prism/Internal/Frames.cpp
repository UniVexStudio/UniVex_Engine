// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "prism/Frames.h"
#include "prism/Application.h"
#include "prism/Canvas.h"
#include <algorithm>
#include <cmath>

namespace prism {

Color frameOutline(const Theme& t, FrameState state) {
  switch (state) {
  case FrameState::Hover: return t.frame.mix(t.frameActive, 0.35f);
  case FrameState::Active: return t.frameActive;
  case FrameState::Rest: break;
  }
  return t.frame;
}

namespace {
// The region between a square corner and its rounded arc, as one row at a time: each row is filled from outside the
// corner (a pixel and a half into the gap, so the corner pixel is covered whole) to where the arc is. The outline stroked
// over the arc softens its edge.
void maskCorner(Canvas& c, float cornerX, float cornerY, float radius, float dirX, float dirY, Color fill) {
  const int rows = int(std::ceil(radius));
  for (int i = 0; i < rows; i++) {
    const float dyc = radius - (float(i) + 0.5f);
    const float inset = radius - std::sqrt(std::max(0.f, radius * radius - dyc * dyc));
    const float xa = cornerX - dirX * 1.5f, xb = cornerX + dirX * inset;
    const float y = dirY > 0 ? cornerY + float(i) : cornerY - float(i) - 1.f;
    c.fillRect({std::min(xa, xb), y, std::fabs(xb - xa), 1.f}, fill);
  }
  // The strip above (or below) the first row, in the gap: the same gap colour, so nothing shows between the mask and the edge.
  c.fillRect({std::min(cornerX - dirX * 1.5f, cornerX), dirY > 0 ? cornerY - 1.5f : cornerY, 1.5f, 1.5f}, fill);
}
} // namespace

void drawFrame(Canvas& c, Rect r, float radius, Color outline, Color cornerFill, bool topLight) {
  if (r.w <= 2.f || r.h <= 2.f) return;
  const float rad = std::min(radius, std::min(r.w, r.h) * 0.5f);
  if (rad >= 1.f && cornerFill.a) {
    maskCorner(c, r.x, r.y, rad, 1.f, 1.f, cornerFill);
    maskCorner(c, r.right(), r.y, rad, -1.f, 1.f, cornerFill);
    maskCorner(c, r.x, r.bottom(), rad, 1.f, -1.f, cornerFill);
    maskCorner(c, r.right(), r.bottom(), rad, -1.f, -1.f, cornerFill);
  }
  if (topLight && r.w > 2.f * rad + 4.f) {
    // A little light along the inside of the top edge: the panel lifts a hair without gloss or a shadow.
    c.hline(r.x + rad, r.right() - rad, r.y + 1.f, theme().text.withAlpha(16));
  }
  c.strokeRoundRect(r, rad, outline, 1);
}

bool holdsFocus(const Widget& w) {
  if (!Application::exists()) return false;
  const Widget* f = Application::get().focus();
  return f != nullptr && f->isDescendantOf(&w);
}

PanelFrame::PanelFrame() {}

PanelFrame& PanelFrame::setChild(Ref<Widget> w) {
  clearChildren();
  w->slot = {};
  addChild(std::move(w));
  return *this;
}

FrameState PanelFrame::state() const {
  if (m_forcedActive || holdsFocus(*this)) return FrameState::Active;
  return m_hovered ? FrameState::Hover : FrameState::Rest;
}

Vec2 PanelFrame::measure(Vec2 avail) {
  Vec2 cd;
  for (auto& ch : m_children)
    if (ch->visible()) cd = ch->measure({avail.x - 2.f, avail.y - 2.f});
  return m_desired = constrain({cd.x + 2.f, cd.y + 2.f});
}

void PanelFrame::arrange(Rect r) {
  m_rect = r;
  for (auto& ch : m_children)
    if (ch->visible()) ch->arrange(r.deflated(1.f));
}

void PanelFrame::paint(Canvas& c) {
  const Theme& t = theme();
  if (m_filled) c.fillRoundRect(m_rect, t.radiusPanel, t.panel);
  paintChildren(c);
  drawFrame(c, m_rect, t.radiusPanel, frameOutline(t, state()), m_corner.get(), true);
}

} // namespace prism
