// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "aabb.h"
#include "vector3.h"

namespace AE::Navigation {

enum class OffMeshLinkType : std::uint8_t {
    Jump = 0U,
    Ladder = 1U,
    Door = 2U,
};

struct NavPoly final {
    std::uint32_t tileId = 0U;
    std::uint8_t layer = 0U;
    Math::Aabb bounds{};
    Math::Vector3 center{};
    std::vector<std::uint32_t> neighbors;
    bool carvedBlocked = false;
};

struct OffMeshLink final {
    Math::Vector3 start{};
    Math::Vector3 end{};
    float radius = 0.5F;
    float traversalCost = 1.5F;
    OffMeshLinkType type = OffMeshLinkType::Jump;
    bool bidirectional = true;
};

struct CrowdAgentState final {
    std::uint32_t id = 0U;
    Math::Vector3 position{};
    Math::Vector3 velocity{};
    Math::Vector3 preferredVelocity{};
    float radius = 0.4F;
    float maxSpeed = 5.0F;
};

/// Multi-layer tiled navigation mesh with `.aenav` binary I/O, dynamic obstacle carving,
/// off-mesh links, A* pathfinding, and RVO/ORCA-style reciprocal crowd avoidance.
class TiledNavMesh final {
public:
    void Clear() noexcept;
    std::uint32_t AddPoly(NavPoly poly);
    void ConnectPolys(std::uint32_t a, std::uint32_t b);
    void AddOffMeshLink(OffMeshLink link);

    /// Marks polygons intersecting `obstacleBounds` as blocked (carving) or clears them.
    void CarveObstacle(const Math::Aabb& obstacleBounds, bool blocked);

    [[nodiscard]] std::uint32_t FindNearestPoly(const Math::Vector3& pos) const noexcept;
    [[nodiscard]] bool FindPath(const Math::Vector3& start, const Math::Vector3& goal,
                                std::vector<Math::Vector3>& outWaypoints) const;

    [[nodiscard]] bool SaveBinary(const std::filesystem::path& path) const;
    [[nodiscard]] bool LoadBinary(const std::filesystem::path& path);

    [[nodiscard]] std::size_t PolyCount() const noexcept { return m_polys.size(); }
    [[nodiscard]] std::size_t OffMeshLinkCount() const noexcept { return m_links.size(); }

    /// Computes collision-free velocities for a crowd of agents using reciprocal velocity avoidance.
    static void StepCrowdAvoidance(std::vector<CrowdAgentState>& agents,
                                   float timeHorizonSeconds = 1.5F,
                                   float deltaTimeSeconds = 1.0F / 60.0F);

private:
    std::vector<NavPoly> m_polys;
    std::vector<OffMeshLink> m_links;
};

} // namespace AE::Navigation
