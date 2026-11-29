// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "editor_widget_arrange.h"
#include "editor_widget_canvas_view.h"
#include "editor_widget_icons.h"
#include "editor_widget_image.h"
#include "editor_widget_safe_zone.h"
#include "editor_widget_snap.h"
#include "entity.h"
#include "prism/Theme.h"
#include "prism/DragDrop.h"
#include "prism/Widget.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AE::Editor {

/// The Widget Editor's Designer: a Widget Blueprint's screen at its design resolution, scaled to
/// fit, every widget drawn the way the game draws it (text, buttons, images, bars, sliders, check
/// boxes, text boxes). Clicking picks a widget; dragging moves it (one undo step, made by the
/// owner through onMoved). What it shows is given to it (SetItems) from the open document.
/// The mouse wheel zooms around the cursor, the middle button drags the canvas, Shift+wheel and
/// Ctrl+wheel pan sideways and up and down, F fits the canvas and 1 shows it at 100%.
/// A widget that is moved or resized snaps to the edges and centres of the others and of the
/// canvas (pink guides show to what); holding Alt turns that off, and G switches an 8-pixel grid.
class WidgetDesignerView final : public prism::Widget {
public:
    using Kind = WidgetKind;

    struct Item {
        Scene::Entity entity = Scene::kInvalidEntity;
        /// The widget it sits in (a Button's label sits in the Button), or none.
        Scene::Entity parent = Scene::kInvalidEntity;
        Kind kind = Kind::Image;
        std::string name;
        /// Design pixels: top-left origin, as the runtime lays them out.
        prism::Rect rect{};
        std::string text;
        prism::Color color{255, 255, 255};
        /// A Button's colours when the pointer is over it and when it is pressed.
        /// An Image's picture (already tinted), or none: it is then a flat colour.
        std::shared_ptr<const WidgetImagePixels> picture;
        prism::Color hoverColor{255, 255, 255};
        prism::Color pressedColor{255, 255, 255};
        float fontSize = 16.0F;
        /// Text laid out as the runtime lays it out: each line's baseline start (design pixels).
        std::vector<std::pair<prism::Vec2, std::string>> lines;
        prism::Color shadow{0, 0, 0, 0};
        prism::Vec2 shadowOffset{};
        prism::Color outline{0, 0, 0, 0};
        float outlineWidth = 0.0F;
        /// A bar's or slider's fraction, a check box's state.
        float value = 0.0F;
        bool checked = false;
        bool visible = true;
    };

    WidgetDesignerView();
    /// The width of `text` at `fontSize` design pixels, in the Designer's own font.
    [[nodiscard]] static float MeasureText(std::string_view text, float fontSize);

    void SetItems(std::vector<Item> items);
    [[nodiscard]] const std::vector<Item>& Items() const noexcept { return m_items; }
    /// The one selected widget (kInvalidEntity: none); the selection becomes just it, unless it is
    /// already the primary one of a larger selection.
    void SetSelected(Scene::Entity entity);
    /// Everything selected (Shift or Ctrl click adds and removes, a marquee drag picks a group); the
    /// primary one, the last picked, is the one the Inspector shows.
    [[nodiscard]] const std::vector<Scene::Entity>& Selection() const noexcept { return m_selection; }
    void SetSelection(std::vector<Scene::Entity> selection, Scene::Entity primary);
    /// Lines the selected widgets up (needs two), or spreads them with equal gaps (needs three).
    /// Reported as one group move. False when there was nothing to do.
    bool AlignSelection(WidgetAlign align);
    bool DistributeSelection(bool horizontal);
    /// The 3D View whose live picture the owner draws under the Designer: its rect is left open.
    void SetLivePreview(Scene::Entity entity);
    [[nodiscard]] Scene::Entity LivePreview() const noexcept { return m_livePreview; }
    /// Where a widget is drawn, in window pixels, cut to the visible canvas (empty when it is not shown).
    [[nodiscard]] prism::Rect ViewRectOf(Scene::Entity entity) const;
    void SetResolution(float width, float height);
    [[nodiscard]] float Width() const noexcept { return m_designW; }
    [[nodiscard]] float Height() const noexcept { return m_designH; }

    /// A widget clicked (kInvalidEntity: the empty canvas).
    std::function<void(Scene::Entity)> onPicked;
    /// The selection changed (a click, a toggle, a marquee), the primary one last.
    std::function<void(const std::vector<Scene::Entity>&)> onSelectionChanged;
    /// A picture from the Content Browser dropped on the canvas: its content path, and where (design
    /// pixels, the top-left of the widget to make).
    std::function<void(const std::string&, prism::Vec2)> onImageDropped;
    /// A widget kind dragged out of the Palette and dropped on the canvas: its id, and where (design pixels).
    std::function<void(const std::string&, prism::Vec2)> onPaletteDropped;
    /// Right click at a window position: the owner shows its menu (Align, Distribute ...).
    std::function<void(prism::Vec2)> onContextMenu;
    /// A group of selected widgets resized from the handles of the box around them: each one's new
    /// rectangle (design pixels), live while held, then the final ones with `finished`.
    std::function<void(const std::vector<std::pair<Scene::Entity, prism::Rect>>&, bool finished)> onResizedGroup;
    /// Several widgets moved at once (a selection dragged, aligned or spread): each with its own
    /// offset in design pixels, live while held, then an empty list with `finished`.
    std::function<void(const std::vector<std::pair<Scene::Entity, prism::Vec2>>&, bool finished)> onMovedGroup;
    /// A widget dragged by `delta` design pixels: live while held, `finished` when let go.
    std::function<void(Scene::Entity, float dx, float dy, bool finished)> onMoved;
    /// A widget resized from one of its corner handles to `rect` (design pixels): live, then `finished`.
    std::function<void(Scene::Entity, prism::Rect rect, bool finished)> onResized;

    /// The canvas fitted whole in the view (the default), or at one design pixel per window pixel.
    void FitCanvas();
    void ActualSizeCanvas();
    /// The scale the canvas is drawn at (window pixels per design pixel).
    [[nodiscard]] float Zoom() const;
    /// Snapping to the other widgets and the canvas (on by default), and the grid (0: off).
    void SetSnapping(bool on);
    [[nodiscard]] bool Snapping() const noexcept { return m_snapping; }
    void SetGridSize(float designPixels);
    [[nodiscard]] float GridSize() const noexcept { return m_grid; }
    /// How the Buttons are drawn: as they rest, as when the pointer is over them, or pressed - to
    /// see and tune each look without running the game.
    enum class PreviewState { Normal, Hovered, Pressed };
    void SetPreviewState(PreviewState state);
    [[nodiscard]] PreviewState GetPreviewState() const noexcept { return m_previewState; }
    /// A safe-zone guide shaded over the canvas (the TV's title-safe area, a phone's cut-out ...).
    void SetSafeZone(WidgetSafeZone zone);
    [[nodiscard]] WidgetSafeZone SafeZone() const noexcept { return m_safeZone; }
    /// The guides shown while a widget is held (design pixels), empty when nothing is held.
    [[nodiscard]] const std::vector<WidgetSnapGuide>& Guides() const noexcept { return m_guides; }
    [[nodiscard]] const WidgetCanvasView& CanvasViewState() const noexcept { return m_view; }

    prism::Vec2 measure(prism::Vec2 available) override;
    void paint(prism::Canvas& c) override;
    bool onMouseDown(const prism::MouseEvent& e) override;
    bool onMouseMove(const prism::MouseEvent& e) override;
    bool onMouseUp(const prism::MouseEvent& e) override;
    bool onMouseWheel(const prism::MouseEvent& e) override;
    bool onKeyDown(const prism::KeyEvent& e) override;
    bool focusable() const override { return true; }
    bool onDragEnter(const prism::DragDropEvent& e) override;
    bool onDragOver(const prism::DragDropEvent& e) override;
    void onDragLeave() override;
    bool onDrop(const prism::DragDropEvent& e) override;
    /// Whether a Content Browser path names a picture a widget can show.
    [[nodiscard]] static bool IsDroppableImage(std::string_view contentPath);
    prism::Cursor cursor() const override;

private:
    /// The part of the view the canvas lives in (below the title strip).
    [[nodiscard]] prism::Rect Viewport() const;
    /// Where the design canvas sits in the view, and its scale.
    [[nodiscard]] prism::Rect CanvasRect() const;
    [[nodiscard]] float Scale() const;
    [[nodiscard]] prism::Rect ToView(const prism::Rect& design) const;
    [[nodiscard]] Scene::Entity Hit(prism::Vec2 p) const;

    std::vector<Item> m_items;
    Scene::Entity m_selected = Scene::kInvalidEntity;
    Scene::Entity m_hover = Scene::kInvalidEntity;
    Scene::Entity m_livePreview = Scene::kInvalidEntity;
    /// The selected widget's corner handle under `p` (0 top-left, 1 top-right, 2 bottom-left,
    /// 3 bottom-right), or -1.
    [[nodiscard]] int HandleAt(prism::Vec2 p) const;
    int m_resizeCorner = -1;
    int m_hoverCorner = -1;
    prism::Rect m_resizeStart{};
    prism::Vec2 m_resizePress{};
    bool m_resized = false;
    /// The rectangles a held widget snaps to: every shown widget but it and what is inside it.
    [[nodiscard]] std::vector<prism::Rect> SnapTargets() const;
    [[nodiscard]] WidgetSnapOptions SnapOptions() const;
    /// The selected widgets that are not inside another selected one: what a drag or an align moves.
    [[nodiscard]] std::vector<const Item*> SelectedRoots() const;
    /// The box around the selected roots, or empty when fewer than two are selected.
    [[nodiscard]] prism::Rect GroupBounds() const;
    /// `start` dragged from `corner` (0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right) to the
    /// mouse at `pos`, snapped unless Alt is held, never smaller than a few pixels.
    [[nodiscard]] prism::Rect DraggedRect(const prism::Rect& start, int corner, prism::Vec2 press, prism::Vec2 pos, std::uint8_t mods);
    std::vector<std::pair<Scene::Entity, prism::Rect>> m_groupStart;
    prism::Rect m_groupBoundsStart{};
    bool m_groupResizing = false;
    void SetSelectionInternal(std::vector<Scene::Entity> selection, Scene::Entity primary, bool notify);
    /// Moves the given roots (and what is inside them) by their own offsets and reports it as one
    /// group move. False when every offset is zero.
    bool ApplyGroupOffsets(const std::vector<std::pair<Scene::Entity, prism::Vec2>>& deltas);
    [[nodiscard]] bool IsSelected(Scene::Entity entity) const;
    std::vector<Scene::Entity> m_selection;
    /// Left pressed on a widget that was already one of several: it only becomes the one selected if
    /// the mouse is let go without having moved it.
    bool m_collapseOnRelease = false;
    bool m_marquee = false;
    bool m_marqueeAdds = false;
    prism::Vec2 m_marqueeStart{};
    prism::Vec2 m_marqueeNow{};
    std::vector<Scene::Entity> m_marqueeBase;
    WidgetCanvasView m_view;
    WidgetSafeZone m_safeZone = WidgetSafeZone::Off;
    PreviewState m_previewState = PreviewState::Normal;
    bool m_snapping = true;
    float m_grid = 0.0F;
    std::vector<WidgetSnapGuide> m_guides;
    prism::Rect m_dragStartRect{};
    prism::Vec2 m_dragPress{};
    bool m_dropHot = false;
    prism::Vec2 m_dropAt{};
    bool m_panning = false;
    prism::Vec2 m_panLast{};
    float m_designW = 1920.0F;
    float m_designH = 1080.0F;
    bool m_dragging = false;
    bool m_moved = false;
};

} // namespace AE::Editor
