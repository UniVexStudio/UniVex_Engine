// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// PRISM - the parts of a list of rich items (a plugin list, a package list, a result list): Badge, LinkButton,
// TextBlock (text that wraps) and Card (the item's surface, with a rail that shows how it is doing).
#pragma once
#include "Containers.h"
#include "Controls.h"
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
  void setText(std::string t) { if (m_text == t) return; m_text = std::move(t); relayout(); }
  void setColor(ThemeColor c) { if (m_color == c) return; m_color = c; invalidate(); }
  void setMaxLines(size_t n) { if (m_maxLines == n) return; m_maxLines = n; relayout(); }
  const std::string& text() const { return m_text; }
  // The lines the text is broken into at `width` pixels (what measure and paint use).
  std::vector<std::string> lines(float width) const;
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
};

// One item of a list: the card surface, a rail down its left edge in a colour that says how it is doing
// (`setRail`), the hover shade, and a focus ring. Put a layout in it (setChild); a click on the card itself (not on a
// control inside it) or Enter calls `onActivate`.
class Card : public Border {
public:
  Card();
  void setRail(ThemeColor c) { if (m_rail == c) return; m_rail = c; invalidate(); }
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
  ThemeColor m_rail{&Theme::borderStrong};
  bool m_pressed = false;
  bool m_dimmed = false;
};

} // namespace prism
