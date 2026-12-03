// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "world_partition_streaming.h"

#include <gtest/gtest.h>

namespace AE::World::Tests {
namespace {

TEST(WorldPartitionStreamingTest, SelectsLoadHlodAndLruEvictionByDistanceAndBudget) {
    WorldPartitionGrid grid(100.0F, 150.0F, 350.0F, 1024U);
    grid.RegisterCell({{0, 0}, "c_0_0.aescene", "c_0_0_hlod.aemodel", 600U});
    grid.RegisterCell({{2, 0}, "c_2_0.aescene", "c_2_0_hlod.aemodel", 600U});
    grid.RegisterCell({{6, 0}, "c_6_0.aescene", "c_6_0_hlod.aemodel", 600U});

    const WorldPartitionStepResult step1 = grid.Evaluate(Math::Vector3{50.0F, 0.0F, 50.0F}, 1U);
    ASSERT_EQ(step1.cellsToLoad.size(), 1U);
    EXPECT_EQ(step1.cellsToLoad[0], (PartitionCellCoord{0, 0}));
    ASSERT_EQ(step1.cellsToShowHlod.size(), 1U);
    EXPECT_EQ(step1.cellsToShowHlod[0], (PartitionCellCoord{2, 0}));

    grid.MarkCellLoaded({0, 0}, 1U);
    EXPECT_EQ(grid.GetResidency({0, 0}), PartitionCellResidency::Loaded);

    // Move near {1, 0} / {2, 0} while keeping {0, 0} barely in range -> triggers LRU budget eviction when both loaded.
    grid.MarkCellLoaded({2, 0}, 2U);
    const WorldPartitionStepResult step2 = grid.Evaluate(Math::Vector3{150.0F, 0.0F, 50.0F}, 3U);
    EXPECT_FALSE(step2.cellsToEvict.empty());
    EXPECT_LE(step2.residentMemoryBytes, 1024U);
}

} // namespace
} // namespace AE::World::Tests
