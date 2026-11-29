// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - the frame around a panel, a viewport or a picture: one thin soft outline with rounded corners and a hint of light
// along the top edge. Neighbouring panels sit a gap apart and each owns its outline, so there is never a second line beside it.
#pragma once
#include "Containers.h"
#include "Theme.h"

namespace prism {

// How a frame looks right now: resting, with the pointer over it, or active (something inside has the keyboard, or it is
// being driven, like a viewport that is orbited).
enum class FrameState { Rest, Hover, Active };

// The outline colour for a state, from the theme (`frame`, `frameActive`).
Color frameOutline(const Theme& t, FrameState state);

// Draws a frame over `r`: the four corners outside the rounded outline are filled with `cornerFill` (so a child that
// paints a plain rectangle, or a 3D view under the UI, gets rounded corners), a 1 px light line runs just inside the top
// edge when `topLight` is set, and the outline is stroked last. Draw it after the children.
void drawFrame(Canvas& c, Rect r, float radius, Color outline, Color cornerFill, bool topLight = true);

// Whether `w` or anything inside it has the keyboard focus.
bool holdsFocus(const Widget& w);

// A panel with a frame: fills with `Theme::panel` (or nothing, for a 3D view that shows through), insets its content by
// the outline's width, and draws the frame over it. Rest / Hover / Active follow the pointer and the keyboard focus, or
// `setActive` for something driven without focus.
class PanelFrame : public Widget {
public:
  PanelFrame();
  PanelFrame& setChild(Ref<Widget> w);
  // No fill: the child (a hole onto a 3D view) is left to show through.
  PanelFrame& setFilled(bool filled) { m_filled = filled; invalidate(); return *this; }
  // The colour behind the corners: the gap colour, `Theme::window` unless told.
  PanelFrame& setCornerFill(ThemeColor c) { m_corner = c; invalidate(); return *this; }
  void setActive(bool active) { if (m_forcedActive == active) return; m_forcedActive = active; invalidate(); }
  FrameState state() const;
  Vec2 measure(Vec2 avail) override;
  void arrange(Rect r) override;
  void paint(Canvas& c) override;
  bool hitSelf() const override { return m_filled; }
  AccessRole accessRole() const override { return AccessRole::Group; }
private:
  bool m_filled = true;
  bool m_forcedActive = false;
  ThemeColor m_corner{&Theme::window};
};

} // namespace prism
