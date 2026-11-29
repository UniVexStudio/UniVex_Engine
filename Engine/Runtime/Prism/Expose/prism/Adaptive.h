// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - what a layout adapts to: how wide the window is, and what the user is pointing with.
#pragma once
#include <algorithm>

namespace prism {

// How much room the window gives the interface, in layout units. A layout asks for its class and arranges itself for
// it (a docked editor, one tabbed side column, one page at a time), instead of squeezing the widest arrangement.
enum class LayoutClass { Compact, Medium, Expanded };

// What the user last pointed with. A finger needs bigger targets than a mouse or a pen (see Density), and has no hover.
enum class PointerKind { Mouse, Touch, Pen };

inline constexpr float kCompactBelow = 600.f;    // narrower than this: Compact
inline constexpr float kExpandedFrom = 1000.f;   // this wide or wider: Expanded
inline constexpr float kClassHysteresis = 24.f;  // how far past an edge the width must go to change class

// The class for a width, with no history.
constexpr LayoutClass layoutClassFor(float width) {
  return width < kCompactBelow ? LayoutClass::Compact : width < kExpandedFrom ? LayoutClass::Medium : LayoutClass::Expanded;
}

// The class for a width given the class it was in: a window dragged back and forth across an edge does not flip
// between two layouts on every pixel; it has to go `kClassHysteresis` past the edge.
constexpr LayoutClass layoutClassFor(float width, LayoutClass previous) {
  switch (previous) {
  case LayoutClass::Compact:
    return width >= kCompactBelow + kClassHysteresis ? layoutClassFor(width - kClassHysteresis) : LayoutClass::Compact;
  case LayoutClass::Medium:
    return width < kCompactBelow - kClassHysteresis ? LayoutClass::Compact
           : width >= kExpandedFrom + kClassHysteresis ? LayoutClass::Expanded
                                                       : LayoutClass::Medium;
  case LayoutClass::Expanded:
    return width < kExpandedFrom - kClassHysteresis ? layoutClassFor(width + kClassHysteresis) : LayoutClass::Expanded;
  }
  return layoutClassFor(width);
}

} // namespace prism
