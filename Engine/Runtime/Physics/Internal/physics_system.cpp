// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "physics_system.h"

#include "physics_constraint_system.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine_assert.h"
#include "quaternion.h"
#include "angular_dynamics.h"
#include "area_3d_runtime.h"
#include "collision_pair.h"
#include "continuous_collision.h"
#include "deterministic_physics.h"
#include "collider_world_aabb_cache.h"
#include "physics_islands.h"
#include "physics_material.h"
#include "collider_component.h"
#include "rigid_3d_component.h"
#include "transform_component.h"
#include "abstract_physics_objects_3d.h"
#include "rigid_3d.h"
#include "static_3d.h"
#include "parallel_for.h"

namespace AE::Physics {

namespace {

[[nodiscard]] bool IsFiniteVector3(const Math::Vector3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

/// Bounding sphere of a collider's world AABB: its centre plus the half-diagonal as radius.
///
/// Deliberately shape-agnostic. The cache also carries the authored shape, but the AABB is a
/// superset by construction, so a sphere built from it can only ever stop a body EARLY - never
/// late - and early is recoverable while a tunneled hit is not.
[[nodiscard]] Physics::SweptSphere MakeSweptSphere(const Detail::ColliderWorldAabb& collider,
                                                        const Math::Vector3& displacement) noexcept {
    const Math::Vector3 center = collider.worldAabb.GetCenter();
    const Math::Vector3 extents{collider.worldAabb.max.x - center.x,
                                   collider.worldAabb.max.y - center.y,
                                   collider.worldAabb.max.z - center.z};
    Physics::SweptSphere sphere{};
    sphere.center = center;
    sphere.radius = std::sqrt(extents.x * extents.x + extents.y * extents.y + extents.z * extents.z);
    sphere.displacement = displacement;
    return sphere;
}

[[nodiscard]] bool TryIntegratePosition(const Math::Vector3& position,
                                           const Math::Vector3& velocity,
                                           float fixedDeltaTimeSeconds,
                                           Math::Vector3& integratedPosition) noexcept {
    const double deltaTime = static_cast<double>(fixedDeltaTimeSeconds);
    const double maxFloat = static_cast<double>(std::numeric_limits<float>::max());
    const double x = static_cast<double>(position.x) + static_cast<double>(velocity.x) * deltaTime;
    const double y = static_cast<double>(position.y) + static_cast<double>(velocity.y) * deltaTime;
    const double z = static_cast<double>(position.z) + static_cast<double>(velocity.z) * deltaTime;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::abs(x) > maxFloat ||
        std::abs(y) > maxFloat || std::abs(z) > maxFloat) {
        return false;
    }
    integratedPosition = Math::Vector3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    return IsFiniteVector3(integratedPosition);
}

/// Per-body state the island solver mutates.
///
/// The entity manager is explicitly single-threaded (see IEntityManager's contract), and so is
/// the scene graph, so a worker thread may not read a component or write a transform. The step
/// therefore takes a snapshot of exactly the fields the resolver touches, solves on plain values,
/// and scatters the result from the calling thread.
struct ResolutionBody final {
    Scene::Entity entity{};
    Math::Vector3 localPosition{};
    Math::Vector3 velocity{};
    /// True when the body has a dynamic rigid body, i.e. when a correction is allowed to change its
    /// velocity as well as its position.
    bool dynamic = false;
    /// Set once the solver has written to this body. An untouched body is not scattered, so a step
    /// whose pairs all resolve against static geometry does not dirty every transform it looked at.
    bool touched = false;
};

/// One pair's precomputed corrections, in the order the solver must apply them.
struct ResolutionPair final {
    std::uint32_t firstBody = 0U;
    std::uint32_t secondBody = 0U;
    /// Unit vector from `first` toward `second`, as reported by the narrow phase.
    Math::Vector3 separationAxis{};
    /// Penetration left after the slop clamp. Kept separate from the shares so the solver performs
    /// the exact same `(penetration * share)` multiplication, in the same order, as the sequential
    /// resolver always has - a reassociated product would round differently and break the promise
    /// that island order does not change the result.
    float penetration = 0.0F;
    /// How much of that penetration each side takes, from inverse mass and yield weight.
    float firstShare = 0.0F;
    float secondShare = 0.0F;
    float friction = 0.0F;
    float restitution = 0.0F;
};

} // namespace

PhysicsSystem::PhysicsSystem(ICollisionSystem& collisionSystem, Math::Vector3 gravity)
    : m_collisionSystem(&collisionSystem), m_gravity(gravity) {}

void PhysicsSystem::SetConstraintSystem(PhysicsConstraintSystem* constraintSystem) noexcept {
    m_constraintSystem = constraintSystem;
}

void PhysicsSystem::SetGravity(Math::Vector3 gravity) noexcept {
    if (IsFiniteVector3(gravity)) {
        m_gravity = gravity;
    }
}

Math::Vector3 PhysicsSystem::GetGravity() const noexcept {
    return m_gravity;
}

void PhysicsSystem::SetSimulationSettings(const PhysicsSimulationSettings& settings) noexcept {
    m_settings = settings;
}

PhysicsSimulationSettings PhysicsSystem::GetSimulationSettings() const noexcept {
    return m_settings;
}

void PhysicsSystem::SetThreadPool(Threading::IThreadPool* threadPool) noexcept {
    m_threadPool = threadPool;
}

bool PhysicsSystem::IsEntitySleeping(const Scene::Entity entity) const noexcept {
    const std::uint64_t key =
        (static_cast<std::uint64_t>(entity.generation) << 32U) | static_cast<std::uint64_t>(entity.index);
    return m_sleepingEntities.find(key) != m_sleepingEntities.end();
}

namespace {

constexpr std::size_t kMaximumWarmStartCacheEntries = 16384U;

[[nodiscard]] std::uint64_t EntityKey(const Scene::Entity entity) noexcept {
    return (static_cast<std::uint64_t>(entity.generation) << 32U) |
           static_cast<std::uint64_t>(entity.index);
}

[[nodiscard]] std::uint64_t WarmStartKey(const Scene::Entity first, const Scene::Entity second,
                                         const std::uint32_t featureId) noexcept {
    auto hashCombine = [](std::uint64_t seed, std::uint64_t v) noexcept {
        v ^= v >> 30U;
        v *= 0xBF58476D1CE4E5B9ULL;
        v ^= v >> 27U;
        v *= 0x94D049BB133111EBULL;
        v ^= v >> 31U;
        return seed ^ (v + 0x9E3779B97F4A7C15ULL + (seed << 6U) + (seed >> 2U));
    };
    std::uint64_t h = EntityKey(first);
    h = hashCombine(h, EntityKey(second));
    h = hashCombine(h, static_cast<std::uint64_t>(featureId));
    return h;
}

void BuildTangentBasis(const Math::Vector3& normal, Math::Vector3& outT1,
                       Math::Vector3& outT2) noexcept {
    const Math::Vector3 helper =
        std::fabs(normal.y) < 0.9F ? Math::Vector3{0.0F, 1.0F, 0.0F}
                                   : Math::Vector3{1.0F, 0.0F, 0.0F};
    outT1 = Math::Cross(helper, normal);
    const float t1LenSq = Math::LengthSquared(outT1);
    if (t1LenSq > 1.0e-12F) {
        outT1 = outT1 * (1.0F / std::sqrt(t1LenSq));
    } else {
        outT1 = Math::Vector3{1.0F, 0.0F, 0.0F};
    }
    outT2 = Math::Cross(normal, outT1);
    const float t2LenSq = Math::LengthSquared(outT2);
    if (t2LenSq > 1.0e-12F) {
        outT2 = outT2 * (1.0F / std::sqrt(t2LenSq));
    } else {
        outT2 = Math::Vector3{0.0F, 0.0F, 1.0F};
    }
}

[[nodiscard]] bool HasRotationalDynamics(const Scene::IEntityManager& entityManager,
                                         const Scene::Entity entity,
                                         const PhysicsSimulationSettings& settings) noexcept {
    if (!entityManager.HasComponent<Scene::Rigid3DComponent>(entity)) {
        return false;
    }
    const Scene::Rigid3DComponent& rb =
        entityManager.GetComponent<Scene::Rigid3DComponent>(entity);
    if (!Scene::Rigid3D::IsDynamic(rb) || !Scene::IsPhysicsObjectSimulated(entityManager, entity)) {
        return false;
    }
    return Math::LengthSquared(rb.inverseInertia) > 0.0F ||
           Math::LengthSquared(rb.angularVelocity) > 0.0F || rb.autoComputeInertia ||
           settings.autoComputeInertia;
}

} // namespace

void PhysicsSystem::ResolveRotationalManifolds(Scene::IEntityManager& entityManager,
                                                Scene::ISceneGraph& sceneGraph,
                                                const std::vector<ContactManifold>& manifolds,
                                                const float fixedDeltaTimeSeconds) {
    if (manifolds.empty()) {
        return;
    }

    struct SolverBody final {
        Scene::Entity entity{};
        Math::Vector3 localPosition{};
        Math::Vector3 worldPosition{};
        Math::Quaternion worldRotation{};
        Math::Vector3 linearVelocity{};
        Math::Vector3 worldAngularVelocity{};
        float inverseMass = 0.0F;
        float yieldWeight = 0.0F;
        InverseInertiaTensor worldInverseInertia{};
        bool dynamic = false;
        bool simulated = false;
        bool touched = false;
    };

    std::vector<SolverBody> bodies;
    bodies.reserve(manifolds.size() * 2U);
    std::unordered_map<std::uint64_t, std::uint32_t> bodyIndices;
    bodyIndices.reserve(manifolds.size() * 2U);

    const auto getBodyIndex = [&](const Scene::Entity entity) -> std::uint32_t {
        const std::uint64_t key = EntityKey(entity);
        const auto inserted = bodyIndices.try_emplace(key, static_cast<std::uint32_t>(bodies.size()));
        if (!inserted.second) {
            return inserted.first->second;
        }
        SolverBody body{};
        body.entity = entity;
        if (entityManager.HasComponent<Scene::TransformComponent>(entity)) {
            body.localPosition =
                entityManager.GetComponent<Scene::TransformComponent>(entity).localPosition;
        }
        if (entityManager.HasComponent<Scene::WorldTransformComponent>(entity)) {
            const auto& world =
                entityManager.GetComponent<Scene::WorldTransformComponent>(entity);
            body.worldPosition = world.worldPosition;
            if (!Math::TryNormalize(world.worldRotation, body.worldRotation)) {
                body.worldRotation = {};
            }
        } else {
            body.worldPosition = body.localPosition;
        }

        const bool simulated = Scene::IsPhysicsObjectSimulated(entityManager, entity);
        body.simulated = simulated;
        if (simulated && entityManager.HasComponent<Scene::Rigid3DComponent>(entity)) {
            const auto& rb = entityManager.GetComponent<Scene::Rigid3DComponent>(entity);
            body.dynamic = Scene::Rigid3D::IsDynamic(rb);
            body.linearVelocity = rb.velocity;
            body.worldAngularVelocity = Math::RotateVector(body.worldRotation, rb.angularVelocity);
            const float rawInvMass = Scene::Rigid3D::InverseMass(rb);
            body.yieldWeight = Scene::GetPhysicsObjectYieldWeight(entityManager, entity, rawInvMass);
            body.inverseMass = (body.dynamic && body.yieldWeight > 0.0F) ? rawInvMass : 0.0F;
            if (body.dynamic && body.yieldWeight > 0.0F) {
                body.worldInverseInertia =
                    TransformWorldInverseInertia(body.worldRotation, rb.inverseInertia);
            }
        }
        bodies.push_back(body);
        return inserted.first->second;
    };

    struct SolverPoint final {
        Math::Vector3 rA{};
        Math::Vector3 rB{};
        Math::Vector3 contactWorld{};
        float normalMass = 0.0F;
        float tangentMass1 = 0.0F;
        float tangentMass2 = 0.0F;
        float velocityBias = 0.0F;
        float penetrationDepth = 0.0F;
        float normalImpulse = 0.0F;
        float tangentImpulse1 = 0.0F;
        float tangentImpulse2 = 0.0F;
        std::uint64_t cacheKey = 0U;
    };

    struct SolverManifold final {
        std::uint32_t bodyA = 0U;
        std::uint32_t bodyB = 0U;
        Math::Vector3 normal{};
        Math::Vector3 t1{};
        Math::Vector3 t2{};
        float friction = 0.0F;
        float restitution = 0.0F;
        std::array<SolverPoint, ContactManifold::kMaximumContactPoints> points{};
        std::size_t pointCount = 0U;
    };

    const float slop = (std::isfinite(m_settings.penetrationSlop) && m_settings.penetrationSlop > 0.0F)
                           ? m_settings.penetrationSlop
                           : 0.0F;
    const float baumgarte =
        (std::isfinite(m_settings.baumgarteFactor) && m_settings.baumgarteFactor > 0.0F &&
         std::isfinite(fixedDeltaTimeSeconds) && fixedDeltaTimeSeconds > 0.0F)
            ? m_settings.baumgarteFactor
            : 0.0F;
    const float restitutionThreshold =
        (std::isfinite(m_settings.restitutionVelocityThreshold) &&
         m_settings.restitutionVelocityThreshold >= 0.0F)
            ? m_settings.restitutionVelocityThreshold
            : 1.0F;

    std::vector<SolverManifold> solverManifolds;
    solverManifolds.reserve(manifolds.size());
    std::unordered_map<std::uint64_t, WarmStartEntry> nextWarmCache;
    nextWarmCache.reserve(std::min<std::size_t>(manifolds.size() * 4U, kMaximumWarmStartCacheEntries));

    auto computeEffectiveMass = [](const SolverBody& a, const SolverBody& b,
                                   const Math::Vector3& rA, const Math::Vector3& rB,
                                   const Math::Vector3& dir) noexcept -> float {
        float k = a.inverseMass + b.inverseMass;
        if (a.inverseMass > 0.0F) {
            const Math::Vector3 rCrossN = Math::Cross(rA, dir);
            const Math::Vector3 term =
                Math::Cross(MultiplyInverseInertia(a.worldInverseInertia, rCrossN), rA);
            k += std::max(0.0F, Math::Dot(term, dir));
        }
        if (b.inverseMass > 0.0F) {
            const Math::Vector3 rCrossN = Math::Cross(rB, dir);
            const Math::Vector3 term =
                Math::Cross(MultiplyInverseInertia(b.worldInverseInertia, rCrossN), rB);
            k += std::max(0.0F, Math::Dot(term, dir));
        }
        return k > 1.0e-12F ? (1.0F / k) : 0.0F;
    };

    auto applyImpulse = [](SolverBody& a, SolverBody& b, const Math::Vector3& rA,
                           const Math::Vector3& rB, const Math::Vector3& impulse) noexcept {
        if (a.inverseMass > 0.0F) {
            a.linearVelocity -= impulse * a.inverseMass;
            a.worldAngularVelocity -=
                MultiplyInverseInertia(a.worldInverseInertia, Math::Cross(rA, impulse));
            a.touched = true;
        }
        if (b.inverseMass > 0.0F) {
            b.linearVelocity += impulse * b.inverseMass;
            b.worldAngularVelocity +=
                MultiplyInverseInertia(b.worldInverseInertia, Math::Cross(rB, impulse));
            b.touched = true;
        }
    };

    for (const ContactManifold& manifold : manifolds) {
        if (manifold.pointCount == 0U || !Math::IsFinite(manifold.normal) ||
            Math::LengthSquared(manifold.normal) <= 1.0e-12F) {
            continue;
        }
        const std::uint32_t idxA = getBodyIndex(manifold.first);
        const std::uint32_t idxB = getBodyIndex(manifold.second);
        SolverBody& bodyA = bodies[idxA];
        SolverBody& bodyB = bodies[idxB];
        if (bodyA.yieldWeight + bodyB.yieldWeight <= 0.0F) {
            continue;
        }

        // Wake any sleeping dynamic body participating alongside an awake body.
        const std::uint64_t keyA = EntityKey(manifold.first);
        const std::uint64_t keyB = EntityKey(manifold.second);
        const bool aSleeping = m_sleepingEntities.find(keyA) != m_sleepingEntities.end();
        const bool bSleeping = m_sleepingEntities.find(keyB) != m_sleepingEntities.end();
        if (aSleeping && bodyB.dynamic && !bSleeping) {
            m_sleepingEntities.erase(keyA);
            m_sleepTimers[keyA] = 0.0F;
        }
        if (bSleeping && bodyA.dynamic && !aSleeping) {
            m_sleepingEntities.erase(keyB);
            m_sleepTimers[keyB] = 0.0F;
        }

        const PhysicsMaterial combined = CombineMaterials(
            MaterialOf(entityManager.GetComponent<Scene::ColliderComponent>(manifold.first)),
            MaterialOf(entityManager.GetComponent<Scene::ColliderComponent>(manifold.second)));

        SolverManifold sm{};
        sm.bodyA = idxA;
        sm.bodyB = idxB;
        sm.normal = manifold.normal * (1.0F / std::sqrt(Math::LengthSquared(manifold.normal)));
        BuildTangentBasis(sm.normal, sm.t1, sm.t2);
        sm.friction = combined.friction;
        sm.restitution = combined.restitution;

        for (std::size_t p = 0U; p < manifold.pointCount; ++p) {
            const ContactPoint& src = manifold.points[p];
            SolverPoint pt{};
            pt.contactWorld = (src.worldPointA + src.worldPointB) * 0.5F;
            pt.rA = src.worldPointA - bodyA.worldPosition;
            pt.rB = src.worldPointB - bodyB.worldPosition;
            pt.penetrationDepth = std::max(0.0F, src.penetrationDepth);
            pt.normalMass = computeEffectiveMass(bodyA, bodyB, pt.rA, pt.rB, sm.normal);
            pt.tangentMass1 = computeEffectiveMass(bodyA, bodyB, pt.rA, pt.rB, sm.t1);
            pt.tangentMass2 = computeEffectiveMass(bodyA, bodyB, pt.rA, pt.rB, sm.t2);
            pt.cacheKey = WarmStartKey(manifold.first, manifold.second, src.featureId);

            const Math::Vector3 velA =
                bodyA.linearVelocity + Math::Cross(bodyA.worldAngularVelocity, pt.rA);
            const Math::Vector3 velB =
                bodyB.linearVelocity + Math::Cross(bodyB.worldAngularVelocity, pt.rB);
            const float vnInitial = Math::Dot(velB - velA, sm.normal);

            float bias = 0.0F;
            if (vnInitial < -restitutionThreshold && sm.restitution > 0.0F) {
                bias += sm.restitution * (-vnInitial);
            }
            if (baumgarte > 0.0F) {
                const float penError = std::max(0.0F, pt.penetrationDepth - slop);
                bias += (baumgarte / fixedDeltaTimeSeconds) * penError;
            }
            pt.velocityBias = bias;

            if (m_settings.warmStarting) {
                const auto it = m_warmStartCache.find(pt.cacheKey);
                if (it != m_warmStartCache.end() &&
                    Math::Dot(it->second.normal, sm.normal) > 0.90F &&
                    Math::LengthSquared(it->second.contactPoint - pt.contactWorld) <= 0.0025F) {
                    pt.normalImpulse = it->second.normalImpulse;
                    pt.tangentImpulse1 = it->second.tangentImpulse1;
                    pt.tangentImpulse2 = it->second.tangentImpulse2;
                }
            }
            sm.points[sm.pointCount++] = pt;
        }
        if (sm.pointCount > 0U) {
            solverManifolds.push_back(sm);
        }
    }

    if (m_settings.warmStarting) {
        for (const SolverManifold& sm : solverManifolds) {
            SolverBody& bodyA = bodies[sm.bodyA];
            SolverBody& bodyB = bodies[sm.bodyB];
            for (std::size_t p = 0U; p < sm.pointCount; ++p) {
                const SolverPoint& pt = sm.points[p];
                const Math::Vector3 warmImpulse = sm.normal * pt.normalImpulse +
                                                  sm.t1 * pt.tangentImpulse1 +
                                                  sm.t2 * pt.tangentImpulse2;
                applyImpulse(bodyA, bodyB, pt.rA, pt.rB, warmImpulse);
            }
        }
    }

    const std::size_t iterations =
        m_settings.solverIterations > 0U ? m_settings.solverIterations : 8U;
    for (std::size_t iter = 0U; iter < iterations; ++iter) {
        for (SolverManifold& sm : solverManifolds) {
            SolverBody& bodyA = bodies[sm.bodyA];
            SolverBody& bodyB = bodies[sm.bodyB];
            for (std::size_t p = 0U; p < sm.pointCount; ++p) {
                SolverPoint& pt = sm.points[p];

                // 1) Normal constraint (J_n >= 0).
                {
                    const Math::Vector3 relVel =
                        (bodyB.linearVelocity + Math::Cross(bodyB.worldAngularVelocity, pt.rB)) -
                        (bodyA.linearVelocity + Math::Cross(bodyA.worldAngularVelocity, pt.rA));
                    const float vn = Math::Dot(relVel, sm.normal);
                    const float deltaJn = pt.normalMass * (-vn + pt.velocityBias);
                    const float oldJn = pt.normalImpulse;
                    pt.normalImpulse = std::max(0.0F, oldJn + deltaJn);
                    const float appliedJn = pt.normalImpulse - oldJn;
                    applyImpulse(bodyA, bodyB, pt.rA, pt.rB, sm.normal * appliedJn);
                }

                // 2) Isotropic 2D Coulomb friction cone (||J_t|| <= mu * J_n).
                if (sm.friction > 0.0F && pt.normalImpulse > 0.0F) {
                    const Math::Vector3 relVel =
                        (bodyB.linearVelocity + Math::Cross(bodyB.worldAngularVelocity, pt.rB)) -
                        (bodyA.linearVelocity + Math::Cross(bodyA.worldAngularVelocity, pt.rA));
                    const float vt1 = Math::Dot(relVel, sm.t1);
                    const float vt2 = Math::Dot(relVel, sm.t2);
                    const float candJt1 = pt.tangentImpulse1 + pt.tangentMass1 * (-vt1);
                    const float candJt2 = pt.tangentImpulse2 + pt.tangentMass2 * (-vt2);

                    const float maxFriction = sm.friction * pt.normalImpulse;
                    const float tangentMagSq = candJt1 * candJt1 + candJt2 * candJt2;
                    float clampedJt1 = candJt1;
                    float clampedJt2 = candJt2;
                    if (tangentMagSq > maxFriction * maxFriction) {
                        const float invMag = maxFriction / std::sqrt(tangentMagSq);
                        clampedJt1 *= invMag;
                        clampedJt2 *= invMag;
                    }
                    const float deltaJt1 = clampedJt1 - pt.tangentImpulse1;
                    const float deltaJt2 = clampedJt2 - pt.tangentImpulse2;
                    pt.tangentImpulse1 = clampedJt1;
                    pt.tangentImpulse2 = clampedJt2;
                    applyImpulse(bodyA, bodyB, pt.rA, pt.rB,
                                 sm.t1 * deltaJt1 + sm.t2 * deltaJt2);
                }
            }
        }
    }

    // Non-energetic positional depenetration pass so stacked bodies do not sink or bounce.
    if (baumgarte <= 0.0F) {
        const float maxDepenetration =
            (std::isfinite(m_settings.maxDepenetrationVelocity) &&
             m_settings.maxDepenetrationVelocity > 0.0F &&
             std::isfinite(fixedDeltaTimeSeconds) && fixedDeltaTimeSeconds > 0.0F)
                ? (m_settings.maxDepenetrationVelocity * fixedDeltaTimeSeconds)
                : std::numeric_limits<float>::infinity();
        for (const SolverManifold& sm : solverManifolds) {
            SolverBody& bodyA = bodies[sm.bodyA];
            SolverBody& bodyB = bodies[sm.bodyB];
            const float totalWeight = bodyA.yieldWeight + bodyB.yieldWeight;
            if (totalWeight <= 0.0F) {
                continue;
            }
            float maxDepth = 0.0F;
            for (std::size_t p = 0U; p < sm.pointCount; ++p) {
                maxDepth = std::max(maxDepth, sm.points[p].penetrationDepth);
            }
            const float correction = std::min(maxDepenetration, std::max(0.0F, maxDepth - slop));
            if (correction <= 0.0F) {
                continue;
            }
            if (bodyA.yieldWeight > 0.0F) {
                bodyA.localPosition -= sm.normal * (correction * (bodyA.yieldWeight / totalWeight));
                bodyA.touched = true;
            }
            if (bodyB.yieldWeight > 0.0F) {
                bodyB.localPosition += sm.normal * (correction * (bodyB.yieldWeight / totalWeight));
                bodyB.touched = true;
            }
        }
    }

    for (const SolverManifold& sm : solverManifolds) {
        for (std::size_t p = 0U; p < sm.pointCount; ++p) {
            const SolverPoint& pt = sm.points[p];
            if (nextWarmCache.size() < kMaximumWarmStartCacheEntries) {
                nextWarmCache.insert_or_assign(
                    pt.cacheKey, WarmStartEntry{sm.normal, pt.contactWorld, pt.normalImpulse,
                                                pt.tangentImpulse1, pt.tangentImpulse2});
            }
        }
    }
    m_warmStartCache = std::move(nextWarmCache);

    for (const SolverBody& body : bodies) {
        if (!body.touched) {
            continue;
        }
        Scene::TransformComponent transform =
            entityManager.GetComponent<Scene::TransformComponent>(body.entity);
        transform.localPosition = body.localPosition;
        sceneGraph.SetLocalTransform(entityManager, body.entity, transform);
        if (body.dynamic) {
            auto& rb = entityManager.GetComponent<Scene::Rigid3DComponent>(body.entity);
            rb.velocity = body.linearVelocity;
            Math::Quaternion invRot{};
            if (!Math::TryInverse(body.worldRotation, invRot)) {
                invRot = {};
            }
            rb.angularVelocity = Math::RotateVector(invRot, body.worldAngularVelocity);
        }
    }
}

void PhysicsSystem::ResolveCollisionPairs(Scene::IEntityManager& entityManager,
                                                Scene::ISceneGraph& sceneGraph,
                                                const std::vector<CollisionPair>& pairs,
                                                const float fixedDeltaTimeSeconds) {
    m_lastStepIslandCount = 0U;
    m_lastStepParallelIslandCount = 0U;
    if (pairs.empty()) {
        return;
    }

    const auto inverseMassOf = [&entityManager](Scene::Entity entity) {
        if (!entityManager.HasComponent<Scene::Rigid3DComponent>(entity)) {
            return Scene::Static3D::InverseMass();
        }
        // An object the simulation may not move - a kinematically driven one, a PhysicsObject3D
        // kept as a static obstacle, or one taken out of the world - has no inverse mass to give
        // way with, exactly like a static collider.
        if (!Scene::IsPhysicsObjectSimulated(entityManager, entity)) {
            return 0.0F;
        }
        return Scene::Rigid3D::InverseMass(
            entityManager.GetComponent<Scene::Rigid3DComponent>(entity));
    };

    std::unordered_set<Scene::Entity> staticBodies;
    for (const CollisionPair& pair : pairs) {
        if (Scene::GetPhysicsObjectYieldWeight(entityManager, pair.first, inverseMassOf(pair.first)) <= 0.0F) {
            staticBodies.insert(pair.first);
        }
        if (Scene::GetPhysicsObjectYieldWeight(entityManager, pair.second, inverseMassOf(pair.second)) <= 0.0F) {
            staticBodies.insert(pair.second);
        }
    }

    const PhysicsIslandPartition partition = BuildPhysicsIslandPartition(pairs, staticBodies);
    if (partition.IsEmpty()) {
        return;
    }
    m_lastStepIslandCount = static_cast<std::uint32_t>(partition.islands.size());

    // ---- snapshot: the only part that touches the ECS ------------------------------------------
    std::vector<ResolutionBody> bodies;
    bodies.reserve(partition.bodyCount);
    std::unordered_map<Scene::Entity, std::uint32_t> bodyIndices;
    bodyIndices.reserve(partition.bodyCount);

    const auto bodyIndexOf = [&entityManager, &bodies, &bodyIndices](const Scene::Entity entity) {
        const auto inserted = bodyIndices.try_emplace(entity, static_cast<std::uint32_t>(bodies.size()));
        if (inserted.second) {
            ResolutionBody body;
            body.entity = entity;
            body.localPosition =
                entityManager.GetComponent<Scene::TransformComponent>(entity).localPosition;
            if (entityManager.HasComponent<Scene::Rigid3DComponent>(entity)) {
                const Scene::Rigid3DComponent& rigidBody =
                    entityManager.GetComponent<Scene::Rigid3DComponent>(entity);
                body.velocity = rigidBody.velocity;
                body.dynamic = Scene::Rigid3D::IsDynamic(rigidBody);
            }
            bodies.push_back(body);
        }
        return inserted.first->second;
    };

    // Slot-indexed, in island order: slot `i` is pair `partition.pairOrder[i]`. Building the
    // resolution list in solve order (rather than in pair order) means the sequential and parallel
    // paths walk the same sequence, so they cannot drift.
    std::vector<ResolutionPair> resolvedPairs(partition.pairOrder.size());
    for (std::size_t slot = 0U; slot < partition.pairOrder.size(); ++slot) {
        const CollisionPair& source = pairs[partition.pairOrder[slot]];
        ResolutionPair& entry = resolvedPairs[slot];
        entry.firstBody = bodyIndexOf(source.first);
        entry.secondBody = bodyIndexOf(source.second);
        entry.separationAxis = source.separationAxis;

        const float firstWeight =
            Scene::GetPhysicsObjectYieldWeight(entityManager, source.first, inverseMassOf(source.first));
        const float secondWeight =
            Scene::GetPhysicsObjectYieldWeight(entityManager, source.second, inverseMassOf(source.second));
        const float totalWeight = firstWeight + secondWeight;
        if (totalWeight <= 0.0F) {
            continue; // Both sides immovable (static/kinematic, or never yields).
        }
        entry.firstShare = firstWeight / totalWeight;
        entry.secondShare = secondWeight / totalWeight;

        const float slop = (std::isfinite(m_settings.penetrationSlop) && m_settings.penetrationSlop > 0.0F)
                               ? m_settings.penetrationSlop
                               : 0.0F;
        float effectivePenetration = std::max(0.0F, source.penetrationDepth - slop);
        if (std::isfinite(m_settings.maxDepenetrationVelocity) && m_settings.maxDepenetrationVelocity > 0.0F &&
            std::isfinite(fixedDeltaTimeSeconds) && fixedDeltaTimeSeconds > 0.0F) {
            effectivePenetration =
                std::min(effectivePenetration, m_settings.maxDepenetrationVelocity * fixedDeltaTimeSeconds);
        }
        entry.penetration = effectivePenetration;

        // Both entities in `source` are guaranteed to have ColliderComponent - DetectCollisions
        // only ever returns pairs where both sides have one.
        const PhysicsMaterial combinedMaterial = CombineMaterials(
            MaterialOf(entityManager.GetComponent<Scene::ColliderComponent>(source.first)),
            MaterialOf(entityManager.GetComponent<Scene::ColliderComponent>(source.second)));
        entry.friction = combinedMaterial.friction;
        entry.restitution = combinedMaterial.restitution;
    }

    // ---- solve: pure value math, safe to run from any thread -----------------------------------
    const auto solvePairs = [&bodies, &resolvedPairs](const std::uint32_t begin, const std::uint32_t end) {
        for (std::uint32_t slot = begin; slot < end; ++slot) {
            const ResolutionPair& pair = resolvedPairs[slot];
            ResolutionBody& first = bodies[pair.firstBody];
            ResolutionBody& second = bodies[pair.secondBody];
            if (pair.firstShare > 0.0F) {
                first.localPosition += -pair.separationAxis * (pair.penetration * pair.firstShare);
                if (first.dynamic) {
                    first.velocity = Scene::Rigid3D::DeflectVelocity(
                        first.velocity, pair.separationAxis, pair.friction, pair.restitution);
                }
                first.touched = true;
            }
            if (pair.secondShare > 0.0F) {
                second.localPosition += pair.separationAxis * (pair.penetration * pair.secondShare);
                if (second.dynamic) {
                    second.velocity = Scene::Rigid3D::DeflectVelocity(
                        second.velocity, -pair.separationAxis, pair.friction, pair.restitution);
                }
                second.touched = true;
            }
        }
    };

    const std::uint32_t pairSlots = static_cast<std::uint32_t>(resolvedPairs.size());
    const bool poolUsable = m_threadPool != nullptr && m_threadPool->GetWorkerCount() > 1U;
    const bool worthSplitting = pairSlots >= m_settings.parallelStepping.minimumPairCount &&
                                partition.islands.size() > 1U;
    if (m_settings.parallelStepping.enabled && poolUsable && worthSplitting) {
        Threading::ParallelFor(
            *m_threadPool, 0U, partition.islands.size(),
            [&partition, &solvePairs](const std::size_t islandIndex) {
                const PhysicsIsland& island = partition.islands[islandIndex];
                solvePairs(island.firstPair, island.firstPair + island.pairCount);
            });
        m_lastStepParallelIslandCount = static_cast<std::uint32_t>(partition.islands.size());
    } else {
        solvePairs(0U, pairSlots);
    }

    // ---- scatter: back on the calling thread ---------------------------------------------------
    for (const ResolutionBody& body : bodies) {
        if (!body.touched) {
            continue;
        }
        Scene::TransformComponent transform =
            entityManager.GetComponent<Scene::TransformComponent>(body.entity);
        transform.localPosition = body.localPosition;
        sceneGraph.SetLocalTransform(entityManager, body.entity, transform);
        if (body.dynamic) {
            entityManager.GetComponent<Scene::Rigid3DComponent>(body.entity).velocity = body.velocity;
        }
    }
}

void PhysicsSystem::Step(Scene::IEntityManager& entityManager, Scene::ISceneGraph& sceneGraph,
                                float fixedDeltaTimeSeconds) {
    if (!std::isfinite(fixedDeltaTimeSeconds) || fixedDeltaTimeSeconds < 0.0F ||
        !std::isfinite(m_gravity.x) || !std::isfinite(m_gravity.y) || !std::isfinite(m_gravity.z)) {
        return;
    }
    const std::vector<Area3DBodySpace> areaSpaces = CollectArea3DBodySpaces(entityManager, m_gravity);
    // One world-AABB snapshot for the whole step. Only the colliders' extents are needed, so this
    // reuses the same deterministic cache the collision and raycast systems already build rather
    // than introducing a second extraction path that could disagree with theirs.
    const bool continuousCollisionEnabled = m_settings.continuousCollision.enabled;
    std::optional<Detail::DynamicAabbBvh> ccdBvh;
    if (continuousCollisionEnabled) {
        ccdBvh.emplace(Detail::BuildColliderWorldAabbCache(entityManager));
    }
    // Scratch for one mover's filtered target list, reused across entities. Cleared per body so a
    // body that stops being fast cannot inherit the previous body's targets.
    std::vector<Math::Aabb> ccdTargets;
    std::vector<std::size_t> ccdCandidateIndices;
    entityManager.ForEach<Scene::TransformComponent, Scene::Rigid3DComponent>(
        [&entityManager, &sceneGraph, &areaSpaces, &ccdBvh, &ccdTargets, &ccdCandidateIndices,
         continuousCollisionEnabled, this, fixedDeltaTimeSeconds](
            Scene::Entity entity, const Scene::TransformComponent& transform,
            Scene::Rigid3DComponent& rigidBody) {
            if (!Scene::IsRigid3DComponentValid(rigidBody)) {
                AE_ASSERT(Scene::IsRigid3DComponentValid(rigidBody));
                return;
            }
            if (!Scene::Rigid3D::IsDynamic(rigidBody)) {
                return;
            }
            // A stopped physics object is either out of the world (its collider never reaches the
            // broad phase, so it is not here at all) or kept as an immovable obstacle: either way
            // the simulation does not move it.
            if (!Scene::IsPhysicsObjectSimulated(entityManager, entity)) {
                return;
            }

            if ((m_settings.autoComputeInertia || rigidBody.autoComputeInertia) &&
                Math::LengthSquared(rigidBody.inverseInertia) <= 0.0F &&
                entityManager.HasComponent<Scene::ColliderComponent>(entity)) {
                const Math::Vector3 worldScale =
                    entityManager.HasComponent<Scene::WorldTransformComponent>(entity)
                        ? entityManager.GetComponent<Scene::WorldTransformComponent>(entity).worldScale
                        : transform.localScale;
                if (const auto computedInvInertia = ComputeColliderInverseInertia(
                        rigidBody.mass,
                        entityManager.GetComponent<Scene::ColliderComponent>(entity), worldScale);
                    computedInvInertia.has_value()) {
                    rigidBody.inverseInertia = *computedInvInertia;
                }
            }

            if (m_settings.allowSleeping) {
                const std::uint64_t bodyKey = EntityKey(entity);
                const bool hasDrive = Math::LengthSquared(rigidBody.force) > 0.0F ||
                                      Math::LengthSquared(rigidBody.torque) > 0.0F;
                if (m_sleepingEntities.find(bodyKey) != m_sleepingEntities.end()) {
                    const float wakeLin =
                        std::max(0.0F, m_settings.sleepThreshold > 0.0F ? m_settings.sleepThreshold
                                                                        : m_settings.sleepLinearThreshold);
                    const float wakeAng =
                        std::max(0.0F, m_settings.sleepThreshold > 0.0F ? m_settings.sleepThreshold
                                                                        : m_settings.sleepAngularThreshold);
                    if (!hasDrive &&
                        Math::LengthSquared(rigidBody.velocity) <= wakeLin * wakeLin &&
                        Math::LengthSquared(rigidBody.angularVelocity) <= wakeAng * wakeAng) {
                        rigidBody.velocity = Math::Vector3{};
                        rigidBody.angularVelocity = Math::Vector3{};
                        return;
                    }
                    m_sleepingEntities.erase(bodyKey);
                    m_sleepTimers[bodyKey] = 0.0F;
                } else if (hasDrive) {
                    m_sleepTimers[bodyKey] = 0.0F;
                }
            }

            Math::Vector3 gravity = m_gravity;
            float linearDamp = rigidBody.drag > 0.0F
                                   ? rigidBody.drag
                                   : ((std::isfinite(m_settings.defaultLinearDamping) &&
                                       m_settings.defaultLinearDamping > 0.0F)
                                          ? m_settings.defaultLinearDamping
                                          : 0.0F);
            float angularDamp = (std::isfinite(m_settings.defaultAngularDamping) &&
                                 m_settings.defaultAngularDamping > 0.0F)
                                    ? m_settings.defaultAngularDamping
                                    : 0.0F;
            if (const Area3DBodySpace* space = FindArea3DBodySpace(areaSpaces, entity)) {
                gravity = space->gravity;
                linearDamp = space->linearDamp;
                angularDamp = space->angularDamp;
            }
            if (!std::isfinite(angularDamp)) {
                return;
            }
            const std::optional<Math::Vector3> candidateVelocity = Scene::Rigid3D::IntegrateLinearVelocity(
                rigidBody.velocity, gravity, rigidBody.gravityScale, linearDamp, fixedDeltaTimeSeconds,
                rigidBody.force, Scene::Rigid3D::InverseMass(rigidBody));
            if (!candidateVelocity.has_value()) {
                return;
            }

            Math::Vector3 candidateAngularVelocity = rigidBody.angularVelocity;
            Math::Vector3 effectiveTorque = rigidBody.torque;
            const auto gyroscopicTorque = EvaluateGyroscopicTorque(
                rigidBody.angularVelocity, rigidBody.inverseInertia);
            if (!gyroscopicTorque.has_value()) {
                return;
            }
            effectiveTorque -= *gyroscopicTorque;
            if (!IsFiniteVector3(effectiveTorque)) {
                return;
            }
            const auto integratedAngularVelocity = IntegrateAngularVelocity(
                rigidBody.angularVelocity, effectiveTorque, rigidBody.inverseInertia,
                fixedDeltaTimeSeconds);
            if (!integratedAngularVelocity.has_value() || !IsFiniteVector3(*integratedAngularVelocity)) {
                return;
            }
            candidateAngularVelocity = *integratedAngularVelocity;
            if (angularDamp > 0.0F) {
                candidateAngularVelocity *=
                    std::max(0.0F, 1.0F - angularDamp * fixedDeltaTimeSeconds);
                if (!IsFiniteVector3(candidateAngularVelocity)) {
                    return;
                }
            }

            Math::Vector3 finalLinearVelocity = *candidateVelocity;
            if (m_settings.allowSleeping && std::isfinite(m_settings.sleepThreshold) &&
                m_settings.sleepThreshold > 0.0F) {
                const float thresholdSq = m_settings.sleepThreshold * m_settings.sleepThreshold;
                const float priorLinearSq = Math::LengthSquared(rigidBody.velocity);
                const float nextLinearSq = Math::LengthSquared(finalLinearVelocity);
                const float nextAngularSq = Math::LengthSquared(candidateAngularVelocity);
                if (priorLinearSq > 0.0F && nextLinearSq <= priorLinearSq &&
                    nextLinearSq < thresholdSq && nextAngularSq < thresholdSq) {
                    finalLinearVelocity = Math::Vector3{0.0F, 0.0F, 0.0F};
                    candidateAngularVelocity = Math::Vector3{0.0F, 0.0F, 0.0F};
                }
            }

            // ---- continuous collision ---------------------------------------------------------
            // The discrete step below moves the body by velocity * dt with no idea what lies
            // between the two positions, so a body travelling more than its own extent in one step
            // can pass clean through a wall. The sweep answers exactly one question - "how far can
            // this body travel before it touches something?" - and shortens the step to that.
            Math::Vector3 integrationVelocity = finalLinearVelocity;
            if (continuousCollisionEnabled && fixedDeltaTimeSeconds > 0.0F && ccdBvh.has_value()) {
                if (const std::optional<std::size_t> ownIndex = ccdBvh->FindCacheIndex(entity)) {
                    const std::vector<Detail::ColliderWorldAabb>& ccdColliders =
                        ccdBvh->GetColliders();
                    const Detail::ColliderWorldAabb& ownCollider = ccdColliders[*ownIndex];
                    const Math::Vector3 displacement{
                        finalLinearVelocity.x * fixedDeltaTimeSeconds,
                        finalLinearVelocity.y * fixedDeltaTimeSeconds,
                        finalLinearVelocity.z * fixedDeltaTimeSeconds};
                    const SweptSphere mover = MakeSweptSphere(ownCollider, displacement);
                    const float pad = mover.radius + 1.0e-3F;
                    const Math::Vector3 endCenter = mover.center + mover.displacement;
                    const Math::Aabb sweptBounds{
                        {std::min(mover.center.x, endCenter.x) - pad,
                         std::min(mover.center.y, endCenter.y) - pad,
                         std::min(mover.center.z, endCenter.z) - pad},
                        {std::max(mover.center.x, endCenter.x) + pad,
                         std::max(mover.center.y, endCenter.y) + pad,
                         std::max(mover.center.z, endCenter.z) + pad}};
                    ccdTargets.clear();
                    if (ccdBvh->Query(sweptBounds, ccdCandidateIndices)) {
                        std::sort(ccdCandidateIndices.begin(), ccdCandidateIndices.end());
                        for (const std::size_t candidateIdx : ccdCandidateIndices) {
                            if (candidateIdx == *ownIndex) {
                                continue;
                            }
                            const Detail::ColliderWorldAabb& target = ccdColliders[candidateIdx];
                            if ((ownCollider.collisionLayer & target.collisionMask) == 0U ||
                                (target.collisionLayer & ownCollider.collisionMask) == 0U) {
                                continue;
                            }
                            ccdTargets.push_back(target.worldAabb);
                        }
                    } else {
                        for (std::size_t candidateIdx = 0U; candidateIdx < ccdColliders.size();
                             ++candidateIdx) {
                            if (candidateIdx == *ownIndex) {
                                continue;
                            }
                            const Detail::ColliderWorldAabb& target = ccdColliders[candidateIdx];
                            if ((ownCollider.collisionLayer & target.collisionMask) == 0U ||
                                (target.collisionLayer & ownCollider.collisionMask) == 0U) {
                                continue;
                            }
                            ccdTargets.push_back(target.worldAabb);
                        }
                    }
                    const ContinuousMotionResult swept = ResolveContinuousMotion(
                        mover, ccdTargets, m_settings.continuousCollision);
                    if (swept.contact.has_value()) {
                        const Math::Vector3& normal = swept.contact->normal;
                        const float intoSurface =
                            finalLinearVelocity.x * normal.x + finalLinearVelocity.y * normal.y +
                            finalLinearVelocity.z * normal.z;
                        if (intoSurface < 0.0F) {
                            // Remove only the component pressed into the surface: the tangential
                            // part is what makes a body slide along a wall instead of sticking.
                            finalLinearVelocity.x -= normal.x * intoSurface;
                            finalLinearVelocity.y -= normal.y * intoSurface;
                            finalLinearVelocity.z -= normal.z * intoSurface;
                        }
                        if (swept.contact->timeOfImpact > 0.0F) {
                            const float inverseDelta = 1.0F / fixedDeltaTimeSeconds;
                            integrationVelocity = Math::Vector3{
                                swept.displacement.x * inverseDelta,
                                swept.displacement.y * inverseDelta,
                                swept.displacement.z * inverseDelta};
                        }
                    }
                }
            }

            Scene::TransformComponent newTransform = transform;
            if (!TryIntegratePosition(transform.localPosition, integrationVelocity, fixedDeltaTimeSeconds,
                                         newTransform.localPosition)) {
                return;
            }
            const float angularSpeedSquared = Math::LengthSquared(candidateAngularVelocity);
            if (std::isfinite(angularSpeedSquared) && angularSpeedSquared > 1.0e-12F &&
                std::isfinite(fixedDeltaTimeSeconds) && fixedDeltaTimeSeconds >= 0.0F) {
                const float angularSpeed = std::sqrt(angularSpeedSquared);
                const Math::Vector3 axis = candidateAngularVelocity * (1.0F / angularSpeed);
                Math::Quaternion deltaRotation;
                if (Math::TryMakeAxisAngle(axis, angularSpeed * fixedDeltaTimeSeconds, deltaRotation)) {
                    Math::Quaternion normalizedRotation;
                    const Math::Quaternion composedRotation =
                        Math::Multiply(newTransform.localRotation, deltaRotation);
                    if (Math::TryNormalize(composedRotation, normalizedRotation)) {
                        newTransform.localRotation = normalizedRotation;
                    }
                }
            }
            rigidBody.velocity = finalLinearVelocity;
            rigidBody.angularVelocity = candidateAngularVelocity;
            sceneGraph.SetLocalTransform(entityManager, entity, newTransform);
        });

    // SetLocalTransform only marks WorldTransformComponent dirty; propagate now so
    // DetectCollisions (which reads WorldTransformComponent) sees this step's
    // post-integration positions, not last step's stale ones.
    sceneGraph.Update(entityManager);

    std::vector<CollisionPair> pairs = m_collisionSystem->DetectCollisions(entityManager);
    if (m_settings.deterministic.enabled) {
        // Canonical order before resolution, not after: the solver is sequential, so every pair
        // writes positions the next pair reads. Sorting a list that has already been resolved
        // would change nothing, which is the mistake this line exists to not make.
        CanonicalizeCollisionPairs(pairs);
    }

    bool anyRotationalPair = false;
    for (const CollisionPair& pair : pairs) {
        if (HasRotationalDynamics(entityManager, pair.first, m_settings) ||
            HasRotationalDynamics(entityManager, pair.second, m_settings)) {
            anyRotationalPair = true;
            break;
        }
    }

    if (!anyRotationalPair) {
        m_warmStartCache.clear();
        ResolveCollisionPairs(entityManager, sceneGraph, pairs, fixedDeltaTimeSeconds);
    } else {
        std::vector<CollisionPair> linearPairs;
        linearPairs.reserve(pairs.size());
        for (const CollisionPair& pair : pairs) {
            if (!HasRotationalDynamics(entityManager, pair.first, m_settings) &&
                !HasRotationalDynamics(entityManager, pair.second, m_settings)) {
                linearPairs.push_back(pair);
            }
        }
        if (!linearPairs.empty()) {
            ResolveCollisionPairs(entityManager, sceneGraph, linearPairs, fixedDeltaTimeSeconds);
        }

        const std::vector<ContactManifold> allManifolds =
            m_collisionSystem->DetectContactManifolds(entityManager);
        std::vector<ContactManifold> rotationalManifolds;
        rotationalManifolds.reserve(allManifolds.size());
        for (const ContactManifold& manifold : allManifolds) {
            if (HasRotationalDynamics(entityManager, manifold.first, m_settings) ||
                HasRotationalDynamics(entityManager, manifold.second, m_settings)) {
                rotationalManifolds.push_back(manifold);
            }
        }
        if (!rotationalManifolds.empty()) {
            ResolveRotationalManifolds(entityManager, sceneGraph, rotationalManifolds,
                                       fixedDeltaTimeSeconds);
        } else {
            m_warmStartCache.clear();
        }
    }

    if (m_constraintSystem != nullptr) {
        const std::size_t solverIterations =
            m_settings.solverIterations > 0U
                ? m_settings.solverIterations
                : PhysicsConstraintSystem::kMaximumSolverIterations;
        const float constraintDt =
            fixedDeltaTimeSeconds > 0.0F ? fixedDeltaTimeSeconds : (1.0F / 60.0F);
        static_cast<void>(
            m_constraintSystem->Solve(entityManager, sceneGraph, solverIterations, constraintDt));
    }

    // Propagate resolution positions too, so a caller inspecting WorldTransformComponent
    // immediately after Step() (tests, or a second Step() this same frame) sees fully
    // resolved state without needing an external Update() call first.
    sceneGraph.Update(entityManager);

    if (m_settings.allowSleeping && std::isfinite(fixedDeltaTimeSeconds) &&
        fixedDeltaTimeSeconds > 0.0F) {
        const float linThresh = std::max(0.0F, m_settings.sleepThreshold > 0.0F
                                                   ? m_settings.sleepThreshold
                                                   : m_settings.sleepLinearThreshold);
        const float angThresh = std::max(0.0F, m_settings.sleepThreshold > 0.0F
                                                   ? m_settings.sleepThreshold
                                                   : m_settings.sleepAngularThreshold);
        const float delay =
            (std::isfinite(m_settings.sleepDelaySeconds) && m_settings.sleepDelaySeconds > 0.0F)
                ? m_settings.sleepDelaySeconds
                : 0.0F;
        std::unordered_set<std::uint64_t> activeKeys;
        entityManager.ForEach<Scene::Rigid3DComponent>(
            [&](const Scene::Entity entity, Scene::Rigid3DComponent& rb) {
                if (!Scene::Rigid3D::IsDynamic(rb) ||
                    !Scene::IsPhysicsObjectSimulated(entityManager, entity)) {
                    return;
                }
                const std::uint64_t key = EntityKey(entity);
                activeKeys.insert(key);
                const bool quiet =
                    Math::LengthSquared(rb.force) <= 0.0F &&
                    Math::LengthSquared(rb.torque) <= 0.0F &&
                    Math::LengthSquared(rb.velocity) <= linThresh * linThresh &&
                    Math::LengthSquared(rb.angularVelocity) <= angThresh * angThresh;
                if (!quiet) {
                    m_sleepTimers[key] = 0.0F;
                    m_sleepingEntities.erase(key);
                    return;
                }
                float& timer = m_sleepTimers[key];
                timer += fixedDeltaTimeSeconds;
                if (timer >= delay) {
                    m_sleepingEntities.insert(key);
                    rb.velocity = Math::Vector3{};
                    rb.angularVelocity = Math::Vector3{};
                }
            });
        for (auto it = m_sleepTimers.begin(); it != m_sleepTimers.end();) {
            if (activeKeys.find(it->first) == activeKeys.end()) {
                m_sleepingEntities.erase(it->first);
                it = m_sleepTimers.erase(it);
            } else {
                ++it;
            }
        }
    } else if (!m_settings.allowSleeping) {
        m_sleepTimers.clear();
        m_sleepingEntities.clear();
    }

    // The digest is taken from the state the step actually published - after resolution, after the
    // constraint solver, after world propagation - because that is the state a peer would send and
    // a replay would compare. Digging it out mid-step would describe a world that never existed.
    if (m_settings.deterministic.enabled) {
        std::vector<DeterministicBodySample> samples;
        entityManager.ForEach<Scene::WorldTransformComponent, Scene::Rigid3DComponent>(
            [&samples](Scene::Entity entity, const Scene::WorldTransformComponent& world,
                       const Scene::Rigid3DComponent& rigidBody) {
                DeterministicBodySample sample{};
                sample.entity = entity;
                sample.position = world.worldPosition;
                sample.rotation = world.worldRotation;
                sample.velocity = rigidBody.velocity;
                sample.angularVelocity = rigidBody.angularVelocity;
                samples.push_back(sample);
            });
        m_lastStepDigest = ComputeWorldDigest(samples, m_settings.deterministic);
    } else {
        m_lastStepDigest = 0U;
    }
}

} // namespace AE::Physics
