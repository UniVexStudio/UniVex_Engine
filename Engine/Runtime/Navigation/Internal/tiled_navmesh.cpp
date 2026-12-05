// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "tiled_navmesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <queue>
#include <utility>

namespace AE::Navigation {
namespace {

constexpr std::array<char, 4U> kAenavMagic{'A', 'E', 'N', 'V'};
constexpr std::uint32_t kAenavVersion = 1U;

template <typename T>
void WritePod(std::ostream& out, const T& v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}

template <typename T>
bool ReadPod(std::istream& in, T& v) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&v), sizeof(T)));
}

[[nodiscard]] float DistSq(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

} // namespace

void TiledNavMesh::Clear() noexcept {
    m_polys.clear();
    m_links.clear();
}

std::uint32_t TiledNavMesh::AddPoly(NavPoly poly) {
    const std::uint32_t id = static_cast<std::uint32_t>(m_polys.size());
    m_polys.push_back(std::move(poly));
    return id;
}

void TiledNavMesh::ConnectPolys(const std::uint32_t a, const std::uint32_t b) {
    if (a >= m_polys.size() || b >= m_polys.size() || a == b) {
        return;
    }
    if (std::find(m_polys[a].neighbors.begin(), m_polys[a].neighbors.end(), b) ==
        m_polys[a].neighbors.end()) {
        m_polys[a].neighbors.push_back(b);
    }
    if (std::find(m_polys[b].neighbors.begin(), m_polys[b].neighbors.end(), a) ==
        m_polys[b].neighbors.end()) {
        m_polys[b].neighbors.push_back(a);
    }
}

void TiledNavMesh::AddOffMeshLink(OffMeshLink link) {
    m_links.push_back(std::move(link));
}

void TiledNavMesh::CarveObstacle(const Math::Aabb& obstacleBounds, const bool blocked) {
    for (NavPoly& poly : m_polys) {
        if (poly.bounds.Intersects(obstacleBounds)) {
            poly.carvedBlocked = blocked;
        }
    }
}

std::uint32_t TiledNavMesh::FindNearestPoly(const Math::Vector3& pos) const noexcept {
    std::uint32_t best = std::numeric_limits<std::uint32_t>::max();
    float bestDistSq = std::numeric_limits<float>::max();
    for (std::uint32_t i = 0U; i < m_polys.size(); ++i) {
        if (m_polys[i].carvedBlocked) {
            continue;
        }
        const float d2 = DistSq(pos, m_polys[i].center);
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            best = i;
        }
    }
    return best;
}

bool TiledNavMesh::FindPath(const Math::Vector3& start, const Math::Vector3& goal,
                            std::vector<Math::Vector3>& outWaypoints) const {
    outWaypoints.clear();
    const std::uint32_t startId = FindNearestPoly(start);
    const std::uint32_t goalId = FindNearestPoly(goal);
    if (startId >= m_polys.size() || goalId >= m_polys.size()) {
        return false;
    }
    if (startId == goalId) {
        outWaypoints.push_back(start);
        outWaypoints.push_back(goal);
        return true;
    }

    const std::size_t n = m_polys.size();
    std::vector<float> gScore(n, std::numeric_limits<float>::infinity());
    std::vector<std::uint32_t> parent(n, std::numeric_limits<std::uint32_t>::max());

    using QItem = std::pair<float, std::uint32_t>;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> open;

    gScore[startId] = 0.0F;
    open.emplace(std::sqrt(DistSq(m_polys[startId].center, m_polys[goalId].center)), startId);

    // Pre-map off-mesh links to nearest polys.
    struct LinkEdge final {
        std::uint32_t to = 0U;
        float cost = 1.0F;
    };
    std::vector<std::vector<LinkEdge>> linkEdges(n);
    for (const OffMeshLink& link : m_links) {
        const std::uint32_t a = FindNearestPoly(link.start);
        const std::uint32_t b = FindNearestPoly(link.end);
        const float maxSnapSq = std::max(link.radius, 1.0F) * std::max(link.radius, 1.0F);
        if (a < n && b < n && a != b &&
            DistSq(link.start, m_polys[a].center) <= maxSnapSq &&
            DistSq(link.end, m_polys[b].center) <= maxSnapSq) {
            const float c = std::max(0.1F, link.traversalCost) * std::sqrt(DistSq(link.start, link.end));
            linkEdges[a].push_back(LinkEdge{b, c});
            if (link.bidirectional) {
                linkEdges[b].push_back(LinkEdge{a, c});
            }
        }
    }

    bool found = false;
    while (!open.empty()) {
        const auto [f, cur] = open.top();
        open.pop();
        (void)f;
        if (cur == goalId) {
            found = true;
            break;
        }
        auto relax = [&](const std::uint32_t next, const float edgeCost) {
            if (next >= n || m_polys[next].carvedBlocked) {
                return;
            }
            const float candG = gScore[cur] + edgeCost;
            if (candG < gScore[next]) {
                gScore[next] = candG;
                parent[next] = cur;
                const float h = std::sqrt(DistSq(m_polys[next].center, m_polys[goalId].center));
                open.emplace(candG + h, next);
            }
        };
        for (const std::uint32_t nb : m_polys[cur].neighbors) {
            relax(nb, std::sqrt(DistSq(m_polys[cur].center, m_polys[nb].center)));
        }
        for (const LinkEdge& le : linkEdges[cur]) {
            relax(le.to, le.cost);
        }
    }

    if (!found) {
        return false;
    }

    std::vector<std::uint32_t> chain;
    for (std::uint32_t cur = goalId; cur != std::numeric_limits<std::uint32_t>::max();
         cur = parent[cur]) {
        chain.push_back(cur);
        if (cur == startId) {
            break;
        }
    }
    std::reverse(chain.begin(), chain.end());

    outWaypoints.push_back(start);
    for (const std::uint32_t id : chain) {
        outWaypoints.push_back(m_polys[id].center);
    }
    outWaypoints.push_back(goal);
    return true;
}

bool TiledNavMesh::SaveBinary(const std::filesystem::path& path) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(kAenavMagic.data(), kAenavMagic.size());
    WritePod(out, kAenavVersion);
    const std::uint32_t polyCount = static_cast<std::uint32_t>(m_polys.size());
    const std::uint32_t linkCount = static_cast<std::uint32_t>(m_links.size());
    WritePod(out, polyCount);
    WritePod(out, linkCount);
    for (const NavPoly& p : m_polys) {
        WritePod(out, p.tileId);
        WritePod(out, p.layer);
        WritePod(out, p.bounds);
        WritePod(out, p.center);
        const std::uint8_t blocked = p.carvedBlocked ? 1U : 0U;
        WritePod(out, blocked);
        const std::uint32_t nbCount = static_cast<std::uint32_t>(p.neighbors.size());
        WritePod(out, nbCount);
        for (const std::uint32_t nb : p.neighbors) {
            WritePod(out, nb);
        }
    }
    for (const OffMeshLink& l : m_links) {
        WritePod(out, l.start);
        WritePod(out, l.end);
        WritePod(out, l.radius);
        WritePod(out, l.traversalCost);
        const std::uint8_t t = static_cast<std::uint8_t>(l.type);
        const std::uint8_t bi = l.bidirectional ? 1U : 0U;
        WritePod(out, t);
        WritePod(out, bi);
    }
    return static_cast<bool>(out);
}

bool TiledNavMesh::LoadBinary(const std::filesystem::path& path) {
    Clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::array<char, 4U> magic{};
    std::uint32_t version = 0U;
    std::uint32_t polyCount = 0U;
    std::uint32_t linkCount = 0U;
    if (!in.read(magic.data(), magic.size()) || magic != kAenavMagic ||
        !ReadPod(in, version) || version != kAenavVersion ||
        !ReadPod(in, polyCount) || !ReadPod(in, linkCount)) {
        return false;
    }
    m_polys.resize(polyCount);
    for (NavPoly& p : m_polys) {
        std::uint8_t blocked = 0U;
        std::uint32_t nbCount = 0U;
        if (!ReadPod(in, p.tileId) || !ReadPod(in, p.layer) || !ReadPod(in, p.bounds) ||
            !ReadPod(in, p.center) || !ReadPod(in, blocked) || !ReadPod(in, nbCount)) {
            Clear();
            return false;
        }
        p.carvedBlocked = (blocked != 0U);
        p.neighbors.resize(nbCount);
        for (std::uint32_t& nb : p.neighbors) {
            if (!ReadPod(in, nb)) {
                Clear();
                return false;
            }
        }
    }
    m_links.resize(linkCount);
    for (OffMeshLink& l : m_links) {
        std::uint8_t t = 0U;
        std::uint8_t bi = 0U;
        if (!ReadPod(in, l.start) || !ReadPod(in, l.end) || !ReadPod(in, l.radius) ||
            !ReadPod(in, l.traversalCost) || !ReadPod(in, t) || !ReadPod(in, bi)) {
            Clear();
            return false;
        }
        l.type = static_cast<OffMeshLinkType>(t);
        l.bidirectional = (bi != 0U);
    }
    return true;
}

void TiledNavMesh::StepCrowdAvoidance(std::vector<CrowdAgentState>& agents,
                                      const float timeHorizonSeconds,
                                      const float deltaTimeSeconds) {
    const float horizon = std::max(0.1F, timeHorizonSeconds);
    const std::size_t n = agents.size();
    std::vector<Math::Vector3> newVelocities(n);

    for (std::size_t i = 0U; i < n; ++i) {
        const CrowdAgentState& self = agents[i];
        Math::Vector3 v = self.preferredVelocity;
        for (std::size_t j = 0U; j < n; ++j) {
            if (i == j) {
                continue;
            }
            const CrowdAgentState& other = agents[j];
            const Math::Vector3 relPos{other.position.x - self.position.x, 0.0F,
                                       other.position.z - self.position.z};
            const float distSq = relPos.x * relPos.x + relPos.z * relPos.z;
            const float combinedRadius = self.radius + other.radius;
            const float maxRange = combinedRadius + (self.maxSpeed + other.maxSpeed) * horizon;
            if (distSq > maxRange * maxRange) {
                continue;
            }
            const Math::Vector3 relVel{v.x - other.velocity.x, 0.0F, v.z - other.velocity.z};
            const float closing = relPos.x * relVel.x + relPos.z * relVel.z;
            if (closing <= 0.0F) {
                continue;
            }
            const float dist = std::max(1.0e-3F, std::sqrt(distSq));
            const Math::Vector3 dir{relPos.x / dist, 0.0F, relPos.z / dist};
            // Reciprocal lateral + radial push away from predicted collision cone.
            const Math::Vector3 tangent{-dir.z, 0.0F, dir.x};
            const float sideSign = (self.id < other.id) ? 1.0F : -1.0F;
            const float urgency = std::clamp(1.0F - (dist - combinedRadius) / maxRange, 0.0F, 1.0F);
            const float push = 0.5F * urgency * self.maxSpeed;
            v.x += (tangent.x * sideSign - dir.x * 0.5F) * push;
            v.z += (tangent.z * sideSign - dir.z * 0.5F) * push;
        }
        const float speedSq = v.x * v.x + v.z * v.z;
        if (speedSq > self.maxSpeed * self.maxSpeed && speedSq > 1.0e-6F) {
            const float scale = self.maxSpeed / std::sqrt(speedSq);
            v.x *= scale;
            v.z *= scale;
        }
        newVelocities[i] = v;
    }

    for (std::size_t i = 0U; i < n; ++i) {
        agents[i].velocity = newVelocities[i];
        agents[i].position.x += agents[i].velocity.x * deltaTimeSeconds;
        agents[i].position.y += agents[i].velocity.y * deltaTimeSeconds;
        agents[i].position.z += agents[i].velocity.z * deltaTimeSeconds;
    }
}

} // namespace AE::Navigation
