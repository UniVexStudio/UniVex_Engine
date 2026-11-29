// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - design tokens: colours, metrics, spacing and fonts. One dark neutral theme ships by default; every size an
// editor window uses comes from here, in one of two densities (a pointer, or a finger).
#pragma once
#include "Core.h"
#include "Font.h"
#include <vector>

namespace prism {

// How large the controls are. Compact is for a mouse or a pen; Touch is for a finger: the same layout with bigger
// rows, bars and hit areas (nothing pressable is smaller than Theme::minTarget).
enum class Density { Compact, Touch };

struct Theme {
  // Surfaces (darkest to lightest)
  Color window, panel, header, control, controlHover, controlPress, field;
  // Lines
  Color border, borderSoft, borderStrong;
  // Text
  Color text, textDim, textDisabled, textBright;
  // Accent & states
  // Accent (amber) marks primary actions and the brand only. What is selected, active, focused or a
  // drop target is shown with the neutral `highlight` (lines, rings, indicators) and `rowSelected`
  // (fills), never with the accent.
  Color accent, accentHover, accentDim, accentText;
  Color highlight;
  Color rowHover, rowSelected, rowSelectedInactive;
  Color success, warning, error, info;
  Color axisX, axisY, axisZ;
  // Special surfaces: logs, the status bar, and floating popups (menus, dropdowns, search lists)
  Color logBg, statusBar, popup;
  // The surface of a card (one item of a list that has a body of its own, such as a plugin): a step above `panel`.
  Color card;
  // The colour popups, toasts and floating windows cast their shadow in (black with an alpha).
  Color shadow;
  // The outline of a panel, a viewport or a picture (`frame`: quiet but visible against the window and the panel it
  // sits on), and the same outline when it is the active one (`frameActive`: something in it has the keyboard).
  Color frame, frameActive;

  // Metrics (set by setDensity; the values below are Compact)
  float controlH = 22;     // standard control height
  float rowH = 20;         // list / tree row
  float menuBarH = 20;
  float toolbarH = 28;     // a bar that holds toolbar buttons (26 high) with a pixel of air above and below
  float tabH = 22;
  float statusH = 20;
  float pad = 6;           // panel padding
  float gap = 4;           // gap between related controls
  float radius = 3;        // controls and fields
  float radiusCard = 6;    // cards, popups, thumbnails
  float radiusPanel = 4;   // the frame of a panel, a viewport or a picture
  float splitter = 4;      // gap between docked panels
  float minTarget = 0;     // the smallest width or height of anything that is pressed (0: no minimum)
  float gloss = 0.3f;      // 0 = matte, flat chrome ... 1 = glossy highlights / sheens / specular (thumbnails, node headers)
  // The spacing scale: use these for padding and gaps instead of loose numbers.
  float space1 = 2, space2 = 4, space3 = 8, space4 = 12, space5 = 16, space6 = 24;
  Density density = Density::Compact;
  // Tighter padding and gaps (the Compact spacing preference), in either density.
  bool tightSpacing = false;
  // Switches the metrics above to a density (colours, fonts and the spacing scale stay).
  void setDensity(Density d);
  // The side of a check box, a tree's expand arrow and other small pressable glyphs, for this density.
  float glyphBox() const { return density == Density::Touch ? 22.f : 14.f; }
  // How wide a scroll bar is to grab (it is drawn thinner); wider for a finger.
  float scrollHitW() const { return density == Density::Touch ? 24.f : 10.f; }

  // Fonts
  Ref<Font> ui, medium, semibold, small, mono, monoLarge;

  static Theme dark();
  static Theme light();
  void loadFonts(const std::string& assetDir);
  std::string fontDir;   // asset directory the fonts were loaded from (lets widgets create extra sizes)

  // Copies colours and metrics from `o`, keeping this theme's fonts (used for live theme switching).
  void adoptStyle(const Theme& o);
  // Applies a flat JSON theme: {"base":"dark|light", "accent":"#3b8eea", "text":"#cfcfd1", "radius":3, ...}.
  // Returns false (with a message in *err) on malformed input; unknown keys are reported in *err but accepted.
  bool applyJson(const std::string& json, std::string* err = nullptr);

  struct ColorToken { const char* name; Color Theme::* member; };
  struct MetricToken { const char* name; float Theme::* member; };
  static const std::vector<ColorToken>& colorTokens();
  static const std::vector<MetricToken>& metricTokens();
};

const Theme& theme();
Theme& themeMutable();

// A colour that is either fixed or resolved from the current theme at paint time, so widgets follow
// live theme changes: `border.setBackground(&Theme::panel)`.
struct ThemeColor {
  Color Theme::* role = nullptr;
  Color fixed{0, 0, 0, 0};
  ThemeColor() = default;
  ThemeColor(Color c) : fixed(c) {}
  ThemeColor(Color Theme::* r) : role(r) {}
  Color get() const { return role ? theme().*role : fixed; }
  bool operator==(const ThemeColor&) const = default;
};

} // namespace prism
