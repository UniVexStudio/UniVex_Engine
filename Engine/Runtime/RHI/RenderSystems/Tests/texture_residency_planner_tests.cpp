// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "texture_residency_planner.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace AE::Render::Tests {
namespace {

TextureResidencyRequest MakeRequest(const std::uint32_t width, const std::uint32_t height,
                                    const std::uint32_t mipLevels, const float screenSizePixels,
                                    const float importance = 1.0F,
                                    const std::uint32_t currentResidentMip = 0U) {
    TextureResidencyRequest request;
    request.width = width;
    request.height = height;
    request.mipLevels = mipLevels;
    request.screenSizePixels = screenSizePixels;
    request.importance = importance;
    request.currentResidentMip = currentResidentMip;
    return request;
}

} // namespace

TEST(TextureResidencyPlannerTest, ResidentTexelCountHalvesPerLevelAndClampsToOneTexel) {
    EXPECT_EQ(ResidentTexelCount(1024U, 1024U, 0U), 1024U * 1024U);
    EXPECT_EQ(ResidentTexelCount(1024U, 1024U, 1U), 512U * 512U);
    EXPECT_EQ(ResidentTexelCount(1024U, 512U, 1U), 512U * 256U);
    EXPECT_EQ(ResidentTexelCount(1024U, 1024U, 20U), 1U); // clamped to 1x1
    EXPECT_EQ(ResidentTexelCount(1U, 1U, 0U), 1U);
    EXPECT_EQ(ResidentTexelCount(0U, 0U, 0U), 1U); // degenerate still yields a texel
}

TEST(TextureResidencyPlannerTest, InvisibleOrInvalidTextureKeepsSmallestMip) {
    const std::vector<TextureResidencyRequest> requests{
        MakeRequest(1024U, 1024U, 11U, 0.0F),         // not visible
        MakeRequest(0U, 0U, 11U, 512.0F),             // zero size
        MakeRequest(1024U, 1024U, 11U, 512.0F, 0.0F), // zero importance
    };
    const auto planned = PlanTextureResidency(requests, {});
    ASSERT_EQ(planned.size(), 3U);
    EXPECT_EQ(planned[0], 10U);
    EXPECT_EQ(planned[1], 10U);
    EXPECT_EQ(planned[2], 10U);
}

TEST(TextureResidencyPlannerTest, OneToOneCoverageKeepsCurrentLevel) {
    const std::vector<TextureResidencyRequest> requests{MakeRequest(1024U, 1024U, 11U, 1024.0F, 1.0F, 0U)};
    const auto planned = PlanTextureResidency(requests, {});
    EXPECT_EQ(planned[0], 0U);
}

TEST(TextureResidencyPlannerTest, UndersampledTexturePromotesOneLevel) {
    // 4096px on screen for a 1024 base: far more pixels than the current (mip 2 -> 256) level.
    const std::vector<TextureResidencyRequest> requests{MakeRequest(1024U, 1024U, 11U, 4096.0F, 1.0F, 2U)};
    const auto planned = PlanTextureResidency(requests, {});
    EXPECT_EQ(planned[0], 1U); // one step sharper, not a jump to 0
}

TEST(TextureResidencyPlannerTest, OversampledTextureDemotesOneLevel) {
    // 64px on screen for a 1024 base at full res: a much smaller level suffices.
    const std::vector<TextureResidencyRequest> requests{MakeRequest(1024U, 1024U, 11U, 64.0F, 1.0F, 0U)};
    const auto planned = PlanTextureResidency(requests, {});
    EXPECT_EQ(planned[0], 1U);
}

TEST(TextureResidencyPlannerTest, LevelsClampAtBothEnds) {
    const std::vector<TextureResidencyRequest> requests{
        MakeRequest(1024U, 1024U, 11U, 100000.0F, 1.0F, 0U), // wants sharper than 0 -> stays 0
        MakeRequest(1024U, 1024U, 11U, 1.0F, 1.0F, 10U),     // already smallest -> stays 10
    };
    const auto planned = PlanTextureResidency(requests, {});
    EXPECT_EQ(planned[0], 0U);
    EXPECT_EQ(planned[1], 10U);
}

TEST(TextureResidencyPlannerTest, PositiveLodBiasDemotesSooner) {
    TextureResidencyConfig config;
    config.lodBias = 3.0F; // 8x blurrier: the same on-screen size now accepts a coarser level
    const std::vector<TextureResidencyRequest> requests{MakeRequest(1024U, 1024U, 11U, 1024.0F, 1.0F, 0U)};
    const auto planned = PlanTextureResidency(requests, config);
    EXPECT_EQ(planned[0], 1U);
}

TEST(TextureResidencyPlannerTest, BudgetDemotesLeastImportantTexturesFirst) {
    // Two full-res 1024x1024 textures = 2,097,152 texels. Budget 1,572,864 forces exactly one
    // demotion, and the less important texture must be the one that yields.
    std::vector<TextureResidencyRequest> requests{
        MakeRequest(1024U, 1024U, 11U, 1024.0F, 1.0F, 0U), // importance 1 (low)
        MakeRequest(1024U, 1024U, 11U, 1024.0F, 5.0F, 0U), // importance 5 (high)
    };
    TextureResidencyConfig config;
    config.texelBudget = 1572864U;
    const auto planned = PlanTextureResidency(requests, config);
    ASSERT_EQ(planned.size(), 2U);
    EXPECT_EQ(planned[0], 1U) << "the low-importance texture is demoted";
    EXPECT_EQ(planned[1], 0U) << "the high-importance texture keeps full resolution";
}

TEST(TextureResidencyPlannerTest, UnlimitedBudgetNeverDemotes) {
    const std::vector<TextureResidencyRequest> requests{MakeRequest(1024U, 1024U, 11U, 1024.0F, 1.0F, 0U)};
    TextureResidencyConfig config;
    config.texelBudget = 0U;
    const auto planned = PlanTextureResidency(requests, config);
    EXPECT_EQ(planned[0], 0U);
}

TEST(TextureResidencyPlannerTest, UnreachableBudgetTerminatesAtSmallestLevels) {
    // A budget below even the smallest resident texels cannot be met; the planner must still
    // terminate and clamp every texture to its smallest level rather than loop forever.
    std::vector<TextureResidencyRequest> requests{
        MakeRequest(1024U, 1024U, 3U, 1024.0F, 1.0F, 0U),
        MakeRequest(1024U, 1024U, 3U, 1024.0F, 1.0F, 0U),
    };
    TextureResidencyConfig config;
    config.texelBudget = 1U;
    const auto planned = PlanTextureResidency(requests, config);
    EXPECT_EQ(planned[0], 2U);
    EXPECT_EQ(planned[1], 2U);
}

TEST(TextureResidencyPlannerTest, PlanningIsDeterministic) {
    const std::vector<TextureResidencyRequest> requests{
        MakeRequest(2048U, 1024U, 12U, 700.0F, 2.0F, 1U),
        MakeRequest(512U, 512U, 10U, 9000.0F, 1.0F, 3U),
        MakeRequest(256U, 256U, 9U, 0.0F, 1.0F, 0U),
    };
    TextureResidencyConfig config;
    config.texelBudget = 3'000'000U;
    const auto first = PlanTextureResidency(requests, config);
    const auto second = PlanTextureResidency(requests, config);
    EXPECT_EQ(first, second);
}

} // namespace AE::Render::Tests
