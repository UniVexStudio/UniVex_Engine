// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "window_manager.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <thread>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <gtest/gtest.h>

#include "event_system.h"
#include "gamepad_input_system.h"
#include "input_system.h"
#include "window_events.h"
#include "monitor_info_validation.h"

namespace AE::Window::Tests {
namespace {

// This sandbox's Mesa/llvmpipe GLX stack caps at OpenGL 4.5 Core (confirmed by direct testing —
// requesting 4.6 fails with GLXBadFBConfig). Tests explicitly request 4.5 so a missing display is
// the only reason IsValid() would be false here — not an unrelated GL-version mismatch. The
// shipped production default (EngineConfig::windowGlVersionMajor/Minor = 4, 6) is untouched.
[[nodiscard]] WindowDesc MakeTestWindowDesc() {
    WindowDesc desc;
    desc.title = "ae_window_manager_ae_tests";
    desc.width = 128;
    desc.height = 128;
    desc.glVersionMajor = 4;
    desc.glVersionMinor = 5;
    return desc;
}

// Needs a real (possibly virtual, e.g. Xvfb) X/Wayland display. Every test's fixture checks this
// at SetUp() and calls GTEST_SKIP() with a clear message if unavailable, so the same ae_tests
// binary runs cleanly with or without a display attached.
class WindowManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        windowManager = std::make_unique<WindowManager>(eventSystem, MakeTestWindowDesc());
        if (!windowManager->IsValid()) {
            GTEST_SKIP() << "No display available for WindowManager - skipping (run under "
                            "xvfb-run to exercise this test)";
        }
    }

    Events::EventSystem eventSystem;
    std::unique_ptr<WindowManager> windowManager;
};

TEST_F(WindowManagerTest, Construction_SucceedsAndReportsRequestedSize) {
    EXPECT_TRUE(windowManager->IsValid());
    EXPECT_EQ(windowManager->GetWidth(), 128U);
    EXPECT_EQ(windowManager->GetHeight(), 128U);
}

TEST_F(WindowManagerTest, GetBackendName_ReturnsGlfw3) {
    EXPECT_EQ(windowManager->GetBackendName(), "GLFW3");
}

TEST_F(WindowManagerTest, GetNativeWindowHandle_ReturnsNonNull) {
    EXPECT_NE(windowManager->GetNativeWindowHandle(), nullptr);
}

TEST_F(WindowManagerTest, TryRecoverSurface_IsNoOpForDesktop) {
    EXPECT_FALSE(windowManager->TryRecoverSurface());
    EXPECT_TRUE(windowManager->IsValid());
}

TEST_F(WindowManagerTest, PollEventsWithAttachedInput_CommitsFiniteMouseSnapshot) {
    Input::InputSystem inputSystem(eventSystem);
    windowManager->AttachInputSystem(&inputSystem);
    windowManager->PollEvents();
    inputSystem.Update();
    const Math::Vector2 mousePosition = inputSystem.GetMousePosition();
    EXPECT_TRUE(std::isfinite(mousePosition.x));
    EXPECT_TRUE(std::isfinite(mousePosition.y));
}

TEST_F(WindowManagerTest, PollEventsAndSwapBuffers_DoNotCrash) {
    windowManager->PollEvents();
    windowManager->SwapBuffers();
    windowManager->PollEvents();
    SUCCEED();
}

TEST_F(WindowManagerTest, IsCloseRequested_FalseUntilUserClosesWindow) {
    EXPECT_FALSE(windowManager->IsCloseRequested());
}

TEST_F(WindowManagerTest, SetVSyncEnabled_RoundTrips) {
    windowManager->SetVSyncEnabled(false);
    EXPECT_FALSE(windowManager->IsVSyncEnabled());
    windowManager->SetVSyncEnabled(true);
    EXPECT_TRUE(windowManager->IsVSyncEnabled());
}

TEST_F(WindowManagerTest, SetFullscreen_RoundTripsWithBackendConfirmedState) {
    auto* const glfwWindow = static_cast<GLFWwindow*>(windowManager->GetNativeWindowHandle());
    GLFWmonitor* const primaryMonitor = glfwGetPrimaryMonitor();
    ASSERT_NE(primaryMonitor, nullptr);
    EXPECT_FALSE(windowManager->IsFullscreen());
    EXPECT_EQ(glfwGetWindowMonitor(glfwWindow), nullptr);
    windowManager->SetFullscreen(true);
    EXPECT_TRUE(windowManager->IsFullscreen());
    // The boolean API promises borderless fullscreen; exclusive monitor attachment is a distinct
    // WindowMode and must not be inferred from this legacy toggle.
    EXPECT_EQ(glfwGetWindowMonitor(glfwWindow), nullptr);
    windowManager->SetFullscreen(false);
    EXPECT_FALSE(windowManager->IsFullscreen());
    EXPECT_EQ(glfwGetWindowMonitor(glfwWindow), nullptr);
}

TEST_F(WindowManagerTest, InvalidWindowDescriptor_FailsClosedBeforeCreation) {
    WindowDesc invalid = MakeTestWindowDesc();
    invalid.width = 0U;
    WindowManager invalidManager(eventSystem, invalid);
    EXPECT_FALSE(invalidManager.IsValid());
    EXPECT_EQ(invalidManager.GetNativeWindowHandle(), nullptr);
    EXPECT_TRUE(invalidManager.EnumerateMonitors().empty());
}

TEST_F(WindowManagerTest, EnumerateMonitors_ReturnsValidatedSnapshot) {
    const std::vector<MonitorInfo> monitors = windowManager->EnumerateMonitors();
    EXPECT_FALSE(monitors.empty());
    EXPECT_TRUE(ValidateMonitorSnapshot(monitors));
}

TEST_F(WindowManagerTest, ResizingWindow_PublishesWindowResizedEvent) {
    bool receivedEvent = false;
    std::uint32_t receivedWidth = 0;
    std::uint32_t receivedHeight = 0;
    eventSystem.Subscribe<WindowResizedEvent>([&](const WindowResizedEvent& event) {
        receivedEvent = true;
        receivedWidth = event.width;
        receivedHeight = event.height;
    });

    auto* const glfwWindow = static_cast<GLFWwindow*>(windowManager->GetNativeWindowHandle());
    glfwSetWindowSize(glfwWindow, 128, 96);

    // The X server delivers the resulting ConfigureNotify asynchronously over the X connection -
    // a single PollEvents() call right after glfwSetWindowSize() races the round-trip time,
    // which varies with X server load (observed to be flaky specifically when many other tests
    // ran against the same virtual display beforehand). Poll in a short bounded loop instead of
    // assuming one call is enough, mirroring how a real frame loop naturally keeps polling.
    for (int attempt = 0; attempt < 50 && !receivedEvent; ++attempt) {
        windowManager->PollEvents();
        if (!receivedEvent) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    EXPECT_TRUE(receivedEvent);
    EXPECT_EQ(receivedWidth, 128U);
    EXPECT_EQ(receivedHeight, 96U);
}

TEST_F(WindowManagerTest, RepeatedCreateDestroyCycles_LeaveEachInstanceIndependentlyValid) {
    // windowManager (from the fixture) is already alive; construct and destroy several more in
    // sequence to prove the refcounted glfwInit()/glfwTerminate() design leaks nothing across
    // repeated create/destroy cycles.
    for (int i = 0; i < 3; ++i) {
        WindowManager extra(eventSystem, MakeTestWindowDesc());
        EXPECT_TRUE(extra.IsValid());
    }
    EXPECT_TRUE(windowManager->IsValid());
}

TEST_F(WindowManagerTest, FallbackOpenGLVersion_SucceedsWhenHighVersionRequested) {
    WindowDesc desc = MakeTestWindowDesc();
    desc.glVersionMajor = 4;
    desc.glVersionMinor = 6;
    WindowManager wm(eventSystem, desc);
    EXPECT_TRUE(wm.IsValid());
}

TEST_F(WindowManagerTest, AttachGamepadInputSystem_SynchronizesConnectedSlotsAndDetachesCleanly) {
    Input::GamepadInputSystem gamepadInputSystem{0.15F};
    gamepadInputSystem.SetConnected(0U, true);
    gamepadInputSystem.SetButtonState(0U, Input::GamepadButton::South, true);
    gamepadInputSystem.Update();
    ASSERT_TRUE(gamepadInputSystem.GetSnapshot(0U).connected);

    windowManager->AttachGamepadInputSystem(&gamepadInputSystem);
    windowManager->PollEvents();
    gamepadInputSystem.Update();

    for (std::size_t gamepadIndex = 0U; gamepadIndex < Input::kMaximumGamepadCount;
         ++gamepadIndex) {
        const int joystickId = GLFW_JOYSTICK_1 + static_cast<int>(gamepadIndex);
        const bool expectedConnected =
            glfwJoystickPresent(joystickId) == GLFW_TRUE &&
            glfwJoystickIsGamepad(joystickId) == GLFW_TRUE;
        EXPECT_EQ(gamepadInputSystem.GetSnapshot(gamepadIndex).connected, expectedConnected);
    }

    windowManager->AttachGamepadInputSystem(nullptr);
    gamepadInputSystem.SetConnected(0U, true);
    windowManager->PollEvents();
    gamepadInputSystem.Update();
    EXPECT_TRUE(gamepadInputSystem.GetSnapshot(0U).connected);
}

} // namespace
} // namespace AE::Window::Tests
