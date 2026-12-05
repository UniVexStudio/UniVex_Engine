// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "tiled_navmesh.h"

#include <filesystem>

#include <gtest/gtest.h>

namespace AE::Navigation::Tests {
namespace {

TEST(TiledNavMeshTest, BinaryRoundTripCarvingOffMeshLinkAndCrowdAvoidance) {
    TiledNavMesh nav;
    const std::uint32_t p0 = nav.AddPoly(
        {0U, 0U, {Math::Vector3{-1, 0, -1}, Math::Vector3{1, 1, 1}}, Math::Vector3{0, 0, 0}, {}, false});
    const std::uint32_t p1 = nav.AddPoly(
        {0U, 0U, {Math::Vector3{1, 0, -1}, Math::Vector3{3, 1, 1}}, Math::Vector3{2, 0, 0}, {}, false});
    nav.AddPoly(
        {1U, 1U, {Math::Vector3{1, 4, -1}, Math::Vector3{3, 5, 1}}, Math::Vector3{2, 4, 0}, {}, false});
    nav.ConnectPolys(p0, p1);
    nav.AddOffMeshLink({Math::Vector3{2, 0, 0}, Math::Vector3{2, 4, 0}, 0.5F, 1.2F, OffMeshLinkType::Ladder, true});

    const std::filesystem::path navPath =
        std::filesystem::temp_directory_path() / "ae_tiled_navmesh_test.aenav";
    std::error_code ec;
    std::filesystem::remove(navPath, ec);
    ASSERT_TRUE(nav.SaveBinary(navPath));

    TiledNavMesh loaded;
    ASSERT_TRUE(loaded.LoadBinary(navPath));
    EXPECT_EQ(loaded.PolyCount(), 3U);
    EXPECT_EQ(loaded.OffMeshLinkCount(), 1U);

    std::vector<Math::Vector3> path;
    ASSERT_TRUE(loaded.FindPath(Math::Vector3{0, 0, 0}, Math::Vector3{2, 4, 0}, path));
    EXPECT_GE(path.size(), 4U);

    // Dynamic obstacle carving blocks p1 and breaks the route.
    loaded.CarveObstacle({Math::Vector3{1.5F, 0.0F, -0.5F}, Math::Vector3{2.5F, 1.0F, 0.5F}}, true);
    EXPECT_FALSE(loaded.FindPath(Math::Vector3{0, 0, 0}, Math::Vector3{2, 4, 0}, path));

    // RVO crowd avoidance steers head-on agents apart laterally.
    std::vector<CrowdAgentState> agents{
        {1U, Math::Vector3{0, 0, 0}, Math::Vector3{2, 0, 0}, Math::Vector3{2, 0, 0}, 0.5F, 3.0F},
        {2U, Math::Vector3{2, 0, 0}, Math::Vector3{-2, 0, 0}, Math::Vector3{-2, 0, 0}, 0.5F, 3.0F},
    };
    TiledNavMesh::StepCrowdAvoidance(agents, 1.5F, 0.1F);
    EXPECT_NE(agents[0].velocity.z, 0.0F);
    EXPECT_NE(agents[1].velocity.z, 0.0F);

    std::filesystem::remove(navPath, ec);
}

} // namespace
} // namespace AE::Navigation::Tests
