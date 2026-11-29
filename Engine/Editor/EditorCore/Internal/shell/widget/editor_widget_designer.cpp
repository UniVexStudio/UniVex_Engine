// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_designer.h"

#include "prism/Application.h"
#include "prism/Canvas.h"
#include "prism/Font.h"
#include "prism/Theme.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AE::Editor {
namespace {

/// The UI font at a pixel size (the game's text drawn as big as it will be on screen).
const prism::Font& FontAt(const float px, const bool bold) {
    static std::map<std::pair<int, bool>, std::shared_ptr<prism::Font>> cache;
    const int size = std::clamp(static_cast<int>(std::lround(px)), 6, 160);
    const auto key = std::make_pair(size, bold);
    if (const auto it = cache.find(key); it != cache.end()) {
        return *it->second;
    }
    auto font = std::make_shared<prism::Font>(prism::theme().fontDir + "/fonts/" + (bold ? "Inter-SemiBold.otf" : "Inter-Regular.otf"), size);
    if (!font->ok()) {
        return bold ? *prism::theme().semibold : *prism::theme().ui;
    }
    cache[key] = font;
    return *font;
}

[[nodiscard]] prism::Color Mix(const prism::Color a, const prism::Color b, const float t) {
    const auto lerp = [t](const std::uint8_t x, const std::uint8_t y) {
        return static_cast<std::uint8_t>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * t));
    };
    return prism::Color(lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b), lerp(a.a, b.a));
}

} // namespace

WidgetDesignerView::WidgetDesignerView() {
    setTooltip("Designer: click a widget to select it, drag it to move it");
}

void WidgetDesignerView::SetItems(std::vector<Item> items) {
    m_items = std::move(items);
    invalidate();
}

void WidgetDesignerView::SetSelected(const Scene::Entity entity) {
    // The editor reports its one selected entity every frame: when that is already the primary
    // one of the designer's selection, a larger selection is left as it is.
    if (m_selected == entity && (entity == Scene::kInvalidEntity ? m_selection.empty() : IsSelected(entity))) {
        return;
    }
    m_selected = entity;
    m_selection.clear();
    if (entity != Scene::kInvalidEntity) {
        m_selection.push_back(entity);
    }
    invalidate();
}

bool WidgetDesignerView::IsSelected(const Scene::Entity entity) const {
    return std::find(m_selection.begin(), m_selection.end(), entity) != m_selection.end();
}

void WidgetDesignerView::SetSelection(std::vector<Scene::Entity> selection, const Scene::Entity primary) {
    SetSelectionInternal(std::move(selection), primary, false);
}

void WidgetDesignerView::SetSelectionInternal(std::vector<Scene::Entity> selection, const Scene::Entity primary, const bool notify) {
    std::vector<Scene::Entity> unique;
    for (const Scene::Entity entity : selection) {
        if (entity != Scene::kInvalidEntity && std::find(unique.begin(), unique.end(), entity) == unique.end()) {
            unique.push_back(entity);
        }
    }
    m_selection = std::move(unique);
    m_selected = primary;
    if (primary != Scene::kInvalidEntity && !IsSelected(primary)) {
        m_selection.push_back(primary);
    }
    invalidate();
    if (notify) {
        if (onSelectionChanged) {
            onSelectionChanged(m_selection);
        }
        if (onPicked) {
            onPicked(primary);
        }
    }
}

std::vector<const WidgetDesignerView::Item*> WidgetDesignerView::SelectedRoots() const {
    std::vector<const Item*> roots;
    for (const Item& item : m_items) {
        if (item.visible && item.kind != Kind::Canvas && IsSelected(item.entity) && !IsSelected(item.parent)) {
            roots.push_back(&item);
        }
    }
    return roots;
}

prism::Rect WidgetDesignerView::GroupBounds() const {
    const std::vector<const Item*> roots = SelectedRoots();
    if (roots.size() < 2U) {
        return prism::Rect{};
    }
    prism::Rect box = roots.front()->rect;
    for (const Item* root : roots) {
        const float right = std::max(box.right(), root->rect.right());
        const float bottom = std::max(box.bottom(), root->rect.bottom());
        box.x = std::min(box.x, root->rect.x);
        box.y = std::min(box.y, root->rect.y);
        box.w = right - box.x;
        box.h = bottom - box.y;
    }
    return box;
}

prism::Rect WidgetDesignerView::DraggedRect(const prism::Rect& start, const int corner, const prism::Vec2 press, const prism::Vec2 pos,
                                            const std::uint8_t mods) {
    const float s = Scale();
    const float dx = std::round((pos.x - press.x) / s);
    const float dy = std::round((pos.y - press.y) / s);
    prism::Rect r = start;
    constexpr float kMinimum = 8.0F;
    const bool left = corner == 0 || corner == 2;
    const bool top = corner == 0 || corner == 1;
    if (left) {
        const float w = std::max(kMinimum, start.w - dx);
        r.x = start.right() - w;
        r.w = w;
    } else {
        r.w = std::max(kMinimum, start.w + dx);
    }
    if (top) {
        const float h = std::max(kMinimum, start.h - dy);
        r.y = start.bottom() - h;
        r.h = h;
    } else {
        r.h = std::max(kMinimum, start.h + dy);
    }
    // The edges being moved snap to the other widgets and the canvas (Alt: not).
    m_guides.clear();
    if ((mods & prism::ModAlt) == 0U) {
        const std::vector<prism::Rect> targets = SnapTargets();
        const unsigned edges = (left ? kEdgeLeft : kEdgeRight) | (top ? kEdgeTop : kEdgeBottom);
        r = SnapResize(r, edges, targets, prism::Rect{0.0F, 0.0F, m_designW, m_designH}, SnapOptions(), &m_guides);
        r = prism::Rect{std::round(r.x), std::round(r.y), std::round(r.w), std::round(r.h)};
        if (r.w < kMinimum) {
            r.x = left ? start.right() - kMinimum : r.x;
            r.w = kMinimum;
        }
        if (r.h < kMinimum) {
            r.y = top ? start.bottom() - kMinimum : r.y;
            r.h = kMinimum;
        }
    }
    return r;
}

bool WidgetDesignerView::ApplyGroupOffsets(const std::vector<std::pair<Scene::Entity, prism::Vec2>>& deltas) {
    std::vector<std::pair<Scene::Entity, prism::Vec2>> moving;
    for (const auto& delta : deltas) {
        if (delta.second.x != 0.0F || delta.second.y != 0.0F) {
            moving.push_back(delta);
        }
    }
    if (moving.empty()) {
        return false;
    }
    for (Item& item : m_items) {
        for (const auto& [root, offset] : moving) {
            if (item.entity == root || item.parent == root) {
                item.rect.x += offset.x;
                item.rect.y += offset.y;
            }
        }
    }
    if (onMovedGroup) {
        onMovedGroup(moving, false);
        onMovedGroup({}, true);
    }
    invalidate();
    return true;
}

bool WidgetDesignerView::AlignSelection(const WidgetAlign align) {
    const std::vector<const Item*> roots = SelectedRoots();
    if (roots.size() < 2U) {
        return false;
    }
    std::vector<prism::Rect> rects;
    for (const Item* item : roots) {
        rects.push_back(item->rect);
    }
    const std::vector<prism::Vec2> offsets = AlignOffsets(rects, align);
    std::vector<std::pair<Scene::Entity, prism::Vec2>> deltas;
    for (std::size_t i = 0U; i < roots.size(); ++i) {
        deltas.emplace_back(roots[i]->entity, offsets[i]);
    }
    return ApplyGroupOffsets(deltas);
}

bool WidgetDesignerView::DistributeSelection(const bool horizontal) {
    const std::vector<const Item*> roots = SelectedRoots();
    if (roots.size() < 3U) {
        return false;
    }
    std::vector<prism::Rect> rects;
    for (const Item* item : roots) {
        rects.push_back(item->rect);
    }
    const std::vector<prism::Vec2> offsets = DistributeOffsets(rects, horizontal);
    std::vector<std::pair<Scene::Entity, prism::Vec2>> deltas;
    for (std::size_t i = 0U; i < roots.size(); ++i) {
        deltas.emplace_back(roots[i]->entity, offsets[i]);
    }
    return ApplyGroupOffsets(deltas);
}

void WidgetDesignerView::SetLivePreview(const Scene::Entity entity) {
    if (m_livePreview != entity) {
        m_livePreview = entity;
        invalidate();
    }
}

prism::Rect WidgetDesignerView::ViewRectOf(const Scene::Entity entity) const {
    for (const Item& item : m_items) {
        if (item.entity != entity || !item.visible) {
            continue;
        }
        const prism::Rect v = ToView(item.rect);
        // Only what is both on the canvas and inside the view is shown.
        const prism::Rect canvas = CanvasRect();
        const prism::Rect view = Viewport();
        const float x0 = std::max({v.x, canvas.x, view.x});
        const float y0 = std::max({v.y, canvas.y, view.y});
        const float x1 = std::min({v.right(), canvas.right(), view.right()});
        const float y1 = std::min({v.bottom(), canvas.bottom(), view.bottom()});
        if (x1 - x0 < 2.0F || y1 - y0 < 2.0F) {
            return prism::Rect{};
        }
        return prism::Rect{std::floor(x0), std::floor(y0), std::floor(x1 - x0), std::floor(y1 - y0)};
    }
    return prism::Rect{};
}

void WidgetDesignerView::SetResolution(const float width, const float height) {
    m_designW = std::max(64.0F, width);
    m_designH = std::max(64.0F, height);
    invalidate();
}

prism::Vec2 WidgetDesignerView::measure(const prism::Vec2 available) {
    return constrain(prism::Vec2{std::max(available.x, 200.0F), std::max(available.y, 150.0F)});
}

prism::Rect WidgetDesignerView::Viewport() const {
    const prism::Rect r = rect();
    // The top strip carries the size and zoom readout.
    return prism::Rect{r.x, r.y + 18.0F, r.w, std::max(0.0F, r.h - 18.0F)};
}

float WidgetDesignerView::Scale() const {
    return m_view.Zoom(Viewport(), m_designW, m_designH);
}

float WidgetDesignerView::Zoom() const {
    return Scale();
}

prism::Rect WidgetDesignerView::CanvasRect() const {
    return m_view.Canvas(Viewport(), m_designW, m_designH);
}

void WidgetDesignerView::FitCanvas() {
    m_view.Fit();
    invalidate();
}

void WidgetDesignerView::ActualSizeCanvas() {
    m_view.ActualSize();
    invalidate();
}

void WidgetDesignerView::SetPreviewState(const PreviewState state) {
    m_previewState = state;
    invalidate();
}

void WidgetDesignerView::SetSafeZone(const WidgetSafeZone zone) {
    m_safeZone = zone;
    invalidate();
}

void WidgetDesignerView::SetSnapping(const bool on) {
    m_snapping = on;
    m_guides.clear();
    invalidate();
}

void WidgetDesignerView::SetGridSize(const float designPixels) {
    m_grid = std::max(0.0F, designPixels);
    invalidate();
}

WidgetSnapOptions WidgetDesignerView::SnapOptions() const {
    // A few window pixels of pull, whatever the zoom.
    return WidgetSnapOptions{m_snapping ? 6.0F / std::max(0.05F, Scale()) : 0.0F, m_grid};
}

std::vector<prism::Rect> WidgetDesignerView::SnapTargets() const {
    std::vector<prism::Rect> targets;
    for (const Item& item : m_items) {
        if (!item.visible || item.kind == Kind::Canvas || IsSelected(item.entity) || IsSelected(item.parent)) {
            continue;
        }
        targets.push_back(item.rect);
    }
    return targets;
}

float WidgetDesignerView::MeasureText(const std::string_view text, const float fontSize) {
    // Measured at a large size and scaled, so small text is not rounded to whole pixels per glyph.
    constexpr float kReferencePx = 64.0F;
    return FontAt(kReferencePx, false).width(text) * (fontSize / kReferencePx);
}

prism::Rect WidgetDesignerView::ToView(const prism::Rect& design) const {
    const prism::Rect canvas = CanvasRect();
    const float s = Scale();
    return prism::Rect{canvas.x + design.x * s, canvas.y + design.y * s, design.w * s, design.h * s};
}

Scene::Entity WidgetDesignerView::Hit(const prism::Vec2 p) const {
    // The last drawn is on top.
    for (auto it = m_items.rbegin(); it != m_items.rend(); ++it) {
        if (it->visible && ToView(it->rect).contains(p)) {
            // A Button's label is part of the Button: the Button is what is picked and moved.
            if (it->kind == Kind::Text && it->parent != Scene::kInvalidEntity) {
                for (const Item& other : m_items) {
                    if (other.entity == it->parent && other.kind == Kind::Button) {
                        return other.entity;
                    }
                }
            }
            return it->entity;
        }
    }
    return Scene::kInvalidEntity;
}

void WidgetDesignerView::paint(prism::Canvas& c) {
    const prism::Theme& t = prism::theme();
    const prism::Rect r = rect();
    c.fillRect(r, prism::Color(24, 25, 28));
    // A faint grid behind the canvas, as a design surface.
    for (float x = r.x + 16.0F; x < r.right(); x += 32.0F) {
        c.vline(std::floor(x), r.y, r.bottom(), prism::Color(30, 31, 35));
    }
    for (float y = r.y + 16.0F; y < r.bottom(); y += 32.0F) {
        c.hline(r.x, r.right(), std::floor(y), prism::Color(30, 31, 35));
    }
    const prism::Rect canvas = CanvasRect();
    const float s = Scale();
    // Everything below is cut to the view: zoomed in, the canvas is bigger than it.
    const prism::Rect view = Viewport();
    c.pushClip(view);
    c.shadow(canvas, 2.0F, 10, prism::Color(0, 0, 0, 120));
    c.fillRect(canvas, prism::Color(46, 52, 62));
    c.gradientV(canvas, prism::Color(54, 62, 76), prism::Color(36, 40, 48));
    c.strokeRect(canvas, prism::Color(90, 96, 108));
    c.popClip();
    // The readout is pinned to the top of the view, so it stays where it can be read when zoomed.
    c.textIn(*t.small, prism::Rect{r.x + 6.0F, r.y + 1.0F, r.w - 12.0F, 16.0F},
             std::to_string(static_cast<int>(m_designW)) + " x " + std::to_string(static_cast<int>(m_designH)) + "   (" +
                 std::to_string(static_cast<int>(std::lround(s * 100.0F))) + "%" + (m_view.IsFit() ? ", fit" : "") +
                 ")   wheel: zoom   middle button: pan   F: fit   1: 100%   G: grid" + (m_grid > 0.0F ? " (on)" : "") +
                 "   Alt: no snap",
             t.textDim, prism::HAlign::Left, false);

    // The canvas cut to the view.
    const float clipX0 = std::max(canvas.x, view.x);
    const float clipY0 = std::max(canvas.y, view.y);
    const prism::Rect canvasClip{clipX0, clipY0, std::max(0.0F, std::min(canvas.right(), view.right()) - clipX0),
                                 std::max(0.0F, std::min(canvas.bottom(), view.bottom()) - clipY0)};
    c.pushClip(canvasClip);
    for (const Item& item : m_items) {
        if (!item.visible) {
            continue;
        }
        const prism::Rect v = ToView(item.rect);
        switch (item.kind) {
            case Kind::Text: {
                const prism::Font& font = FontAt(item.fontSize * s, false);
                const auto drawLines = [&](const prism::Vec2 offset, const prism::Color colour) {
                    for (const auto& [baseline, line] : item.lines) {
                        // `text` takes the line box's top: the baseline less the font's ascent.
                        c.text(font, prism::Vec2{canvas.x + (baseline.x + offset.x) * s, canvas.y + (baseline.y + offset.y) * s - font.ascent()},
                               line, colour);
                    }
                };
                if (item.shadow.a > 0) {
                    drawLines(item.shadowOffset, item.shadow);
                }
                if (item.outlineWidth > 0.0F && item.outline.a > 0) {
                    const float w = item.outlineWidth;
                    for (const prism::Vec2 o : {prism::Vec2{-w, 0.0F}, prism::Vec2{w, 0.0F}, prism::Vec2{0.0F, -w}, prism::Vec2{0.0F, w}}) {
                        drawLines(o, item.outline);
                    }
                }
                drawLines(prism::Vec2{}, item.color);
                break;
            }
            case Kind::Button: {
                // The state being previewed decides the look; at rest, the pointer over it still lights it.
                prism::Color base = item.color;
                if (m_previewState == PreviewState::Hovered) {
                    base = item.hoverColor;
                } else if (m_previewState == PreviewState::Pressed) {
                    base = item.pressedColor;
                } else if (item.entity == m_hover) {
                    base = Mix(item.color, prism::Color(255, 255, 255), 0.12F);
                }
                c.fillRoundRect(v, 4.0F * s, base);
                c.strokeRoundRect(v, 4.0F * s, Mix(base, prism::Color(0, 0, 0), 0.35F));
                break;
            }
            case Kind::Image:
                if (item.picture && !item.picture->Empty()) {
                    c.blitBlend(item.picture->argb.data(), item.picture->width, item.picture->height, item.picture->width, v);
                } else {
                    c.fillRect(v, item.color);
                }
                break;
            case Kind::ProgressBar: {
                c.fillRoundRect(v, 3.0F * s, prism::Color(30, 32, 36));
                prism::Rect fill = v;
                fill.w = std::floor(v.w * std::clamp(item.value, 0.0F, 1.0F));
                c.fillRoundRect(fill, 3.0F * s, prism::Color(88, 180, 110));
                c.strokeRoundRect(v, 3.0F * s, prism::Color(80, 84, 92));
                break;
            }
            case Kind::Slider: {
                const float mid = v.y + v.h * 0.5F;
                c.fillRoundRect(prism::Rect{v.x, mid - 2.0F, v.w, 4.0F}, 2.0F, prism::Color(70, 74, 82));
                const float knobX = v.x + v.w * std::clamp(item.value, 0.0F, 1.0F);
                c.fillRoundRect(prism::Rect{v.x, mid - 2.0F, knobX - v.x, 4.0F}, 2.0F, t.highlight);
                c.fillCircle(prism::Vec2{knobX, mid}, std::max(4.0F, v.h * 0.35F), prism::Color(230, 232, 236));
                break;
            }
            case Kind::CheckBox: {
                const float side = std::min(v.w, v.h);
                const prism::Rect box{v.x, v.y + (v.h - side) * 0.5F, side, side};
                c.fillRoundRect(box, 3.0F, item.checked ? t.highlight : t.field);
                c.strokeRoundRect(box, 3.0F, t.borderStrong);
                if (item.checked) {
                    const prism::Vec2 a{box.x + side * 0.22F, box.y + side * 0.52F};
                    const prism::Vec2 b{box.x + side * 0.42F, box.y + side * 0.72F};
                    const prism::Vec2 d{box.x + side * 0.78F, box.y + side * 0.28F};
                    c.line(a, b, prism::Color(255, 255, 255), std::max(1.5F, side * 0.1F));
                    c.line(b, d, prism::Color(255, 255, 255), std::max(1.5F, side * 0.1F));
                }
                break;
            }
            case Kind::ComboBox: {
                c.fillRoundRect(v, 3.0F * s, prism::Color(34, 34, 40));
                c.strokeRoundRect(v, 3.0F * s, prism::Color(150, 120, 230));
                const prism::Font& font = FontAt(item.fontSize * s, false);
                c.textIn(font, prism::Rect{v.x + 6.0F * s, v.y, v.w - v.h - 8.0F * s, v.h}, item.text, item.color, prism::HAlign::Left, true);
                const float a = std::max(3.0F, v.h * 0.18F);
                const prism::Vec2 mid{v.right() - v.h * 0.5F, v.y + v.h * 0.5F};
                const prism::Vec2 tri[] = {{mid.x - a, mid.y - a * 0.5F}, {mid.x + a, mid.y - a * 0.5F}, {mid.x, mid.y + a * 0.6F}};
                c.fillPolygon(tri, prism::Color(220, 210, 245));
                break;
            }
            case Kind::VerticalBox:
            case Kind::HorizontalBox:
            case Kind::WrapBox:
            case Kind::ScrollBox: {
                // A panel lays its children out; it draws nothing in the game, so the Designer marks
                // where it is with a dashed edge and its name.
                const prism::Color edge = item.kind == Kind::ScrollBox ? prism::Color(60, 200, 190, 200) : prism::Color(245, 160, 60, 200);
                const float dash = 6.0F;
                for (float x = v.x; x < v.right(); x += dash * 2.0F) {
                    c.hline(x, std::min(x + dash, v.right()), std::floor(v.y), edge);
                    c.hline(x, std::min(x + dash, v.right()), std::floor(v.bottom()) - 1.0F, edge);
                }
                for (float y = v.y; y < v.bottom(); y += dash * 2.0F) {
                    c.vline(std::floor(v.x), y, std::min(y + dash, v.bottom()), edge);
                    c.vline(std::floor(v.right()) - 1.0F, y, std::min(y + dash, v.bottom()), edge);
                }
                if (item.kind == Kind::ScrollBox) {
                    const prism::Rect track{v.right() - 8.0F, v.y + 3.0F, 5.0F, v.h - 6.0F};
                    c.fillRoundRect(track, 2.0F, prism::Color(30, 32, 38));
                    c.fillRoundRect(prism::Rect{track.x, track.y, track.w, track.h * 0.35F}, 2.0F, prism::Color(60, 200, 190));
                }
                if (const EditorIcons::Image icon = WidgetIcon(item.kind, 14); icon) {
                    c.blitBlend(icon.pixels, icon.size, icon.size, icon.size, prism::Rect{v.x + 3.0F, v.y + 3.0F, 14.0F, 14.0F});
                }
                c.textIn(*t.small, prism::Rect{v.x + 20.0F, v.y + 2.0F, std::max(0.0F, v.w - 24.0F), 16.0F}, item.name, edge,
                         prism::HAlign::Left, true);
                break;
            }
            case Kind::Border:
                c.fillRoundRect(v, 6.0F * s, item.color);
                c.strokeRoundRect(v, 6.0F * s, Mix(item.color, prism::Color(255, 255, 255), 0.3F), std::max(1, static_cast<int>(3.0F * s)));
                break;
            case Kind::Spacer:
                if (item.entity == m_hover || item.entity == m_selected) {
                    c.fillRect(v, prism::Color(200, 200, 210, 30));
                }
                break;
            case Kind::View3D: {
                if (item.entity == m_livePreview) {
                    // The live picture is drawn under the Designer: leave its place open, and name it.
                    const prism::Rect hole = ViewRectOf(item.entity);
                    if (hole.w > 0.0F) {
                        c.fillRaw(hole, 0x00000000U);
                        const prism::Rect strip{hole.x, hole.y, hole.w, std::min(hole.h, 20.0F)};
                        c.fillRect(strip, prism::Color(10, 12, 18, 150));
                        if (const EditorIcons::Image icon = WidgetIcon(Kind::View3D, 14); icon) {
                            c.blitBlend(icon.pixels, icon.size, icon.size, icon.size, prism::Rect{strip.x + 3.0F, strip.y + 3.0F, 14.0F, 14.0F});
                        }
                        c.textIn(*t.small, prism::Rect{strip.x + 20.0F, strip.y + 2.0F, std::max(0.0F, strip.w - 24.0F), 16.0F}, item.text,
                                 prism::Color(225, 232, 244), prism::HAlign::Left, true);
                    }
                    break;
                }
                // The asset turns here in the game; the Designer shows where, and what.
                c.pushClip(v);
                c.gradientV(v, prism::Color(28, 34, 48), prism::Color(14, 16, 22));
                const float unit = std::min(v.w, v.h);
                const prism::Vec2 mid{v.x + v.w * 0.5F, v.y + v.h * 0.52F};
                const prism::Color figure(70, 110, 170);
                c.fillCircle(prism::Vec2{mid.x, mid.y - unit * 0.24F}, unit * 0.09F, figure);
                c.fillRoundRect(prism::Rect{mid.x - unit * 0.14F, mid.y - unit * 0.13F, unit * 0.28F, unit * 0.32F}, unit * 0.06F, figure);
                c.fillRoundRect(prism::Rect{mid.x - unit * 0.11F, mid.y + unit * 0.17F, unit * 0.09F, unit * 0.2F}, unit * 0.03F, figure);
                c.fillRoundRect(prism::Rect{mid.x + unit * 0.02F, mid.y + unit * 0.17F, unit * 0.09F, unit * 0.2F}, unit * 0.03F, figure);
                for (int i = 0; i < 48; ++i) {
                    const float a0 = static_cast<float>(i) / 48.0F * 6.2832F;
                    const float a1 = static_cast<float>(i + 1) / 48.0F * 6.2832F;
                    if (i % 2 == 0 && std::sin(a0) > -0.2F) {
                        c.line(prism::Vec2{mid.x + std::cos(a0) * unit * 0.36F, mid.y + unit * 0.38F + std::sin(a0) * unit * 0.07F},
                               prism::Vec2{mid.x + std::cos(a1) * unit * 0.36F, mid.y + unit * 0.38F + std::sin(a1) * unit * 0.07F},
                               prism::Color(250, 205, 80, 200), 1.5F);
                    }
                }
                if (const EditorIcons::Image icon = WidgetIcon(Kind::View3D, 16); icon) {
                    c.blitBlend(icon.pixels, icon.size, icon.size, icon.size, prism::Rect{v.x + 4.0F, v.y + 4.0F, 16.0F, 16.0F});
                }
                c.textIn(*t.small, prism::Rect{v.x + 24.0F, v.y + 4.0F, std::max(0.0F, v.w - 28.0F), 16.0F},
                         item.text.empty() ? std::string("3D View - the widget's Stage") : item.text, prism::Color(220, 228, 240),
                         prism::HAlign::Left, true);
                c.textIn(*t.small, prism::Rect{v.x + 4.0F, v.bottom() - 18.0F, std::max(0.0F, v.w - 8.0F), 16.0F}, "Live 3D in the game",
                         prism::Color(150, 160, 178), prism::HAlign::Center, true);
                c.popClip();
                break;
            }
            case Kind::Canvas:
                break;
            case Kind::TextBox: {
                c.fillRoundRect(v, 3.0F * s, prism::Color(22, 23, 26));
                c.strokeRoundRect(v, 3.0F * s, prism::Color(96, 102, 112));
                const prism::Font& font = FontAt(item.fontSize * s, false);
                c.textIn(font, prism::Rect{v.x + 6.0F * s, v.y, v.w - 12.0F * s, v.h}, item.text.empty() ? item.name : item.text,
                         item.text.empty() ? prism::Color(120, 124, 132) : item.color, prism::HAlign::Left, true);
                break;
            }
        }
    }
    c.popClip();

    // A picture being dragged in: where its widget would land.
    if (m_dropHot) {
        const prism::Rect hint = ToView(prism::Rect{std::round(m_dropAt.x), std::round(m_dropAt.y), 128.0F, 128.0F});
        c.pushClip(view);
        c.fillRect(hint, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 60));
        c.strokeRect(hint, t.highlight, 2);
        c.popClip();
    }
    // The safe zone: what lies outside it is shaded, and its edge is drawn.
    if (m_safeZone != WidgetSafeZone::Off) {
        c.pushClip(view);
        const prism::Rect safe = SafeZoneRect(m_safeZone, m_designW, m_designH);
        const prism::Color shade(10, 12, 16, 120);
        const float sx = canvas.x + safe.x * s;
        const float sy = canvas.y + safe.y * s;
        const float sw = safe.w * s;
        const float sh = safe.h * s;
        c.fillRect(prism::Rect{canvas.x, canvas.y, canvas.w, sy - canvas.y}, shade);
        c.fillRect(prism::Rect{canvas.x, sy + sh, canvas.w, canvas.bottom() - (sy + sh)}, shade);
        c.fillRect(prism::Rect{canvas.x, sy, sx - canvas.x, sh}, shade);
        c.fillRect(prism::Rect{sx + sw, sy, canvas.right() - (sx + sw), sh}, shade);
        c.strokeRect(prism::Rect{sx, sy, sw, sh}, prism::Color(240, 200, 70, 200));
        c.popClip();
    }
    // Hover and selection on top: an outline, and handles on the selected one.
    c.pushClip(view);
    for (const Item& item : m_items) {
        const bool chosen = IsSelected(item.entity);
        if (!item.visible || (!chosen && item.entity != m_hover)) {
            continue;
        }
        const prism::Rect v = ToView(item.rect);
        const prism::Rect frame{std::floor(v.x) - 1.0F, std::floor(v.y) - 1.0F, std::ceil(v.w) + 2.0F, std::ceil(v.h) + 2.0F};
        if (chosen) {
            c.strokeRect(frame, t.highlight, item.entity == m_selected ? 2 : 1);
            if (m_selection.size() > 1U) {
                continue;
            }
            for (const prism::Vec2 corner : {frame.pos(), prism::Vec2{frame.right(), frame.y}, prism::Vec2{frame.x, frame.bottom()},
                                             prism::Vec2{frame.right(), frame.bottom()}}) {
                c.fillRect(prism::Rect{corner.x - 3.0F, corner.y - 3.0F, 6.0F, 6.0F}, prism::Color(255, 255, 255));
                c.strokeRect(prism::Rect{corner.x - 3.0F, corner.y - 3.0F, 6.0F, 6.0F}, t.highlight);
            }
            c.textIn(*t.small, prism::Rect{frame.x, frame.bottom() + 3.0F, std::max(frame.w, 160.0F), 14.0F}, item.name, t.highlight,
                     prism::HAlign::Left, true);
        } else {
            c.strokeRect(frame, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 140));
        }
    }
    // The box around several selected widgets, with handles to resize them all.
    if (m_selection.size() > 1U) {
        const prism::Rect box = GroupBounds();
        if (!box.empty()) {
            const prism::Rect v = ToView(box);
            const prism::Rect frame{std::floor(v.x) - 1.0F, std::floor(v.y) - 1.0F, std::ceil(v.w) + 2.0F, std::ceil(v.h) + 2.0F};
            c.strokeRect(frame, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 160), 1);
            for (const prism::Vec2 corner : {frame.pos(), prism::Vec2{frame.right(), frame.y}, prism::Vec2{frame.x, frame.bottom()},
                                             prism::Vec2{frame.right(), frame.bottom()}}) {
                c.fillRect(prism::Rect{corner.x - 3.0F, corner.y - 3.0F, 6.0F, 6.0F}, prism::Color(255, 255, 255));
                c.strokeRect(prism::Rect{corner.x - 3.0F, corner.y - 3.0F, 6.0F, 6.0F}, t.highlight);
            }
        }
    }
    // The marquee being dragged.
    if (m_marquee) {
        const prism::Vec2 a = prism::Vec2{canvas.x + std::min(m_marqueeStart.x, m_marqueeNow.x) * s,
                                           canvas.y + std::min(m_marqueeStart.y, m_marqueeNow.y) * s};
        const prism::Vec2 b = prism::Vec2{canvas.x + std::max(m_marqueeStart.x, m_marqueeNow.x) * s,
                                           canvas.y + std::max(m_marqueeStart.y, m_marqueeNow.y) * s};
        const prism::Rect box{a.x, a.y, b.x - a.x, b.y - a.y};
        c.fillRect(box, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 40));
        c.strokeRect(box, prism::Color(t.highlight.r, t.highlight.g, t.highlight.b, 200));
    }
    // The lines a held widget snapped to.
    for (const WidgetSnapGuide& guide : m_guides) {
        const prism::Color pink(255, 70, 170, 220);
        if (guide.vertical) {
            const float x = std::floor(canvas.x + guide.position * s);
            c.vline(x, canvas.y + guide.from * s, canvas.y + guide.to * s, pink);
        } else {
            const float y = std::floor(canvas.y + guide.position * s);
            c.hline(canvas.x + guide.from * s, canvas.x + guide.to * s, y, pink);
        }
    }
    c.popClip();
}

int WidgetDesignerView::HandleAt(const prism::Vec2 p) const {
    // One selected widget has handles on itself; several, on the box around them all.
    prism::Rect box{};
    if (m_selection.size() > 1U) {
        box = GroupBounds();
        if (box.empty()) {
            return -1;
        }
    } else {
        for (const Item& item : m_items) {
            if (item.entity == m_selected && item.visible && item.kind != Kind::Canvas) {
                box = item.rect;
            }
        }
        if (box.empty()) {
            return -1;
        }
    }
    const prism::Rect v = ToView(box);
    const prism::Rect frame{std::floor(v.x) - 1.0F, std::floor(v.y) - 1.0F, std::ceil(v.w) + 2.0F, std::ceil(v.h) + 2.0F};
    const prism::Vec2 corners[] = {frame.pos(), prism::Vec2{frame.right(), frame.y}, prism::Vec2{frame.x, frame.bottom()},
                                   prism::Vec2{frame.right(), frame.bottom()}};
    for (int i = 0; i < 4; ++i) {
        if (std::fabs(p.x - corners[i].x) <= 6.0F && std::fabs(p.y - corners[i].y) <= 6.0F) {
            return i;
        }
    }
    return -1;
}

prism::Cursor WidgetDesignerView::cursor() const {
    if (m_panning) {
        return prism::Cursor::SizeAll;
    }
    if (m_resizeCorner >= 0 || m_hoverCorner >= 0) {
        return prism::Cursor::SizeAll;
    }
    return m_dragging ? prism::Cursor::SizeAll : (m_hover != Scene::kInvalidEntity ? prism::Cursor::Hand : prism::Cursor::Arrow);
}

bool WidgetDesignerView::onMouseDown(const prism::MouseEvent& e) {
    if (prism::Application::exists()) {
        prism::Application::get().setFocus(this);
    }
    if (e.button == prism::MouseButton::Middle) {
        m_panning = true;
        m_panLast = e.pos;
        return true;
    }
    if (e.button == prism::MouseButton::Right) {
        // Right click: what is under the mouse is selected (if it is not already), and the owner may
        // offer its menu (Align, Distribute ...).
        const Scene::Entity under = Hit(e.pos);
        if (under != Scene::kInvalidEntity && !IsSelected(under)) {
            SetSelectionInternal({under}, under, true);
        }
        return onContextMenu ? (onContextMenu(e.pos), true) : false;
    }
    if (e.button != prism::MouseButton::Left) {
        return false;
    }
    // A corner handle of the selected widget (or of the box around several) resizes it.
    if (const int corner = HandleAt(e.pos); corner >= 0 && m_selection.size() > 1U) {
        m_groupStart.clear();
        for (const Item* root : SelectedRoots()) {
            m_groupStart.emplace_back(root->entity, root->rect);
        }
        m_groupBoundsStart = GroupBounds();
        m_resizeCorner = corner;
        m_resizePress = e.pos;
        m_groupResizing = true;
        m_resized = false;
        return true;
    } else if (corner >= 0) {
        for (const Item& item : m_items) {
            if (item.entity == m_selected) {
                m_resizeCorner = corner;
                m_resizeStart = item.rect;
                m_resizePress = e.pos;
                m_resized = false;
                return true;
            }
        }
    }
    const Scene::Entity hit = Hit(e.pos);
    const bool toggle = (e.mods & (prism::ModShift | prism::ModCtrl)) != 0U;
    m_collapseOnRelease = false;
    if (hit == Scene::kInvalidEntity) {
        // The empty canvas: a marquee starts (Shift or Ctrl adds to what is selected).
        const prism::Vec2 at = m_view.ToDesign(Viewport(), m_designW, m_designH, e.pos);
        m_marquee = true;
        m_marqueeAdds = toggle;
        m_marqueeBase = toggle ? m_selection : std::vector<Scene::Entity>{};
        m_marqueeStart = at;
        m_marqueeNow = at;
        if (!toggle) {
            SetSelectionInternal({}, Scene::kInvalidEntity, true);
        }
        invalidate();
        return true;
    }
    if (toggle) {
        std::vector<Scene::Entity> next = m_selection;
        Scene::Entity primary = m_selected;
        if (const auto it = std::find(next.begin(), next.end(), hit); it != next.end()) {
            next.erase(it);
            primary = next.empty() ? Scene::kInvalidEntity : next.back();
        } else {
            next.push_back(hit);
            primary = hit;
        }
        SetSelectionInternal(std::move(next), primary, true);
        return true;
    }
    if (!IsSelected(hit)) {
        SetSelectionInternal({hit}, hit, true);
    } else {
        // Part of the selection: it stays whole for a drag, and shrinks to this one on a plain click.
        m_collapseOnRelease = m_selection.size() > 1U;
        if (hit != m_selected) {
            SetSelectionInternal(m_selection, hit, true);
        } else if (onPicked) {
            onPicked(hit);
        }
    }
    m_dragging = true;
    m_moved = false;
    m_dragPress = e.pos;
    bool first = true;
    for (const Item* root : SelectedRoots()) {
        if (first) {
            m_dragStartRect = root->rect;
            first = false;
        } else {
            const float right = std::max(m_dragStartRect.right(), root->rect.right());
            const float bottom = std::max(m_dragStartRect.bottom(), root->rect.bottom());
            m_dragStartRect.x = std::min(m_dragStartRect.x, root->rect.x);
            m_dragStartRect.y = std::min(m_dragStartRect.y, root->rect.y);
            m_dragStartRect.w = right - m_dragStartRect.x;
            m_dragStartRect.h = bottom - m_dragStartRect.y;
        }
    }
    invalidate();
    return true;
}

bool WidgetDesignerView::onMouseMove(const prism::MouseEvent& e) {
    if (m_panning) {
        m_view.PanBy(Viewport(), m_designW, m_designH, e.pos - m_panLast);
        m_panLast = e.pos;
        invalidate();
        return true;
    }
    if (m_marquee) {
        m_marqueeNow = m_view.ToDesign(Viewport(), m_designW, m_designH, e.pos);
        invalidate();
        return true;
    }
    if (m_resizeCorner >= 0 && m_groupResizing) {
        const prism::Rect box = DraggedRect(m_groupBoundsStart, m_resizeCorner, m_resizePress, e.pos, e.mods);
        const float scaleX = m_groupBoundsStart.w > 0.0F ? box.w / m_groupBoundsStart.w : 1.0F;
        const float scaleY = m_groupBoundsStart.h > 0.0F ? box.h / m_groupBoundsStart.h : 1.0F;
        // The corner opposite the one held stays where it is.
        const bool left = m_resizeCorner == 0 || m_resizeCorner == 2;
        const bool top = m_resizeCorner == 0 || m_resizeCorner == 1;
        const prism::Vec2 anchor{left ? m_groupBoundsStart.right() : m_groupBoundsStart.x, top ? m_groupBoundsStart.bottom() : m_groupBoundsStart.y};
        std::vector<prism::Rect> starts;
        for (const auto& [entity, rect] : m_groupStart) {
            starts.push_back(rect);
        }
        const std::vector<prism::Rect> scaled = ScaleRectsAbout(starts, anchor, scaleX, scaleY, 4.0F);
        std::vector<std::pair<Scene::Entity, prism::Rect>> now;
        for (std::size_t i = 0U; i < m_groupStart.size(); ++i) {
            now.emplace_back(m_groupStart[i].first, scaled[i]);
            for (Item& item : m_items) {
                if (item.entity == m_groupStart[i].first) {
                    item.rect = scaled[i];
                }
            }
        }
        m_resized = true;
        if (onResizedGroup) {
            onResizedGroup(now, false);
        }
        invalidate();
        return true;
    }
    if (m_resizeCorner >= 0) {
        const prism::Rect r = DraggedRect(m_resizeStart, m_resizeCorner, m_resizePress, e.pos, e.mods);
        for (Item& item : m_items) {
            if (item.entity == m_selected) {
                item.rect = r;
            }
        }
        m_resized = true;
        if (onResized) {
            onResized(m_selected, r, false);
        }
        invalidate();
        return true;
    }
    if (!m_dragging) {
        const int corner = HandleAt(e.pos);
        if (corner != m_hoverCorner) {
            m_hoverCorner = corner;
            invalidate();
        }
        const Scene::Entity hover = Hit(e.pos);
        if (hover != m_hover) {
            m_hover = hover;
            invalidate();
        }
        return false;
    }
    const float s = Scale();
    // Where the held widgets (their bounding box) would be if they followed the mouse exactly, then
    // pulled to a line of the other widgets or the canvas (Alt: not), and always on whole pixels.
    prism::Rect candidate = m_dragStartRect;
    candidate.x += (e.pos.x - m_dragPress.x) / s;
    candidate.y += (e.pos.y - m_dragPress.y) / s;
    m_guides.clear();
    if ((e.mods & prism::ModAlt) == 0U) {
        const WidgetSnapResult snapped =
            SnapMove(candidate, SnapTargets(), prism::Rect{0.0F, 0.0F, m_designW, m_designH}, SnapOptions());
        candidate.x += snapped.offset.x;
        candidate.y += snapped.offset.y;
        m_guides = snapped.guides;
    }
    const std::vector<const Item*> roots = SelectedRoots();
    if (roots.empty()) {
        return true;
    }
    prism::Rect current = roots.front()->rect;
    for (const Item* root : roots) {
        const float right = std::max(current.right(), root->rect.right());
        const float bottom = std::max(current.bottom(), root->rect.bottom());
        current.x = std::min(current.x, root->rect.x);
        current.y = std::min(current.y, root->rect.y);
        current.w = right - current.x;
        current.h = bottom - current.y;
    }
    const float dx = std::round(candidate.x) - current.x;
    const float dy = std::round(candidate.y) - current.y;
    if (dx == 0.0F && dy == 0.0F) {
        invalidate();
        return true;
    }
    m_moved = true;
    std::vector<std::pair<Scene::Entity, prism::Vec2>> deltas;
    for (const Item* root : roots) {
        deltas.emplace_back(root->entity, prism::Vec2{dx, dy});
    }
    for (Item& item : m_items) {
        if (IsSelected(item.entity) || IsSelected(item.parent)) {
            item.rect.x += dx;
            item.rect.y += dy;
        }
    }
    if (m_selection.size() > 1U && onMovedGroup) {
        onMovedGroup(deltas, false);
    } else if (onMoved) {
        onMoved(m_selected, dx, dy, false);
    }
    invalidate();
    return true;
}

bool WidgetDesignerView::onMouseUp(const prism::MouseEvent& e) {
    if (e.button == prism::MouseButton::Middle && m_panning) {
        m_panning = false;
        return true;
    }
    if (e.button == prism::MouseButton::Left && m_marquee) {
        m_marquee = false;
        const prism::Rect box{std::min(m_marqueeStart.x, m_marqueeNow.x), std::min(m_marqueeStart.y, m_marqueeNow.y),
                              std::fabs(m_marqueeNow.x - m_marqueeStart.x), std::fabs(m_marqueeNow.y - m_marqueeStart.y)};
        std::vector<Scene::Entity> picked = m_marqueeBase;
        if (box.w >= 2.0F || box.h >= 2.0F) {
            std::vector<prism::Rect> rects;
            std::vector<Scene::Entity> owners;
            for (const Item& item : m_items) {
                // A canvas is the surface; a Button's label is part of the Button.
                const bool label = item.kind == Kind::Text && item.parent != Scene::kInvalidEntity;
                if (item.visible && item.kind != Kind::Canvas && !label) {
                    rects.push_back(item.rect);
                    owners.push_back(item.entity);
                }
            }
            for (const std::size_t index : RectsTouching(rects, box)) {
                if (std::find(picked.begin(), picked.end(), owners[index]) == picked.end()) {
                    picked.push_back(owners[index]);
                }
            }
        }
        const Scene::Entity primary = picked.empty() ? Scene::kInvalidEntity : picked.back();
        SetSelectionInternal(std::move(picked), primary, true);
        return true;
    }
    if (e.button == prism::MouseButton::Left && m_resizeCorner >= 0 && m_groupResizing) {
        m_resizeCorner = -1;
        m_groupResizing = false;
        m_guides.clear();
        if (m_resized && onResizedGroup) {
            std::vector<std::pair<Scene::Entity, prism::Rect>> finalRects;
            for (const auto& [entity, start] : m_groupStart) {
                for (const Item& item : m_items) {
                    if (item.entity == entity) {
                        finalRects.emplace_back(entity, item.rect);
                    }
                }
            }
            onResizedGroup(finalRects, true);
        }
        m_resized = false;
        m_groupStart.clear();
        return true;
    }
    if (e.button == prism::MouseButton::Left && m_resizeCorner >= 0) {
        m_resizeCorner = -1;
        m_guides.clear();
        if (m_resized && onResized) {
            for (const Item& item : m_items) {
                if (item.entity == m_selected) {
                    onResized(m_selected, item.rect, true);
                }
            }
        }
        m_resized = false;
        return true;
    }
    if (e.button != prism::MouseButton::Left || !m_dragging) {
        return false;
    }
    m_dragging = false;
    m_guides.clear();
    if (m_moved) {
        if (m_selection.size() > 1U && onMovedGroup) {
            onMovedGroup({}, true);
        } else if (onMoved) {
            onMoved(m_selected, 0.0F, 0.0F, true);
        }
    } else if (m_collapseOnRelease && m_selected != Scene::kInvalidEntity) {
        SetSelectionInternal({m_selected}, m_selected, true);
    }
    m_collapseOnRelease = false;
    m_moved = false;
    return true;
}

bool WidgetDesignerView::IsDroppableImage(const std::string_view contentPath) {
    std::string extension = std::filesystem::path(std::string(contentPath)).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return extension == ".aetex" || extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".bmp" ||
           extension == ".tga";
}

bool WidgetDesignerView::onDragEnter(const prism::DragDropEvent& e) {
    return onDragOver(e);
}

bool WidgetDesignerView::onDragOver(const prism::DragDropEvent& e) {
    const std::string* path = e.operation && e.operation->tag() == "ae.content" ? e.operation->getPayload<std::string>() : nullptr;
    const std::string* widget = e.operation && e.operation->tag() == "ae.widget" ? e.operation->getPayload<std::string>() : nullptr;
    const bool accepts = (path != nullptr && IsDroppableImage(*path)) || (widget != nullptr && !widget->empty());
    if (accepts) {
        const prism::Vec2 at = m_view.ToDesign(Viewport(), m_designW, m_designH, e.pos);
        if (!m_dropHot || at != m_dropAt) {
            m_dropAt = at;
            invalidate();
        }
    }
    if (accepts != m_dropHot) {
        m_dropHot = accepts;
        invalidate();
    }
    return accepts;
}

void WidgetDesignerView::onDragLeave() {
    m_dropHot = false;
    invalidate();
}

bool WidgetDesignerView::onDrop(const prism::DragDropEvent& e) {
    const bool accepted = onDragOver(e);
    m_dropHot = false;
    invalidate();
    if (!accepted) {
        return false;
    }
    if (e.operation->tag() == "ae.widget") {
        if (!onPaletteDropped) {
            return false;
        }
        const prism::Vec2 spot{std::clamp(std::round(m_dropAt.x), 0.0F, m_designW), std::clamp(std::round(m_dropAt.y), 0.0F, m_designH)};
        onPaletteDropped(*e.operation->getPayload<std::string>(), spot);
        return true;
    }
    if (!onImageDropped) {
        return false;
    }
    // The picture's top-left lands where the cursor is, on whole design pixels, inside the canvas.
    const prism::Vec2 at{std::clamp(std::round(m_dropAt.x), 0.0F, m_designW), std::clamp(std::round(m_dropAt.y), 0.0F, m_designH)};
    onImageDropped(*e.operation->getPayload<std::string>(), at);
    return true;
}

bool WidgetDesignerView::onMouseWheel(const prism::MouseEvent& e) {
    if (e.wheel.y == 0.0F) {
        return false;
    }
    const prism::Rect viewport = Viewport();
    if ((e.mods & prism::ModShift) != 0U || (e.mods & prism::ModCtrl) != 0U) {
        // Shift: sideways; Ctrl: up and down. A notch moves 60 window pixels.
        const float step = e.wheel.y * 60.0F;
        m_view.PanBy(viewport, m_designW, m_designH,
                     (e.mods & prism::ModShift) != 0U ? prism::Vec2{step, 0.0F} : prism::Vec2{0.0F, step});
    } else {
        m_view.ZoomAround(viewport, m_designW, m_designH, e.pos, e.wheel.y > 0.0F ? 1.15F : 1.0F / 1.15F);
    }
    invalidate();
    return true;
}

bool WidgetDesignerView::onKeyDown(const prism::KeyEvent& e) {
    if ((e.mods & (prism::ModCtrl | prism::ModAlt)) != 0U) {
        return false;
    }
    if (e.key == prism::Key::F) {
        FitCanvas();
        return true;
    }
    if (e.key == prism::Key::N1) {
        ActualSizeCanvas();
        return true;
    }
    if (e.key == prism::Key::G) {
        SetGridSize(m_grid > 0.0F ? 0.0F : 8.0F);
        return true;
    }
    return false;
}

} // namespace AE::Editor
