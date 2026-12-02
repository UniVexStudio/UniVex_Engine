// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aabb.h"
#include "quaternion.h"
#include "collider_component.h"
#include "i_entity_manager.h"
#include "physics_material.h"

namespace AE::Physics::Detail {

/// One entity's world-space AABB and collision layer/mask, computed once and reused across every
/// query against it. NOT a stable public contract — this is an internal implementation detail
/// shared by CollisionSystem, its transient BVH builder, and RaycastSystem (Increment 16)
/// so their shape extraction and iteration inputs cannot independently drift; nothing outside
/// engine/physics should depend on this type or function.
struct ColliderWorldAabb {
    Scene::Entity entity;
    Math::Aabb worldAabb;
    std::uint32_t collisionLayer;
    std::uint32_t collisionMask;
    Scene::ColliderShapeType shapeType = Scene::ColliderShapeType::Box;
    float shapeRadius = 0.0F;
    Math::Vector3 shapeHalfExtents{};
    Math::Quaternion shapeRotation{};
    Math::Vector3 shapeSegmentStart{};
    Math::Vector3 shapeSegmentEnd{};
    /// The collider's own surface properties, carried alongside the shape so a consumer that resolves
    /// a contact (ragdoll bodies today) does not have to re-fetch the component it was built from.
    /// Defaults are the zero the collision pair resolver already treats as "unset".
    PhysicsMaterial material{};
    std::optional<Math::Vector3> shapeOrigin = std::nullopt;
    float shapeHeight = 1.0F;
    std::vector<Math::Vector3> shapeConvexPoints{};
    std::vector<Scene::CompoundChildCollider> shapeCompoundChildren{};
    Scene::HeightfieldColliderData shapeHeightfield{};

    [[nodiscard]] Math::Vector3 GetShapeOrigin() const noexcept {
        return shapeOrigin.value_or(worldAabb.GetCenter());
    }
};

enum class DynamicColliderWorldAabbUpdateCode : std::uint8_t {
    Applied = 0,
    InvalidEntity,
    UnknownProxy,
    StaleGeneration,
    InvalidAabb,
};

struct DynamicColliderWorldAabbUpdateResult final {
    DynamicColliderWorldAabbUpdateCode code = DynamicColliderWorldAabbUpdateCode::UnknownProxy;
    std::string message;

    [[nodiscard]] bool IsApplied() const noexcept {
        return code == DynamicColliderWorldAabbUpdateCode::Applied;
    }
};

/// Owns a copied static median-split topology and supports deterministic refit-only updates of
/// individual collider AABBs. Cache indices and leaf membership never change during updates, so
/// callers retain the original encounter ordering while moved bounds update broad-phase pruning.
class DynamicAabbBvh final {
public:
    static constexpr std::size_t kMaximumProxies = 16384U;

    explicit DynamicAabbBvh(std::vector<ColliderWorldAabb> colliders);

    [[nodiscard]] bool IsValid() const noexcept {
        return m_isValid;
    }

    [[nodiscard]] const std::vector<ColliderWorldAabb>& GetColliders() const noexcept {
        return m_colliders;
    }

    [[nodiscard]] std::optional<std::size_t> FindCacheIndex(
        Scene::Entity entity) const noexcept;

    [[nodiscard]] DynamicColliderWorldAabbUpdateResult UpdateAabb(
        Scene::Entity entity, const Math::Aabb& worldAabb) noexcept;

    [[nodiscard]] bool Query(const Math::Aabb& bounds, std::vector<std::size_t>& candidates) const;

    [[nodiscard]] bool QueryRay(const Math::Ray& ray, float maxDistance,
                                std::vector<std::size_t>& candidates) const;

    /// Front-to-back ordered ray traversal with live distance shrinking via `effectiveMaxDistance`.
    /// Strict `>` entry culling guarantees exact-distance ties still visit all candidate leaves.
    template <typename TVisitLeaf>
    [[nodiscard]] bool QueryRayClosest(const Math::Ray& ray, const float maxDistance,
                                       TVisitLeaf&& visitLeaf) const {
        if (!m_isValid || !Math::IsFinite(ray.origin) || !Math::IsFinite(ray.direction) ||
            !std::isfinite(maxDistance) || maxDistance < 0.0F) {
            return false;
        }
        if (m_indices.empty()) {
            return true;
        }
        float effectiveMaxDistance = maxDistance;
        const std::optional<Math::RayHit> rootHit =
            Math::IntersectRay(ray, m_objects[m_root].bounds, effectiveMaxDistance);
        if (!rootHit.has_value()) {
            return true;
        }

        struct TraversalNode final {
            std::size_t objectIndex = 0U;
            float entryDistance = 0.0F;
        };
        std::array<TraversalNode, kMaximumTraversalStack> stack{};
        std::size_t stackSize = 0U;
        stack[stackSize++] = TraversalNode{m_root, rootHit->distance};

        while (stackSize > 0U) {
            const TraversalNode node = stack[--stackSize];
            if (node.entryDistance > effectiveMaxDistance) {
                continue;
            }
            const Object& object = m_objects[node.objectIndex];
            if (object.isLeaf) {
                for (std::size_t index = object.begin; index < object.end; ++index) {
                    visitLeaf(m_indices[index], effectiveMaxDistance);
                }
                continue;
            }

            const std::optional<Math::RayHit> leftHit =
                Math::IntersectRay(ray, m_objects[object.left].bounds, effectiveMaxDistance);
            const std::optional<Math::RayHit> rightHit =
                Math::IntersectRay(ray, m_objects[object.right].bounds, effectiveMaxDistance);
            if (leftHit.has_value() && rightHit.has_value()) {
                if (stackSize + 2U > stack.size()) {
                    return false;
                }
                if (leftHit->distance <= rightHit->distance) {
                    stack[stackSize++] = TraversalNode{object.right, rightHit->distance};
                    stack[stackSize++] = TraversalNode{object.left, leftHit->distance};
                } else {
                    stack[stackSize++] = TraversalNode{object.left, leftHit->distance};
                    stack[stackSize++] = TraversalNode{object.right, rightHit->distance};
                }
            } else if (leftHit.has_value()) {
                if (stackSize + 1U > stack.size()) {
                    return false;
                }
                stack[stackSize++] = TraversalNode{object.left, leftHit->distance};
            } else if (rightHit.has_value()) {
                if (stackSize + 1U > stack.size()) {
                    return false;
                }
                stack[stackSize++] = TraversalNode{object.right, rightHit->distance};
            }
        }
        return true;
    }

private:
    static constexpr std::size_t kInvalidObjectIndex = static_cast<std::size_t>(-1);
    static constexpr std::size_t kMaximumTraversalStack = 128U;

    struct Object final {
        Math::Aabb bounds;
        std::size_t begin = 0U;
        std::size_t end = 0U;
        std::size_t left = kInvalidObjectIndex;
        std::size_t right = kInvalidObjectIndex;
        std::size_t parent = kInvalidObjectIndex;
        bool isLeaf = false;
    };

    [[nodiscard]] std::size_t BuildObject(std::size_t begin, std::size_t end,
                                            std::size_t parent);
    void RefitFromLeaf(std::size_t leafObjectIndex) noexcept;

    std::vector<ColliderWorldAabb> m_colliders;
    std::vector<std::size_t> m_indices;
    std::vector<std::size_t> m_leafObjectByCacheIndex;
    std::unordered_map<std::uint64_t, std::size_t> m_cacheIndexByEntity;
    std::unordered_set<std::uint32_t> m_entityIndices;
    std::vector<Object> m_objects;
    std::size_t m_root = kInvalidObjectIndex;
    bool m_isValid = true;
};

/// Builds a flat cache of every entity with both WorldTransformComponent and
/// ColliderComponent via one ForEach pass. CollisionSystem builds its transient static
/// BVH from this snapshot, while RaycastSystem retains its deterministic linear query path.
[[nodiscard]] std::vector<ColliderWorldAabb> BuildColliderWorldAabbCache(
    Scene::IEntityManager& entityManager);

} // namespace AE::Physics::Detail
