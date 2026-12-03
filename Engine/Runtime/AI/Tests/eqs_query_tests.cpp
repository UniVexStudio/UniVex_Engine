// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "eqs_query.h"

#include <gtest/gtest.h>

namespace AE::AI::Tests {
namespace {

TEST(EqsQueryTest, RanksCandidatesByDistanceAndLineOfSightAndBudgetsLodTicks) {
    EqsQueryDesc desc;
    desc.origin = Math::Vector3{0.0F, 0.0F, 0.0F};
    desc.target = Math::Vector3{10.0F, 0.0F, 0.0F};
    desc.ringRadiusMeters = 6.0F;
    desc.gridStepMeters = 3.0F;
    desc.preferredTargetDistance = 4.0F;
    desc.distanceWeight = 1.0F;
    desc.lineOfSightWeight = 2.0F;

    const auto results = EvaluateEqsGrid(desc, [](const Math::Vector3& from, const Math::Vector3&) {
        return from.z >= 0.0F; // Negative Z is occluded
    });
    ASSERT_FALSE(results.empty());
    EXPECT_TRUE(results[0].hasLineOfSight);
    EXPECT_GE(results[0].score, results.back().score);

    // Far AI agent ticks every 8 frames; near agent ticks every frame.
    int nearTicks = 0;
    int farTicks = 0;
    for (std::uint64_t f = 0U; f < 16U; ++f) {
        if (ShouldTickAiAgentThisFrame(f, 0U, 5.0F)) {
            ++nearTicks;
        }
        if (ShouldTickAiAgentThisFrame(f, 0U, 150.0F)) {
            ++farTicks;
        }
    }
    EXPECT_EQ(nearTicks, 16);
    EXPECT_EQ(farTicks, 2);
}

} // namespace
} // namespace AE::AI::Tests
