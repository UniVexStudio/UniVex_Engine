// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "physics_constraint_system.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "angular_dynamics.h"
#include "hierarchy_component.h"
#include "hinge_motor_limit.h"
#include "rigid_3d_component.h"
#include "transform_component.h"
#include "world_transform_component.h"
#include "quaternion.h"
#include "vector3.h"

namespace AE::Physics {
namespace {

[[nodiscard]] float ConstraintLength(const Math::Vector3& value) noexcept {
    const float squared = Math::LengthSquared(value);
    if (std::isinf(squared)) {
        return std::numeric_limits<float>::infinity();
    }
    return std::isfinite(squared) && squared >= 0.0F ? std::sqrt(squared) : 0.0F;
}

[[nodiscard]] Math::Vector3 NormalizeOrDefault(const Math::Vector3& value,
                                              Math::Vector3 fallback) noexcept {
    const float length = ConstraintLength(value);
    if (!std::isfinite(length) || length <= PhysicsConstraintSystem::kConstraintEpsilon) {
        return fallback;
    }
    return value * (1.0F / length);
}

[[nodiscard]] Math::Quaternion NormalizeRotationOrIdentity(const Math::Quaternion& value) noexcept {
    Math::Quaternion out{};
    if (Math::TryNormalize(value, out)) {
        return out;
    }
    return {};
}

[[nodiscard]] Math::Vector3 BuildPerpendicularVector(const Math::Vector3& unitAxis) noexcept {
    const Math::Vector3 candidate =
        std::fabs(unitAxis.x) < 0.8F ? Math::Vector3{1.0F, 0.0F, 0.0F}
                                     : Math::Vector3{0.0F, 1.0F, 0.0F};
    return NormalizeOrDefault(Math::Cross(unitAxis, candidate), Math::Vector3{0.0F, 0.0F, 1.0F});
}

void ApplyLocalDelta(Scene::IEntityManager& entityManager, Scene::ISceneGraph& sceneGraph,
                     Scene::Entity entity, Math::Vector3 delta) {
    Scene::TransformComponent transform = entityManager.GetComponent<Scene::TransformComponent>(entity);
    transform.localPosition += delta;
    sceneGraph.SetLocalTransform(entityManager, entity, transform);
}

void ApplyLocalRotationDelta(Scene::IEntityManager& entityManager, Scene::ISceneGraph& sceneGraph,
                             Scene::Entity entity, const Math::Vector3& worldAxis,
                             const float deltaAngleRadians) {
    if (!Math::IsFinite(worldAxis) || !std::isfinite(deltaAngleRadians) ||
        std::fabs(deltaAngleRadians) <= 1.0e-6F) {
        return;
    }
    Math::Quaternion deltaQ{};
    if (!Math::TryMakeAxisAngle(worldAxis, deltaAngleRadians, deltaQ)) {
        return;
    }
    Scene::TransformComponent transform = entityManager.GetComponent<Scene::TransformComponent>(entity);
    const Math::Quaternion composed = Math::Multiply(deltaQ, transform.localRotation);
    Math::Quaternion normalized{};
    if (Math::TryNormalize(composed, normalized)) {
        transform.localRotation = normalized;
        sceneGraph.SetLocalTransform(entityManager, entity, transform);
    }
}

[[nodiscard]] bool IsLocalDeltaValid(Scene::IEntityManager& entityManager,
                                     Scene::Entity entity,
                                     const Math::Vector3 delta) {
    if (!Math::IsFinite(delta)) {
        return false;
    }
    Scene::TransformComponent candidate =
        entityManager.GetComponent<Scene::TransformComponent>(entity);
    candidate.localPosition += delta;
    return Scene::IsTransformComponentValid(candidate);
}

[[nodiscard]] float InverseMass(Scene::IEntityManager& entityManager,
                                Scene::Entity entity) noexcept {
    if (!entityManager.HasComponent<Scene::Rigid3DComponent>(entity)) {
        return 0.0F;
    }
    const Scene::Rigid3DComponent& rigidBody =
        entityManager.GetComponent<Scene::Rigid3DComponent>(entity);
    if (!Scene::IsRigid3DComponentValid(rigidBody) || rigidBody.isKinematic || rigidBody.mass <= 0.0F) {
        return 0.0F;
    }
    return 1.0F / rigidBody.mass;
}

[[nodiscard]] float AngularWeightAlongAxis(Scene::IEntityManager& entityManager,
                                           Scene::Entity entity,
                                           const Math::Quaternion& worldRot,
                                           const Math::Vector3& worldAxis) noexcept {
    const float invMass = InverseMass(entityManager, entity);
    if (!(invMass > 0.0F)) {
        return 0.0F;
    }
    const auto& rb = entityManager.GetComponent<Scene::Rigid3DComponent>(entity);
    if (Math::LengthSquared(rb.inverseInertia) > 0.0F) {
        const InverseInertiaTensor tensor =
            TransformWorldInverseInertia(worldRot, rb.inverseInertia);
        const Math::Vector3 projected = MultiplyInverseInertia(tensor, worldAxis);
        const float w = Math::Dot(projected, worldAxis);
        if (std::isfinite(w) && w > 0.0F) {
            return w;
        }
    }
    return invMass;
}

} // namespace

PhysicsConstraintMutationResult PhysicsConstraintSystem::AddDistanceConstraint(
    const DistanceConstraint& constraint) {
    return Add(Kind::Distance, &constraint, nullptr, nullptr, nullptr);
}

PhysicsConstraintMutationResult PhysicsConstraintSystem::AddHingeConstraint(
    const HingeConstraint& constraint) {
    return Add(Kind::Hinge, nullptr, &constraint, nullptr, nullptr);
}

PhysicsConstraintMutationResult PhysicsConstraintSystem::AddBallSocketConstraint(
    const BallSocketConstraint& constraint) {
    return Add(Kind::BallSocket, nullptr, nullptr, &constraint, nullptr);
}

PhysicsConstraintMutationResult PhysicsConstraintSystem::AddFixedConstraint(
    const FixedConstraint& constraint) {
    return Add(Kind::Fixed, nullptr, nullptr, nullptr, &constraint);
}

PhysicsConstraintMutationResult PhysicsConstraintSystem::Add(
    Kind kind, const DistanceConstraint* distance, const HingeConstraint* hinge,
    const BallSocketConstraint* ballSocket, const FixedConstraint* fixed) {
    if ((kind == Kind::Distance && (distance == nullptr || !IsValidDistance(*distance))) ||
        (kind == Kind::Hinge && (hinge == nullptr || !IsValidHinge(*hinge))) ||
        (kind == Kind::BallSocket && (ballSocket == nullptr || !IsValidBallSocket(*ballSocket))) ||
        (kind == Kind::Fixed && (fixed == nullptr || !IsValidFixed(*fixed)))) {
        return PhysicsConstraintMutationResult{PhysicsConstraintCode::InvalidConstraint, {}};
    }
    for (std::size_t index = 0U; index < slots_.size(); ++index) {
        Slot& slot = slots_[index];
        if (slot.occupied) {
            continue;
        }
        slot.kind = kind;
        if (kind == Kind::Distance) {
            slot.distance = *distance;
        } else if (kind == Kind::Hinge) {
            slot.hinge = *hinge;
        } else if (kind == Kind::BallSocket) {
            slot.ballSocket = *ballSocket;
        } else if (kind == Kind::Fixed) {
            slot.fixed = *fixed;
        }
        slot.occupied = true;
        slot.broken = false;
        return PhysicsConstraintMutationResult{
            PhysicsConstraintCode::Accepted,
            PhysicsConstraintHandle{static_cast<std::uint32_t>(index), slot.generation}};
    }
    return PhysicsConstraintMutationResult{PhysicsConstraintCode::CapacityExceeded, {}};
}

PhysicsConstraintMutationResult PhysicsConstraintSystem::RemoveConstraint(
    PhysicsConstraintHandle handle) noexcept {
    if (!handle.IsValid() || handle.index >= slots_.size()) {
        return PhysicsConstraintMutationResult{PhysicsConstraintCode::NotFound, handle};
    }
    Slot& slot = slots_[handle.index];
    if (!slot.occupied) {
        return PhysicsConstraintMutationResult{PhysicsConstraintCode::NotFound, handle};
    }
    if (slot.generation != handle.generation) {
        return PhysicsConstraintMutationResult{PhysicsConstraintCode::StaleGeneration, handle};
    }
    slot.occupied = false;
    slot.broken = false;
    slot.generation = slot.generation == std::numeric_limits<std::uint32_t>::max() ? 1U : slot.generation + 1U;
    return PhysicsConstraintMutationResult{PhysicsConstraintCode::Accepted, handle};
}

void PhysicsConstraintSystem::Clear() noexcept {
    for (Slot& slot : slots_) {
        slot.occupied = false;
        slot.broken = false;
        slot.generation = slot.generation == std::numeric_limits<std::uint32_t>::max() ? 1U : slot.generation + 1U;
    }
}

std::size_t PhysicsConstraintSystem::GetConstraintCount() const noexcept {
    return static_cast<std::size_t>(std::count_if(slots_.begin(), slots_.end(), [](const Slot& slot) {
        return slot.occupied;
    }));
}

bool PhysicsConstraintSystem::IsConstraintBroken(const PhysicsConstraintHandle handle) const noexcept {
    if (!handle.IsValid() || handle.index >= slots_.size()) {
        return false;
    }
    const Slot& slot = slots_[handle.index];
    return slot.occupied && slot.generation == handle.generation && slot.broken;
}

std::size_t PhysicsConstraintSystem::GetBrokenConstraintCount() const noexcept {
    return static_cast<std::size_t>(std::count_if(slots_.begin(), slots_.end(), [](const Slot& slot) {
        return slot.occupied && slot.broken;
    }));
}

bool PhysicsConstraintSystem::IsValidDistance(const DistanceConstraint& constraint) noexcept {
    return constraint.firstEntity != Scene::kInvalidEntity &&
           constraint.secondEntity != Scene::kInvalidEntity &&
           constraint.firstEntity != constraint.secondEntity && Math::IsFinite(constraint.firstAnchor) &&
           Math::IsFinite(constraint.secondAnchor) && std::isfinite(constraint.restLength) &&
           constraint.restLength >= 0.0F && std::isfinite(constraint.compliance) &&
           constraint.compliance >= 0.0F && std::isfinite(constraint.breakImpulse) &&
           constraint.breakImpulse >= 0.0F;
}

bool PhysicsConstraintSystem::IsValidHinge(const HingeConstraint& constraint) noexcept {
    const float worldAxisLength = ConstraintLength(constraint.worldAxis);
    return constraint.firstEntity != Scene::kInvalidEntity &&
           constraint.secondEntity != Scene::kInvalidEntity &&
           constraint.firstEntity != constraint.secondEntity && Math::IsFinite(constraint.firstAnchor) &&
           Math::IsFinite(constraint.secondAnchor) && Math::IsFinite(constraint.worldAxis) &&
           std::isfinite(worldAxisLength) &&
           worldAxisLength > PhysicsConstraintSystem::kConstraintEpsilon &&
           Math::IsFinite(constraint.secondAxis) &&
           std::isfinite(constraint.lowerLimitRadians) &&
           std::isfinite(constraint.upperLimitRadians) &&
           constraint.lowerLimitRadians <= constraint.upperLimitRadians &&
           std::isfinite(constraint.motorTargetVelocity) &&
           std::isfinite(constraint.maxMotorTorque) && constraint.maxMotorTorque >= 0.0F &&
           std::isfinite(constraint.breakImpulse) && constraint.breakImpulse >= 0.0F;
}

bool PhysicsConstraintSystem::IsValidBallSocket(const BallSocketConstraint& constraint) noexcept {
    return constraint.firstEntity != Scene::kInvalidEntity &&
           constraint.secondEntity != Scene::kInvalidEntity &&
           constraint.firstEntity != constraint.secondEntity && Math::IsFinite(constraint.firstAnchor) &&
           Math::IsFinite(constraint.secondAnchor) && std::isfinite(constraint.breakImpulse) &&
           constraint.breakImpulse >= 0.0F;
}

bool PhysicsConstraintSystem::IsValidFixed(const FixedConstraint& constraint) noexcept {
    Math::Quaternion unusedNorm{};
    const bool validRelRot =
        !constraint.lockRotation || Math::TryNormalize(constraint.targetRelativeRotation, unusedNorm);
    return constraint.firstEntity != Scene::kInvalidEntity &&
           constraint.secondEntity != Scene::kInvalidEntity &&
           constraint.firstEntity != constraint.secondEntity && Math::IsFinite(constraint.firstAnchor) &&
           Math::IsFinite(constraint.secondAnchor) && validRelRot &&
           std::isfinite(constraint.breakImpulse) && constraint.breakImpulse >= 0.0F;
}

PhysicsConstraintSolveResult PhysicsConstraintSystem::Solve(
    Scene::IEntityManager& entityManager, Scene::ISceneGraph& sceneGraph,
    std::size_t maximumIterations, float fixedDeltaTimeSeconds) const {
    PhysicsConstraintSolveResult result;
    const std::size_t constraintCount = GetConstraintCount();
    if (constraintCount == 0U) {
        result.islandPlanValid = true;
        return result;
    }

    const float effectiveDt =
        (std::isfinite(fixedDeltaTimeSeconds) && fixedDeltaTimeSeconds > 0.0F)
            ? fixedDeltaTimeSeconds
            : (1.0F / 60.0F);

    std::array<ConstraintIslandEdge, kMaximumConstraints> edges{};
    std::size_t edgeCount = 0U;
    const auto getEntities = [](const Slot& slot) noexcept {
        switch (slot.kind) {
            case Kind::Distance:
                return std::pair<Scene::Entity, Scene::Entity>{slot.distance.firstEntity, slot.distance.secondEntity};
            case Kind::Hinge:
                return std::pair<Scene::Entity, Scene::Entity>{slot.hinge.firstEntity, slot.hinge.secondEntity};
            case Kind::BallSocket:
                return std::pair<Scene::Entity, Scene::Entity>{slot.ballSocket.firstEntity, slot.ballSocket.secondEntity};
            case Kind::Fixed:
                return std::pair<Scene::Entity, Scene::Entity>{slot.fixed.firstEntity, slot.fixed.secondEntity};
        }
        return std::pair<Scene::Entity, Scene::Entity>{Scene::kInvalidEntity, Scene::kInvalidEntity};
    };
    for (const Slot& slot : slots_) {
        if (!slot.occupied || slot.broken) {
            continue;
        }
        const auto [firstEntity, secondEntity] = getEntities(slot);
        edges[edgeCount++] = ConstraintIslandEdge{firstEntity, secondEntity};
    }

    ConstraintIslandPlan islandPlan;
    if (!BuildConstraintIslandPlan(std::span<const ConstraintIslandEdge>{edges.data(), edgeCount}, islandPlan)) {
        return result;
    }
    result.islandPlanValid = true;
    result.islandCount = islandPlan.islandCount;
    if (edgeCount == 0U) {
        return result;
    }

    const std::size_t iterationLimit = std::min(maximumIterations, kMaximumSolverIterations);
    if (iterationLimit == 0U) {
        return result;
    }

    std::array<std::size_t, kMaximumConstraints> orderedIndices{};
    std::size_t orderedCount = 0U;
    for (std::size_t island = 0U; island < islandPlan.islandCount; ++island) {
        for (std::size_t slotIndex = 0U; slotIndex < slots_.size(); ++slotIndex) {
            const Slot& slot = slots_[slotIndex];
            if (!slot.occupied || slot.broken) {
                continue;
            }
            const auto [firstEntity, secondEntity] = getEntities(slot);
            std::size_t firstEntityIndex = ConstraintIslandPlan::kMaximumEntities;
            for (std::size_t entityIndex = 0U; entityIndex < islandPlan.entityCount; ++entityIndex) {
                if (islandPlan.entities[entityIndex] == firstEntity) {
                    firstEntityIndex = entityIndex;
                    break;
                }
            }
            if (firstEntityIndex != ConstraintIslandPlan::kMaximumEntities &&
                islandPlan.islandIndices[firstEntityIndex] == island) {
                orderedIndices[orderedCount++] = slotIndex;
            }
        }
    }

    std::array<bool, kMaximumConstraints> reportedSkipped{};
    std::array<float, kMaximumConstraints> accumulatedImpulse{};
    bool hasParentedConstraintEntity = false;
    for (std::size_t orderIndex = 0U; orderIndex < orderedCount; ++orderIndex) {
        const auto [firstEntity, secondEntity] = getEntities(slots_[orderedIndices[orderIndex]]);
        const auto isParented = [&entityManager](const Scene::Entity entity) noexcept {
            return entityManager.IsAlive(entity) &&
                   entityManager.HasComponent<Scene::HierarchyComponent>(entity) &&
                   entityManager.GetComponent<Scene::HierarchyComponent>(entity).parent !=
                       Scene::kInvalidEntity;
        };
        if (isParented(firstEntity) || isParented(secondEntity)) {
            hasParentedConstraintEntity = true;
            break;
        }
    }
    sceneGraph.Update(entityManager);
    bool anyConstraintChanged = false;
    for (std::size_t iteration = 0U; iteration < iterationLimit; ++iteration) {
        bool changed = false;
        for (std::size_t orderIndex = 0U; orderIndex < orderedCount; ++orderIndex) {
            const std::size_t index = orderedIndices[orderIndex];
            const Slot& slot = slots_[index];
            if (!slot.occupied || slot.broken) {
                continue;
            }
            const auto [firstEntity, secondEntity] = getEntities(slot);
            if (!entityManager.IsAlive(firstEntity) || !entityManager.IsAlive(secondEntity) ||
                !entityManager.HasComponent<Scene::TransformComponent>(firstEntity) ||
                !entityManager.HasComponent<Scene::TransformComponent>(secondEntity) ||
                !entityManager.HasComponent<Scene::WorldTransformComponent>(firstEntity) ||
                !entityManager.HasComponent<Scene::WorldTransformComponent>(secondEntity)) {
                if (!reportedSkipped[index]) {
                    ++result.skippedConstraintCount;
                    reportedSkipped[index] = true;
                }
                continue;
            }

            const Math::Vector3 firstWorldPos = hasParentedConstraintEntity
                ? entityManager.GetComponent<Scene::WorldTransformComponent>(firstEntity).worldPosition
                : entityManager.GetComponent<Scene::TransformComponent>(firstEntity).localPosition;
            const Math::Vector3 secondWorldPos = hasParentedConstraintEntity
                ? entityManager.GetComponent<Scene::WorldTransformComponent>(secondEntity).worldPosition
                : entityManager.GetComponent<Scene::TransformComponent>(secondEntity).localPosition;
            const Math::Quaternion firstWorldRot = NormalizeRotationOrIdentity(
                hasParentedConstraintEntity
                    ? entityManager.GetComponent<Scene::WorldTransformComponent>(firstEntity).worldRotation
                    : entityManager.GetComponent<Scene::TransformComponent>(firstEntity).localRotation);
            const Math::Quaternion secondWorldRot = NormalizeRotationOrIdentity(
                hasParentedConstraintEntity
                    ? entityManager.GetComponent<Scene::WorldTransformComponent>(secondEntity).worldRotation
                    : entityManager.GetComponent<Scene::TransformComponent>(secondEntity).localRotation);

            const auto getAnchorOffsets = [](const Slot& s) noexcept {
                switch (s.kind) {
                    case Kind::Distance:
                        return std::pair<Math::Vector3, Math::Vector3>{s.distance.firstAnchor, s.distance.secondAnchor};
                    case Kind::Hinge:
                        return std::pair<Math::Vector3, Math::Vector3>{s.hinge.firstAnchor, s.hinge.secondAnchor};
                    case Kind::BallSocket:
                        return std::pair<Math::Vector3, Math::Vector3>{s.ballSocket.firstAnchor, s.ballSocket.secondAnchor};
                    case Kind::Fixed:
                        return std::pair<Math::Vector3, Math::Vector3>{s.fixed.firstAnchor, s.fixed.secondAnchor};
                }
                return std::pair<Math::Vector3, Math::Vector3>{Math::Vector3{}, Math::Vector3{}};
            };
            const auto [firstAnchorOffset, secondAnchorOffset] = getAnchorOffsets(slot);
            const Math::Vector3 firstAnchor =
                firstWorldPos + Math::RotateVector(firstWorldRot, firstAnchorOffset);
            const Math::Vector3 secondAnchor =
                secondWorldPos + Math::RotateVector(secondWorldRot, secondAnchorOffset);
            const Math::Vector3 delta = secondAnchor - firstAnchor;
            if (!Math::IsFinite(delta)) {
                if (!reportedSkipped[index]) {
                    ++result.skippedConstraintCount;
                    reportedSkipped[index] = true;
                }
                continue;
            }

            const float firstInverseMass = InverseMass(entityManager, firstEntity);
            const float secondInverseMass = InverseMass(entityManager, secondEntity);
            const float totalInverseMass = firstInverseMass + secondInverseMass;
            if (!std::isfinite(firstInverseMass) || !std::isfinite(secondInverseMass) ||
                !std::isfinite(totalInverseMass)) {
                if (!reportedSkipped[index]) {
                    ++result.skippedConstraintCount;
                    reportedSkipped[index] = true;
                }
                continue;
            }
            if (totalInverseMass <= 0.0F) {
                continue;
            }

            const float breakThreshold = [&slot]() noexcept {
                switch (slot.kind) {
                case Kind::Distance:
                    return slot.distance.breakImpulse;
                case Kind::Hinge:
                    return slot.hinge.breakImpulse;
                case Kind::BallSocket:
                    return slot.ballSocket.breakImpulse;
                case Kind::Fixed:
                    return slot.fixed.breakImpulse;
                }
                return 0.0F;
            }();

            Math::Vector3 correction{};
            bool applyPositionCorrection = false;
            if (slot.kind == Kind::Distance) {
                const float distance = ConstraintLength(delta);
                const float error = distance - slot.distance.restLength;
                if (!std::isfinite(error)) {
                    if (!reportedSkipped[index]) {
                        ++result.skippedConstraintCount;
                        reportedSkipped[index] = true;
                    }
                    continue;
                }
                if (std::fabs(error) > kConstraintEpsilon) {
                    const Math::Vector3 direction =
                        NormalizeOrDefault(delta, Math::Vector3{1.0F, 0.0F, 0.0F});
                    float scaleFactor = 1.0F;
                    if (slot.distance.compliance > 0.0F) {
                        const float alpha = slot.distance.compliance / (effectiveDt * effectiveDt);
                        scaleFactor = totalInverseMass / (totalInverseMass + alpha);
                    }
                    correction = direction * (error * scaleFactor);
                    applyPositionCorrection = true;
                }
            } else {
                if (ConstraintLength(delta) > kConstraintEpsilon) {
                    correction = delta;
                    applyPositionCorrection = true;
                }
            }

            if (applyPositionCorrection) {
                const float correctionLen = ConstraintLength(correction);
                const float impulseMag = (correctionLen / totalInverseMass) / effectiveDt;
                accumulatedImpulse[index] += impulseMag;
                if (breakThreshold > 0.0F && accumulatedImpulse[index] > breakThreshold) {
                    slot.broken = true;
                    continue;
                }

                const Math::Vector3 firstDelta = correction * (firstInverseMass / totalInverseMass);
                const Math::Vector3 secondDelta = correction * (-secondInverseMass / totalInverseMass);
                if (!IsLocalDeltaValid(entityManager, firstEntity, firstDelta) ||
                    !IsLocalDeltaValid(entityManager, secondEntity, secondDelta)) {
                    if (!reportedSkipped[index]) {
                        ++result.skippedConstraintCount;
                        reportedSkipped[index] = true;
                    }
                    continue;
                }
                ApplyLocalDelta(entityManager, sceneGraph, firstEntity, firstDelta);
                ApplyLocalDelta(entityManager, sceneGraph, secondEntity, secondDelta);
                ++result.solvedConstraintCount;
                changed = true;
                anyConstraintChanged = true;
            }

            // Angular degrees of freedom (Hinge axis alignment / motor / limits, Fixed relative rotation).
            if (slot.kind == Kind::Hinge) {
                const Math::Vector3 axisLocal1 =
                    NormalizeOrDefault(slot.hinge.worldAxis, Math::Vector3{0.0F, 1.0F, 0.0F});
                const Math::Vector3 axisWorld1 =
                    NormalizeOrDefault(Math::RotateVector(firstWorldRot, axisLocal1), axisLocal1);

                // 1) Align secondAxis with axisWorld1 when secondAxis is configured.
                if (ConstraintLength(slot.hinge.secondAxis) > kConstraintEpsilon) {
                    const Math::Vector3 axisLocal2 = NormalizeOrDefault(slot.hinge.secondAxis, axisLocal1);
                    const Math::Vector3 axisWorld2 =
                        NormalizeOrDefault(Math::RotateVector(secondWorldRot, axisLocal2), axisWorld1);
                    const Math::Vector3 swingAxis = Math::Cross(axisWorld2, axisWorld1);
                    const float swingSin = ConstraintLength(swingAxis);
                    const float swingCos = Math::Dot(axisWorld2, axisWorld1);
                    const float swingAngle = std::atan2(swingSin, std::clamp(swingCos, -1.0F, 1.0F));
                    if (std::fabs(swingAngle) > kConstraintEpsilon) {
                        const Math::Vector3 swingUnit =
                            swingSin > 1.0e-6F ? (swingAxis * (1.0F / swingSin))
                                               : BuildPerpendicularVector(axisWorld1);
                        const float w1 = AngularWeightAlongAxis(entityManager, firstEntity,
                                                                firstWorldRot, swingUnit);
                        const float w2 = AngularWeightAlongAxis(entityManager, secondEntity,
                                                                secondWorldRot, swingUnit);
                        const float wTotal = w1 + w2;
                        if (wTotal > 0.0F) {
                            const float angImpulse =
                                (std::fabs(swingAngle) / wTotal) / effectiveDt;
                            accumulatedImpulse[index] += angImpulse;
                            if (breakThreshold > 0.0F && accumulatedImpulse[index] > breakThreshold) {
                                slot.broken = true;
                                continue;
                            }
                            ApplyLocalRotationDelta(entityManager, sceneGraph, firstEntity,
                                                    swingUnit, -swingAngle * (w1 / wTotal));
                            ApplyLocalRotationDelta(entityManager, sceneGraph, secondEntity,
                                                    swingUnit, swingAngle * (w2 / wTotal));
                            ++result.solvedConstraintCount;
                            changed = true;
                            anyConstraintChanged = true;
                        }
                    }
                }

                // 2) Hinge angular motor & angle limits around hinge axis (velocity once, angle iteratively).
                if (slot.hinge.enableMotor || slot.hinge.enableLimits) {
                    const Math::Vector3 refLocal = BuildPerpendicularVector(axisLocal1);
                    const Math::Vector3 u1 =
                        NormalizeOrDefault(Math::RotateVector(firstWorldRot, refLocal), refLocal);
                    const Math::Vector3 u2Raw = Math::RotateVector(secondWorldRot, refLocal);
                    const Math::Vector3 u2Proj = NormalizeOrDefault(
                        u2Raw - axisWorld1 * Math::Dot(u2Raw, axisWorld1), u1);
                    const float sinTheta = Math::Dot(axisWorld1, Math::Cross(u1, u2Proj));
                    const float cosTheta = std::clamp(Math::Dot(u1, u2Proj), -1.0F, 1.0F);
                    const float currentAngle = std::atan2(sinTheta, cosTheta);

                    const float w1 = AngularWeightAlongAxis(entityManager, firstEntity,
                                                            firstWorldRot, axisWorld1);
                    const float w2 = AngularWeightAlongAxis(entityManager, secondEntity,
                                                            secondWorldRot, axisWorld1);
                    const float wTotal = w1 + w2;
                    if (wTotal > 0.0F) {
                        Math::Vector3 worldW1{};
                        Math::Vector3 worldW2{};
                        if (entityManager.HasComponent<Scene::Rigid3DComponent>(firstEntity)) {
                            worldW1 = Math::RotateVector(
                                firstWorldRot,
                                entityManager.GetComponent<Scene::Rigid3DComponent>(firstEntity)
                                    .angularVelocity);
                        }
                        if (entityManager.HasComponent<Scene::Rigid3DComponent>(secondEntity)) {
                            worldW2 = Math::RotateVector(
                                secondWorldRot,
                                entityManager.GetComponent<Scene::Rigid3DComponent>(secondEntity)
                                    .angularVelocity);
                        }
                        const float relSpeed = Math::Dot(worldW2 - worldW1, axisWorld1);

                        HingeMotorLimitInput mInput{};
                        mInput.currentAngleRadians = currentAngle;
                        mInput.currentRelativeSpeedRadians = relSpeed;
                        mInput.deltaTimeSeconds = effectiveDt;
                        mInput.effectiveInverseInertia = wTotal;
                        mInput.motorEnabled = slot.hinge.enableMotor && iteration == 0U;
                        mInput.targetSpeedRadians = slot.hinge.motorTargetVelocity;
                        mInput.maximumMotorTorque = slot.hinge.maxMotorTorque;
                        mInput.limitsEnabled = slot.hinge.enableLimits;
                        mInput.minimumAngleRadians = slot.hinge.lowerLimitRadians;
                        mInput.maximumAngleRadians = slot.hinge.upperLimitRadians;
                        HingeMotorLimitResult mOutput{};
                        if (EvaluateHingeMotorLimit(mInput, mOutput)) {
                            if (mOutput.motorApplied &&
                                std::fabs(mOutput.angularSpeedDeltaRadians) > 1.0e-6F) {
                                if (firstInverseMass > 0.0F &&
                                    entityManager.HasComponent<Scene::Rigid3DComponent>(firstEntity)) {
                                    auto& rb1 = entityManager.GetComponent<Scene::Rigid3DComponent>(
                                        firstEntity);
                                    const Math::Vector3 deltaW =
                                        axisWorld1 * (-mOutput.angularSpeedDeltaRadians * (w1 / wTotal));
                                    Math::Quaternion invQ1{};
                                    if (!Math::TryInverse(firstWorldRot, invQ1)) invQ1 = {};
                                    rb1.angularVelocity += Math::RotateVector(invQ1, deltaW);
                                }
                                if (secondInverseMass > 0.0F &&
                                    entityManager.HasComponent<Scene::Rigid3DComponent>(secondEntity)) {
                                    auto& rb2 = entityManager.GetComponent<Scene::Rigid3DComponent>(
                                        secondEntity);
                                    const Math::Vector3 deltaW =
                                        axisWorld1 * (mOutput.angularSpeedDeltaRadians * (w2 / wTotal));
                                    Math::Quaternion invQ2{};
                                    if (!Math::TryInverse(secondWorldRot, invQ2)) invQ2 = {};
                                    rb2.angularVelocity += Math::RotateVector(invQ2, deltaW);
                                }
                                ++result.solvedConstraintCount;
                                changed = true;
                                anyConstraintChanged = true;
                            }
                            if (mOutput.limitApplied &&
                                std::fabs(mOutput.angleCorrectionRadians) > kConstraintEpsilon) {
                                ApplyLocalRotationDelta(
                                    entityManager, sceneGraph, firstEntity, axisWorld1,
                                    -mOutput.angleCorrectionRadians * (w1 / wTotal));
                                ApplyLocalRotationDelta(
                                    entityManager, sceneGraph, secondEntity, axisWorld1,
                                    mOutput.angleCorrectionRadians * (w2 / wTotal));
                                ++result.solvedConstraintCount;
                                changed = true;
                                anyConstraintChanged = true;
                            }
                        }
                    }
                }
            } else if (slot.kind == Kind::Fixed && slot.fixed.lockRotation) {
                const Math::Quaternion targetRel =
                    NormalizeRotationOrIdentity(slot.fixed.targetRelativeRotation);
                const Math::Quaternion desiredSecond =
                    NormalizeRotationOrIdentity(Math::Multiply(firstWorldRot, targetRel));
                Math::Quaternion invSecond{};
                if (!Math::TryInverse(secondWorldRot, invSecond)) {
                    invSecond = {};
                }
                Math::Quaternion err =
                    NormalizeRotationOrIdentity(Math::Multiply(desiredSecond, invSecond));
                if (err.w < 0.0F) {
                    err = Math::Quaternion{-err.x, -err.y, -err.z, -err.w};
                }
                const float vecLenSq = err.x * err.x + err.y * err.y + err.z * err.z;
                if (vecLenSq > 1.0e-10F) {
                    const float vecLen = std::sqrt(vecLenSq);
                    const float angle = 2.0F * std::atan2(vecLen, std::clamp(err.w, -1.0F, 1.0F));
                    if (std::fabs(angle) > kConstraintEpsilon) {
                        const Math::Vector3 errAxis{err.x / vecLen, err.y / vecLen, err.z / vecLen};
                        const float w1 = AngularWeightAlongAxis(entityManager, firstEntity,
                                                                firstWorldRot, errAxis);
                        const float w2 = AngularWeightAlongAxis(entityManager, secondEntity,
                                                                secondWorldRot, errAxis);
                        const float wTotal = w1 + w2;
                        if (wTotal > 0.0F) {
                            const float angImpulse = (std::fabs(angle) / wTotal) / effectiveDt;
                            accumulatedImpulse[index] += angImpulse;
                            if (breakThreshold > 0.0F && accumulatedImpulse[index] > breakThreshold) {
                                slot.broken = true;
                                continue;
                            }
                            ApplyLocalRotationDelta(entityManager, sceneGraph, firstEntity, errAxis,
                                                    -angle * (w1 / wTotal));
                            ApplyLocalRotationDelta(entityManager, sceneGraph, secondEntity, errAxis,
                                                    angle * (w2 / wTotal));
                            ++result.solvedConstraintCount;
                            changed = true;
                            anyConstraintChanged = true;
                        }
                    }
                }
            }

            if (hasParentedConstraintEntity) {
                sceneGraph.Update(entityManager);
            }
        }
        result.iterations = iteration + 1U;
        if (!changed) {
            if (anyConstraintChanged && !hasParentedConstraintEntity) {
                sceneGraph.Update(entityManager);
            }
            return result;
        }
    }
    if (anyConstraintChanged && !hasParentedConstraintEntity) {
        sceneGraph.Update(entityManager);
    }
    result.iterationCapReached = true;
    return result;
}

} // namespace AE::Physics
