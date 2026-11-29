// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "editor_widget_canvas_view.h"
#include "editor_widget_designer.h"

namespace AE::Editor {
namespace {

constexpr float kDesignW = 1920.0F;
constexpr float kDesignH = 1080.0F;
const prism::Rect kViewport{100.0F, 50.0F, 1000.0F, 600.0F};

TEST(WidgetCanvasViewTest, FitShowsTheWholeCanvasCentredInsideTheViewport) {
    const WidgetCanvasView view;
    const prism::Rect canvas = view.Canvas(kViewport, kDesignW, kDesignH);
    EXPECT_TRUE(view.IsFit());
    EXPECT_GE(canvas.x, kViewport.x + WidgetCanvasView::kFitMargin - 1.0F);
    EXPECT_LE(canvas.right(), kViewport.right() - WidgetCanvasView::kFitMargin + 1.0F);
    EXPECT_GE(canvas.y, kViewport.y + WidgetCanvasView::kFitMargin - 1.0F);
    EXPECT_LE(canvas.bottom(), kViewport.bottom() - WidgetCanvasView::kFitMargin + 1.0F);
    EXPECT_NEAR(canvas.center().x, kViewport.center().x, 1.0F);
    EXPECT_NEAR(canvas.center().y, kViewport.center().y, 1.0F);
    EXPECT_NEAR(canvas.w / canvas.h, kDesignW / kDesignH, 0.01F);
}

TEST(WidgetCanvasViewTest, ZoomKeepsTheDesignPointUnderTheCursorStill) {
    WidgetCanvasView view;
    const prism::Vec2 cursor{820.0F, 210.0F};
    const prism::Vec2 before = view.ToDesign(kViewport, kDesignW, kDesignH, cursor);
    view.ZoomAround(kViewport, kDesignW, kDesignH, cursor, 1.15F);
    view.ZoomAround(kViewport, kDesignW, kDesignH, cursor, 1.15F);
    view.ZoomAround(kViewport, kDesignW, kDesignH, cursor, 1.15F);
    const prism::Vec2 after = view.ToDesign(kViewport, kDesignW, kDesignH, cursor);
    EXPECT_FALSE(view.IsFit());
    EXPECT_NEAR(before.x, after.x, 0.01F);
    EXPECT_NEAR(before.y, after.y, 0.01F);
    const prism::Vec2 back = view.ToWindow(kViewport, kDesignW, kDesignH, after);
    EXPECT_NEAR(back.x, cursor.x, 0.01F);
    EXPECT_NEAR(back.y, cursor.y, 0.01F);
}

TEST(WidgetCanvasViewTest, ZoomOutAroundTheCursorAlsoKeepsThePointStill) {
    WidgetCanvasView view;
    view.ActualSize();
    const prism::Vec2 cursor{300.0F, 400.0F};
    const prism::Vec2 before = view.ToDesign(kViewport, kDesignW, kDesignH, cursor);
    view.ZoomAround(kViewport, kDesignW, kDesignH, cursor, 1.0F / 1.15F);
    const prism::Vec2 after = view.ToDesign(kViewport, kDesignW, kDesignH, cursor);
    EXPECT_NEAR(before.x, after.x, 0.01F);
    EXPECT_NEAR(before.y, after.y, 0.01F);
}

TEST(WidgetCanvasViewTest, ZoomStaysBetweenTheLimits) {
    WidgetCanvasView view;
    for (int i = 0; i < 80; ++i) {
        view.ZoomAround(kViewport, kDesignW, kDesignH, kViewport.center(), 1.5F);
    }
    EXPECT_FLOAT_EQ(view.Zoom(kViewport, kDesignW, kDesignH), WidgetCanvasView::kMaxZoom);
    for (int i = 0; i < 80; ++i) {
        view.ZoomAround(kViewport, kDesignW, kDesignH, kViewport.center(), 1.0F / 1.5F);
    }
    EXPECT_FLOAT_EQ(view.Zoom(kViewport, kDesignW, kDesignH), WidgetCanvasView::kMinZoom);
    // A factor that is not positive changes nothing.
    view.ZoomAround(kViewport, kDesignW, kDesignH, kViewport.center(), 0.0F);
    EXPECT_FLOAT_EQ(view.Zoom(kViewport, kDesignW, kDesignH), WidgetCanvasView::kMinZoom);
}

TEST(WidgetCanvasViewTest, ActualSizeIsOneDesignPixelPerWindowPixelAndFitComesBack) {
    WidgetCanvasView view;
    view.ActualSize();
    const prism::Rect canvas = view.Canvas(kViewport, kDesignW, kDesignH);
    EXPECT_FLOAT_EQ(canvas.w, kDesignW);
    EXPECT_FLOAT_EQ(canvas.h, kDesignH);
    EXPECT_NEAR(canvas.center().x, kViewport.center().x, 1.0F);
    view.Fit();
    EXPECT_TRUE(view.IsFit());
    EXPECT_LT(view.Zoom(kViewport, kDesignW, kDesignH), 1.0F);
}

TEST(WidgetCanvasViewTest, PanMovesTheCanvasButNeverLosesIt) {
    WidgetCanvasView view;
    view.ActualSize();
    const prism::Rect centred = view.Canvas(kViewport, kDesignW, kDesignH);
    view.PanBy(kViewport, kDesignW, kDesignH, prism::Vec2{-40.0F, 25.0F});
    const prism::Rect moved = view.Canvas(kViewport, kDesignW, kDesignH);
    EXPECT_FLOAT_EQ(moved.x, centred.x - 40.0F);
    EXPECT_FLOAT_EQ(moved.y, centred.y + 25.0F);

    view.PanBy(kViewport, kDesignW, kDesignH, prism::Vec2{-100000.0F, -100000.0F});
    prism::Rect lost = view.Canvas(kViewport, kDesignW, kDesignH);
    EXPECT_GE(lost.right(), kViewport.x + WidgetCanvasView::kKeepVisible - 1.0F);
    EXPECT_GE(lost.bottom(), kViewport.y + WidgetCanvasView::kKeepVisible - 1.0F);
    view.PanBy(kViewport, kDesignW, kDesignH, prism::Vec2{100000.0F, 100000.0F});
    lost = view.Canvas(kViewport, kDesignW, kDesignH);
    EXPECT_LE(lost.x, kViewport.right() - WidgetCanvasView::kKeepVisible + 1.0F);
    EXPECT_LE(lost.y, kViewport.bottom() - WidgetCanvasView::kKeepVisible + 1.0F);
}

TEST(WidgetCanvasViewTest, PanFromFitKeepsTheCurrentScale) {
    WidgetCanvasView view;
    const float fitZoom = view.Zoom(kViewport, kDesignW, kDesignH);
    view.PanBy(kViewport, kDesignW, kDesignH, prism::Vec2{10.0F, 0.0F});
    EXPECT_FALSE(view.IsFit());
    EXPECT_FLOAT_EQ(view.Zoom(kViewport, kDesignW, kDesignH), fitZoom);
}

// ---- the Designer view

struct DesignerFixture {
    WidgetDesignerView designer;
    Scene::Entity button{3, 1};
    Scene::Entity other{4, 1};
    Scene::Entity picked = Scene::kInvalidEntity;

    DesignerFixture() {
        designer.SetResolution(kDesignW, kDesignH);
        designer.arrange(prism::Rect{0.0F, 0.0F, 1018.0F, 618.0F});
        WidgetDesignerView::Item a;
        a.entity = button;
        a.kind = WidgetDesignerView::Kind::Button;
        a.name = "Play";
        a.rect = prism::Rect{900.0F, 500.0F, 200.0F, 80.0F};
        WidgetDesignerView::Item b;
        b.entity = other;
        b.kind = WidgetDesignerView::Kind::Image;
        b.name = "Logo";
        b.rect = prism::Rect{100.0F, 100.0F, 300.0F, 200.0F};
        designer.SetItems({a, b});
        designer.onPicked = [this](const Scene::Entity e) { picked = e; };
    }

    [[nodiscard]] prism::Vec2 Window(const prism::Vec2 design) const {
        const prism::Rect r = designer.rect();
        const prism::Rect viewport{r.x, r.y + 18.0F, r.w, r.h - 18.0F};
        return designer.CanvasViewState().ToWindow(viewport, kDesignW, kDesignH, design);
    }

    void Click(const prism::Vec2 at) {
        prism::MouseEvent e;
        e.pos = at;
        e.button = prism::MouseButton::Left;
        designer.onMouseDown(e);
        designer.onMouseUp(e);
    }

    bool Wheel(const prism::Vec2 at, const float y, const std::uint8_t mods = 0) {
        prism::MouseEvent e;
        e.pos = at;
        e.wheel = prism::Vec2{0.0F, y};
        e.mods = mods;
        return designer.onMouseWheel(e);
    }
};

TEST(WidgetDesignerViewTest, WheelZoomsAroundTheCursorAndKeepsThePointUnderIt) {
    DesignerFixture f;
    const float fit = f.designer.Zoom();
    const prism::Vec2 cursor = f.Window(prism::Vec2{1000.0F, 540.0F});
    EXPECT_TRUE(f.Wheel(cursor, 1.0F));
    EXPECT_TRUE(f.Wheel(cursor, 1.0F));
    EXPECT_GT(f.designer.Zoom(), fit);
    EXPECT_FALSE(f.designer.CanvasViewState().IsFit());
    const prism::Vec2 still = f.Window(prism::Vec2{1000.0F, 540.0F});
    EXPECT_NEAR(still.x, cursor.x, 0.5F);
    EXPECT_NEAR(still.y, cursor.y, 0.5F);
    f.Wheel(cursor, -1.0F);
    f.Wheel(cursor, -1.0F);
    EXPECT_NEAR(f.designer.Zoom(), fit, fit * 0.01F);
}

TEST(WidgetDesignerViewTest, PicksTheWidgetUnderTheCursorWhenZoomedAndPanned) {
    DesignerFixture f;
    f.Click(f.Window(prism::Vec2{1000.0F, 540.0F}));
    EXPECT_EQ(f.picked, f.button);

    const prism::Vec2 around = f.Window(prism::Vec2{1000.0F, 540.0F});
    for (int i = 0; i < 6; ++i) {
        f.Wheel(around, 1.0F);
    }
    f.picked = Scene::kInvalidEntity;
    f.Click(f.Window(prism::Vec2{1000.0F, 540.0F}));
    EXPECT_EQ(f.picked, f.button);

    // The other widget is far from the cursor now, out of the view: the point that is on the empty
    // canvas picks nothing.
    f.Click(f.Window(prism::Vec2{1500.0F, 540.0F}));
    EXPECT_EQ(f.picked, Scene::kInvalidEntity);
}

TEST(WidgetDesignerViewTest, MiddleButtonDragPansTheCanvas) {
    DesignerFixture f;
    f.Wheel(prism::Vec2{500.0F, 300.0F}, 1.0F);
    const prism::Vec2 before = f.Window(prism::Vec2{960.0F, 540.0F});
    prism::MouseEvent down;
    down.pos = prism::Vec2{500.0F, 300.0F};
    down.button = prism::MouseButton::Middle;
    EXPECT_TRUE(f.designer.onMouseDown(down));
    prism::MouseEvent move = down;
    move.pos = prism::Vec2{470.0F, 330.0F};
    EXPECT_TRUE(f.designer.onMouseMove(move));
    EXPECT_TRUE(f.designer.onMouseUp(move));
    const prism::Vec2 after = f.Window(prism::Vec2{960.0F, 540.0F});
    EXPECT_NEAR(after.x, before.x - 30.0F, 0.5F);
    EXPECT_NEAR(after.y, before.y + 30.0F, 0.5F);
    // Letting go ends the pan: moving on does not move the canvas.
    move.pos = prism::Vec2{300.0F, 300.0F};
    f.designer.onMouseMove(move);
    EXPECT_NEAR(f.Window(prism::Vec2{960.0F, 540.0F}).x, after.x, 0.01F);
}

TEST(WidgetDesignerViewTest, ShiftAndControlWheelPanSidewaysAndUpAndDown) {
    DesignerFixture f;
    f.designer.ActualSizeCanvas();
    const prism::Vec2 before = f.Window(prism::Vec2{0.0F, 0.0F});
    f.Wheel(prism::Vec2{500.0F, 300.0F}, 1.0F, prism::ModShift);
    const prism::Vec2 sideways = f.Window(prism::Vec2{0.0F, 0.0F});
    EXPECT_NE(sideways.x, before.x);
    EXPECT_FLOAT_EQ(sideways.y, before.y);
    f.Wheel(prism::Vec2{500.0F, 300.0F}, 1.0F, prism::ModCtrl);
    const prism::Vec2 vertical = f.Window(prism::Vec2{0.0F, 0.0F});
    EXPECT_FLOAT_EQ(vertical.x, sideways.x);
    EXPECT_NE(vertical.y, sideways.y);
}

TEST(WidgetDesignerViewTest, KeysFitAndShowActualSize) {
    DesignerFixture f;
    f.Wheel(prism::Vec2{500.0F, 300.0F}, 1.0F);
    ASSERT_FALSE(f.designer.CanvasViewState().IsFit());
    prism::KeyEvent key;
    key.key = prism::Key::N1;
    EXPECT_TRUE(f.designer.onKeyDown(key));
    EXPECT_FLOAT_EQ(f.designer.Zoom(), 1.0F);
    key.key = prism::Key::F;
    EXPECT_TRUE(f.designer.onKeyDown(key));
    EXPECT_TRUE(f.designer.CanvasViewState().IsFit());
    // Control + F is somebody else's.
    key.mods = prism::ModCtrl;
    EXPECT_FALSE(f.designer.onKeyDown(key));
}

TEST(WidgetDesignerViewTest, ResizeHandleStillGrabsTheCornerWhenZoomed) {
    DesignerFixture f;
    f.Click(f.Window(prism::Vec2{1000.0F, 540.0F}));
    ASSERT_EQ(f.picked, f.button);
    const prism::Vec2 around = f.Window(prism::Vec2{1000.0F, 540.0F});
    for (int i = 0; i < 5; ++i) {
        f.Wheel(around, 1.0F);
    }
    std::vector<prism::Rect> sizes;
    f.designer.onResized = [&sizes](const Scene::Entity, const prism::Rect r, const bool) { sizes.push_back(r); };
    // The bottom-right corner of the button, drawn one pixel outside it.
    const prism::Vec2 corner = f.Window(prism::Vec2{1100.0F, 580.0F});
    prism::MouseEvent down;
    down.pos = prism::Vec2{corner.x + 1.0F, corner.y + 1.0F};
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    prism::MouseEvent move = down;
    const float zoom = f.designer.Zoom();
    move.pos = prism::Vec2{down.pos.x + 20.0F * zoom, down.pos.y + 10.0F * zoom};
    f.designer.onMouseMove(move);
    f.designer.onMouseUp(move);
    ASSERT_FALSE(sizes.empty());
    EXPECT_FLOAT_EQ(sizes.back().w, 220.0F);
    EXPECT_FLOAT_EQ(sizes.back().h, 90.0F);
}

TEST(WidgetDesignerViewTest, DragMovesByDesignPixelsWhateverTheZoom) {
    DesignerFixture f;
    const prism::Vec2 around = f.Window(prism::Vec2{1000.0F, 540.0F});
    for (int i = 0; i < 4; ++i) {
        f.Wheel(around, 1.0F);
    }
    float movedX = 0.0F;
    float movedY = 0.0F;
    f.designer.onMoved = [&](const Scene::Entity, const float dx, const float dy, const bool) {
        movedX += dx;
        movedY += dy;
    };
    const float zoom = f.designer.Zoom();
    prism::MouseEvent down;
    down.pos = f.Window(prism::Vec2{1000.0F, 540.0F});
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    prism::MouseEvent move = down;
    move.pos = prism::Vec2{down.pos.x + 30.0F * zoom, down.pos.y - 12.0F * zoom};
    f.designer.onMouseMove(move);
    f.designer.onMouseUp(move);
    EXPECT_NEAR(movedX, 30.0F, 1.0F);
    EXPECT_NEAR(movedY, -12.0F, 1.0F);
}

TEST(WidgetDesignerViewTest, ThePlaceOfAShownWidgetIsCutToTheView) {
    DesignerFixture f;
    WidgetDesignerView::Item view3d;
    view3d.entity = Scene::Entity{7, 1};
    view3d.kind = WidgetDesignerView::Kind::View3D;
    view3d.rect = prism::Rect{0.0F, 0.0F, kDesignW, kDesignH};
    f.designer.SetItems({view3d});
    const prism::Rect fitted = f.designer.ViewRectOf(view3d.entity);
    EXPECT_GT(fitted.w, 0.0F);
    for (int i = 0; i < 8; ++i) {
        f.Wheel(prism::Vec2{500.0F, 300.0F}, 1.0F);
    }
    const prism::Rect zoomed = f.designer.ViewRectOf(view3d.entity);
    const prism::Rect r = f.designer.rect();
    EXPECT_GE(zoomed.x, r.x);
    EXPECT_GE(zoomed.y, r.y + 18.0F);
    EXPECT_LE(zoomed.right(), r.right());
    EXPECT_LE(zoomed.bottom(), r.bottom());
}

TEST(WidgetDesignerViewTest, AHeldWidgetSnapsToTheEdgeOfAnotherAndShowsAGuide) {
    DesignerFixture f;
    float movedX = 0.0F;
    f.designer.onMoved = [&](const Scene::Entity, const float dx, const float, const bool) { movedX += dx; };
    const float zoom = f.designer.Zoom();
    prism::MouseEvent down;
    down.pos = f.Window(prism::Vec2{1000.0F, 540.0F});
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    // Dropped with its left edge 3 design pixels right of the Logo's right edge (400).
    prism::MouseEvent move = down;
    move.pos = prism::Vec2{down.pos.x - 497.0F * zoom, down.pos.y};
    f.designer.onMouseMove(move);
    EXPECT_NEAR(movedX, -500.0F, 0.5F) << "pulled to x 400";
    bool vertical = false;
    for (const WidgetSnapGuide& guide : f.designer.Guides()) {
        vertical = vertical || (guide.vertical && std::fabs(guide.position - 400.0F) < 0.01F);
    }
    EXPECT_TRUE(vertical) << "the pink line is drawn at the edge it snapped to";
    f.designer.onMouseUp(move);
    EXPECT_TRUE(f.designer.Guides().empty()) << "letting go takes the guides away";
}

TEST(WidgetDesignerViewTest, AltHoldsTheWidgetWhereTheMouseIs) {
    DesignerFixture f;
    float movedX = 0.0F;
    f.designer.onMoved = [&](const Scene::Entity, const float dx, const float, const bool) { movedX += dx; };
    const float zoom = f.designer.Zoom();
    prism::MouseEvent down;
    down.pos = f.Window(prism::Vec2{1000.0F, 540.0F});
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    prism::MouseEvent move = down;
    move.mods = prism::ModAlt;
    move.pos = prism::Vec2{down.pos.x - 497.0F * zoom, down.pos.y};
    f.designer.onMouseMove(move);
    EXPECT_NEAR(movedX, -497.0F, 0.5F);
    EXPECT_TRUE(f.designer.Guides().empty());
    f.designer.onMouseUp(move);
}

TEST(WidgetDesignerViewTest, SnappingCanBeSwitchedOffAndTheGridOn) {
    DesignerFixture f;
    f.designer.SetSnapping(false);
    float movedX = 0.0F;
    f.designer.onMoved = [&](const Scene::Entity, const float dx, const float, const bool) { movedX += dx; };
    const float zoom = f.designer.Zoom();
    prism::MouseEvent down;
    down.pos = f.Window(prism::Vec2{1000.0F, 540.0F});
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    prism::MouseEvent move = down;
    move.pos = prism::Vec2{down.pos.x - 497.0F * zoom, down.pos.y};
    f.designer.onMouseMove(move);
    EXPECT_NEAR(movedX, -497.0F, 0.5F) << "off: it goes where the mouse goes";
    f.designer.onMouseUp(move);

    f.designer.SetGridSize(8.0F);
    prism::KeyEvent key;
    key.key = prism::Key::G;
    EXPECT_TRUE(f.designer.onKeyDown(key));
    EXPECT_FLOAT_EQ(f.designer.GridSize(), 0.0F) << "G switches the grid off again";
}

TEST(WidgetDesignerViewTest, ResizeSnapsTheMovedEdgeToTheCanvasEdge) {
    DesignerFixture f;
    f.Click(f.Window(prism::Vec2{1000.0F, 540.0F}));
    ASSERT_EQ(f.picked, f.button);
    std::vector<prism::Rect> sizes;
    f.designer.onResized = [&sizes](const Scene::Entity, const prism::Rect r, const bool) { sizes.push_back(r); };
    const float zoom = f.designer.Zoom();
    const prism::Vec2 corner = f.Window(prism::Vec2{1100.0F, 580.0F});
    prism::MouseEvent down;
    down.pos = prism::Vec2{corner.x + 1.0F, corner.y + 1.0F};
    down.button = prism::MouseButton::Left;
    f.designer.onMouseDown(down);
    // The right edge is dragged to 1917, 3 design pixels short of the canvas edge (1920).
    prism::MouseEvent move = down;
    move.pos = prism::Vec2{down.pos.x + 817.0F * zoom, down.pos.y};
    f.designer.onMouseMove(move);
    ASSERT_FALSE(sizes.empty());
    EXPECT_FLOAT_EQ(sizes.back().right(), 1920.0F);
    EXPECT_FLOAT_EQ(sizes.back().x, 900.0F) << "the left edge stays";
    f.designer.onMouseUp(move);
}

} // namespace
} // namespace AE::Editor
