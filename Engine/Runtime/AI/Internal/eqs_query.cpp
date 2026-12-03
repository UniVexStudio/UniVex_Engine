// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "eqs_query.h"

#include <algorithm>
#include <cmath>

namespace AE::AI {

std::vector<EqsScoredCandidate> EvaluateEqsGrid(
    const EqsQueryDesc& desc,
    const std::function<bool(const Math::Vector3& from, const Math::Vector3& to)>& lineOfSightFn) {
    std::vector<EqsScoredCandidate> out;
    const float radius = std::max(1.0F, desc.ringRadiusMeters);
    const float step = std::max(0.5F, desc.gridStepMeters);
    const int halfCells = static_cast<int>(std::floor(radius / step));

    for (int gz = -halfCells; gz <= halfCells; ++gz) {
        for (int gx = -halfCells; gx <= halfCells; ++gx) {
            const float dx = static_cast<float>(gx) * step;
            const float dz = static_cast<float>(gz) * step;
            if (dx * dx + dz * dz > radius * radius) {
                continue;
            }
            const Math::Vector3 pos{desc.origin.x + dx, desc.origin.y, desc.origin.z + dz};
            const float tx = pos.x - desc.target.x;
            const float ty = pos.y - desc.target.y;
            const float tz = pos.z - desc.target.z;
            const float dist = std::sqrt(tx * tx + ty * ty + tz * tz);
            const float distScore =
                1.0F / (1.0F + std::abs(dist - desc.preferredTargetDistance));

            const bool los = lineOfSightFn ? lineOfSightFn(pos, desc.target) : true;
            const float losScore = los ? 1.0F : 0.0F;

            const float total = desc.distanceWeight * distScore + desc.lineOfSightWeight * losScore;
            out.push_back(EqsScoredCandidate{pos, total, los});
        }
    }

    std::sort(out.begin(), out.end(),
              [](const EqsScoredCandidate& a, const EqsScoredCandidate& b) {
                  return a.score > b.score;
              });
    return out;
}

bool ShouldTickAiAgentThisFrame(const std::uint64_t frameIndex, const std::uint32_t agentId,
                                const float distanceToViewerMeters) noexcept {
    std::uint64_t interval = 1ULL;
    if (distanceToViewerMeters > 100.0F) {
        interval = 8ULL;
    } else if (distanceToViewerMeters > 50.0F) {
        interval = 4ULL;
    } else if (distanceToViewerMeters > 20.0F) {
        interval = 2ULL;
    }
    return ((frameIndex + agentId) % interval) == 0ULL;
}

} // namespace AE::AI
