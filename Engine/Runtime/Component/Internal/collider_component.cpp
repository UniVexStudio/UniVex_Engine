// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "collider_component.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace AE::Scene {

namespace {

[[nodiscard]] bool IsFiniteVec3(const Math::Vector3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] Math::Vector3 ChildLocalExtents(const CompoundChildCollider& child) noexcept {
    Math::Vector3 raw{};
    switch (child.shapeType) {
    case ColliderShapeType::Sphere:
        raw = {child.radius, child.radius, child.radius};
        break;
    case ColliderShapeType::Capsule:
    case ColliderShapeType::Cylinder:
        raw = {child.radius, child.height * 0.5F, child.radius};
        break;
    case ColliderShapeType::Box:
    default:
        raw = child.halfExtents;
        break;
    }
    Math::Quaternion rot{};
    if (!Math::TryNormalize(child.localRotation, rot)) {
        return raw;
    }
    const Math::Vector3 rx = Math::RotateVector(rot, {raw.x, 0.0F, 0.0F});
    const Math::Vector3 ry = Math::RotateVector(rot, {0.0F, raw.y, 0.0F});
    const Math::Vector3 rz = Math::RotateVector(rot, {0.0F, 0.0F, raw.z});
    return {std::fabs(rx.x) + std::fabs(ry.x) + std::fabs(rz.x),
            std::fabs(rx.y) + std::fabs(ry.y) + std::fabs(rz.y),
            std::fabs(rx.z) + std::fabs(ry.z) + std::fabs(rz.z)};
}

} // namespace

[[nodiscard]] Math::Vector3 GetColliderLocalHalfExtents(
    const ColliderComponent& collider) noexcept {
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere:
        return {collider.radius, collider.radius, collider.radius};
    case ColliderShapeType::Capsule:
    case ColliderShapeType::Cylinder:
        return {collider.radius, collider.height * 0.5F, collider.radius};
    case ColliderShapeType::ConvexHull: {
        if (collider.convexPoints.empty()) {
            return collider.halfExtents;
        }
        Math::Vector3 ext{1.0e-4F, 1.0e-4F, 1.0e-4F};
        for (const Math::Vector3& pt : collider.convexPoints) {
            if (!IsFiniteVec3(pt)) continue;
            ext.x = std::max(ext.x, std::fabs(pt.x));
            ext.y = std::max(ext.y, std::fabs(pt.y));
            ext.z = std::max(ext.z, std::fabs(pt.z));
        }
        return ext;
    }
    case ColliderShapeType::Compound: {
        if (collider.compoundChildren.empty()) {
            return collider.halfExtents;
        }
        Math::Vector3 ext{1.0e-4F, 1.0e-4F, 1.0e-4F};
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            const Math::Vector3 ce = ChildLocalExtents(child);
            ext.x = std::max(ext.x, std::fabs(child.localPosition.x) + ce.x);
            ext.y = std::max(ext.y, std::fabs(child.localPosition.y) + ce.y);
            ext.z = std::max(ext.z, std::fabs(child.localPosition.z) + ce.z);
        }
        return ext;
    }
    case ColliderShapeType::Heightfield: {
        const auto& hf = collider.heightfield;
        if (hf.columns < 2U || hf.rows < 2U ||
            hf.heights.size() != static_cast<std::size_t>(hf.columns) * static_cast<std::size_t>(hf.rows)) {
            return collider.halfExtents;
        }
        const float hx = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
        const float hz = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
        float maxAbsH = 0.05F;
        for (const float h : hf.heights) {
            if (std::isfinite(h)) {
                maxAbsH = std::max(maxAbsH, std::fabs(h));
            }
        }
        return {std::max(hx, 1.0e-4F), std::max(maxAbsH, 1.0e-4F), std::max(hz, 1.0e-4F)};
    }
    case ColliderShapeType::Box:
    default:
        return collider.halfExtents;
    }
}

namespace {

/// One axis of a world scale, made usable: absolute, finite, and never so small the shape stops
/// existing. A mirror (negative) scale still occupies the same space, so only the magnitude is
/// read - a shape is not inside-out.
[[nodiscard]] float UsableAxisScale(const float scale) noexcept {
    const float magnitude = std::isfinite(scale) ? std::fabs(scale) : 1.0F;
    return std::max(magnitude, kMinimumColliderWorldScale);
}

} // namespace

ColliderComponent ScaleCollider(const ColliderComponent& collider,
                                      const Math::Vector3& worldScale) noexcept {
    const float sx = UsableAxisScale(worldScale.x);
    const float sy = UsableAxisScale(worldScale.y);
    const float sz = UsableAxisScale(worldScale.z);
    if (sx == 1.0F && sy == 1.0F && sz == 1.0F) {
        // The overwhelmingly common case: an unscaled body must be bit-identical to what it
        // always was, so nothing that never touched scale can regress here.
        return collider;
    }
    ColliderComponent scaled = collider;
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere: {
        const float radius = collider.radius * std::max({sx, sy, sz});
        scaled.radius = radius;
        scaled.halfExtents = Math::Vector3{radius, radius, radius};
        break;
    }
    case ColliderShapeType::Capsule:
    case ColliderShapeType::Cylinder: {
        const float radius = collider.radius * std::max(sx, sz);
        scaled.radius = radius;
        scaled.height = collider.shapeType == ColliderShapeType::Capsule
                            ? std::max(collider.height * sy, 2.0F * radius)
                            : collider.height * sy;
        scaled.halfExtents = Math::Vector3{radius, scaled.height * 0.5F, radius};
        break;
    }
    case ColliderShapeType::ConvexHull: {
        for (Math::Vector3& pt : scaled.convexPoints) {
            pt.x *= sx;
            pt.y *= sy;
            pt.z *= sz;
        }
        scaled.halfExtents = GetColliderLocalHalfExtents(scaled);
        break;
    }
    case ColliderShapeType::Compound: {
        for (CompoundChildCollider& child : scaled.compoundChildren) {
            child.localPosition.x *= sx;
            child.localPosition.y *= sy;
            child.localPosition.z *= sz;
            if (child.shapeType == ColliderShapeType::Sphere) {
                child.radius *= std::max({sx, sy, sz});
                child.halfExtents = {child.radius, child.radius, child.radius};
            } else if (child.shapeType == ColliderShapeType::Capsule ||
                       child.shapeType == ColliderShapeType::Cylinder) {
                child.radius *= std::max(sx, sz);
                child.height = child.shapeType == ColliderShapeType::Capsule
                                   ? std::max(child.height * sy, 2.0F * child.radius)
                                   : child.height * sy;
                child.halfExtents = {child.radius, child.height * 0.5F, child.radius};
            } else {
                child.halfExtents.x *= sx;
                child.halfExtents.y *= sy;
                child.halfExtents.z *= sz;
            }
        }
        scaled.halfExtents = GetColliderLocalHalfExtents(scaled);
        break;
    }
    case ColliderShapeType::Heightfield: {
        scaled.heightfield.cellSizeX *= sx;
        scaled.heightfield.cellSizeZ *= sz;
        for (float& h : scaled.heightfield.heights) {
            h *= sy;
        }
        scaled.halfExtents = GetColliderLocalHalfExtents(scaled);
        break;
    }
    case ColliderShapeType::Box:
    default:
        scaled.halfExtents = Math::Vector3{collider.halfExtents.x * sx,
                                              collider.halfExtents.y * sy,
                                              collider.halfExtents.z * sz};
        break;
    }
    return scaled;
}

[[nodiscard]] bool IsColliderComponentValid(const ColliderComponent& collider) noexcept {
    const bool validCommon = std::isfinite(collider.halfExtents.x) && std::isfinite(collider.halfExtents.y) &&
                              std::isfinite(collider.halfExtents.z) && collider.halfExtents.x > 0.0F &&
                              collider.halfExtents.y > 0.0F && collider.halfExtents.z > 0.0F &&
                              collider.collisionLayer != 0U && std::isfinite(collider.friction) &&
                              collider.friction >= 0.0F && collider.friction <= 1.0F &&
                              std::isfinite(collider.restitution) && collider.restitution >= 0.0F &&
                              collider.restitution <= 1.0F && std::isfinite(collider.density) &&
                              collider.density > 0.0F;
    if (!validCommon) {
        return false;
    }
    switch (collider.shapeType) {
    case ColliderShapeType::Box:
        return true;
    case ColliderShapeType::Sphere:
        return std::isfinite(collider.radius) && collider.radius > 0.0F;
    case ColliderShapeType::Capsule:
        return std::isfinite(collider.radius) && collider.radius > 0.0F &&
               std::isfinite(collider.height) && collider.height >= 2.0F * collider.radius;
    case ColliderShapeType::Cylinder:
        return std::isfinite(collider.radius) && collider.radius > 0.0F &&
               std::isfinite(collider.height) && collider.height > 0.0F;
    case ColliderShapeType::ConvexHull: {
        if (collider.convexPoints.size() < 4U ||
            collider.convexPoints.size() > kMaximumColliderConvexPoints) {
            return false;
        }
        Math::Vector3 minP = collider.convexPoints[0];
        Math::Vector3 maxP = collider.convexPoints[0];
        for (const Math::Vector3& pt : collider.convexPoints) {
            if (!IsFiniteVec3(pt)) {
                return false;
            }
            minP.x = std::min(minP.x, pt.x);
            minP.y = std::min(minP.y, pt.y);
            minP.z = std::min(minP.z, pt.z);
            maxP.x = std::max(maxP.x, pt.x);
            maxP.y = std::max(maxP.y, pt.y);
            maxP.z = std::max(maxP.z, pt.z);
        }
        return (maxP.x - minP.x) > 1.0e-5F && (maxP.y - minP.y) > 1.0e-5F &&
               (maxP.z - minP.z) > 1.0e-5F;
    }
    case ColliderShapeType::Compound: {
        if (collider.compoundChildren.empty() ||
            collider.compoundChildren.size() > kMaximumColliderCompoundChildren) {
            return false;
        }
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            Math::Quaternion normRot{};
            if (!IsFiniteVec3(child.localPosition) || !Math::TryNormalize(child.localRotation, normRot)) {
                return false;
            }
            switch (child.shapeType) {
            case ColliderShapeType::Box:
                if (!IsFiniteVec3(child.halfExtents) || child.halfExtents.x <= 0.0F ||
                    child.halfExtents.y <= 0.0F || child.halfExtents.z <= 0.0F) {
                    return false;
                }
                break;
            case ColliderShapeType::Sphere:
                if (!std::isfinite(child.radius) || child.radius <= 0.0F) {
                    return false;
                }
                break;
            case ColliderShapeType::Capsule:
                if (!std::isfinite(child.radius) || child.radius <= 0.0F ||
                    !std::isfinite(child.height) || child.height < 2.0F * child.radius) {
                    return false;
                }
                break;
            case ColliderShapeType::Cylinder:
                if (!std::isfinite(child.radius) || child.radius <= 0.0F ||
                    !std::isfinite(child.height) || child.height <= 0.0F) {
                    return false;
                }
                break;
            default:
                return false;
            }
        }
        return true;
    }
    case ColliderShapeType::Heightfield: {
        const auto& hf = collider.heightfield;
        if (hf.columns < 2U || hf.rows < 2U ||
            hf.columns > kMaximumColliderHeightfieldDimension ||
            hf.rows > kMaximumColliderHeightfieldDimension ||
            !std::isfinite(hf.cellSizeX) || hf.cellSizeX <= 0.0F ||
            !std::isfinite(hf.cellSizeZ) || hf.cellSizeZ <= 0.0F) {
            return false;
        }
        const std::size_t expected =
            static_cast<std::size_t>(hf.columns) * static_cast<std::size_t>(hf.rows);
        if (hf.heights.size() != expected) {
            return false;
        }
        for (const float h : hf.heights) {
            if (!std::isfinite(h)) {
                return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

float MinimumCapsuleHeight(const float radius) noexcept {
    return 2.0F * radius;
}

ColliderComponent FitColliderShape(const ColliderComponent& collider) noexcept {
    if (collider.shapeType != ColliderShapeType::Capsule) {
        return collider;
    }
    const float radius = collider.radius;
    if (!std::isfinite(radius) || radius <= 0.0F) {
        return collider;
    }
    // A barrel counts only if it is strictly positive. Equality is the degenerate case the fit
    // exists for: caps of one radius meeting at a point is a sphere, and a shape that renders as a
    // ball while the Inspector reads "Capsule" is the bug this repairs.
    const float halfHeight = collider.height * 0.5F;
    if (std::isfinite(collider.height) && halfHeight - radius > 0.0F) {
        return collider;
    }
    ColliderComponent fitted = collider;
    // Barrel as long as the capsule is wide: at the field default of radius 0.5 that is height 2,
    // the proportion a capsule is drawn with everywhere, so a fresh Capsule looks like one.
    fitted.height = 4.0F * radius;
    fitted.halfExtents = {radius, fitted.height * 0.5F, radius};
    return fitted;
}

} // namespace AE::Scene
