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
  drawFocusRing(c, *this, m_rect, 2);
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
const std::vector<std::string>& TextBlock::lines(float width) const {
  if (width == m_cacheW) return m_cacheLines;
  m_cacheW = width;
  ++m_layouts;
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
  m_cacheLines = std::move(out);
  return m_cacheLines;
}

Vec2 TextBlock::measure(Vec2 avail) {
  const Font& f = fontFor(m_font);
  const float width = avail.x > 0 ? avail.x : 100000.f;
  const std::vector<std::string>& ls = lines(width);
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

// ------------------------------------------------------------------ StatusDot
void StatusDot::paint(Canvas& c) {
  const float d = std::min({m_d, m_rect.w, m_rect.h});
  c.fillCircle({m_rect.x + m_rect.w * 0.5f, m_rect.y + m_rect.h * 0.5f}, d * 0.5f, enabled() ? m_colour.get() : theme().textDisabled);
}

// ------------------------------------------------------------------ Card
Card::Card() {
  setBackground(&Theme::card);
  setRadius(theme().radiusCard);
}

void Card::paint(Canvas& c) {
  const Theme& t = theme();
  const float r = t.radiusCard;
  c.fillRoundRect(m_rect, r, t.card);
  if (m_hovered && enabled()) c.fillRoundRect(m_rect, r, t.rowHover);
  paintChildren(c);
  if (m_dimmed) c.fillRoundRect(m_rect, r, Color(t.panel.r, t.panel.g, t.panel.b, 90));
  drawFocusRing(c, *this, m_rect, r);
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

// ------------------------------------------------------------------ SearchField
Ref<TextInput> makeSearchField(std::string placeholder, std::function<void(const std::string&)> onChanged) {
  auto field = make<TextInput>("", std::move(placeholder));
  field->setLeadingIcon(Icon::Search);
  field->setClearable(true);
  field->onChanged = std::move(onChanged);
  return field;
}

// ------------------------------------------------------------------ EmptyState
EmptyState::EmptyState(Icon icon, std::string title, std::string hint, std::string actionText, Callback<> action)
    : m_icon(icon), m_title(std::move(title)), m_hint(std::move(hint)) {
  if (!actionText.empty() && action) {
    m_action = make<Button>(std::move(actionText), Icon::None, ButtonStyle::Default);
    m_action->onClick = std::move(action);
    addChild(m_action);
  }
}

Vec2 EmptyState::measure(Vec2) {
  if (m_action) m_action->measure({400, 100});
  return m_desired = constrain({0, 0});
}

EmptyState::Layout EmptyState::layoutFor(const Rect& r) const {
  const Theme& t = theme();
  Layout l;
  const float textW = std::min(std::max(r.w - 2.f * t.space5, 80.f), 360.f);
  FontStack stack;
  stack.add(*t.small);
  if (!m_hint.empty())
    for (const TextLine& tl : wrapText(stack, m_hint, textW)) l.hintLines.push_back(tl.text);
  float h = 0;
  if (m_icon != Icon::None) h += 24.f + t.space3;
  h += t.medium->lineHeight();
  if (!l.hintLines.empty()) h += t.space2 + t.small->lineHeight() * float(l.hintLines.size());
  if (m_action) h += t.space4 + m_action->desired().y;
  l.height = h;
  l.top = std::floor(r.y + std::max(0.f, (r.h - h) * 0.45f));
  return l;
}

void EmptyState::arrange(Rect r) {
  m_rect = r;
  if (!m_action) return;
  const Theme& t = theme();
  const Layout l = layoutFor(r);
  const Vec2 d = m_action->desired();
  m_action->arrange({std::floor(r.x + (r.w - d.x) * 0.5f), l.top + l.height - d.y, d.x, d.y});
  (void)t;
}

void EmptyState::paint(Canvas& c) {
  const Theme& t = theme();
  const Layout l = layoutFor(m_rect);
  float y = l.top;
  if (m_icon != Icon::None) {
    drawIcon(c, m_icon, {std::floor(m_rect.x + (m_rect.w - 24.f) * 0.5f), y, 24.f, 24.f}, t.textDisabled);
    y += 24.f + t.space3;
  }
  c.textIn(*t.medium, {m_rect.x, y, m_rect.w, t.medium->lineHeight()}, m_title, t.text, HAlign::Center, true);
  y += t.medium->lineHeight();
  if (!l.hintLines.empty()) {
    y += t.space2;
    for (const std::string& line : l.hintLines) {
      c.textIn(*t.small, {m_rect.x, y, m_rect.w, t.small->lineHeight()}, line, t.textDim, HAlign::Center, true);
      y += t.small->lineHeight();
    }
  }
  paintChildren(c);
}

} // namespace prism
