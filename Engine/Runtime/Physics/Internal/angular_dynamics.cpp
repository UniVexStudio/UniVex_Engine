// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "vector3.h"
#include "angular_dynamics.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "collider_3d.h"
#include "collider_component.h"

namespace AE::Physics {
namespace {

[[nodiscard]] Math::Vector3 MultiplyComponents(
    const Math::Vector3& lhs, const Math::Vector3& rhs) noexcept {
    return Math::Vector3{lhs.x * rhs.x, lhs.y * rhs.y, lhs.z * rhs.z};
}

[[nodiscard]] Math::Vector3 VecMin(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

[[nodiscard]] Math::Vector3 VecMax(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

[[nodiscard]] std::optional<Math::Vector3> InvertPositiveDiagonal(const double ix, const double iy,
                                                                  const double iz) noexcept {
    if (!std::isfinite(ix) || !std::isfinite(iy) || !std::isfinite(iz) ||
        !(ix > 0.0) || !(iy > 0.0) || !(iz > 0.0)) {
        return std::nullopt;
    }
    const Math::Vector3 result{
        static_cast<float>(1.0 / ix),
        static_cast<float>(1.0 / iy),
        static_cast<float>(1.0 / iz),
    };
    if (!Math::IsFinite(result) || !(result.x > 0.0F) || !(result.y > 0.0F) || !(result.z > 0.0F)) {
        return std::nullopt;
    }
    return result;
}

} // namespace

std::optional<Math::Vector3> ComputeBoxInverseInertia(
    const float mass, const Math::Vector3 halfExtents) noexcept {
    if (!std::isfinite(mass) || mass < 0.0F || !Math::IsFinite(halfExtents) ||
        halfExtents.x <= 0.0F || halfExtents.y <= 0.0F || halfExtents.z <= 0.0F) {
        return std::nullopt;
    }
    if (mass == 0.0F) {
        return Math::Vector3{};
    }

    const double doubleMass = static_cast<double>(mass);
    const double xSquared = static_cast<double>(halfExtents.x) * static_cast<double>(halfExtents.x);
    const double ySquared = static_cast<double>(halfExtents.y) * static_cast<double>(halfExtents.y);
    const double zSquared = static_cast<double>(halfExtents.z) * static_cast<double>(halfExtents.z);
    if (!std::isfinite(xSquared) || !std::isfinite(ySquared) || !std::isfinite(zSquared) ||
        !std::isfinite(1.0 / doubleMass)) {
        return std::nullopt;
    }
    const double inertiaX = (doubleMass / 3.0) * (ySquared + zSquared);
    const double inertiaY = (doubleMass / 3.0) * (xSquared + zSquared);
    const double inertiaZ = (doubleMass / 3.0) * (xSquared + ySquared);
    return InvertPositiveDiagonal(inertiaX, inertiaY, inertiaZ);
}

std::optional<Math::Vector3> ComputeSphereInverseInertia(const float mass,
                                                         const float radius) noexcept {
    if (!std::isfinite(mass) || mass < 0.0F || !std::isfinite(radius) || !(radius > 0.0F)) {
        return std::nullopt;
    }
    if (mass == 0.0F) {
        return Math::Vector3{};
    }
    const double r = static_cast<double>(radius);
    const double inertia = 0.4 * static_cast<double>(mass) * r * r;
    return InvertPositiveDiagonal(inertia, inertia, inertia);
}

std::optional<Math::Vector3> ComputeCylinderInverseInertia(const float mass, const float radius,
                                                           const float height) noexcept {
    if (!std::isfinite(mass) || mass < 0.0F || !std::isfinite(radius) || !(radius > 0.0F) ||
        !std::isfinite(height) || !(height > 0.0F)) {
        return std::nullopt;
    }
    if (mass == 0.0F) {
        return Math::Vector3{};
    }
    const double m = static_cast<double>(mass);
    const double rSq = static_cast<double>(radius) * static_cast<double>(radius);
    const double hSq = static_cast<double>(height) * static_cast<double>(height);
    const double inertiaY = 0.5 * m * rSq;
    const double inertiaXZ = (m / 12.0) * (3.0 * rSq + hSq);
    return InvertPositiveDiagonal(inertiaXZ, inertiaY, inertiaXZ);
}

std::optional<Math::Vector3> ComputeCapsuleInverseInertiaForHeight(
    const float mass, const float radius, const float totalHeight) noexcept {
    if (!std::isfinite(mass) || mass < 0.0F || !std::isfinite(radius) || !(radius > 0.0F) ||
        !std::isfinite(totalHeight) || totalHeight < 2.0F * radius) {
        return std::nullopt;
    }
    if (mass == 0.0F) {
        return Math::Vector3{};
    }
    const double r = static_cast<double>(radius);
    const double hc = std::max(0.0, static_cast<double>(totalHeight) - 2.0 * r);
    const double rSq = r * r;
    const double cylVol = std::numbers::pi_v<double> * rSq * hc;
    const double sphVol = (4.0 / 3.0) * std::numbers::pi_v<double> * rSq * r;
    const double totalVol = cylVol + sphVol;
    if (!(totalVol > 0.0)) {
        return std::nullopt;
    }
    const double mc = static_cast<double>(mass) * (cylVol / totalVol);
    const double ms = static_cast<double>(mass) * (sphVol / totalVol);
    const double inertiaY = (0.5 * mc + 0.4 * ms) * rSq;
    const double inertiaXZ = mc * (hc * hc / 12.0 + 0.25 * rSq) +
                             ms * (0.4 * rSq + 0.375 * hc * r + 0.25 * hc * hc);
    return InvertPositiveDiagonal(inertiaXZ, inertiaY, inertiaXZ);
}

std::optional<Math::Vector3> ComputeColliderInverseInertia(
    const float mass, const Scene::ColliderComponent& collider,
    const Math::Vector3 worldScale) noexcept {
    if (!std::isfinite(mass) || mass < 0.0F || !Math::IsFinite(worldScale)) {
        return std::nullopt;
    }
    if (mass == 0.0F) {
        return Math::Vector3{};
    }
    const Scene::ColliderComponent scaled = Scene::ScaleCollider(collider, worldScale);
    if (!Scene::IsColliderComponentValid(scaled)) {
        return std::nullopt;
    }

    switch (scaled.shapeType) {
    case Scene::ColliderShapeType::Box:
        return ComputeBoxInverseInertia(mass, scaled.halfExtents);
    case Scene::ColliderShapeType::Sphere:
        return ComputeSphereInverseInertia(mass, scaled.radius);
    case Scene::ColliderShapeType::Capsule:
        return ComputeCapsuleInverseInertiaForHeight(mass, scaled.radius, scaled.height);
    case Scene::ColliderShapeType::Cylinder:
        return ComputeCylinderInverseInertia(mass, scaled.radius, scaled.height);
    case Scene::ColliderShapeType::ConvexHull: {
        Math::Vector3 minP = scaled.convexPoints[0];
        Math::Vector3 maxP = scaled.convexPoints[0];
        for (std::size_t i = 1U; i < scaled.convexPoints.size(); ++i) {
            minP = VecMin(minP, scaled.convexPoints[i]);
            maxP = VecMax(maxP, scaled.convexPoints[i]);
        }
        const Math::Vector3 half{
            std::max(1.0e-3F, 0.5F * (maxP.x - minP.x)),
            std::max(1.0e-3F, 0.5F * (maxP.y - minP.y)),
            std::max(1.0e-3F, 0.5F * (maxP.z - minP.z)),
        };
        return ComputeBoxInverseInertia(mass, half);
    }
    case Scene::ColliderShapeType::Compound: {
        double totalVolume = 0.0;
        for (const Scene::CompoundChildCollider& child : scaled.compoundChildren) {
            Scene::ColliderComponent childCollider{};
            childCollider.shapeType = child.shapeType;
            childCollider.halfExtents = child.halfExtents;
            childCollider.radius = child.radius;
            childCollider.height = child.height;
            totalVolume += static_cast<double>(Scene::Collider3D::GetVolume(childCollider));
        }
        if (!(totalVolume > 0.0)) {
            return ComputeBoxInverseInertia(
                mass, VecMax(Scene::GetColliderLocalHalfExtents(scaled),
                                Math::Vector3{1.0e-3F, 1.0e-3F, 1.0e-3F}));
        }
        double totalIx = 0.0;
        double totalIy = 0.0;
        double totalIz = 0.0;
        for (const Scene::CompoundChildCollider& child : scaled.compoundChildren) {
            Scene::ColliderComponent childCollider{};
            childCollider.shapeType = child.shapeType;
            childCollider.halfExtents = child.halfExtents;
            childCollider.radius = child.radius;
            childCollider.height = child.height;
            const double vol = static_cast<double>(Scene::Collider3D::GetVolume(childCollider));
            if (!(vol > 0.0)) {
                continue;
            }
            const float childMass = static_cast<float>(static_cast<double>(mass) * (vol / totalVolume));
            const auto childInvI =
                ComputeColliderInverseInertia(childMass, childCollider, Math::Vector3{1.0F, 1.0F, 1.0F});
            if (!childInvI.has_value() || !(childInvI->x > 0.0F) || !(childInvI->y > 0.0F) ||
                !(childInvI->z > 0.0F)) {
                continue;
            }
            // Transform local child inertia diagonal into parent frame via R * diag(I) * R^T, then
            // apply parallel-axis offset `m * (d_j^2 + d_k^2)`.
            Math::Quaternion qChild{};
            if (!Math::TryNormalize(child.localRotation, qChild)) {
                qChild = {};
            }
            const Math::Vector3 rx = Math::RotateVector(qChild, Math::Vector3{1.0F, 0.0F, 0.0F});
            const Math::Vector3 ry = Math::RotateVector(qChild, Math::Vector3{0.0F, 1.0F, 0.0F});
            const Math::Vector3 rz = Math::RotateVector(qChild, Math::Vector3{0.0F, 0.0F, 1.0F});
            const double ixLocal = 1.0 / static_cast<double>(childInvI->x);
            const double iyLocal = 1.0 / static_cast<double>(childInvI->y);
            const double izLocal = 1.0 / static_cast<double>(childInvI->z);
            const double cm = static_cast<double>(childMass);
            const double dx = static_cast<double>(child.localPosition.x);
            const double dy = static_cast<double>(child.localPosition.y);
            const double dz = static_cast<double>(child.localPosition.z);

            totalIx += ixLocal * rx.x * rx.x + iyLocal * ry.x * ry.x + izLocal * rz.x * rz.x +
                       cm * (dy * dy + dz * dz);
            totalIy += ixLocal * rx.y * rx.y + iyLocal * ry.y * ry.y + izLocal * rz.y * rz.y +
                       cm * (dx * dx + dz * dz);
            totalIz += ixLocal * rx.z * rx.z + iyLocal * ry.z * ry.z + izLocal * rz.z * rz.z +
                       cm * (dx * dx + dy * dy);
        }
        return InvertPositiveDiagonal(totalIx, totalIy, totalIz);
    }
    case Scene::ColliderShapeType::Heightfield:
        return Math::Vector3{};
    }
    return std::nullopt;
}

InverseInertiaTensor TransformWorldInverseInertia(const Math::Quaternion& worldRotation,
                                                  const Math::Vector3 localInverseInertia) noexcept {
    if (!Math::IsFinite(localInverseInertia)) {
        return InverseInertiaTensor{};
    }
    Math::Quaternion q{};
    if (!Math::TryNormalize(worldRotation, q)) {
        q = {};
    }
    const Math::Vector3 rx = Math::RotateVector(q, Math::Vector3{1.0F, 0.0F, 0.0F});
    const Math::Vector3 ry = Math::RotateVector(q, Math::Vector3{0.0F, 1.0F, 0.0F});
    const Math::Vector3 rz = Math::RotateVector(q, Math::Vector3{0.0F, 0.0F, 1.0F});
    const float ix = std::max(0.0F, localInverseInertia.x);
    const float iy = std::max(0.0F, localInverseInertia.y);
    const float iz = std::max(0.0F, localInverseInertia.z);

    InverseInertiaTensor out{};
    out.m00 = ix * rx.x * rx.x + iy * ry.x * ry.x + iz * rz.x * rz.x;
    out.m01 = ix * rx.x * rx.y + iy * ry.x * ry.y + iz * rz.x * rz.y;
    out.m02 = ix * rx.x * rx.z + iy * ry.x * ry.z + iz * rz.x * rz.z;
    out.m11 = ix * rx.y * rx.y + iy * ry.y * ry.y + iz * rz.y * rz.y;
    out.m12 = ix * rx.y * rx.z + iy * ry.y * ry.z + iz * rz.y * rz.z;
    out.m22 = ix * rx.z * rx.z + iy * ry.z * ry.z + iz * rz.z * rz.z;
    return out;
}

Math::Vector3 MultiplyInverseInertia(const InverseInertiaTensor& tensor,
                                     const Math::Vector3 angularImpulse) noexcept {
    return Math::Vector3{
        tensor.m00 * angularImpulse.x + tensor.m01 * angularImpulse.y + tensor.m02 * angularImpulse.z,
        tensor.m01 * angularImpulse.x + tensor.m11 * angularImpulse.y + tensor.m12 * angularImpulse.z,
        tensor.m02 * angularImpulse.x + tensor.m12 * angularImpulse.y + tensor.m22 * angularImpulse.z,
    };
}

std::optional<Math::Vector3> IntegrateAngularVelocity(
    const Math::Vector3 angularVelocity, const Math::Vector3 torque,
    const Math::Vector3 inverseInertia, const float deltaTimeSeconds) noexcept {
    if (!Math::IsFinite(angularVelocity) || !Math::IsFinite(torque) ||
        !Math::IsFinite(inverseInertia) || !std::isfinite(deltaTimeSeconds) || deltaTimeSeconds < 0.0F ||
        inverseInertia.x < 0.0F || inverseInertia.y < 0.0F || inverseInertia.z < 0.0F) {
        return std::nullopt;
    }
    const Math::Vector3 angularAcceleration = MultiplyComponents(torque, inverseInertia);
    const Math::Vector3 result = angularVelocity + angularAcceleration * deltaTimeSeconds;
    return Math::IsFinite(result) ? std::optional<Math::Vector3>{result} : std::nullopt;
}

std::optional<Math::Vector3> ApplyAngularImpulse(
    const Math::Vector3 angularVelocity, const Math::Vector3 angularImpulse,
    const Math::Vector3 inverseInertia) noexcept {
    if (!Math::IsFinite(angularVelocity) || !Math::IsFinite(angularImpulse) ||
        !Math::IsFinite(inverseInertia) || inverseInertia.x < 0.0F || inverseInertia.y < 0.0F ||
        inverseInertia.z < 0.0F) {
        return std::nullopt;
    }
    const Math::Vector3 result = angularVelocity + MultiplyComponents(angularImpulse, inverseInertia);
    return Math::IsFinite(result) ? std::optional<Math::Vector3>{result} : std::nullopt;
}

std::optional<Math::Vector3> EvaluateGyroscopicTorque(
    const Math::Vector3 angularVelocity, const Math::Vector3 inverseInertia) noexcept {
    if (!Math::IsFinite(angularVelocity) || !Math::IsFinite(inverseInertia) ||
        inverseInertia.x < 0.0F || inverseInertia.y < 0.0F || inverseInertia.z < 0.0F) {
        return std::nullopt;
    }
    const Math::Vector3 angularMomentum{
        inverseInertia.x > 0.0F ? angularVelocity.x / inverseInertia.x : 0.0F,
        inverseInertia.y > 0.0F ? angularVelocity.y / inverseInertia.y : 0.0F,
        inverseInertia.z > 0.0F ? angularVelocity.z / inverseInertia.z : 0.0F};
    const Math::Vector3 result{
        angularVelocity.y * angularMomentum.z - angularVelocity.z * angularMomentum.y,
        angularVelocity.z * angularMomentum.x - angularVelocity.x * angularMomentum.z,
        angularVelocity.x * angularMomentum.y - angularVelocity.y * angularMomentum.x};
    return Math::IsFinite(result) ? std::optional<Math::Vector3>{result} : std::nullopt;
}

} // namespace AE::Physics
