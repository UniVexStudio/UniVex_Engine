// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "collider_3d.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>
#include <utility>

#include "i_entity_manager.h"
#include "scalar.h"
#include "object_3d.h"

namespace AE::Scene {
namespace {

[[nodiscard]] Math::Quaternion UsableRotation(const Math::Quaternion& rotation) noexcept {
    Math::Quaternion normalized{};
    if (Math::TryNormalize(rotation, normalized)) {
        return normalized;
    }
    return {};
}

[[nodiscard]] Math::Vector3 VecMin(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

[[nodiscard]] Math::Vector3 VecMax(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

[[nodiscard]] bool IsRuntimeColliderValid(const ColliderComponent& collider) noexcept {
    ColliderComponent sanitized = collider;
    sanitized.friction = std::isfinite(sanitized.friction) ? std::clamp(sanitized.friction, 0.0F, 1.0F) : 0.0F;
    sanitized.restitution =
        std::isfinite(sanitized.restitution) ? std::clamp(sanitized.restitution, 0.0F, 1.0F) : 0.0F;
    return IsColliderComponentValid(sanitized);
}

[[nodiscard]] Math::Vector3 ToLocal(const Math::Vector3& center,
                                          const Math::Quaternion& rotation,
                                          const Math::Vector3& point) noexcept {
    Math::Quaternion inverse{};
    if (!Math::TryInverse(rotation, inverse)) {
        inverse = {};
    }
    return Math::RotateVector(inverse, point - center);
}

[[nodiscard]] Math::Vector3 ClosestPointOnSegment(const Math::Vector3& start,
                                                        const Math::Vector3& end,
                                                        const Math::Vector3& point) noexcept {
    const Math::Vector3 delta = end - start;
    const float lengthSquared = Math::LengthSquared(delta);
    if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0F) {
        return start;
    }
    const float t = std::clamp(Math::Dot(point - start, delta) / lengthSquared, 0.0F, 1.0F);
    return start + delta * t;
}

[[nodiscard]] bool CapsuleSegment(const ColliderComponent& collider,
                                     const Math::Vector3& center,
                                     const Math::Quaternion& rotation, Math::Vector3& start,
                                     Math::Vector3& end) noexcept {
    const float half = collider.height * 0.5F - collider.radius;
    if (!std::isfinite(half) || half < 0.0F) {
        return false;
    }
    const Math::Vector3 offset = Math::RotateVector(rotation, Math::Vector3{0.0F, half, 0.0F});
    start = center - offset;
    end = center + offset;
    return Math::IsFinite(start) && Math::IsFinite(end);
}

[[nodiscard]] std::optional<Math::RayHit> RaySphere(const Math::Ray& ray,
                                                          const Math::Vector3& center, const float radius,
                                                          const float maxDistance) noexcept {
    if (!Math::IsFinite(ray.origin) || !Math::IsFinite(ray.direction) || !Math::IsFinite(center) ||
        !std::isfinite(radius) || radius <= 0.0F || !std::isfinite(maxDistance) || maxDistance < 0.0F) {
        return std::nullopt;
    }
    const double ox = static_cast<double>(ray.origin.x) - static_cast<double>(center.x);
    const double oy = static_cast<double>(ray.origin.y) - static_cast<double>(center.y);
    const double oz = static_cast<double>(ray.origin.z) - static_cast<double>(center.z);
    const double dx = static_cast<double>(ray.direction.x);
    const double dy = static_cast<double>(ray.direction.y);
    const double dz = static_cast<double>(ray.direction.z);
    const double a = dx * dx + dy * dy + dz * dz;
    const double c = ox * ox + oy * oy + oz * oz - static_cast<double>(radius) * static_cast<double>(radius);
    if (!std::isfinite(a) || a <= 0.0) {
        return std::nullopt;
    }
    if (c <= 0.0) {
        return Math::RayHit{0.0F, {}};
    }
    const double b = 2.0 * (ox * dx + oy * dy + oz * dz);
    const double disc = b * b - 4.0 * a * c;
    if (!std::isfinite(disc) || disc < 0.0) {
        return std::nullopt;
    }
    const double root = std::sqrt(disc);
    double t = (-b - root) / (2.0 * a);
    if (t < 0.0) {
        t = (-b + root) / (2.0 * a);
    }
    if (!std::isfinite(t) || t < 0.0 || t > static_cast<double>(maxDistance)) {
        return std::nullopt;
    }
    const Math::Vector3 hit = ray.origin + ray.direction * static_cast<float>(t);
    const Math::Vector3 outward = hit - center;
    const float lengthSquared = Math::LengthSquared(outward);
    if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0F) {
        return Math::RayHit{static_cast<float>(t), {}};
    }
    return Math::RayHit{static_cast<float>(t), Math::Normalize(outward)};
}

[[nodiscard]] std::optional<Math::RayHit> RayCapsule(const Math::Ray& ray,
                                                           const Math::Vector3& start,
                                                           const Math::Vector3& end, const float radius,
                                                           const float maxDistance) noexcept {
    const Math::Vector3 axis = end - start;
    const float axisLengthSquared = Math::LengthSquared(axis);
    if (!std::isfinite(axisLengthSquared) || axisLengthSquared <= 0.0F) {
        return RaySphere(ray, start, radius, maxDistance);
    }
    const float axisLength = std::sqrt(axisLengthSquared);
    const Math::Vector3 unit = axis * (1.0F / axisLength);
    if (!Math::IsFinite(unit)) {
        return std::nullopt;
    }

    std::optional<Math::RayHit> best = RaySphere(ray, start, radius, maxDistance);
    const auto consider = [&best](const std::optional<Math::RayHit>& hit) {
        if (!hit.has_value()) {
            return;
        }
        if (!best.has_value() || hit->distance < best->distance) {
            best = hit;
        }
    };
    consider(RaySphere(ray, end, radius, maxDistance));

    const double ux = static_cast<double>(unit.x);
    const double uy = static_cast<double>(unit.y);
    const double uz = static_cast<double>(unit.z);
    const double px = static_cast<double>(ray.origin.x) - static_cast<double>(start.x);
    const double py = static_cast<double>(ray.origin.y) - static_cast<double>(start.y);
    const double pz = static_cast<double>(ray.origin.z) - static_cast<double>(start.z);
    const double dx = static_cast<double>(ray.direction.x);
    const double dy = static_cast<double>(ray.direction.y);
    const double dz = static_cast<double>(ray.direction.z);
    const double dAxial = dx * ux + dy * uy + dz * uz;
    const double pAxial = px * ux + py * uy + pz * uz;
    const double vx = dx - dAxial * ux;
    const double vy = dy - dAxial * uy;
    const double vz = dz - dAxial * uz;
    const double wx = px - pAxial * ux;
    const double wy = py - pAxial * uy;
    const double wz = pz - pAxial * uz;
    const double a = vx * vx + vy * vy + vz * vz;
    const double c = wx * wx + wy * wy + wz * wz -
                     static_cast<double>(radius) * static_cast<double>(radius);
    if (std::isfinite(a) && a > 0.0) {
        const double b = 2.0 * (vx * wx + vy * wy + vz * wz);
        const double disc = b * b - 4.0 * a * c;
        if (std::isfinite(disc) && disc >= 0.0) {
            const double root = std::sqrt(disc);
            const double candidates[2]{(-b - root) / (2.0 * a), (-b + root) / (2.0 * a)};
            for (const double t : candidates) {
                if (!std::isfinite(t) || t < 0.0 || t > static_cast<double>(maxDistance)) {
                    continue;
                }
                const double axial = pAxial + t * dAxial;
                if (axial < 0.0 || axial > static_cast<double>(axisLength)) {
                    continue;
                }
                const Math::Vector3 hit = ray.origin + ray.direction * static_cast<float>(t);
                const Math::Vector3 onAxis = start + unit * static_cast<float>(axial);
                const Math::Vector3 outward = hit - onAxis;
                const float lengthSquared = Math::LengthSquared(outward);
                if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0F) {
                    continue;
                }
                consider(Math::RayHit{static_cast<float>(t), Math::Normalize(outward)});
            }
        }
    }
    return best;
}

[[nodiscard]] ColliderComponent CompoundChildToCollider(const CompoundChildCollider& child) noexcept {
    ColliderComponent component{};
    component.shapeType = child.shapeType;
    component.halfExtents = child.halfExtents;
    component.radius = child.radius;
    component.height = child.height;
    return component;
}

[[nodiscard]] bool ComputeHeightfieldHeightRange(const HeightfieldColliderData& hf, float& outMinY,
                                                 float& outMaxY) noexcept {
    if (hf.columns < 2U || hf.rows < 2U || hf.columns > kMaximumColliderHeightfieldDimension ||
        hf.rows > kMaximumColliderHeightfieldDimension || !std::isfinite(hf.cellSizeX) ||
        !(hf.cellSizeX > 0.0F) || !std::isfinite(hf.cellSizeZ) || !(hf.cellSizeZ > 0.0F)) {
        return false;
    }
    const std::size_t expectedCount =
        static_cast<std::size_t>(hf.columns) * static_cast<std::size_t>(hf.rows);
    if (hf.heights.size() != expectedCount) {
        return false;
    }
    float minY = std::numeric_limits<float>::infinity();
    float maxY = -std::numeric_limits<float>::infinity();
    for (const float h : hf.heights) {
        if (!std::isfinite(h)) {
            return false;
        }
        minY = std::min(minY, h);
        maxY = std::max(maxY, h);
    }
    outMinY = minY;
    outMaxY = maxY;
    return true;
}

[[nodiscard]] Math::Vector3 HeightfieldVertex(const HeightfieldColliderData& hf,
                                              const std::uint32_t col,
                                              const std::uint32_t row) noexcept {
    const float halfSpanX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
    const float halfSpanZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
    return Math::Vector3{
        static_cast<float>(col) * hf.cellSizeX - halfSpanX,
        hf.heights[static_cast<std::size_t>(row) * static_cast<std::size_t>(hf.columns) + col],
        static_cast<float>(row) * hf.cellSizeZ - halfSpanZ,
    };
}

[[nodiscard]] Math::Vector3 ClosestPointOnTriangle(const Math::Vector3& p, const Math::Vector3& a,
                                                   const Math::Vector3& b,
                                                   const Math::Vector3& c) noexcept {
    const Math::Vector3 ab = b - a;
    const Math::Vector3 ac = c - a;
    const Math::Vector3 ap = p - a;

    const float d1 = Math::Dot(ab, ap);
    const float d2 = Math::Dot(ac, ap);
    if (d1 <= 0.0F && d2 <= 0.0F) {
        return a;
    }

    const Math::Vector3 bp = p - b;
    const float d3 = Math::Dot(ab, bp);
    const float d4 = Math::Dot(ac, bp);
    if (d3 >= 0.0F && d4 <= d3) {
        return b;
    }

    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F) {
        const float denom = d1 - d3;
        const float v = denom != 0.0F ? (d1 / denom) : 0.0F;
        return a + ab * v;
    }

    const Math::Vector3 cp = p - c;
    const float d5 = Math::Dot(ab, cp);
    const float d6 = Math::Dot(ac, cp);
    if (d6 >= 0.0F && d5 <= d6) {
        return c;
    }

    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F) {
        const float denom = d2 - d6;
        const float w = denom != 0.0F ? (d2 / denom) : 0.0F;
        return a + ac * w;
    }

    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0F && (d4 - d3) >= 0.0F && (d5 - d6) >= 0.0F) {
        const float denom = (d4 - d3) + (d5 - d6);
        const float w = denom != 0.0F ? ((d4 - d3) / denom) : 0.0F;
        return b + (c - b) * w;
    }

    const float denom = va + vb + vc;
    if (denom <= 0.0F) {
        return a;
    }
    const float invDenom = 1.0F / denom;
    const float v = vb * invDenom;
    const float w = vc * invDenom;
    return a + ab * v + ac * w;
}

[[nodiscard]] std::optional<Math::RayHit> IntersectRayTriangle(const Math::Ray& ray,
                                                               const Math::Vector3& a,
                                                               const Math::Vector3& b,
                                                               const Math::Vector3& c,
                                                               const float maxDistance) noexcept {
    const Math::Vector3 e1 = b - a;
    const Math::Vector3 e2 = c - a;
    const Math::Vector3 pvec = Math::Cross(ray.direction, e2);
    const float det = Math::Dot(e1, pvec);
    if (!std::isfinite(det) || std::fabs(det) <= 1.0e-8F) {
        return std::nullopt;
    }
    const float invDet = 1.0F / det;
    const Math::Vector3 tvec = ray.origin - a;
    const float u = Math::Dot(tvec, pvec) * invDet;
    if (u < -1.0e-5F || u > 1.0F + 1.0e-5F) {
        return std::nullopt;
    }
    const Math::Vector3 qvec = Math::Cross(tvec, e1);
    const float v = Math::Dot(ray.direction, qvec) * invDet;
    if (v < -1.0e-5F || u + v > 1.0F + 1.0e-5F) {
        return std::nullopt;
    }
    const float t = Math::Dot(e2, qvec) * invDet;
    if (!std::isfinite(t) || t < 0.0F || t > maxDistance) {
        return std::nullopt;
    }
    Math::Vector3 normal = Math::Cross(e1, e2);
    const float normalLenSq = Math::LengthSquared(normal);
    if (!std::isfinite(normalLenSq) || normalLenSq <= 1.0e-12F) {
        return std::nullopt;
    }
    normal = normal * (1.0F / std::sqrt(normalLenSq));
    if (Math::Dot(normal, ray.direction) > 0.0F) {
        normal = Math::Vector3{-normal.x, -normal.y, -normal.z};
    }
    return Math::RayHit{t, normal};
}

[[nodiscard]] std::optional<Math::RayHit> RayLocalCylinder(const Math::Ray& ray, const float radius,
                                                           const float halfHeight,
                                                           const float maxDistance) noexcept {
    if (!(radius > 0.0F) || !(halfHeight > 0.0F)) {
        return std::nullopt;
    }
    const double px = static_cast<double>(ray.origin.x);
    const double py = static_cast<double>(ray.origin.y);
    const double pz = static_cast<double>(ray.origin.z);
    const double r = static_cast<double>(radius);
    const double h = static_cast<double>(halfHeight);
    if (px * px + pz * pz <= r * r && std::fabs(py) <= h) {
        return Math::RayHit{0.0F, {}};
    }

    std::optional<Math::RayHit> best;
    const auto consider = [&best, maxDistance](const double t, const Math::Vector3& normal) {
        if (!std::isfinite(t) || t < 0.0 || t > static_cast<double>(maxDistance)) {
            return;
        }
        const float tf = static_cast<float>(t);
        if (!best.has_value() || tf < best->distance) {
            best = Math::RayHit{tf, normal};
        }
    };

    const double dx = static_cast<double>(ray.direction.x);
    const double dy = static_cast<double>(ray.direction.y);
    const double dz = static_cast<double>(ray.direction.z);
    const double a = dx * dx + dz * dz;
    if (a > 1.0e-12) {
        const double b = 2.0 * (px * dx + pz * dz);
        const double c = px * px + pz * pz - r * r;
        const double disc = b * b - 4.0 * a * c;
        if (disc >= 0.0) {
            const double root = std::sqrt(disc);
            const double candidates[2]{(-b - root) / (2.0 * a), (-b + root) / (2.0 * a)};
            for (const double t : candidates) {
                if (t < 0.0) {
                    continue;
                }
                const double hy = py + t * dy;
                if (std::fabs(hy) <= h + 1.0e-6) {
                    const double hx = px + t * dx;
                    const double hz = pz + t * dz;
                    const double len = std::sqrt(hx * hx + hz * hz);
                    const Math::Vector3 normal =
                        len > 1.0e-12 ? Math::Vector3{static_cast<float>(hx / len), 0.0F,
                                                      static_cast<float>(hz / len)}
                                      : Math::Vector3{1.0F, 0.0F, 0.0F};
                    consider(t, normal);
                }
            }
        }
    }

    if (std::fabs(dy) > 1.0e-12) {
        for (const int sign : {-1, 1}) {
            const double capY = sign > 0 ? h : -h;
            const double t = (capY - py) / dy;
            if (t < 0.0) {
                continue;
            }
            const double hx = px + t * dx;
            const double hz = pz + t * dz;
            if (hx * hx + hz * hz <= r * r + 1.0e-6) {
                consider(t, Math::Vector3{0.0F, sign > 0 ? 1.0F : -1.0F, 0.0F});
            }
        }
    }
    return best;
}

struct HullFace final {
    std::uint32_t a = 0U;
    std::uint32_t b = 0U;
    std::uint32_t c = 0U;
    Math::Vector3 normal{};
};

struct ConvexHullTopology final {
    std::vector<Math::Vector3> points{};
    std::vector<HullFace> faces{};
    Math::Vector3 centroid{};
    bool validSolid = false;
};

[[nodiscard]] Math::Vector3 ComputeTriangleUnitNormal(const Math::Vector3& a, const Math::Vector3& b,
                                                      const Math::Vector3& c) noexcept {
    const Math::Vector3 cross = Math::Cross(b - a, c - a);
    const float lenSq = Math::LengthSquared(cross);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-14F) {
        return {};
    }
    return cross * (1.0F / std::sqrt(lenSq));
}

[[nodiscard]] ConvexHullTopology BuildConvexHullTopology(
    std::span<const Math::Vector3> inputPoints) noexcept {
    ConvexHullTopology topo;
    if (inputPoints.empty()) {
        return topo;
    }

    Math::Vector3 minBounds{std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::infinity()};
    Math::Vector3 maxBounds{-std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()};
    for (const Math::Vector3& p : inputPoints) {
        if (!Math::IsFinite(p)) {
            return {};
        }
        minBounds = VecMin(minBounds, p);
        maxBounds = VecMax(maxBounds, p);
    }
    const float scale = std::max(1.0F, Math::Length(maxBounds - minBounds));
    const float dedupEpsSq = (1.0e-5F * scale) * (1.0e-5F * scale);

    for (const Math::Vector3& p : inputPoints) {
        bool duplicate = false;
        for (const Math::Vector3& existing : topo.points) {
            if (Math::LengthSquared(p - existing) <= dedupEpsSq) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            topo.points.push_back(p);
        }
    }
    if (topo.points.size() < 4U) {
        return topo;
    }

    std::uint32_t i0 = 0U;
    for (std::uint32_t i = 1U; i < static_cast<std::uint32_t>(topo.points.size()); ++i) {
        if (topo.points[i].x < topo.points[i0].x) {
            i0 = i;
        }
    }
    std::uint32_t i1 = i0;
    float bestDistSq = 0.0F;
    for (std::uint32_t i = 0U; i < static_cast<std::uint32_t>(topo.points.size()); ++i) {
        const float d2 = Math::LengthSquared(topo.points[i] - topo.points[i0]);
        if (d2 > bestDistSq) {
            bestDistSq = d2;
            i1 = i;
        }
    }
    if (bestDistSq <= dedupEpsSq) {
        return topo;
    }

    const Math::Vector3 edge01 = topo.points[i1] - topo.points[i0];
    const float edge01LenSq = Math::LengthSquared(edge01);
    std::uint32_t i2 = i0;
    float bestLineDistSq = 0.0F;
    for (std::uint32_t i = 0U; i < static_cast<std::uint32_t>(topo.points.size()); ++i) {
        if (i == i0 || i == i1) {
            continue;
        }
        const Math::Vector3 cross = Math::Cross(edge01, topo.points[i] - topo.points[i0]);
        const float distSq = Math::LengthSquared(cross) / edge01LenSq;
        if (distSq > bestLineDistSq) {
            bestLineDistSq = distSq;
            i2 = i;
        }
    }
    if (bestLineDistSq <= dedupEpsSq) {
        return topo;
    }

    const Math::Vector3 baseNormal =
        ComputeTriangleUnitNormal(topo.points[i0], topo.points[i1], topo.points[i2]);
    std::uint32_t i3 = i0;
    float bestPlaneDist = 0.0F;
    for (std::uint32_t i = 0U; i < static_cast<std::uint32_t>(topo.points.size()); ++i) {
        if (i == i0 || i == i1 || i == i2) {
            continue;
        }
        const float d = std::fabs(Math::Dot(baseNormal, topo.points[i] - topo.points[i0]));
        if (d > bestPlaneDist) {
            bestPlaneDist = d;
            i3 = i;
        }
    }
    const float eps = 1.0e-5F * scale;
    if (bestPlaneDist <= eps) {
        return topo;
    }

    topo.centroid =
        (topo.points[i0] + topo.points[i1] + topo.points[i2] + topo.points[i3]) * 0.25F;
    const auto makeOutwardFace = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        Math::Vector3 n = ComputeTriangleUnitNormal(topo.points[a], topo.points[b], topo.points[c]);
        if (Math::Dot(n, topo.points[a] - topo.centroid) < 0.0F) {
            std::swap(b, c);
            n = Math::Vector3{-n.x, -n.y, -n.z};
        }
        if (Math::LengthSquared(n) > 0.0F) {
            topo.faces.push_back(HullFace{a, b, c, n});
        }
    };
    makeOutwardFace(i0, i1, i2);
    makeOutwardFace(i0, i1, i3);
    makeOutwardFace(i1, i2, i3);
    makeOutwardFace(i2, i0, i3);

    struct DirectedEdge final {
        std::uint32_t a = 0U;
        std::uint32_t b = 0U;
    };
    for (std::uint32_t pIdx = 0U; pIdx < static_cast<std::uint32_t>(topo.points.size()); ++pIdx) {
        if (pIdx == i0 || pIdx == i1 || pIdx == i2 || pIdx == i3) {
            continue;
        }
        const Math::Vector3& pt = topo.points[pIdx];
        std::vector<std::size_t> visible;
        for (std::size_t fIdx = 0U; fIdx < topo.faces.size(); ++fIdx) {
            const HullFace& f = topo.faces[fIdx];
            if (Math::Dot(f.normal, pt - topo.points[f.a]) > eps) {
                visible.push_back(fIdx);
            }
        }
        if (visible.empty()) {
            continue;
        }

        std::vector<DirectedEdge> visibleEdges;
        visibleEdges.reserve(visible.size() * 3U);
        for (const std::size_t fIdx : visible) {
            const HullFace& f = topo.faces[fIdx];
            visibleEdges.push_back(DirectedEdge{f.a, f.b});
            visibleEdges.push_back(DirectedEdge{f.b, f.c});
            visibleEdges.push_back(DirectedEdge{f.c, f.a});
        }

        std::vector<DirectedEdge> horizon;
        for (const DirectedEdge& e : visibleEdges) {
            bool hasTwin = false;
            for (const DirectedEdge& other : visibleEdges) {
                if (other.a == e.b && other.b == e.a) {
                    hasTwin = true;
                    break;
                }
            }
            if (!hasTwin) {
                horizon.push_back(e);
            }
        }
        if (horizon.empty()) {
            continue;
        }

        std::vector<HullFace> kept;
        kept.reserve(topo.faces.size() - visible.size() + horizon.size());
        std::size_t visCursor = 0U;
        for (std::size_t fIdx = 0U; fIdx < topo.faces.size(); ++fIdx) {
            if (visCursor < visible.size() && visible[visCursor] == fIdx) {
                ++visCursor;
                continue;
            }
            kept.push_back(topo.faces[fIdx]);
        }
        for (const DirectedEdge& e : horizon) {
            Math::Vector3 n =
                ComputeTriangleUnitNormal(topo.points[e.a], topo.points[e.b], topo.points[pIdx]);
            if (Math::LengthSquared(n) <= 0.0F) {
                continue;
            }
            std::uint32_t fa = e.a;
            std::uint32_t fb = e.b;
            if (Math::Dot(n, topo.points[fa] - topo.centroid) < 0.0F) {
                std::swap(fa, fb);
                n = Math::Vector3{-n.x, -n.y, -n.z};
            }
            kept.push_back(HullFace{fa, fb, pIdx, n});
        }
        topo.faces = std::move(kept);
    }

    topo.validSolid = topo.faces.size() >= 4U;
    return topo;
}

[[nodiscard]] bool ContainsPointDegenerateHull(std::span<const Math::Vector3> points,
                                               const Math::Vector3& local) noexcept {
    constexpr float kTolSq = 1.0e-6F;
    if (points.empty()) {
        return false;
    }
    if (points.size() == 1U) {
        return Math::LengthSquared(local - points[0]) <= kTolSq;
    }
    if (points.size() == 2U) {
        const Math::Vector3 cp = ClosestPointOnSegment(points[0], points[1], local);
        return Math::LengthSquared(local - cp) <= kTolSq;
    }
    for (std::size_t i = 2U; i < points.size(); ++i) {
        const Math::Vector3 cp = ClosestPointOnTriangle(local, points[0], points[i - 1U], points[i]);
        if (Math::LengthSquared(local - cp) <= kTolSq) {
            return true;
        }
    }
    return false;
}

} // namespace

bool IsCollider3DObjectDefinitionValid(const Collider3DObjectDefinition& value) noexcept {
    return IsColliderComponentValid(value.collider);
}

void ApplyCollider3DObjectDefinition(IEntityManager& entityManager, const Entity entity,
                                     const Collider3DObjectDefinition& value) {
    EnsureObject3DBaseline(entityManager, entity, Collider3DObjectDefinition::defaultName);
    entityManager.AddComponent<ColliderComponent>(entity, value.collider);
}

ColliderComponent Collider3D::MakeBox(const Math::Vector3& halfExtents) noexcept {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Box;
    collider.halfExtents = halfExtents;
    return collider;
}

ColliderComponent Collider3D::MakeSphere(const float radius) noexcept {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Sphere;
    collider.radius = radius;
    collider.halfExtents = {radius, radius, radius};
    return collider;
}

ColliderComponent Collider3D::MakeCapsule(const float radius, const float height) noexcept {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Capsule;
    collider.radius = radius;
    collider.height = height;
    collider.halfExtents = {radius, height * 0.5F, radius};
    return collider;
}

ColliderComponent Collider3D::MakeCylinder(const float radius, const float height) noexcept {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Cylinder;
    collider.radius = radius;
    collider.height = height;
    collider.halfExtents = {radius, height * 0.5F, radius};
    return collider;
}

ColliderComponent Collider3D::MakeConvexHull(std::vector<Math::Vector3> points) {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::ConvexHull;
    collider.convexPoints = std::move(points);
    collider.halfExtents = GetColliderLocalHalfExtents(collider);
    return collider;
}

ColliderComponent Collider3D::MakeCompound(std::vector<CompoundChildCollider> children) {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Compound;
    collider.compoundChildren = std::move(children);
    collider.halfExtents = GetColliderLocalHalfExtents(collider);
    return collider;
}

ColliderComponent Collider3D::MakeHeightfield(const std::uint32_t columns, const std::uint32_t rows,
                                              const float cellSizeX, const float cellSizeZ,
                                              std::vector<float> heights) {
    ColliderComponent collider{};
    collider.shapeType = ColliderShapeType::Heightfield;
    collider.heightfield.columns = columns;
    collider.heightfield.rows = rows;
    collider.heightfield.cellSizeX = cellSizeX;
    collider.heightfield.cellSizeZ = cellSizeZ;
    collider.heightfield.heights = std::move(heights);
    collider.halfExtents = GetColliderLocalHalfExtents(collider);
    return collider;
}

bool Collider3D::IsParticipating(const ColliderComponent& collider) noexcept {
    return IsRuntimeColliderValid(collider) && !collider.disabled;
}

Math::Aabb Collider3D::GetLocalAabb(const ColliderComponent& collider) noexcept {
    return Math::Aabb::FromCenterExtents({}, GetColliderLocalHalfExtents(collider));
}

Math::Aabb Collider3D::GetWorldAabb(const ColliderComponent& collider, const Math::Vector3& center,
                                    const Math::Quaternion& rotation,
                                    const Math::Vector3& worldScale) noexcept {
    const Math::Quaternion usable = UsableRotation(rotation);
    // Scale first, then rotate the already-scaled extents. The other order scales a rotated
    // bounding box, which is neither what the shape is nor what the mesh looks like.
    const ColliderComponent scaled = ScaleCollider(collider, worldScale);
    const Math::Vector3 local = GetColliderLocalHalfExtents(scaled);
    Math::Vector3 worldHalf = local;
    switch (scaled.shapeType) {
    case ColliderShapeType::Sphere:
        break;
    case ColliderShapeType::Capsule: {
        Math::Vector3 start{};
        Math::Vector3 end{};
        if (CapsuleSegment(scaled, center, usable, start, end)) {
            const Math::Vector3 offset = end - center;
            worldHalf = {scaled.radius + std::fabs(offset.x),
                         scaled.radius + std::fabs(offset.y),
                         scaled.radius + std::fabs(offset.z)};
        }
        break;
    }
    case ColliderShapeType::Cylinder: {
        const Math::Vector3 axis = Math::RotateVector(usable, Math::Vector3{0.0F, 1.0F, 0.0F});
        const float halfH = scaled.height * 0.5F;
        const float rx = std::sqrt(std::max(0.0F, 1.0F - axis.x * axis.x));
        const float ry = std::sqrt(std::max(0.0F, 1.0F - axis.y * axis.y));
        const float rz = std::sqrt(std::max(0.0F, 1.0F - axis.z * axis.z));
        worldHalf = {halfH * std::fabs(axis.x) + scaled.radius * rx,
                     halfH * std::fabs(axis.y) + scaled.radius * ry,
                     halfH * std::fabs(axis.z) + scaled.radius * rz};
        break;
    }
    case ColliderShapeType::ConvexHull: {
        if (!scaled.convexPoints.empty()) {
            Math::Vector3 minP{std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity()};
            Math::Vector3 maxP{-std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity()};
            bool anyValid = false;
            for (const Math::Vector3& p : scaled.convexPoints) {
                if (!Math::IsFinite(p)) {
                    continue;
                }
                const Math::Vector3 wp = center + Math::RotateVector(usable, p);
                if (!Math::IsFinite(wp)) {
                    continue;
                }
                minP = VecMin(minP, wp);
                maxP = VecMax(maxP, wp);
                anyValid = true;
            }
            if (anyValid) {
                return Math::Aabb{minP, maxP};
            }
        }
        break;
    }
    case ColliderShapeType::Compound: {
        if (!scaled.compoundChildren.empty()) {
            Math::Vector3 minP{std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity()};
            Math::Vector3 maxP{-std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity()};
            bool anyValid = false;
            for (const CompoundChildCollider& child : scaled.compoundChildren) {
                const ColliderComponent childCollider = CompoundChildToCollider(child);
                if (!IsColliderComponentValid(childCollider) ||
                    !Math::IsFinite(child.localPosition)) {
                    continue;
                }
                const Math::Vector3 childCenter =
                    center + Math::RotateVector(usable, child.localPosition);
                const Math::Quaternion childRotation = Math::Multiply(usable, UsableRotation(child.localRotation));
                const Math::Aabb childAabb =
                    GetWorldAabb(childCollider, childCenter, childRotation, Math::Vector3{1.0F, 1.0F, 1.0F});
                minP = VecMin(minP, childAabb.min);
                maxP = VecMax(maxP, childAabb.max);
                anyValid = true;
            }
            if (anyValid) {
                return Math::Aabb{minP, maxP};
            }
        }
        break;
    }
    case ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (ComputeHeightfieldHeightRange(scaled.heightfield, minY, maxY)) {
            const float halfX =
                0.5F * static_cast<float>(scaled.heightfield.columns - 1U) * scaled.heightfield.cellSizeX;
            const float halfZ =
                0.5F * static_cast<float>(scaled.heightfield.rows - 1U) * scaled.heightfield.cellSizeZ;
            const float midY = 0.5F * (minY + maxY);
            const float halfY = 0.5F * (maxY - minY);
            const Math::Vector3 localCenter{0.0F, midY, 0.0F};
            const Math::Vector3 worldCenter = center + Math::RotateVector(usable, localCenter);
            const Math::Vector3 x = Math::RotateVector(usable, Math::Vector3{halfX, 0.0F, 0.0F});
            const Math::Vector3 y = Math::RotateVector(usable, Math::Vector3{0.0F, halfY, 0.0F});
            const Math::Vector3 z = Math::RotateVector(usable, Math::Vector3{0.0F, 0.0F, halfZ});
            const Math::Vector3 hfHalf{
                std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x),
                std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y),
                std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z),
            };
            return Math::Aabb::FromCenterExtents(worldCenter, hfHalf);
        }
        break;
    }
    case ColliderShapeType::Box: {
        const Math::Vector3 x = Math::RotateVector(usable, Math::Vector3{local.x, 0.0F, 0.0F});
        const Math::Vector3 y = Math::RotateVector(usable, Math::Vector3{0.0F, local.y, 0.0F});
        const Math::Vector3 z = Math::RotateVector(usable, Math::Vector3{0.0F, 0.0F, local.z});
        worldHalf = {std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x),
                     std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y),
                     std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z)};
        break;
    }
    }
    return Math::Aabb::FromCenterExtents(center, worldHalf);
}

float Collider3D::GetVolume(const ColliderComponent& collider) noexcept {
    if (!IsRuntimeColliderValid(collider)) {
        return 0.0F;
    }
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere: {
        const float r = collider.radius;
        return (4.0F / 3.0F) * Math::kPi * r * r * r;
    }
    case ColliderShapeType::Capsule: {
        const float r = collider.radius;
        const float cylinder = collider.height - 2.0F * r;
        return Math::kPi * r * r * cylinder + (4.0F / 3.0F) * Math::kPi * r * r * r;
    }
    case ColliderShapeType::Cylinder: {
        const float r = collider.radius;
        return Math::kPi * r * r * collider.height;
    }
    case ColliderShapeType::ConvexHull: {
        const ConvexHullTopology topo = BuildConvexHullTopology(collider.convexPoints);
        if (!topo.validSolid) {
            return 0.0F;
        }
        float signedVolumeSix = 0.0F;
        for (const HullFace& face : topo.faces) {
            const Math::Vector3 a = topo.points[face.a] - topo.centroid;
            const Math::Vector3 b = topo.points[face.b] - topo.centroid;
            const Math::Vector3 c = topo.points[face.c] - topo.centroid;
            signedVolumeSix += std::fabs(Math::Dot(a, Math::Cross(b, c)));
        }
        return signedVolumeSix / 6.0F;
    }
    case ColliderShapeType::Compound: {
        float total = 0.0F;
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            total += GetVolume(CompoundChildToCollider(child));
        }
        return total;
    }
    case ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (!ComputeHeightfieldHeightRange(collider.heightfield, minY, maxY)) {
            return 0.0F;
        }
        const float spanX =
            static_cast<float>(collider.heightfield.columns - 1U) * collider.heightfield.cellSizeX;
        const float spanZ =
            static_cast<float>(collider.heightfield.rows - 1U) * collider.heightfield.cellSizeZ;
        return spanX * spanZ * std::max(0.0F, maxY - minY);
    }
    case ColliderShapeType::Box:
        return 8.0F * collider.halfExtents.x * collider.halfExtents.y * collider.halfExtents.z;
    }
    return 0.0F;
}

bool Collider3D::ContainsPoint(const ColliderComponent& collider, const Math::Vector3& center,
                               const Math::Quaternion& rotation,
                               const Math::Vector3& point) noexcept {
    if (!IsParticipating(collider) || !Math::IsFinite(center) || !Math::IsFinite(point)) {
        return false;
    }
    const Math::Quaternion usable = UsableRotation(rotation);
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere: {
        const float distanceSquared = Math::LengthSquared(point - center);
        return std::isfinite(distanceSquared) &&
               distanceSquared <= collider.radius * collider.radius;
    }
    case ColliderShapeType::Capsule: {
        Math::Vector3 start{};
        Math::Vector3 end{};
        if (!CapsuleSegment(collider, center, usable, start, end)) {
            return false;
        }
        const Math::Vector3 closest = ClosestPointOnSegment(start, end, point);
        const float distanceSquared = Math::LengthSquared(point - closest);
        return std::isfinite(distanceSquared) &&
               distanceSquared <= collider.radius * collider.radius;
    }
    case ColliderShapeType::Cylinder: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        const float halfH = collider.height * 0.5F;
        const float radialSq = local.x * local.x + local.z * local.z;
        return std::fabs(local.y) <= halfH && radialSq <= collider.radius * collider.radius;
    }
    case ColliderShapeType::ConvexHull: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        const ConvexHullTopology topo = BuildConvexHullTopology(collider.convexPoints);
        if (!topo.validSolid) {
            return ContainsPointDegenerateHull(topo.points, local);
        }
        for (const HullFace& face : topo.faces) {
            if (Math::Dot(face.normal, local - topo.points[face.a]) > 1.0e-5F) {
                return false;
            }
        }
        return true;
    }
    case ColliderShapeType::Compound: {
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            const ColliderComponent childCollider = CompoundChildToCollider(child);
            const Math::Vector3 childCenter =
                center + Math::RotateVector(usable, child.localPosition);
            const Math::Quaternion childRotation = Math::Multiply(usable, UsableRotation(child.localRotation));
            if (ContainsPoint(childCollider, childCenter, childRotation, point)) {
                return true;
            }
        }
        return false;
    }
    case ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (!ComputeHeightfieldHeightRange(collider.heightfield, minY, maxY)) {
            return false;
        }
        const Math::Vector3 local = ToLocal(center, usable, point);
        const auto& hf = collider.heightfield;
        const float halfX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
        const float halfZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
        if (local.x < -halfX || local.x > halfX || local.z < -halfZ || local.z > halfZ) {
            return false;
        }
        const float fx = std::clamp((local.x + halfX) / hf.cellSizeX, 0.0F,
                                    static_cast<float>(hf.columns - 1U));
        const float fz = std::clamp((local.z + halfZ) / hf.cellSizeZ, 0.0F,
                                    static_cast<float>(hf.rows - 1U));
        const std::uint32_t col =
            std::min(static_cast<std::uint32_t>(fx), hf.columns - 2U);
        const std::uint32_t row =
            std::min(static_cast<std::uint32_t>(fz), hf.rows - 2U);
        const float tx = fx - static_cast<float>(col);
        const float tz = fz - static_cast<float>(row);
        const float h00 = hf.heights[static_cast<std::size_t>(row) * hf.columns + col];
        const float h10 = hf.heights[static_cast<std::size_t>(row) * hf.columns + col + 1U];
        const float h01 = hf.heights[static_cast<std::size_t>(row + 1U) * hf.columns + col];
        const float h11 = hf.heights[static_cast<std::size_t>(row + 1U) * hf.columns + col + 1U];
        const float terrainY = (tx + tz <= 1.0F)
                                   ? (h00 + tx * (h10 - h00) + tz * (h01 - h00))
                                   : (h11 + (1.0F - tx) * (h01 - h11) + (1.0F - tz) * (h10 - h11));
        return local.y >= minY - 1.0e-5F && local.y <= terrainY + 1.0e-5F;
    }
    case ColliderShapeType::Box: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        return std::fabs(local.x) <= collider.halfExtents.x &&
               std::fabs(local.y) <= collider.halfExtents.y &&
               std::fabs(local.z) <= collider.halfExtents.z;
    }
    }
    return false;
}

std::optional<Math::Vector3> Collider3D::ClosestPoint(const ColliderComponent& collider,
                                                      const Math::Vector3& center,
                                                      const Math::Quaternion& rotation,
                                                      const Math::Vector3& point) noexcept {
    if (!IsParticipating(collider) || !Math::IsFinite(center) || !Math::IsFinite(point)) {
        return std::nullopt;
    }
    const Math::Quaternion usable = UsableRotation(rotation);
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere: {
        const Math::Vector3 offset = point - center;
        const float lengthSquared = Math::LengthSquared(offset);
        if (!std::isfinite(lengthSquared)) {
            return std::nullopt;
        }
        if (lengthSquared <= collider.radius * collider.radius) {
            return point;
        }
        if (lengthSquared <= 0.0F) {
            return center;
        }
        return center + Math::Normalize(offset) * collider.radius;
    }
    case ColliderShapeType::Capsule: {
        Math::Vector3 start{};
        Math::Vector3 end{};
        if (!CapsuleSegment(collider, center, usable, start, end)) {
            return std::nullopt;
        }
        const Math::Vector3 onAxis = ClosestPointOnSegment(start, end, point);
        const Math::Vector3 offset = point - onAxis;
        const float lengthSquared = Math::LengthSquared(offset);
        if (!std::isfinite(lengthSquared)) {
            return std::nullopt;
        }
        if (lengthSquared <= collider.radius * collider.radius) {
            return point;
        }
        if (lengthSquared <= 0.0F) {
            return onAxis;
        }
        return onAxis + Math::Normalize(offset) * collider.radius;
    }
    case ColliderShapeType::Cylinder: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        const float halfH = collider.height * 0.5F;
        const float cy = std::clamp(local.y, -halfH, halfH);
        const float radialSq = local.x * local.x + local.z * local.z;
        Math::Vector3 clamped{local.x, cy, local.z};
        if (radialSq > collider.radius * collider.radius) {
            const float radial = std::sqrt(radialSq);
            const float scale = collider.radius / radial;
            clamped.x = local.x * scale;
            clamped.z = local.z * scale;
        }
        return center + Math::RotateVector(usable, clamped);
    }
    case ColliderShapeType::ConvexHull: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        const ConvexHullTopology topo = BuildConvexHullTopology(collider.convexPoints);
        if (topo.points.empty()) {
            return std::nullopt;
        }
        if (topo.validSolid) {
            bool inside = true;
            for (const HullFace& face : topo.faces) {
                if (Math::Dot(face.normal, local - topo.points[face.a]) > 1.0e-5F) {
                    inside = false;
                    break;
                }
            }
            if (inside) {
                return point;
            }
            Math::Vector3 bestLocal = topo.points[0];
            float bestDistSq = std::numeric_limits<float>::infinity();
            for (const HullFace& face : topo.faces) {
                const Math::Vector3 cand = ClosestPointOnTriangle(
                    local, topo.points[face.a], topo.points[face.b], topo.points[face.c]);
                const float d2 = Math::LengthSquared(cand - local);
                if (d2 < bestDistSq) {
                    bestDistSq = d2;
                    bestLocal = cand;
                }
            }
            return center + Math::RotateVector(usable, bestLocal);
        }
        if (topo.points.size() == 1U) {
            return center + Math::RotateVector(usable, topo.points[0]);
        }
        if (topo.points.size() == 2U) {
            const Math::Vector3 cp = ClosestPointOnSegment(topo.points[0], topo.points[1], local);
            return center + Math::RotateVector(usable, cp);
        }
        Math::Vector3 bestLocal = topo.points[0];
        float bestDistSq = std::numeric_limits<float>::infinity();
        for (std::size_t i = 2U; i < topo.points.size(); ++i) {
            const Math::Vector3 cand =
                ClosestPointOnTriangle(local, topo.points[0], topo.points[i - 1U], topo.points[i]);
            const float d2 = Math::LengthSquared(cand - local);
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                bestLocal = cand;
            }
        }
        return center + Math::RotateVector(usable, bestLocal);
    }
    case ColliderShapeType::Compound: {
        std::optional<Math::Vector3> bestWorld;
        float bestDistSq = std::numeric_limits<float>::infinity();
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            const ColliderComponent childCollider = CompoundChildToCollider(child);
            const Math::Vector3 childCenter =
                center + Math::RotateVector(usable, child.localPosition);
            const Math::Quaternion childRotation = Math::Multiply(usable, UsableRotation(child.localRotation));
            const std::optional<Math::Vector3> cand =
                ClosestPoint(childCollider, childCenter, childRotation, point);
            if (!cand.has_value()) {
                continue;
            }
            const float d2 = Math::LengthSquared(*cand - point);
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                bestWorld = cand;
            }
        }
        return bestWorld;
    }
    case ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (!ComputeHeightfieldHeightRange(collider.heightfield, minY, maxY)) {
            return std::nullopt;
        }
        const Math::Vector3 local = ToLocal(center, usable, point);
        const auto& hf = collider.heightfield;
        Math::Vector3 bestLocal{};
        float bestDistSq = std::numeric_limits<float>::infinity();
        for (std::uint32_t row = 0U; row + 1U < hf.rows; ++row) {
            for (std::uint32_t col = 0U; col + 1U < hf.columns; ++col) {
                const Math::Vector3 v00 = HeightfieldVertex(hf, col, row);
                const Math::Vector3 v10 = HeightfieldVertex(hf, col + 1U, row);
                const Math::Vector3 v01 = HeightfieldVertex(hf, col, row + 1U);
                const Math::Vector3 v11 = HeightfieldVertex(hf, col + 1U, row + 1U);
                const Math::Vector3 c0 = ClosestPointOnTriangle(local, v00, v01, v10);
                const float d0 = Math::LengthSquared(c0 - local);
                if (d0 < bestDistSq) {
                    bestDistSq = d0;
                    bestLocal = c0;
                }
                const Math::Vector3 c1 = ClosestPointOnTriangle(local, v10, v01, v11);
                const float d1 = Math::LengthSquared(c1 - local);
                if (d1 < bestDistSq) {
                    bestDistSq = d1;
                    bestLocal = c1;
                }
            }
        }
        if (!std::isfinite(bestDistSq)) {
            return std::nullopt;
        }
        return center + Math::RotateVector(usable, bestLocal);
    }
    case ColliderShapeType::Box: {
        const Math::Vector3 local = ToLocal(center, usable, point);
        const Math::Vector3 clamped{
            std::clamp(local.x, -collider.halfExtents.x, collider.halfExtents.x),
            std::clamp(local.y, -collider.halfExtents.y, collider.halfExtents.y),
            std::clamp(local.z, -collider.halfExtents.z, collider.halfExtents.z),
        };
        return center + Math::RotateVector(usable, clamped);
    }
    }
    return std::nullopt;
}

std::optional<Math::RayHit> Collider3D::IntersectRay(const ColliderComponent& collider,
                                                     const Math::Vector3& center,
                                                     const Math::Quaternion& rotation,
                                                     const Math::Ray& ray,
                                                     const float maxDistance) noexcept {
    if (!IsParticipating(collider) || !Math::IsFinite(center) || !Math::IsFinite(ray.origin) ||
        !Math::IsFinite(ray.direction) || !std::isfinite(maxDistance) || maxDistance < 0.0F) {
        return std::nullopt;
    }
    const Math::Quaternion usable = UsableRotation(rotation);
    Math::Quaternion inverse{};
    if (!Math::TryInverse(usable, inverse)) {
        inverse = {};
    }
    switch (collider.shapeType) {
    case ColliderShapeType::Sphere:
        return RaySphere(ray, center, collider.radius, maxDistance);
    case ColliderShapeType::Capsule: {
        Math::Vector3 start{};
        Math::Vector3 end{};
        if (!CapsuleSegment(collider, center, usable, start, end)) {
            return std::nullopt;
        }
        if (ContainsPoint(collider, center, usable, ray.origin)) {
            return Math::RayHit{0.0F, {}};
        }
        return RayCapsule(ray, start, end, collider.radius, maxDistance);
    }
    case ColliderShapeType::Cylinder: {
        const Math::Ray localRay{ToLocal(center, usable, ray.origin),
                                 Math::RotateVector(inverse, ray.direction)};
        const std::optional<Math::RayHit> localHit =
            RayLocalCylinder(localRay, collider.radius, collider.height * 0.5F, maxDistance);
        if (!localHit.has_value()) {
            return std::nullopt;
        }
        return Math::RayHit{localHit->distance, Math::RotateVector(usable, localHit->normal)};
    }
    case ColliderShapeType::ConvexHull: {
        const Math::Ray localRay{ToLocal(center, usable, ray.origin),
                                 Math::RotateVector(inverse, ray.direction)};
        const ConvexHullTopology topo = BuildConvexHullTopology(collider.convexPoints);
        if (!topo.validSolid) {
            return std::nullopt;
        }
        float tEnter = 0.0F;
        float tExit = maxDistance;
        Math::Vector3 enterNormal{};
        bool hitBoundary = false;
        for (const HullFace& face : topo.faces) {
            const float dist = Math::Dot(face.normal, localRay.origin - topo.points[face.a]);
            const float denom = Math::Dot(face.normal, localRay.direction);
            if (std::fabs(denom) <= 1.0e-7F) {
                if (dist > 1.0e-5F) {
                    return std::nullopt;
                }
                continue;
            }
            const float t = -dist / denom;
            if (denom < 0.0F) {
                if (t > tEnter) {
                    tEnter = t;
                    enterNormal = face.normal;
                    hitBoundary = true;
                }
            } else {
                tExit = std::min(tExit, t);
            }
            if (tEnter > tExit) {
                return std::nullopt;
            }
        }
        if (!hitBoundary) {
            // Origin is inside or touching the solid convex hull.
            return Math::RayHit{0.0F, {}};
        }
        if (tEnter > maxDistance) {
            return std::nullopt;
        }
        return Math::RayHit{tEnter, Math::RotateVector(usable, enterNormal)};
    }
    case ColliderShapeType::Compound: {
        std::optional<Math::RayHit> best;
        for (const CompoundChildCollider& child : collider.compoundChildren) {
            const ColliderComponent childCollider = CompoundChildToCollider(child);
            const Math::Vector3 childCenter =
                center + Math::RotateVector(usable, child.localPosition);
            const Math::Quaternion childRotation = Math::Multiply(usable, UsableRotation(child.localRotation));
            const std::optional<Math::RayHit> hit =
                IntersectRay(childCollider, childCenter, childRotation, ray, maxDistance);
            if (!hit.has_value()) {
                continue;
            }
            if (!best.has_value() || hit->distance < best->distance) {
                best = hit;
            }
        }
        return best;
    }
    case ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (!ComputeHeightfieldHeightRange(collider.heightfield, minY, maxY)) {
            return std::nullopt;
        }
        const Math::Ray localRay{ToLocal(center, usable, ray.origin),
                                 Math::RotateVector(inverse, ray.direction)};
        const auto& hf = collider.heightfield;
        const float halfX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
        const float halfZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
        const Math::Aabb localAabb{Math::Vector3{-halfX, minY - 1.0e-4F, -halfZ},
                                   Math::Vector3{halfX, maxY + 1.0e-4F, halfZ}};
        if (!Math::IntersectRay(localRay, localAabb, maxDistance).has_value()) {
            return std::nullopt;
        }
        std::optional<Math::RayHit> best;
        float currentMaxDist = maxDistance;
        for (std::uint32_t row = 0U; row + 1U < hf.rows; ++row) {
            for (std::uint32_t col = 0U; col + 1U < hf.columns; ++col) {
                const Math::Vector3 v00 = HeightfieldVertex(hf, col, row);
                const Math::Vector3 v10 = HeightfieldVertex(hf, col + 1U, row);
                const Math::Vector3 v01 = HeightfieldVertex(hf, col, row + 1U);
                const Math::Vector3 v11 = HeightfieldVertex(hf, col + 1U, row + 1U);
                const float cellMinY = std::min({v00.y, v10.y, v01.y, v11.y}) - 1.0e-4F;
                const float cellMaxY = std::max({v00.y, v10.y, v01.y, v11.y}) + 1.0e-4F;
                const Math::Aabb cellAabb{Math::Vector3{v00.x, cellMinY, v00.z},
                                          Math::Vector3{v11.x, cellMaxY, v11.z}};
                if (!Math::IntersectRay(localRay, cellAabb, currentMaxDist).has_value()) {
                    continue;
                }
                if (const std::optional<Math::RayHit> h0 =
                        IntersectRayTriangle(localRay, v00, v01, v10, currentMaxDist);
                    h0.has_value()) {
                    best = h0;
                    currentMaxDist = h0->distance;
                }
                if (const std::optional<Math::RayHit> h1 =
                        IntersectRayTriangle(localRay, v10, v01, v11, currentMaxDist);
                    h1.has_value()) {
                    best = h1;
                    currentMaxDist = h1->distance;
                }
            }
        }
        if (!best.has_value()) {
            return std::nullopt;
        }
        return Math::RayHit{best->distance, Math::RotateVector(usable, best->normal)};
    }
    case ColliderShapeType::Box: {
        const Math::Ray localRay{ToLocal(center, usable, ray.origin),
                                 Math::RotateVector(inverse, ray.direction)};
        const std::optional<Math::RayHit> localHit = Math::IntersectRay(
            localRay, Math::Aabb::FromCenterExtents({}, collider.halfExtents), maxDistance);
        if (!localHit.has_value()) {
            return std::nullopt;
        }
        return Math::RayHit{localHit->distance, Math::RotateVector(usable, localHit->normal)};
    }
    }
    return std::nullopt;
}

} // namespace AE::Scene
