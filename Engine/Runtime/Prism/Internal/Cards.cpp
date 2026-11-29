// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "prism/Cards.h"
#include "prism/Canvas.h"
#include "prism/TextLayout.h"
#include <algorithm>
#include <cmath>

namespace prism {

// ------------------------------------------------------------------ Badge
Vec2 Badge::measure(Vec2) {
  const Font& f = *theme().small;
  return m_desired = constrain({std::ceil(f.width(m_text)) + 14.f, std::max(18.f, f.lineHeight() + 4.f)});
}

void Badge::paint(Canvas& c) {
  const Theme& t = theme();
  Color fill = t.control, text = t.text;
  switch (m_tone) {
  case Tone::Neutral: fill = t.control; text = t.text; break;
  case Tone::Accent: fill = t.accent; text = t.accentText; break;
  case Tone::Info: fill = t.info; text = t.accentText; break;
  case Tone::Success: fill = t.success; text = t.accentText; break;
  case Tone::Warning: fill = t.warning; text = t.accentText; break;
  case Tone::Error: fill = t.error; text = t.accentText; break;
  }
  c.fillRoundRect(m_rect, m_rect.h * 0.5f, fill);
  c.textIn(*t.small, m_rect, m_text, text, HAlign::Center, false);
}

// ------------------------------------------------------------------ LinkButton
Vec2 LinkButton::measure(Vec2) {
  const Font& f = fontFor(m_font);
  return m_desired = constrain({std::ceil(f.width(m_text)) + 4.f, std::max(18.f, f.lineHeight() + 2.f)});
}

void LinkButton::paint(Canvas& c) {
  const Theme& t = theme();
  const Font& f = fontFor(m_font);
  const bool hot = m_hovered || m_pressed;
  const Color col = !enabled() ? t.textDisabled : hot ? t.info.lighten(0.15f) : t.info;
  c.textIn(f, m_rect, m_text, col, HAlign::Left, true);
  const float w = std::min(m_rect.w, f.width(m_text));
  const float y = std::floor(m_rect.y + (m_rect.h + f.lineHeight()) * 0.5f);
  if (hot) c.hline(m_rect.x, m_rect.x + w, y, col);
  if (m_focused) c.strokeRoundRect(m_rect.inflated(1), 2, t.highlight);
}

bool LinkButton::onMouseDown(const MouseEvent& e) {
  if (e.button != MouseButton::Left) return false;
  m_pressed = true;
  invalidate();
  return true;
}

bool LinkButton::onMouseUp(const MouseEvent& e) {
  const bool fire = m_pressed && m_rect.contains(e.pos);
  m_pressed = false;
  invalidate();
  if (fire && onClick) onClick();
  return true;
}

bool LinkButton::onKeyDown(const KeyEvent& e) {
  if (e.key != Key::Space && e.key != Key::Enter) return false;
  if (onClick) onClick();
  return true;
}

// ------------------------------------------------------------------ TextBlock
std::vector<std::string> TextBlock::lines(float width) const {
  const Font& f = fontFor(m_font);
  FontStack stack;
  stack.add(f);
  std::vector<std::string> out;
  // A paragraph at a time, so a line break of its own stays one (wrapText keeps the empty line too).
  for (const TextLine& l : wrapText(stack, m_text, std::max(width, 8.f))) out.push_back(l.text);
  if (out.empty()) out.emplace_back();
  if (m_maxLines > 0 && out.size() > m_maxLines) {
    out.resize(m_maxLines);
    out.back() += "...";
  }
  return out;
}

Vec2 TextBlock::measure(Vec2 avail) {
  const Font& f = fontFor(m_font);
  const float width = avail.x > 0 ? avail.x : 100000.f;
  const std::vector<std::string> ls = lines(width);
  float w = 0;
  for (const std::string& l : ls) w = std::max(w, std::ceil(f.width(l)));
  return m_desired = constrain({std::min(w, width), f.lineHeight() * float(ls.size())});
}

void TextBlock::paint(Canvas& c) {
  const Font& f = fontFor(m_font);
  const Color col = enabled() ? m_color.get() : theme().textDisabled;
  float y = m_rect.y;
  for (const std::string& l : lines(m_rect.w)) {
    c.textIn(f, {m_rect.x, y, m_rect.w, f.lineHeight()}, l, col, HAlign::Left, true);
    y += f.lineHeight();
  }
}

// ------------------------------------------------------------------ Card
Card::Card() {
  setBackground(&Theme::card);
  setRadius(theme().radius * 2.f);
}

void Card::paint(Canvas& c) {
  const Theme& t = theme();
  const float r = t.radius * 2.f;
  c.fillRoundRect(m_rect, r, t.card);
  c.strokeRoundRect(m_rect, r, t.borderSoft);
  if (m_hovered && enabled()) c.fillRoundRect(m_rect, r, t.rowHover);
  // The rail: how it is doing, readable from across the list.
  c.fillRoundRect({m_rect.x + 1.f, m_rect.y + 6.f, 3.f, std::max(0.f, m_rect.h - 12.f)}, 1.5f, m_rail.get());
  paintChildren(c);
  if (m_dimmed) c.fillRoundRect(m_rect, r, Color(t.panel.r, t.panel.g, t.panel.b, 90));
  if (m_focused) c.strokeRoundRect(m_rect, r, t.highlight, 2);
}

bool Card::onMouseDown(const MouseEvent& e) {
  if (e.button != MouseButton::Left || !onActivate) return false;
  m_pressed = true;
  return true;
}

bool Card::onMouseUp(const MouseEvent& e) {
  const bool fire = m_pressed && m_rect.contains(e.pos);
  m_pressed = false;
  if (fire && onActivate) onActivate();
  return fire;
}

bool Card::onKeyDown(const KeyEvent& e) {
  if (e.key != Key::Enter || !onActivate) return false;
  onActivate();
  return true;
}

} // namespace prism
