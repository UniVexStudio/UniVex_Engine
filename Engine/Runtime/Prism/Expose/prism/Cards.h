// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - the parts of a list of rich items (a plugin list, a package list, a result list): Badge, LinkButton,
// TextBlock (text that wraps) and Card (the item's surface), plus the two parts every list needs around its items: a
// search field and an empty state.
#pragma once
#include "Containers.h"
#include "Controls.h"
#include "TextInput.h"
#include <functional>
#include <string>
#include <vector>

namespace prism {

// A small pill with a few words in it ("Experimental", "Beta", "New"); its colour says what kind of word it is.
class Badge : public Widget {
public:
  enum class Tone { Neutral, Accent, Info, Success, Warning, Error };
  explicit Badge(std::string text = "", Tone tone = Tone::Neutral) : m_text(std::move(text)), m_tone(tone) {}
  void setText(std::string t) { if (m_text == t) return; m_text = std::move(t); relayout(); }
  void setTone(Tone t) { if (m_tone == t) return; m_tone = t; invalidate(); }
  const std::string& text() const { return m_text; }
  Vec2 measure(Vec2 avail) override;
  void paint(Canvas& c) override;
  bool hitSelf() const override { return !m_tooltip.empty(); }
  AccessRole accessRole() const override { return AccessRole::Label; }
  std::string accessName() const override { return m_text; }
private:
  std::string m_text;
  Tone m_tone;
};

// Text that looks like a link: coloured, underlined under the pointer, a hand cursor; Enter or Space follow it.
class LinkButton : public Widget {
public:
  explicit LinkButton(std::string text = "", FontRole f = FontRole::Small) : m_text(std::move(text)), m_font(f) {}
  void setText(std::string t) { if (m_text == t) return; m_text = std::move(t); relayout(); }
  const std::string& text() const { return m_text; }
  Callback<> onClick;
  Vec2 measure(Vec2 avail) override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  bool onMouseUp(const MouseEvent& e) override;
  bool onKeyDown(const KeyEvent& e) override;
  void onMouseEnter() override { invalidate(); }
  void onMouseLeave() override { m_pressed = false; invalidate(); }
  Cursor cursor() const override { return Cursor::Hand; }
  bool focusable() const override { return true; }
  AccessRole accessRole() const override { return AccessRole::Button; }
  std::string accessName() const override { return m_text; }
  bool accessActivate() override { if (onClick) onClick(); return true; }
private:
  std::string m_text;
  FontRole m_font;
  bool m_pressed = false;
};

// Text that wraps to the width it is given, at most `maxLines` lines (0: as many as it needs); the last line
// ends in "..." when text was left out. `Label` never wraps.
class TextBlock : public Widget {
public:
  explicit TextBlock(std::string text = "", FontRole f = FontRole::Small, size_t maxLines = 0)
      : m_text(std::move(text)), m_font(f), m_maxLines(maxLines) {}
  void setText(std::string t) { if (m_text == t) return; m_text = std::move(t); m_cacheW = -1.f; relayout(); }
  void setColor(ThemeColor c) { if (m_color == c) return; m_color = c; invalidate(); }
  void setMaxLines(size_t n) { if (m_maxLines == n) return; m_maxLines = n; m_cacheW = -1.f; relayout(); }
  const std::string& text() const { return m_text; }
  // The lines the text is broken into at `width` pixels (what measure and paint use). Broken once per width: measure
  // and paint at the same width reuse the result, so an idle list does no text layout.
  const std::vector<std::string>& lines(float width) const;
  // How many times the text has been broken into lines (for tests of that caching).
  int layoutCount() const { return m_layouts; }
  Vec2 measure(Vec2 avail) override;
  void paint(Canvas& c) override;
  bool hitSelf() const override { return !m_tooltip.empty(); }
  AccessRole accessRole() const override { return AccessRole::Label; }
  std::string accessName() const override { return m_text; }
private:
  std::string m_text;
  FontRole m_font;
  size_t m_maxLines;
  ThemeColor m_color{&Theme::text};
  mutable float m_cacheW = -1.f;
  mutable std::vector<std::string> m_cacheLines;
  mutable int m_layouts = 0;
};

// A small filled dot in front of a status ("Loaded", "Failed"): the colour says how it is doing, and the words next to it
// say it too, so nothing is told by colour alone.
class StatusDot : public Widget {
public:
  explicit StatusDot(ThemeColor colour = ThemeColor(&Theme::textDisabled), float diameter = 8.f) : m_colour(colour), m_d(diameter) {}
  void setColour(ThemeColor c) { if (m_colour == c) return; m_colour = c; invalidate(); }
  Vec2 measure(Vec2) override { return m_desired = constrain({m_d, m_d}); }
  void paint(Canvas& c) override;
  bool hitSelf() const override { return false; }
private:
  ThemeColor m_colour;
  float m_d;
};

// One item of a list: the card surface (a step above the panel, so it needs no outline), the hover shade, and a focus
// ring. Put a layout in it (setChild); a click on the card itself (not on a control inside it) or Enter calls
// `onActivate`.
class Card : public Border {
public:
  Card();
  void setDimmed(bool d) { if (m_dimmed == d) return; m_dimmed = d; invalidate(); }
  Callback<> onActivate;
  void paint(Canvas& c) override;
  bool hitSelf() const override { return true; }
  bool onMouseDown(const MouseEvent& e) override;
  bool onMouseUp(const MouseEvent& e) override;
  bool onKeyDown(const KeyEvent& e) override;
  void onMouseEnter() override { invalidate(); }
  void onMouseLeave() override { m_pressed = false; invalidate(); }
  bool focusable() const override { return static_cast<bool>(onActivate); }
  AccessRole accessRole() const override { return AccessRole::ListItem; }
private:
  bool m_pressed = false;
  bool m_dimmed = false;
};

// The search field every list uses: a text box with a magnifier in front, a clear button, and `onChanged` on every edit.
Ref<TextInput> makeSearchField(std::string placeholder, std::function<void(const std::string&)> onChanged = {});

// What fills a list or a panel that has nothing in it: an icon, what is missing, what to do about it, and the action
// itself when there is one. Centred, and never taller than it needs.
class EmptyState : public Widget {
public:
  EmptyState(Icon icon, std::string title, std::string hint = "", std::string actionText = "", Callback<> action = {});
  void setTitle(std::string t) { if (m_title == t) return; m_title = std::move(t); relayout(); }
  void setHint(std::string h) { if (m_hint == h) return; m_hint = std::move(h); relayout(); }
  Vec2 measure(Vec2 avail) override;
  void arrange(Rect r) override;
  void paint(Canvas& c) override;
  bool hitSelf() const override { return false; }
  AccessRole accessRole() const override { return AccessRole::Group; }
  std::string accessName() const override { return m_title; }
private:
  struct Layout { std::vector<std::string> hintLines; float height = 0, top = 0; };
  Layout layoutFor(const Rect& r) const;
  Icon m_icon;
  std::string m_title, m_hint;
  Ref<Button> m_action;
};

} // namespace prism
