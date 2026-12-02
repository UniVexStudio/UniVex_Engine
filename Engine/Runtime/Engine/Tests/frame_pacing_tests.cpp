// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "frame_pacing.h"

#include <chrono>
#include <cstdint>
#include <optional>

#include <gtest/gtest.h>

namespace AE::Core::Tests {
namespace {

using Clock = FramePacingDecision::Clock;

TEST(FramePacingTest, SelectsFocusedAndUnfocusedCapsAndLeavesHeadlessRuntimeUncapped) {
    EXPECT_EQ(SelectFrameRateCap(true, true, 60U, 15U), 60U);
    EXPECT_EQ(SelectFrameRateCap(true, false, 60U, 15U), 15U);
    EXPECT_EQ(SelectFrameRateCap(false, true, 60U, 15U), 0U);
}

TEST(FramePacingTest, FirstFrameEstablishesPeriodWithoutSleeping) {
    const Clock::time_point now{};
    const FramePacingDecision decision =
        ComputeFramePacingDecision(60U, 0U, std::nullopt, now);

    EXPECT_EQ(decision.frameRateCap, 60U);
    EXPECT_EQ(decision.framePeriod,
              std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>{1.0 / 60.0}));
    EXPECT_FALSE(decision.sleepUntil.has_value());
}

TEST(FramePacingTest, WaitsUntilTheSameCapDeadlineButNotAtOrAfterIt) {
    const Clock::time_point start{};
    const auto period = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>{1.0 / 60.0});
    const Clock::time_point deadline = start + period;

    const FramePacingDecision early = ComputeFramePacingDecision(
        60U, 60U, deadline, start + std::chrono::milliseconds{5});
    ASSERT_TRUE(early.sleepUntil.has_value());
    EXPECT_EQ(*early.sleepUntil, deadline);

    const FramePacingDecision onTime =
        ComputeFramePacingDecision(60U, 60U, deadline, deadline);
    EXPECT_FALSE(onTime.sleepUntil.has_value());

    const FramePacingDecision late = ComputeFramePacingDecision(
        60U, 60U, deadline, deadline + std::chrono::milliseconds{1});
    EXPECT_FALSE(late.sleepUntil.has_value());
}

TEST(FramePacingTest, CapChangeStartsANewPacingWindowInsteadOfUsingStaleDeadline) {
    const Clock::time_point start{};
    const Clock::time_point staleDeadline = start + std::chrono::seconds{1};

    const FramePacingDecision decision = ComputeFramePacingDecision(
        30U, 60U, staleDeadline, start + std::chrono::milliseconds{1});

    EXPECT_EQ(decision.frameRateCap, 30U);
    EXPECT_EQ(decision.framePeriod,
              std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>{1.0 / 30.0}));
    EXPECT_FALSE(decision.sleepUntil.has_value());
}

TEST(FramePacingTest, ZeroOrInvalidCapDisablesPacing) {
    const Clock::time_point now{};
    const Clock::time_point deadline = now + std::chrono::seconds{1};

    const FramePacingDecision uncapped = ComputeFramePacingDecision(0U, 60U, deadline, now);
    EXPECT_EQ(uncapped.frameRateCap, 0U);
    EXPECT_EQ(uncapped.framePeriod, Clock::duration{});
    EXPECT_FALSE(uncapped.sleepUntil.has_value());

    const FramePacingDecision invalid = ComputeFramePacingDecision(
        kMaximumFrameRateCap + 1U, 0U, std::nullopt, now);
    EXPECT_EQ(invalid.frameRateCap, 0U);
    EXPECT_FALSE(invalid.sleepUntil.has_value());
}

TEST(FramePacingTest, AdvanceFrameDeadline_CancelsWakeupDriftAndResetsAfterHitch) {
    const Clock::time_point t0{};
    const auto period = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>{1.0 / 60.0});
    const FramePacingDecision decision{60U, period, std::nullopt};

    // Initial deadline starts one period ahead of `t0`.
    const Clock::time_point d1 = AdvanceFrameDeadline(std::nullopt, 0U, decision, t0);
    EXPECT_EQ(d1, t0 + period);

    // Small OS wakeup overshoot (+1 ms past d1): next deadline locks to `d1 + period`, not `now + period`.
    const Clock::time_point lateWake = d1 + std::chrono::milliseconds{1};
    const Clock::time_point d2 = AdvanceFrameDeadline(d1, 60U, decision, lateWake);
    EXPECT_EQ(d2, d1 + period);

    // Huge hitch (>= full frame period behind): reset from `now` so we do not fast-forward catchup frames.
    const Clock::time_point hitchWake = d2 + period + std::chrono::milliseconds{5};
    const Clock::time_point d3 = AdvanceFrameDeadline(d2, 60U, decision, hitchWake);
    EXPECT_EQ(d3, hitchWake + period);
}

} // namespace
} // namespace AE::Core::Tests
