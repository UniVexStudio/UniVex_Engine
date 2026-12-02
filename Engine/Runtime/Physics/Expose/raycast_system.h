// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <memory>
#include <optional>
#include <span>

#include "i_raycast_system.h"

namespace AE::Physics {

/// RaycastSystem is the concrete, engine-standard implementation of IRaycastSystem.
/// Deliberately stateless (no members) — matches CollisionSystem's precedent exactly.
class RaycastSystem final : public IRaycastSystem {
public:
    [[nodiscard]] std::optional<RaycastHit> Raycast(Scene::IEntityManager& entityManager,
                                                             const RaycastQuery& query) const override;

    [[nodiscard]] std::unique_ptr<IRaycastQuerySession> CreateQuerySession(
        Scene::IEntityManager& entityManager) const override;

    void RaycastBatch(Scene::IEntityManager& entityManager,
                      std::span<const RaycastQuery> queries,
                      std::span<std::optional<RaycastHit>> outHits) const override;
};

} // namespace AE::Physics
