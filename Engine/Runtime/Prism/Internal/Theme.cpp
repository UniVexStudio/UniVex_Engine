// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "prism/Theme.h"
#include <cctype>
#include <cstdlib>

namespace prism {

// The AfterlightEngine palette: graphite surfaces, neutral highlights for what is selected or active, and deep
// amber only for primary actions and the brand.
Theme Theme::dark() {
  Theme t;
  // A neutral graphite ramp: every step from the viewport backdrop up to a pressed control is at least 1.17:1, so
  // surfaces separate by themselves and lines are only needed where something is pressed or typed into.
  t.window = Color::hex(0x0e1116);       // the viewport backdrop and the gaps between docked panels
  t.panel = Color::hex(0x1e2126);        // panels
  t.header = Color::hex(0x2b2e33);       // raised surfaces: headers, toolbars, title bars, cards
  t.control = Color::hex(0x36393e);
  t.controlHover = Color::hex(0x414449);
  t.controlPress = Color::hex(0x24272c);
  t.field = Color::hex(0x14171b);        // inset fields sit below the panel they are on
  t.border = Color::hex(0x0e1116);       // a line that must be there reads as part of the gap
  t.borderSoft = Color::hex(0x33373d);   // quiet outlines (a thumbnail, a popup)
  t.borderStrong = Color::hex(0x6a707b); // what must be seen: a field's edge, a checkbox, a focus ring (3:1 on panels)
  t.text = Color::hex(0xe6e8ec);
  t.textDim = Color::hex(0xa6acb7);
  t.textDisabled = Color::hex(0x858b96);
  t.textBright = Color::hex(0xf7f8fa);
  t.accent = Color::hex(0xe5a126);
  t.accentHover = Color::hex(0xf2b84b);
  t.accentDim = Color::hex(0x3b2e19);    // subtle amber, for amber-tinted surfaces only
  t.accentText = Color::hex(0x17191d);   // text on an amber fill
  t.highlight = Color::hex(0xb9bfc9);    // selected, active and focused indicators
  t.rowHover = Color(255, 255, 255, 12);
  t.rowSelected = Color::hex(0x3a3f48);
  t.rowSelectedInactive = Color::hex(0x2b2e33);
  t.success = Color::hex(0x55b982);
  t.warning = Color::hex(0xe5a126);
  t.error = Color::hex(0xe05c5c);
  t.info = Color::hex(0x7aa7d9);
  t.axisX = Color::hex(0xe4574c);
  t.axisY = Color::hex(0x6fbf4a);
  t.axisZ = Color::hex(0x4a8fe7);
  t.logBg = Color::hex(0x14171b);
  t.statusBar = Color::hex(0x16181d);
  t.popup = Color::hex(0x2f3237);
  t.card = Color::hex(0x2b2e33);
  t.shadow = Color(0, 0, 0, 150);
  t.frame = Color::hex(0x40454d);        // 1.9:1 on the window, 1.7:1 on a panel
  t.frameActive = Color::hex(0x8a909b);  // 5:1 on a panel
  return t;
}

void Theme::setDensity(Density d) {
  density = d;
  if (d == Density::Touch) {
    controlH = 36; rowH = 32; menuBarH = 36; toolbarH = 28; tabH = 36; statusH = 28;
    pad = 8; gap = 6; splitter = 6; minTarget = 40;
  } else {
    controlH = 22; rowH = 20; menuBarH = 20; toolbarH = 28; tabH = 22; statusH = 20;
    pad = 6; gap = 4; splitter = 4; minTarget = 0;
  }
  if (tightSpacing) {
    pad = std::max(2.f, pad - 2.f);
    gap = std::max(2.f, gap - 1.f);
  }
}

Theme Theme::light() {
  Theme t = dark();
  t.window = Color::hex(0xe4e4e8);
  t.panel = Color::hex(0xf5f5f7);
  t.header = Color::hex(0xebebee);
  t.control = Color::hex(0xe1e1e5);
  t.controlHover = Color::hex(0xd6d6dc);
  t.controlPress = Color::hex(0xcacad2);
  t.field = Color::hex(0xffffff);
  t.border = Color::hex(0xc2c2c9);
  t.borderSoft = Color::hex(0xd9d9df);
  t.borderStrong = Color::hex(0xa6a6b0);
  t.text = Color::hex(0x2a2a30);
  t.textDim = Color::hex(0x6a6a74);
  t.textDisabled = Color::hex(0xa6a6ae);
  t.textBright = Color::hex(0x000000);
  t.accent = Color::hex(0x2f7fe0);
  t.accentHover = Color::hex(0x4a90ea);
  t.accentDim = Color::hex(0xb9d4f6);
  t.rowHover = Color(0, 0, 0, 14);
  t.rowSelected = Color::hex(0xcde0f8);
  t.rowSelectedInactive = Color::hex(0xdadae0);
  t.success = Color::hex(0x2f9a52);
  t.warning = Color::hex(0xb7791f);
  t.error = Color::hex(0xd0382f);
  t.info = Color::hex(0x2f7fe0);
  t.logBg = Color::hex(0xffffff);
  t.statusBar = Color::hex(0xdcdce1);
  t.popup = Color::hex(0xffffff);
  t.card = Color::hex(0xffffff);
  t.highlight = Color::hex(0x5a606b);
  t.frame = Color::hex(0xb4b4be);
  t.frameActive = Color::hex(0x6a6a74);
  return t;
}

const std::vector<Theme::ColorToken>& Theme::colorTokens() {
  static const std::vector<ColorToken> v = {
#define T(n) {#n, &Theme::n}
      T(window), T(panel), T(header), T(control), T(controlHover), T(controlPress), T(field), T(border), T(borderSoft),
      T(borderStrong), T(text), T(textDim), T(textDisabled), T(textBright), T(accent), T(accentHover), T(accentDim),
      T(accentText), T(highlight), T(rowHover), T(rowSelected), T(rowSelectedInactive), T(success), T(warning), T(error), T(info),
      T(axisX), T(axisY), T(axisZ), T(logBg), T(statusBar), T(popup), T(card), T(shadow), T(frame), T(frameActive)
#undef T
  };
  return v;
}

const std::vector<Theme::MetricToken>& Theme::metricTokens() {
  static const std::vector<MetricToken> v = {
#define T(n) {#n, &Theme::n}
      T(controlH), T(rowH), T(menuBarH), T(toolbarH), T(tabH), T(statusH), T(pad), T(gap), T(radius), T(radiusCard), T(radiusPanel), T(splitter),
      T(minTarget), T(gloss), T(space1), T(space2), T(space3), T(space4), T(space5), T(space6)
#undef T
  };
  return v;
}

void Theme::adoptStyle(const Theme& o) {
  for (auto& t : colorTokens()) this->*t.member = o.*t.member;
  for (auto& t : metricTokens()) this->*t.member = o.*t.member;
  density = o.density;
  tightSpacing = o.tightSpacing;
}

namespace {

struct JsonValue { std::string str; double num = 0; bool isStr = false; };

// Tiny parser for a flat JSON object of string/number values (enough for theme files).
bool parseFlatJson(const std::string& s, std::vector<std::pair<std::string, JsonValue>>& out, std::string& err) {
  size_t i = 0;
  auto ws = [&] { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++; };
  auto str = [&](std::string& r) {
    if (i >= s.size() || s[i] != '"') return false;
    i++;
    while (i < s.size() && s[i] != '"') {
      if (s[i] == '\\' && i + 1 < s.size()) i++;
      r += s[i++];
    }
    if (i >= s.size()) return false;
    i++;
    return true;
  };
  ws();
  if (i >= s.size() || s[i] != '{') { err = "expected '{'"; return false; }
  i++;
  ws();
  if (i < s.size() && s[i] == '}') return true;
  while (true) {
    ws();
    std::string key;
    if (!str(key)) { err = "expected a quoted key near offset " + std::to_string(i); return false; }
    ws();
    if (i >= s.size() || s[i] != ':') { err = "expected ':' after \"" + key + "\""; return false; }
    i++;
    ws();
    JsonValue v;
    if (i < s.size() && s[i] == '"') {
      v.isStr = true;
      if (!str(v.str)) { err = "unterminated string for \"" + key + "\""; return false; }
    } else {
      size_t st = i;
      while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.' || s[i] == '-' || s[i] == '+' || s[i] == 'e' || s[i] == 'E')) i++;
      if (st == i) { err = "bad value for \"" + key + "\""; return false; }
      v.num = std::strtod(s.substr(st, i - st).c_str(), nullptr);
    }
    out.emplace_back(std::move(key), std::move(v));
    ws();
    if (i < s.size() && s[i] == ',') { i++; continue; }
    if (i < s.size() && s[i] == '}') return true;
    err = "expected ',' or '}' near offset " + std::to_string(i);
    return false;
  }
}

bool parseColor(const std::string& v, Color& c) {
  if (v.size() < 7 || v[0] != '#' || (v.size() != 7 && v.size() != 9)) return false;
  for (size_t k = 1; k < v.size(); k++) if (!std::isxdigit(static_cast<unsigned char>(v[k]))) return false;
  uint32_t rgb = uint32_t(std::stoul(v.substr(1, 6), nullptr, 16));
  uint8_t a = v.size() == 9 ? uint8_t(std::stoul(v.substr(7, 2), nullptr, 16)) : 255;
  c = Color::hex(rgb, a);
  return true;
}

} // namespace

bool Theme::applyJson(const std::string& json, std::string* err) {
  std::vector<std::pair<std::string, JsonValue>> kv;
  std::string e;
  if (!parseFlatJson(json, kv, e)) { if (err) *err = "theme JSON: " + e; return false; }
  Theme t = *this;
  std::string warn;
  for (auto& [k, v] : kv)
    if (k == "base") {
      Theme b = v.str == "light" ? Theme::light() : Theme::dark();
      t.adoptStyle(b);
    }
  for (auto& [k, v] : kv) {
    if (k == "base" || k == "name") continue;
    bool found = false;
    for (auto& tok : colorTokens())
      if (k == tok.name) {
        Color c;
        if (!v.isStr || !parseColor(v.str, c)) { if (err) *err = "theme JSON: \"" + k + "\" needs a colour like \"#rrggbb\""; return false; }
        t.*tok.member = c;
        found = true;
      }
    for (auto& tok : metricTokens())
      if (k == tok.name) {
        if (v.isStr) { if (err) *err = "theme JSON: \"" + k + "\" needs a number"; return false; }
        t.*tok.member = float(v.num);
        found = true;
      }
    if (!found) warn += (warn.empty() ? "" : ", ") + k;
  }
  adoptStyle(t);
  if (err) *err = warn.empty() ? std::string() : "unknown keys ignored: " + warn;
  return true;
}

void Theme::loadFonts(const std::string& dir) {
  fontDir = dir;
  auto load = [&](const char* file, int px) { return std::make_shared<Font>(dir + "/fonts/" + file, px); };
  ui = load("Inter-Regular.otf", 12);
  medium = load("Inter-Medium.otf", 12);
  semibold = load("Inter-SemiBold.otf", 12);
  small = load("Inter-Regular.otf", 11);
  mono = load("DejaVuSansMono.ttf", 11);
  monoLarge = load("DejaVuSansMono.ttf", 14);
}

namespace {
Theme g_theme = Theme::dark();
}
const Theme& theme() { return g_theme; }
Theme& themeMutable() { return g_theme; }

} // namespace prism
