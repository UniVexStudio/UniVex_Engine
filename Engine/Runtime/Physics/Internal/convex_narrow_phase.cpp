// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "convex_narrow_phase.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "collider_world_aabb_cache.h"
#include "scalar.h"
#include "shape_narrow_phase.h"

namespace AE::Physics::Detail {
namespace {

constexpr float kGjkEpsilon = 1.0e-5F;
constexpr float kHeightfieldPrismSkirt = 1.0F;
constexpr std::size_t kMaxGjkIterations = 64U;
constexpr std::size_t kMaxEpaVertices = 128U;
constexpr std::size_t kMaxEpaFaces = 256U;
constexpr std::size_t kMaxEpaIterations = 64U;

[[nodiscard]] Math::Quaternion SafeNormalizeRotation(const Math::Quaternion& q) noexcept {
    Math::Quaternion out{};
    if (Math::TryNormalize(q, out)) {
        return out;
    }
    return {};
}

[[nodiscard]] Math::Vector3 SafeNormalizeOr(const Math::Vector3& v,
                                            const Math::Vector3& fallback) noexcept {
    const float lenSq = Math::LengthSquared(v);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12F) {
        return fallback;
    }
    return v * (1.0F / std::sqrt(lenSq));
}

[[nodiscard]] Math::Vector3 VecMin(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

[[nodiscard]] Math::Vector3 VecMax(const Math::Vector3& a, const Math::Vector3& b) noexcept {
    return Math::Vector3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

[[nodiscard]] ConvexSupportShape MakeBoxSupportShape(const Math::Vector3& center,
                                                     const Math::Vector3& halfExtents,
                                                     const Math::Quaternion& rotation) noexcept {
    ConvexSupportShape shape{};
    shape.kind = ConvexPrimitiveKind::Box;
    shape.center = center;
    shape.rotation = SafeNormalizeRotation(rotation);
    shape.halfExtents = halfExtents;
    return shape;
}

[[nodiscard]] bool ComputeHeightfieldBounds(const Scene::HeightfieldColliderData& hf,
                                            float& outMinY, float& outMaxY) noexcept {
    if (hf.columns < 2U || hf.rows < 2U ||
        hf.columns > Scene::kMaximumColliderHeightfieldDimension ||
        hf.rows > Scene::kMaximumColliderHeightfieldDimension ||
        !std::isfinite(hf.cellSizeX) || !(hf.cellSizeX > 0.0F) ||
        !std::isfinite(hf.cellSizeZ) || !(hf.cellSizeZ > 0.0F)) {
        return false;
    }
    const std::size_t expected =
        static_cast<std::size_t>(hf.columns) * static_cast<std::size_t>(hf.rows);
    if (hf.heights.size() != expected) {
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

[[nodiscard]] Math::Vector3 HeightfieldWorldVertex(const ColliderWorldAabb& hfCollider,
                                                   const std::uint32_t col,
                                                   const std::uint32_t row) noexcept {
    const auto& hf = hfCollider.shapeHeightfield;
    const float halfSpanX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
    const float halfSpanZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
    const Math::Vector3 local{
        static_cast<float>(col) * hf.cellSizeX - halfSpanX,
        hf.heights[static_cast<std::size_t>(row) * static_cast<std::size_t>(hf.columns) + col],
        static_cast<float>(row) * hf.cellSizeZ - halfSpanZ,
    };
    return hfCollider.GetShapeOrigin() +
           Math::RotateVector(SafeNormalizeRotation(hfCollider.shapeRotation), local);
}

[[nodiscard]] ConvexSupportShape MakeTrianglePrismShape(const Math::Vector3& w0,
                                                        const Math::Vector3& w1,
                                                        const Math::Vector3& w2,
                                                        const Math::Vector3& worldUp) noexcept {
    ConvexSupportShape prism{};
    prism.kind = ConvexPrimitiveKind::TrianglePrism;
    const Math::Vector3 drop = worldUp * kHeightfieldPrismSkirt;
    prism.prismVertices = {w0, w1, w2, w0 - drop, w1 - drop, w2 - drop};
    prism.center = (w0 + w1 + w2) * (1.0F / 3.0F);
    return prism;
}

struct SupportVertex final {
    Math::Vector3 point{};
    Math::Vector3 pointA{};
    Math::Vector3 pointB{};
};

[[nodiscard]] SupportVertex ComputeMinkowskiSupport(const ConvexSupportShape& first,
                                                   const ConvexSupportShape& second,
                                                   const Math::Vector3& direction) noexcept {
    const Math::Vector3 pA = SupportPoint(first, direction);
    const Math::Vector3 pB = SupportPoint(second, -direction);
    return SupportVertex{pA - pB, pA, pB};
}

void ClosestPointTriangleWeights(const Math::Vector3& a, const Math::Vector3& b,
                                 const Math::Vector3& c, float& outU, float& outV,
                                 float& outW) noexcept {
    const Math::Vector3 ab = b - a;
    const Math::Vector3 ac = c - a;
    const Math::Vector3 ap = -a;

    const float d1 = Math::Dot(ab, ap);
    const float d2 = Math::Dot(ac, ap);
    if (d1 <= 0.0F && d2 <= 0.0F) {
        outU = 1.0F;
        outV = 0.0F;
        outW = 0.0F;
        return;
    }

    const Math::Vector3 bp = -b;
    const float d3 = Math::Dot(ab, bp);
    const float d4 = Math::Dot(ac, bp);
    if (d3 >= 0.0F && d4 <= d3) {
        outU = 0.0F;
        outV = 1.0F;
        outW = 0.0F;
        return;
    }

    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F) {
        const float denom = d1 - d3;
        const float v = std::fabs(denom) > 1.0e-12F ? (d1 / denom) : 0.0F;
        outU = 1.0F - v;
        outV = v;
        outW = 0.0F;
        return;
    }

    const Math::Vector3 cp = -c;
    const float d5 = Math::Dot(ab, cp);
    const float d6 = Math::Dot(ac, cp);
    if (d6 >= 0.0F && d5 <= d6) {
        outU = 0.0F;
        outV = 0.0F;
        outW = 1.0F;
        return;
    }

    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F) {
        const float denom = d2 - d6;
        const float w = std::fabs(denom) > 1.0e-12F ? (d2 / denom) : 0.0F;
        outU = 1.0F - w;
        outV = 0.0F;
        outW = w;
        return;
    }

    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0F && (d4 - d3) >= 0.0F && (d5 - d6) >= 0.0F) {
        const float denom = (d4 - d3) + (d5 - d6);
        const float w = std::fabs(denom) > 1.0e-12F ? ((d4 - d3) / denom) : 0.0F;
        outU = 0.0F;
        outV = 1.0F - w;
        outW = w;
        return;
    }

    const float denom = va + vb + vc;
    if (!(denom > 1.0e-12F)) {
        outU = 1.0F / 3.0F;
        outV = 1.0F / 3.0F;
        outW = 1.0F / 3.0F;
        return;
    }
    const float invDenom = 1.0F / denom;
    outV = vb * invDenom;
    outW = vc * invDenom;
    outU = 1.0F - outV - outW;
}

[[nodiscard]] bool PointOutsideTrianglePlane(const Math::Vector3& p, const Math::Vector3& a,
                                             const Math::Vector3& b, const Math::Vector3& c,
                                             const Math::Vector3& referenceOpposite) noexcept {
    const Math::Vector3 n = Math::Cross(b - a, c - a);
    const float signP = Math::Dot(p - a, n);
    const float signRef = Math::Dot(referenceOpposite - a, n);
    return signP * signRef < 0.0F;
}

struct GjkSimplex final {
    std::array<SupportVertex, 4U> vertices{};
    std::array<float, 4U> weights{};
    std::size_t count = 0U;
};

[[nodiscard]] Math::Vector3 ReduceSimplexToOriginClosest(GjkSimplex& simplex,
                                                         bool& outOriginInside) noexcept {
    outOriginInside = false;
    if (simplex.count == 1U) {
        simplex.weights[0] = 1.0F;
        return simplex.vertices[0].point;
    }

    if (simplex.count == 2U) {
        const Math::Vector3& a = simplex.vertices[0].point;
        const Math::Vector3& b = simplex.vertices[1].point;
        const Math::Vector3 ab = b - a;
        const float lenSq = Math::LengthSquared(ab);
        if (lenSq <= 1.0e-12F) {
            simplex.count = 1U;
            simplex.weights[0] = 1.0F;
            return a;
        }
        const float t = std::clamp(Math::Dot(-a, ab) / lenSq, 0.0F, 1.0F);
        if (t <= 0.0F) {
            simplex.count = 1U;
            simplex.weights[0] = 1.0F;
            return a;
        }
        if (t >= 1.0F) {
            simplex.vertices[0] = simplex.vertices[1];
            simplex.count = 1U;
            simplex.weights[0] = 1.0F;
            return b;
        }
        simplex.weights[0] = 1.0F - t;
        simplex.weights[1] = t;
        return a + ab * t;
    }

    if (simplex.count == 3U) {
        float u = 0.0F;
        float v = 0.0F;
        float w = 0.0F;
        ClosestPointTriangleWeights(simplex.vertices[0].point, simplex.vertices[1].point,
                                    simplex.vertices[2].point, u, v, w);
        const Math::Vector3 closest = simplex.vertices[0].point * u +
                                      simplex.vertices[1].point * v +
                                      simplex.vertices[2].point * w;
        std::size_t newCount = 0U;
        const std::array<float, 3U> rawWeights{u, v, w};
        const std::array<SupportVertex, 3U> rawVerts{simplex.vertices[0], simplex.vertices[1],
                                                     simplex.vertices[2]};
        for (std::size_t i = 0U; i < 3U; ++i) {
            if (rawWeights[i] > 1.0e-6F) {
                simplex.vertices[newCount] = rawVerts[i];
                simplex.weights[newCount] = rawWeights[i];
                ++newCount;
            }
        }
        if (newCount == 0U) {
            simplex.count = 1U;
            simplex.weights[0] = 1.0F;
            return simplex.vertices[0].point;
        }
        simplex.count = newCount;
        return closest;
    }

    // 4-simplex (tetrahedron)
    const Math::Vector3& a = simplex.vertices[0].point;
    const Math::Vector3& b = simplex.vertices[1].point;
    const Math::Vector3& c = simplex.vertices[2].point;
    const Math::Vector3& d = simplex.vertices[3].point;

    const std::array<std::array<std::size_t, 4U>, 4U> faceIndices{{
        {{0U, 1U, 2U, 3U}},
        {{0U, 2U, 3U, 1U}},
        {{0U, 3U, 1U, 2U}},
        {{1U, 2U, 3U, 0U}},
    }};

    bool anyOutside = false;
    float bestDistSq = std::numeric_limits<float>::infinity();
    GjkSimplex bestSimplex = simplex;
    Math::Vector3 bestClosest{};

    for (const auto& idx : faceIndices) {
        if (!PointOutsideTrianglePlane({}, simplex.vertices[idx[0]].point,
                                       simplex.vertices[idx[1]].point,
                                       simplex.vertices[idx[2]].point,
                                       simplex.vertices[idx[3]].point)) {
            continue;
        }
        anyOutside = true;
        GjkSimplex sub{};
        sub.vertices[0] = simplex.vertices[idx[0]];
        sub.vertices[1] = simplex.vertices[idx[1]];
        sub.vertices[2] = simplex.vertices[idx[2]];
        sub.count = 3U;
        bool unused = false;
        const Math::Vector3 cand = ReduceSimplexToOriginClosest(sub, unused);
        const float distSq = Math::LengthSquared(cand);
        if (distSq < bestDistSq) {
            bestDistSq = distSq;
            bestClosest = cand;
            bestSimplex = sub;
        }
    }

    if (!anyOutside) {
        // Compute degenerate tetrahedron check: if volume is near zero, solve via faces anyway.
        const float signedVol = Math::Dot(b - a, Math::Cross(c - a, d - a));
        if (std::fabs(signedVol) > 1.0e-10F) {
            outOriginInside = true;
            return {};
        }
        for (const auto& idx : faceIndices) {
            GjkSimplex sub{};
            sub.vertices[0] = simplex.vertices[idx[0]];
            sub.vertices[1] = simplex.vertices[idx[1]];
            sub.vertices[2] = simplex.vertices[idx[2]];
            sub.count = 3U;
            bool unused = false;
            const Math::Vector3 cand = ReduceSimplexToOriginClosest(sub, unused);
            const float distSq = Math::LengthSquared(cand);
            if (distSq < bestDistSq) {
                bestDistSq = distSq;
                bestClosest = cand;
                bestSimplex = sub;
            }
        }
    }

    simplex = bestSimplex;
    return bestClosest;
}

[[nodiscard]] bool RunGjkInternal(const ConvexSupportShape& first, const ConvexSupportShape& second,
                                  const bool stopOnSeparatingPlane, GjkSimplex& outSimplex,
                                  Math::Vector3& outClosestPoint, bool& outIntersecting) noexcept {
    outIntersecting = false;
    Math::Vector3 dir = second.center - first.center;
    if (Math::LengthSquared(dir) <= 1.0e-10F) {
        dir = Math::Vector3{1.0F, 0.0F, 0.0F};
    } else {
        dir = SafeNormalizeOr(dir, Math::Vector3{1.0F, 0.0F, 0.0F});
    }

    outSimplex = {};
    outSimplex.vertices[0] = ComputeMinkowskiSupport(first, second, dir);
    outSimplex.weights[0] = 1.0F;
    outSimplex.count = 1U;
    outClosestPoint = outSimplex.vertices[0].point;

    for (std::size_t iter = 0U; iter < kMaxGjkIterations; ++iter) {
        const float closestLenSq = Math::LengthSquared(outClosestPoint);
        if (closestLenSq <= 1.0e-10F) {
            outIntersecting = true;
            outClosestPoint = {};
            return true;
        }

        const Math::Vector3 searchDir = -outClosestPoint * (1.0F / std::sqrt(closestLenSq));
        const SupportVertex next = ComputeMinkowskiSupport(first, second, searchDir);
        const float nextAlongSearch = Math::Dot(next.point, searchDir);

        if (stopOnSeparatingPlane && nextAlongSearch < 0.0F) {
            outIntersecting = false;
            return true;
        }

        const float currentAlongSearch = Math::Dot(outClosestPoint, searchDir);
        const float tolerance = kGjkEpsilon * std::max(1.0F, std::sqrt(closestLenSq));
        if (nextAlongSearch - currentAlongSearch <= tolerance) {
            outIntersecting = false;
            return true;
        }

        bool duplicate = false;
        for (std::size_t i = 0U; i < outSimplex.count; ++i) {
            if (Math::LengthSquared(next.point - outSimplex.vertices[i].point) <= 1.0e-10F) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            outIntersecting = false;
            return true;
        }

        outSimplex.vertices[outSimplex.count] = next;
        ++outSimplex.count;

        bool inside = false;
        outClosestPoint = ReduceSimplexToOriginClosest(outSimplex, inside);
        if (inside) {
            outIntersecting = true;
            outClosestPoint = {};
            return true;
        }
    }

    outIntersecting = false;
    return true;
}

[[nodiscard]] bool BuildInitialEpaTetrahedron(const ConvexSupportShape& first,
                                              const ConvexSupportShape& second,
                                              GjkSimplex& simplex) noexcept {
    static constexpr std::array<Math::Vector3, 6U> kAxes{{
        {1.0F, 0.0F, 0.0F},
        {-1.0F, 0.0F, 0.0F},
        {0.0F, 1.0F, 0.0F},
        {0.0F, -1.0F, 0.0F},
        {0.0F, 0.0F, 1.0F},
        {0.0F, 0.0F, -1.0F},
    }};

    const auto hasVertex = [&simplex](const Math::Vector3& pt) {
        for (std::size_t i = 0U; i < simplex.count; ++i) {
            if (Math::LengthSquared(simplex.vertices[i].point - pt) <= 1.0e-9F) {
                return true;
            }
        }
        return false;
    };

    if (simplex.count == 0U) {
        simplex.vertices[0] = ComputeMinkowskiSupport(first, second, kAxes[0]);
        simplex.count = 1U;
    }

    if (simplex.count == 1U) {
        for (const Math::Vector3& axis : kAxes) {
            const SupportVertex cand = ComputeMinkowskiSupport(first, second, axis);
            if (Math::LengthSquared(cand.point - simplex.vertices[0].point) > 1.0e-8F) {
                simplex.vertices[1] = cand;
                simplex.count = 2U;
                break;
            }
        }
        if (simplex.count < 2U) {
            return false;
        }
    }

    if (simplex.count == 2U) {
        const Math::Vector3 edge = simplex.vertices[1].point - simplex.vertices[0].point;
        for (const Math::Vector3& axis : kAxes) {
            const Math::Vector3 ortho = Math::Cross(edge, axis);
            if (Math::LengthSquared(ortho) <= 1.0e-9F) {
                continue;
            }
            const Math::Vector3 dir = SafeNormalizeOr(ortho, axis);
            for (const float sign : {1.0F, -1.0F}) {
                const SupportVertex cand = ComputeMinkowskiSupport(first, second, dir * sign);
                const Math::Vector3 area =
                    Math::Cross(edge, cand.point - simplex.vertices[0].point);
                if (!hasVertex(cand.point) && Math::LengthSquared(area) > 1.0e-9F) {
                    simplex.vertices[2] = cand;
                    simplex.count = 3U;
                    break;
                }
            }
            if (simplex.count == 3U) {
                break;
            }
        }
        if (simplex.count < 3U) {
            return false;
        }
    }

    if (simplex.count == 3U) {
        const Math::Vector3 normal =
            Math::Cross(simplex.vertices[1].point - simplex.vertices[0].point,
                        simplex.vertices[2].point - simplex.vertices[0].point);
        if (Math::LengthSquared(normal) <= 1.0e-12F) {
            return false;
        }
        const Math::Vector3 dir = SafeNormalizeOr(normal, kAxes[1]);
        for (const float sign : {1.0F, -1.0F}) {
            const SupportVertex cand = ComputeMinkowskiSupport(first, second, dir * sign);
            const float vol = std::fabs(Math::Dot(cand.point - simplex.vertices[0].point, dir));
            if (!hasVertex(cand.point) && vol > 1.0e-6F) {
                simplex.vertices[3] = cand;
                simplex.count = 4U;
                break;
            }
        }
        if (simplex.count < 4U) {
            return false;
        }
    }

    const Math::Vector3& p0 = simplex.vertices[0].point;
    const Math::Vector3& p1 = simplex.vertices[1].point;
    const Math::Vector3& p2 = simplex.vertices[2].point;
    const Math::Vector3& p3 = simplex.vertices[3].point;
    return std::fabs(Math::Dot(p1 - p0, Math::Cross(p2 - p0, p3 - p0))) > 1.0e-10F;
}

struct EpaFace final {
    std::uint16_t a = 0U;
    std::uint16_t b = 0U;
    std::uint16_t c = 0U;
    Math::Vector3 normal{};
    float distance = 0.0F;
};

[[nodiscard]] bool MakeOutwardEpaFace(std::span<const SupportVertex> verts, std::uint16_t ia,
                                      std::uint16_t ib, std::uint16_t ic,
                                      const Math::Vector3& interiorPoint,
                                      EpaFace& outFace) noexcept {
    const Math::Vector3& a = verts[ia].point;
    const Math::Vector3& b = verts[ib].point;
    const Math::Vector3& c = verts[ic].point;
    Math::Vector3 cross = Math::Cross(b - a, c - a);
    const float lenSq = Math::LengthSquared(cross);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-14F) {
        return false;
    }
    Math::Vector3 normal = cross * (1.0F / std::sqrt(lenSq));
    if (Math::Dot(normal, a - interiorPoint) < 0.0F) {
        std::swap(ib, ic);
        normal = -normal;
    }
    const float dist = Math::Dot(normal, verts[ia].point);
    if (!std::isfinite(dist)) {
        return false;
    }
    outFace = EpaFace{ia, ib, ic, normal, dist};
    return true;
}

[[nodiscard]] std::optional<Math::RayHit> IntersectRayUnitBoxLocal(
    const Math::Ray& localRay, const Math::Vector3& halfExtents, const float maxDistance) noexcept {
    return Math::IntersectRay(localRay, Math::Aabb::FromCenterExtents({}, halfExtents), maxDistance);
}

[[nodiscard]] std::optional<Math::RayHit> IntersectRayCylinderLocal(
    const Math::Ray& localRay, const float radius, const float halfHeight,
    const float maxDistance) noexcept {
    if (!(radius > 0.0F) || !(halfHeight > 0.0F)) {
        return std::nullopt;
    }
    const double px = static_cast<double>(localRay.origin.x);
    const double py = static_cast<double>(localRay.origin.y);
    const double pz = static_cast<double>(localRay.origin.z);
    const double r = static_cast<double>(radius);
    const double h = static_cast<double>(halfHeight);
    if (px * px + pz * pz <= r * r && std::fabs(py) <= h) {
        return Math::RayHit{0.0F, {}};
    }

    std::optional<Math::RayHit> best;
    const auto consider = [&best, maxDistance](const double t, const Math::Vector3& n) {
        if (!std::isfinite(t) || t < 0.0 || t > static_cast<double>(maxDistance)) {
            return;
        }
        const float tf = static_cast<float>(t);
        if (!best.has_value() || tf < best->distance) {
            best = Math::RayHit{tf, n};
        }
    };

    const double dx = static_cast<double>(localRay.direction.x);
    const double dy = static_cast<double>(localRay.direction.y);
    const double dz = static_cast<double>(localRay.direction.z);
    const double a = dx * dx + dz * dz;
    if (a > 1.0e-12) {
        const double b = 2.0 * (px * dx + pz * dz);
        const double c = px * px + pz * pz - r * r;
        const double disc = b * b - 4.0 * a * c;
        if (disc >= 0.0) {
            const double root = std::sqrt(disc);
            for (const double t : {(-b - root) / (2.0 * a), (-b + root) / (2.0 * a)}) {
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

[[nodiscard]] std::optional<Math::RayHit> IntersectRayTriangleDoubleSided(
    const Math::Ray& ray, const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c,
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
    Math::Vector3 n = Math::Cross(e1, e2);
    const float lenSq = Math::LengthSquared(n);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12F) {
        return std::nullopt;
    }
    n = n * (1.0F / std::sqrt(lenSq));
    if (Math::Dot(n, ray.direction) > 0.0F) {
        n = -n;
    }
    return Math::RayHit{t, n};
}

[[nodiscard]] Math::Aabb ComputeConvexShapeWorldAabb(const ConvexSupportShape& shape) noexcept {
    switch (shape.kind) {
    case ConvexPrimitiveKind::Sphere:
        return Math::Aabb::FromCenterExtents(shape.center,
                                             Math::Vector3{shape.radius, shape.radius, shape.radius});
    case ConvexPrimitiveKind::Capsule: {
        const Math::Vector3 minS = VecMin(shape.segmentStart, shape.segmentEnd);
        const Math::Vector3 maxS = VecMax(shape.segmentStart, shape.segmentEnd);
        const Math::Vector3 r{shape.radius, shape.radius, shape.radius};
        return Math::Aabb{minS - r, maxS + r};
    }
    case ConvexPrimitiveKind::Box: {
        const Math::Quaternion r = SafeNormalizeRotation(shape.rotation);
        const Math::Vector3 x = Math::RotateVector(r, Math::Vector3{shape.halfExtents.x, 0.0F, 0.0F});
        const Math::Vector3 y = Math::RotateVector(r, Math::Vector3{0.0F, shape.halfExtents.y, 0.0F});
        const Math::Vector3 z = Math::RotateVector(r, Math::Vector3{0.0F, 0.0F, shape.halfExtents.z});
        const Math::Vector3 e{
            std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x),
            std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y),
            std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z),
        };
        return Math::Aabb::FromCenterExtents(shape.center, e);
    }
    case ConvexPrimitiveKind::Cylinder: {
        const Math::Quaternion r = SafeNormalizeRotation(shape.rotation);
        const Math::Vector3 axis = Math::RotateVector(r, Math::Vector3{0.0F, 1.0F, 0.0F});
        const float halfH = shape.height * 0.5F;
        const float rx = std::sqrt(std::max(0.0F, 1.0F - axis.x * axis.x));
        const float ry = std::sqrt(std::max(0.0F, 1.0F - axis.y * axis.y));
        const float rz = std::sqrt(std::max(0.0F, 1.0F - axis.z * axis.z));
        const Math::Vector3 e{
            halfH * std::fabs(axis.x) + shape.radius * rx,
            halfH * std::fabs(axis.y) + shape.radius * ry,
            halfH * std::fabs(axis.z) + shape.radius * rz,
        };
        return Math::Aabb::FromCenterExtents(shape.center, e);
    }
    case ConvexPrimitiveKind::ConvexHull: {
        Math::Vector3 minP{std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::infinity()};
        Math::Vector3 maxP{-std::numeric_limits<float>::infinity(),
                           -std::numeric_limits<float>::infinity(),
                           -std::numeric_limits<float>::infinity()};
        const Math::Quaternion r = SafeNormalizeRotation(shape.rotation);
        for (const Math::Vector3& lp : shape.hullPoints) {
            const Math::Vector3 wp = shape.center + Math::RotateVector(r, lp);
            minP = VecMin(minP, wp);
            maxP = VecMax(maxP, wp);
        }
        return Math::Aabb{minP, maxP};
    }
    case ConvexPrimitiveKind::TrianglePrism: {
        Math::Vector3 minP = shape.prismVertices[0];
        Math::Vector3 maxP = shape.prismVertices[0];
        for (std::size_t i = 1U; i < shape.prismVertices.size(); ++i) {
            minP = VecMin(minP, shape.prismVertices[i]);
            maxP = VecMax(maxP, shape.prismVertices[i]);
        }
        return Math::Aabb{minP, maxP};
    }
    }
    return Math::Aabb{};
}

[[nodiscard]] bool ComputeHeightfieldCellRangeForAabb(const ColliderWorldAabb& hfCollider,
                                                      const Math::Aabb& opponentWorldAabb,
                                                      std::uint32_t& outColMin,
                                                      std::uint32_t& outColMax,
                                                      std::uint32_t& outRowMin,
                                                      std::uint32_t& outRowMax) noexcept {
    float minY = 0.0F;
    float maxY = 0.0F;
    if (!ComputeHeightfieldBounds(hfCollider.shapeHeightfield, minY, maxY)) {
        return false;
    }
    const auto& hf = hfCollider.shapeHeightfield;
    const Math::Quaternion rot = SafeNormalizeRotation(hfCollider.shapeRotation);
    Math::Quaternion invRot{};
    if (!Math::TryInverse(rot, invRot)) {
        invRot = {};
    }
    const Math::Vector3 origin = hfCollider.GetShapeOrigin();
    Math::Vector3 localMin{std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::infinity()};
    Math::Vector3 localMax{-std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity()};
    for (int corner = 0; corner < 8; ++corner) {
        const Math::Vector3 worldCorner{
            (corner & 1) ? opponentWorldAabb.max.x : opponentWorldAabb.min.x,
            (corner & 2) ? opponentWorldAabb.max.y : opponentWorldAabb.min.y,
            (corner & 4) ? opponentWorldAabb.max.z : opponentWorldAabb.min.z,
        };
        const Math::Vector3 localCorner = Math::RotateVector(invRot, worldCorner - origin);
        localMin = VecMin(localMin, localCorner);
        localMax = VecMax(localMax, localCorner);
    }
    if (localMax.y < minY - kHeightfieldPrismSkirt || localMin.y > maxY + 1.0e-3F) {
        return false;
    }
    const float halfSpanX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
    const float halfSpanZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
    if (localMax.x < -halfSpanX - 1.0e-3F || localMin.x > halfSpanX + 1.0e-3F ||
        localMax.z < -halfSpanZ - 1.0e-3F || localMin.z > halfSpanZ + 1.0e-3F) {
        return false;
    }
    const int cMin = static_cast<int>(std::floor((localMin.x + halfSpanX) / hf.cellSizeX));
    const int cMax = static_cast<int>(std::floor((localMax.x + halfSpanX) / hf.cellSizeX));
    const int rMin = static_cast<int>(std::floor((localMin.z + halfSpanZ) / hf.cellSizeZ));
    const int rMax = static_cast<int>(std::floor((localMax.z + halfSpanZ) / hf.cellSizeZ));

    const int maxCol = static_cast<int>(hf.columns) - 2;
    const int maxRow = static_cast<int>(hf.rows) - 2;
    outColMin = static_cast<std::uint32_t>(std::clamp(cMin, 0, maxCol));
    outColMax = static_cast<std::uint32_t>(std::clamp(cMax, 0, maxCol));
    outRowMin = static_cast<std::uint32_t>(std::clamp(rMin, 0, maxRow));
    outRowMax = static_cast<std::uint32_t>(std::clamp(rMax, 0, maxRow));
    return outColMin <= outColMax && outRowMin <= outRowMax;
}

[[nodiscard]] std::optional<EpaContact> ComputePrimitivePairEpa(
    const ConvexSupportShape& first, const ConvexSupportShape& second) noexcept {
    // Use existing exact fast-path formulas for basic primitive pairs where available.
    if (first.kind == ConvexPrimitiveKind::Sphere && second.kind == ConvexPrimitiveKind::Sphere) {
        const auto pen =
            ComputeSphereSpherePenetration(first.center, first.radius, second.center, second.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        return EpaContact{pen->axis, pen->depth, first.center + pen->axis * first.radius,
                          second.center - pen->axis * second.radius};
    }
    if (first.kind == ConvexPrimitiveKind::Sphere && second.kind == ConvexPrimitiveKind::Box) {
        const auto pen = ComputeSphereOrientedBoxPenetration(second.center, second.halfExtents,
                                                             second.rotation, first.center, first.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptA = first.center + pen->axis * first.radius;
        const Math::Vector3 ptB = ptA - pen->axis * pen->depth;
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Box && second.kind == ConvexPrimitiveKind::Sphere) {
        const auto pen = ComputeSphereOrientedBoxPenetration(first.center, first.halfExtents,
                                                             first.rotation, second.center, second.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 normal = -pen->axis;
        const Math::Vector3 ptB = second.center - normal * second.radius;
        const Math::Vector3 ptA = ptB + normal * pen->depth;
        return EpaContact{normal, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Sphere && second.kind == ConvexPrimitiveKind::Cylinder) {
        const auto pen = ComputeSphereCylinderPenetration(
            first.center, first.radius, second.center, second.radius, second.height, second.rotation);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptA = first.center + pen->axis * first.radius;
        const Math::Vector3 ptB = ptA - pen->axis * pen->depth;
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Cylinder && second.kind == ConvexPrimitiveKind::Sphere) {
        const auto pen = ComputeSphereCylinderPenetration(
            second.center, second.radius, first.center, first.radius, first.height, first.rotation);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 normal = -pen->axis;
        const Math::Vector3 ptB = second.center - normal * second.radius;
        const Math::Vector3 ptA = ptB + normal * pen->depth;
        return EpaContact{normal, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Capsule && second.kind == ConvexPrimitiveKind::Sphere) {
        const auto pen = ComputeCapsuleSpherePenetration(first.segmentStart, first.segmentEnd,
                                                         first.radius, second.center, second.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptB = second.center - pen->axis * second.radius;
        const Math::Vector3 ptA = ptB + pen->axis * pen->depth;
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Sphere && second.kind == ConvexPrimitiveKind::Capsule) {
        const auto pen = ComputeCapsuleSpherePenetration(second.segmentStart, second.segmentEnd,
                                                         second.radius, first.center, first.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 normal = -pen->axis;
        const Math::Vector3 ptA = first.center + normal * first.radius;
        const Math::Vector3 ptB = ptA - normal * pen->depth;
        return EpaContact{normal, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Capsule && second.kind == ConvexPrimitiveKind::Capsule) {
        const auto pen = ComputeCapsuleCapsulePenetration(
            first.segmentStart, first.segmentEnd, first.radius, second.segmentStart,
            second.segmentEnd, second.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptA = SupportPoint(first, pen->axis);
        const Math::Vector3 ptB = SupportPoint(second, -pen->axis);
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Capsule && second.kind == ConvexPrimitiveKind::Box) {
        const auto pen = ComputeCapsuleOrientedBoxPenetration(
            second.center, second.halfExtents, second.rotation, first.segmentStart,
            first.segmentEnd, first.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptA = SupportPoint(first, pen->axis);
        const Math::Vector3 ptB = ptA - pen->axis * pen->depth;
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Box && second.kind == ConvexPrimitiveKind::Capsule) {
        const auto pen = ComputeCapsuleOrientedBoxPenetration(
            first.center, first.halfExtents, first.rotation, second.segmentStart,
            second.segmentEnd, second.radius);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 normal = -pen->axis;
        const Math::Vector3 ptB = SupportPoint(second, -normal);
        const Math::Vector3 ptA = ptB + normal * pen->depth;
        return EpaContact{normal, pen->depth, ptA, ptB};
    }
    if (first.kind == ConvexPrimitiveKind::Box && second.kind == ConvexPrimitiveKind::Box) {
        const auto pen = ComputeOrientedBoxOrientedBoxPenetration(
            first.center, first.halfExtents, first.rotation, second.center, second.halfExtents,
            second.rotation);
        if (!pen.has_value()) {
            return std::nullopt;
        }
        const Math::Vector3 ptA = SupportPoint(first, pen->axis);
        const Math::Vector3 ptB = SupportPoint(second, -pen->axis);
        return EpaContact{pen->axis, pen->depth, ptA, ptB};
    }

    return ComputeGjkEpaPenetration(first, second);
}

[[nodiscard]] std::optional<EpaContact> TestConvexVsHeightfieldTriangle(
    const ConvexSupportShape& shape, const Math::Vector3& w0, const Math::Vector3& w1,
    const Math::Vector3& w2, const Math::Vector3& worldUp, const bool allowEdgeTilt) noexcept {
    Math::Vector3 triNormal = Math::Cross(w1 - w0, w2 - w0);
    const float triLenSq = Math::LengthSquared(triNormal);
    if (!std::isfinite(triLenSq) || triLenSq <= 1.0e-12F) {
        return std::nullopt;
    }
    triNormal = triNormal * (1.0F / std::sqrt(triLenSq));
    if (Math::Dot(triNormal, worldUp) < 0.0F) {
        triNormal = -triNormal;
    }

    const ConvexSupportShape prism = MakeTrianglePrismShape(w0, w1, w2, worldUp);
    std::optional<EpaContact> contact = ComputeGjkEpaPenetration(prism, shape);
    if (!contact.has_value() || !(contact->depth > 0.0F)) {
        return std::nullopt;
    }

    // Reject hits whose minimum separation points through the bottom skirt (shape sitting deeply
    // below terrain bottom unless approaching top face).
    if (Math::Dot(contact->normal, triNormal) <= -0.15F) {
        return std::nullopt;
    }

    // Suppress internal diagonal/grid seam kicks when normal aligns weakly with triNormal on flat/smooth cells.
    if (!allowEdgeTilt && Math::Dot(contact->normal, triNormal) < 0.99F) {
        const Math::Vector3 lowestOnShape = SupportPoint(shape, -triNormal);
        const float topDepth = -Math::Dot(lowestOnShape - w0, triNormal);
        if (topDepth > 0.0F && topDepth <= kHeightfieldPrismSkirt * 0.75F) {
            contact->normal = triNormal;
            contact->depth = topDepth;
            contact->pointOnSecond = lowestOnShape;
            contact->pointOnFirst = lowestOnShape + triNormal * topDepth;
        }
    }
    return contact;
}

[[nodiscard]] std::optional<Math::Penetration> ComputeConvexVsHeightfieldPenetration(
    const ColliderWorldAabb& hfCollider, const ConvexSupportShape& second,
    const Math::Aabb& secondWorldAabb) noexcept {
    std::uint32_t colMin = 0U;
    std::uint32_t colMax = 0U;
    std::uint32_t rowMin = 0U;
    std::uint32_t rowMax = 0U;
    if (!ComputeHeightfieldCellRangeForAabb(hfCollider, secondWorldAabb, colMin, colMax, rowMin,
                                            rowMax)) {
        return std::nullopt;
    }

    const Math::Vector3 worldUp =
        Math::RotateVector(SafeNormalizeRotation(hfCollider.shapeRotation), {0.0F, 1.0F, 0.0F});
    const auto& hf = hfCollider.shapeHeightfield;
    std::optional<Math::Penetration> deepest;

    for (std::uint32_t row = rowMin; row <= rowMax; ++row) {
        for (std::uint32_t col = colMin; col <= colMax; ++col) {
            const Math::Vector3 v00 = HeightfieldWorldVertex(hfCollider, col, row);
            const Math::Vector3 v10 = HeightfieldWorldVertex(hfCollider, col + 1U, row);
            const Math::Vector3 v01 = HeightfieldWorldVertex(hfCollider, col, row + 1U);
            const Math::Vector3 v11 = HeightfieldWorldVertex(hfCollider, col + 1U, row + 1U);
            const bool exterior =
                (col == 0U || col == hf.columns - 2U || row == 0U || row == hf.rows - 2U);

            if (const auto hit0 = TestConvexVsHeightfieldTriangle(second, v00, v01, v10, worldUp,
                                                                 exterior);
                hit0.has_value()) {
                if (!deepest.has_value() || hit0->depth > deepest->depth) {
                    deepest = Math::Penetration{hit0->normal, hit0->depth};
                }
            }
            if (const auto hit1 = TestConvexVsHeightfieldTriangle(second, v10, v01, v11, worldUp,
                                                                 exterior);
                hit1.has_value()) {
                if (!deepest.has_value() || hit1->depth > deepest->depth) {
                    deepest = Math::Penetration{hit1->normal, hit1->depth};
                }
            }
        }
    }
    return deepest;
}

} // namespace

ConvexSupportShape MakeConvexSupportShape(const ColliderWorldAabb& collider) noexcept {
    ConvexSupportShape shape{};
    shape.center = collider.GetShapeOrigin();
    shape.rotation = SafeNormalizeRotation(collider.shapeRotation);
    shape.halfExtents = collider.shapeHalfExtents;
    shape.radius = collider.shapeRadius;
    shape.height = collider.shapeHeight;
    shape.segmentStart = collider.shapeSegmentStart;
    shape.segmentEnd = collider.shapeSegmentEnd;
    shape.hullPoints = collider.shapeConvexPoints;
    switch (collider.shapeType) {
    case Scene::ColliderShapeType::Sphere:
        shape.kind = ConvexPrimitiveKind::Sphere;
        break;
    case Scene::ColliderShapeType::Capsule:
        shape.kind = ConvexPrimitiveKind::Capsule;
        break;
    case Scene::ColliderShapeType::Box:
        shape.kind = ConvexPrimitiveKind::Box;
        break;
    case Scene::ColliderShapeType::Cylinder:
        shape.kind = ConvexPrimitiveKind::Cylinder;
        break;
    case Scene::ColliderShapeType::ConvexHull:
        shape.kind = ConvexPrimitiveKind::ConvexHull;
        break;
    case Scene::ColliderShapeType::Compound:
    case Scene::ColliderShapeType::Heightfield:
        shape.kind = ConvexPrimitiveKind::Box;
        break;
    }
    return shape;
}

ConvexSupportShape MakeCompoundChildSupportShape(const Scene::CompoundChildCollider& child,
                                                 const Math::Vector3& parentOrigin,
                                                 const Math::Quaternion& parentRotation) noexcept {
    const Math::Quaternion usableParent = SafeNormalizeRotation(parentRotation);
    const Math::Quaternion usableChild = SafeNormalizeRotation(child.localRotation);
    const Math::Quaternion worldRot = Math::Multiply(usableParent, usableChild);
    const Math::Vector3 worldCenter =
        parentOrigin + Math::RotateVector(usableParent, child.localPosition);

    ConvexSupportShape shape{};
    shape.center = worldCenter;
    shape.rotation = worldRot;
    shape.halfExtents = child.halfExtents;
    shape.radius = child.radius;
    shape.height = child.height;
    switch (child.shapeType) {
    case Scene::ColliderShapeType::Sphere:
        shape.kind = ConvexPrimitiveKind::Sphere;
        shape.halfExtents = {child.radius, child.radius, child.radius};
        break;
    case Scene::ColliderShapeType::Capsule: {
        shape.kind = ConvexPrimitiveKind::Capsule;
        const float half = std::max(0.0F, child.height * 0.5F - child.radius);
        const Math::Vector3 axisOffset = Math::RotateVector(worldRot, Math::Vector3{0.0F, half, 0.0F});
        shape.segmentStart = worldCenter - axisOffset;
        shape.segmentEnd = worldCenter + axisOffset;
        break;
    }
    case Scene::ColliderShapeType::Cylinder: {
        shape.kind = ConvexPrimitiveKind::Cylinder;
        const float half = std::max(0.0F, child.height * 0.5F);
        const Math::Vector3 axisOffset = Math::RotateVector(worldRot, Math::Vector3{0.0F, half, 0.0F});
        shape.segmentStart = worldCenter - axisOffset;
        shape.segmentEnd = worldCenter + axisOffset;
        break;
    }
    case Scene::ColliderShapeType::Box:
    default:
        shape.kind = ConvexPrimitiveKind::Box;
        break;
    }
    return shape;
}

Math::Vector3 SupportPoint(const ConvexSupportShape& shape,
                           const Math::Vector3& worldDirection) noexcept {
    const Math::Vector3 dir = SafeNormalizeOr(worldDirection, Math::Vector3{1.0F, 0.0F, 0.0F});
    switch (shape.kind) {
    case ConvexPrimitiveKind::Sphere:
        return shape.center + dir * shape.radius;
    case ConvexPrimitiveKind::Capsule: {
        const Math::Vector3 base =
            Math::Dot(shape.segmentEnd - shape.segmentStart, dir) >= 0.0F ? shape.segmentEnd
                                                                         : shape.segmentStart;
        return base + dir * shape.radius;
    }
    case ConvexPrimitiveKind::Box: {
        const Math::Quaternion rot = SafeNormalizeRotation(shape.rotation);
        Math::Quaternion inv{};
        if (!Math::TryInverse(rot, inv)) {
            inv = {};
        }
        const Math::Vector3 localDir = Math::RotateVector(inv, dir);
        const Math::Vector3 localSupport{
            localDir.x >= 0.0F ? shape.halfExtents.x : -shape.halfExtents.x,
            localDir.y >= 0.0F ? shape.halfExtents.y : -shape.halfExtents.y,
            localDir.z >= 0.0F ? shape.halfExtents.z : -shape.halfExtents.z,
        };
        return shape.center + Math::RotateVector(rot, localSupport);
    }
    case ConvexPrimitiveKind::Cylinder: {
        const Math::Quaternion rot = SafeNormalizeRotation(shape.rotation);
        Math::Quaternion inv{};
        if (!Math::TryInverse(rot, inv)) {
            inv = {};
        }
        const Math::Vector3 localDir = Math::RotateVector(inv, dir);
        const float halfH = shape.height * 0.5F;
        Math::Vector3 localSupport{0.0F, localDir.y >= 0.0F ? halfH : -halfH, 0.0F};
        const float radialSq = localDir.x * localDir.x + localDir.z * localDir.z;
        if (radialSq > 1.0e-12F) {
            const float invRadial = shape.radius / std::sqrt(radialSq);
            localSupport.x = localDir.x * invRadial;
            localSupport.z = localDir.z * invRadial;
        }
        return shape.center + Math::RotateVector(rot, localSupport);
    }
    case ConvexPrimitiveKind::ConvexHull: {
        if (shape.hullPoints.empty()) {
            return shape.center;
        }
        const Math::Quaternion rot = SafeNormalizeRotation(shape.rotation);
        Math::Quaternion inv{};
        if (!Math::TryInverse(rot, inv)) {
            inv = {};
        }
        const Math::Vector3 localDir = Math::RotateVector(inv, dir);
        Math::Vector3 bestLocal = shape.hullPoints[0];
        float bestProj = Math::Dot(bestLocal, localDir);
        for (std::size_t i = 1U; i < shape.hullPoints.size(); ++i) {
            const float proj = Math::Dot(shape.hullPoints[i], localDir);
            if (proj > bestProj) {
                bestProj = proj;
                bestLocal = shape.hullPoints[i];
            }
        }
        return shape.center + Math::RotateVector(rot, bestLocal);
    }
    case ConvexPrimitiveKind::TrianglePrism: {
        Math::Vector3 best = shape.prismVertices[0];
        float bestProj = Math::Dot(best, dir);
        for (std::size_t i = 1U; i < shape.prismVertices.size(); ++i) {
            const float proj = Math::Dot(shape.prismVertices[i], dir);
            if (proj > bestProj) {
                bestProj = proj;
                best = shape.prismVertices[i];
            }
        }
        return best;
    }
    }
    return shape.center;
}

std::optional<Math::Penetration> ComputeSphereCylinderPenetration(
    const Math::Vector3& sphereCenter, const float sphereRadius, const Math::Vector3& cylinderCenter,
    const float cylinderRadius, const float cylinderHeight,
    const Math::Quaternion& cylinderRotation) noexcept {
    if (!Math::IsFinite(sphereCenter) || !Math::IsFinite(cylinderCenter) ||
        !std::isfinite(sphereRadius) || !(sphereRadius > 0.0F) ||
        !std::isfinite(cylinderRadius) || !(cylinderRadius > 0.0F) ||
        !std::isfinite(cylinderHeight) || !(cylinderHeight > 0.0F)) {
        return std::nullopt;
    }
    const Math::Quaternion rot = SafeNormalizeRotation(cylinderRotation);
    Math::Quaternion inv{};
    if (!Math::TryInverse(rot, inv)) {
        inv = {};
    }
    const Math::Vector3 localCenter = Math::RotateVector(inv, sphereCenter - cylinderCenter);
    const float halfH = cylinderHeight * 0.5F;
    const float radialSq = localCenter.x * localCenter.x + localCenter.z * localCenter.z;
    const float radial = std::sqrt(radialSq);

    const bool insideRadial = radial <= cylinderRadius;
    const bool insideAxial = std::fabs(localCenter.y) <= halfH;

    Math::Vector3 localNormal{}; // cylinder -> sphere
    float depth = 0.0F;

    if (insideRadial && insideAxial) {
        const float axialPen = halfH - std::fabs(localCenter.y) + sphereRadius;
        const float radialPen = cylinderRadius - radial + sphereRadius;
        if (axialPen <= radialPen) {
            localNormal = Math::Vector3{0.0F, localCenter.y >= 0.0F ? 1.0F : -1.0F, 0.0F};
            depth = axialPen;
        } else if (radial > 1.0e-6F) {
            localNormal = Math::Vector3{localCenter.x / radial, 0.0F, localCenter.z / radial};
            depth = radialPen;
        } else {
            localNormal = Math::Vector3{1.0F, 0.0F, 0.0F};
            depth = radialPen;
        }
    } else {
        const float clampedY = std::clamp(localCenter.y, -halfH, halfH);
        Math::Vector3 closest{localCenter.x, clampedY, localCenter.z};
        if (radial > cylinderRadius) {
            const float scale = cylinderRadius / radial;
            closest.x = localCenter.x * scale;
            closest.z = localCenter.z * scale;
        }
        const Math::Vector3 delta = localCenter - closest;
        const float distSq = Math::LengthSquared(delta);
        if (!(distSq < sphereRadius * sphereRadius)) {
            return std::nullopt;
        }
        const float dist = std::sqrt(distSq);
        if (dist > 1.0e-6F) {
            localNormal = delta * (1.0F / dist);
        } else {
            localNormal = SafeNormalizeOr(localCenter, Math::Vector3{0.0F, 1.0F, 0.0F});
        }
        depth = sphereRadius - dist;
    }

    if (!(depth > 0.0F)) {
        return std::nullopt;
    }
    // Convention: return axis pointing from Sphere (`first`) toward Cylinder (`second`).
    const Math::Vector3 worldSphereToCyl = -Math::RotateVector(rot, localNormal);
    return Math::Penetration{SafeNormalizeOr(worldSphereToCyl, Math::Vector3{1.0F, 0.0F, 0.0F}),
                             depth};
}

GjkClosestResult GjkIntersectOrDistance(const ConvexSupportShape& first,
                                        const ConvexSupportShape& second,
                                        const bool computeWitnessWhenDisjoint) noexcept {
    GjkSimplex simplex{};
    Math::Vector3 closest{};
    bool intersecting = false;
    static_cast<void>(
        RunGjkInternal(first, second, !computeWitnessWhenDisjoint, simplex, closest, intersecting));

    GjkClosestResult result{};
    result.intersecting = intersecting;
    if (intersecting) {
        result.distance = 0.0F;
        return result;
    }
    if (!computeWitnessWhenDisjoint) {
        return result;
    }

    Math::Vector3 pA{};
    Math::Vector3 pB{};
    for (std::size_t i = 0U; i < simplex.count; ++i) {
        pA += simplex.vertices[i].pointA * simplex.weights[i];
        pB += simplex.vertices[i].pointB * simplex.weights[i];
    }
    const Math::Vector3 aToB = pB - pA;
    const float dist = Math::Length(aToB);
    result.distance = dist;
    result.pointA = pA;
    result.pointB = pB;
    result.normal = dist > 1.0e-7F ? (aToB * (1.0F / dist))
                                   : SafeNormalizeOr(-closest, Math::Vector3{1.0F, 0.0F, 0.0F});
    return result;
}

std::optional<EpaContact> ComputeGjkEpaPenetration(const ConvexSupportShape& first,
                                                   const ConvexSupportShape& second) noexcept {
    GjkSimplex simplex{};
    Math::Vector3 closest{};
    bool intersecting = false;
    static_cast<void>(RunGjkInternal(first, second, true, simplex, closest, intersecting));
    if (!intersecting) {
        return std::nullopt;
    }

    if (!BuildInitialEpaTetrahedron(first, second, simplex)) {
        return std::nullopt;
    }

    std::array<SupportVertex, kMaxEpaVertices> vertices{};
    std::array<EpaFace, kMaxEpaFaces> faces{};
    std::size_t vertexCount = 4U;
    std::size_t faceCount = 0U;

    for (std::size_t i = 0U; i < 4U; ++i) {
        vertices[i] = simplex.vertices[i];
    }
    const Math::Vector3 interior =
        (vertices[0].point + vertices[1].point + vertices[2].point + vertices[3].point) * 0.25F;

    const auto addInitialFace = [&](std::uint16_t a, std::uint16_t b, std::uint16_t c) {
        EpaFace f{};
        if (MakeOutwardEpaFace(std::span<const SupportVertex>(vertices.data(), vertexCount), a, b,
                               c, interior, f)) {
            faces[faceCount++] = f;
        }
    };
    addInitialFace(0U, 1U, 2U);
    addInitialFace(0U, 1U, 3U);
    addInitialFace(1U, 2U, 3U);
    addInitialFace(2U, 0U, 3U);
    if (faceCount < 4U) {
        return std::nullopt;
    }

    struct EdgePair final {
        std::uint16_t a = 0U;
        std::uint16_t b = 0U;
    };

    std::size_t bestFaceIdx = 0U;
    for (std::size_t iter = 0U; iter < kMaxEpaIterations; ++iter) {
        bestFaceIdx = 0U;
        float bestDist = faces[0].distance;
        for (std::size_t f = 1U; f < faceCount; ++f) {
            if (faces[f].distance < bestDist) {
                bestDist = faces[f].distance;
                bestFaceIdx = f;
            }
        }

        const EpaFace closestFace = faces[bestFaceIdx];
        const SupportVertex nextVert = ComputeMinkowskiSupport(first, second, closestFace.normal);
        const float nextDist = Math::Dot(nextVert.point, closestFace.normal);
        const float tol = 1.0e-4F * std::max(1.0F, std::fabs(closestFace.distance));
        if (nextDist - closestFace.distance <= tol || vertexCount >= kMaxEpaVertices) {
            break;
        }

        bool duplicate = false;
        for (std::size_t i = 0U; i < vertexCount; ++i) {
            if (Math::LengthSquared(nextVert.point - vertices[i].point) <= 1.0e-10F) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            break;
        }

        const std::uint16_t newVertIdx = static_cast<std::uint16_t>(vertexCount);
        vertices[vertexCount++] = nextVert;

        std::array<EdgePair, kMaxEpaFaces * 3U> edges{};
        std::size_t edgeCount = 0U;
        std::size_t keptFaceCount = 0U;

        const auto addHorizonEdge = [&](std::uint16_t ea, std::uint16_t eb) {
            for (std::size_t k = 0U; k < edgeCount; ++k) {
                if (edges[k].a == eb && edges[k].b == ea) {
                    edges[k] = edges[--edgeCount];
                    return;
                }
            }
            if (edgeCount < edges.size()) {
                edges[edgeCount++] = EdgePair{ea, eb};
            }
        };

        for (std::size_t f = 0U; f < faceCount; ++f) {
            const EpaFace& face = faces[f];
            if (Math::Dot(face.normal, nextVert.point - vertices[face.a].point) > 1.0e-5F) {
                addHorizonEdge(face.a, face.b);
                addHorizonEdge(face.b, face.c);
                addHorizonEdge(face.c, face.a);
            } else {
                faces[keptFaceCount++] = face;
            }
        }
        faceCount = keptFaceCount;

        if (edgeCount == 0U || faceCount + edgeCount > kMaxEpaFaces) {
            break;
        }

        for (std::size_t e = 0U; e < edgeCount; ++e) {
            EpaFace newFace{};
            if (MakeOutwardEpaFace(std::span<const SupportVertex>(vertices.data(), vertexCount),
                                   edges[e].a, edges[e].b, newVertIdx, interior, newFace)) {
                faces[faceCount++] = newFace;
            }
        }
        if (faceCount == 0U) {
            return std::nullopt;
        }
    }

    bestFaceIdx = 0U;
    for (std::size_t f = 1U; f < faceCount; ++f) {
        if (faces[f].distance < faces[bestFaceIdx].distance) {
            bestFaceIdx = f;
        }
    }
    const EpaFace& finalFace = faces[bestFaceIdx];
    if (!(finalFace.distance > 1.0e-6F) || !Math::IsFinite(finalFace.normal)) {
        return std::nullopt;
    }

    float u = 0.0F;
    float v = 0.0F;
    float w = 0.0F;
    ClosestPointTriangleWeights(vertices[finalFace.a].point, vertices[finalFace.b].point,
                                vertices[finalFace.c].point, u, v, w);
    const Math::Vector3 pointOnFirst = vertices[finalFace.a].pointA * u +
                                       vertices[finalFace.b].pointA * v +
                                       vertices[finalFace.c].pointA * w;
    const Math::Vector3 pointOnSecond = vertices[finalFace.a].pointB * u +
                                        vertices[finalFace.b].pointB * v +
                                        vertices[finalFace.c].pointB * w;
    return EpaContact{SafeNormalizeOr(finalFace.normal, Math::Vector3{1.0F, 0.0F, 0.0F}),
                      finalFace.distance, pointOnFirst, pointOnSecond};
}

std::optional<Math::Penetration> ComputeColliderPairPenetration(
    const ColliderWorldAabb& first, const ColliderWorldAabb& second) noexcept {
    // Handle Compound on either or both sides cleanly.
    if (first.shapeType == Scene::ColliderShapeType::Compound) {
        const Math::Vector3 origin = first.GetShapeOrigin();
        const Math::Quaternion rot = SafeNormalizeRotation(first.shapeRotation);
        std::optional<Math::Penetration> deepest;
        for (const Scene::CompoundChildCollider& child : first.shapeCompoundChildren) {
            const ConvexSupportShape childShape = MakeCompoundChildSupportShape(child, origin, rot);
            if (second.shapeType == Scene::ColliderShapeType::Compound) {
                const Math::Vector3 secondOrigin = second.GetShapeOrigin();
                const Math::Quaternion secondRot = SafeNormalizeRotation(second.shapeRotation);
                for (const Scene::CompoundChildCollider& secondChild : second.shapeCompoundChildren) {
                    const ConvexSupportShape secondChildShape =
                        MakeCompoundChildSupportShape(secondChild, secondOrigin, secondRot);
                    if (const auto contact = ComputePrimitivePairEpa(childShape, secondChildShape);
                        contact.has_value()) {
                        if (!deepest.has_value() || contact->depth > deepest->depth) {
                            deepest = Math::Penetration{contact->normal, contact->depth};
                        }
                    }
                }
            } else if (second.shapeType == Scene::ColliderShapeType::Heightfield) {
                if (const auto pen = ComputeConvexVsHeightfieldPenetration(
                        second, childShape, ComputeConvexShapeWorldAabb(childShape));
                    pen.has_value()) {
                    const Math::Penetration oriented{-pen->axis, pen->depth};
                    if (!deepest.has_value() || oriented.depth > deepest->depth) {
                        deepest = oriented;
                    }
                }
            } else {
                const ConvexSupportShape secondShape = MakeConvexSupportShape(second);
                if (const auto contact = ComputePrimitivePairEpa(childShape, secondShape);
                    contact.has_value()) {
                    if (!deepest.has_value() || contact->depth > deepest->depth) {
                        deepest = Math::Penetration{contact->normal, contact->depth};
                    }
                }
            }
        }
        return deepest;
    }

    if (second.shapeType == Scene::ColliderShapeType::Compound) {
        const std::optional<Math::Penetration> swapped =
            ComputeColliderPairPenetration(second, first);
        if (!swapped.has_value()) {
            return std::nullopt;
        }
        return Math::Penetration{-swapped->axis, swapped->depth};
    }

    if (first.shapeType == Scene::ColliderShapeType::Heightfield &&
        second.shapeType == Scene::ColliderShapeType::Heightfield) {
        return std::nullopt;
    }
    if (first.shapeType == Scene::ColliderShapeType::Heightfield) {
        return ComputeConvexVsHeightfieldPenetration(first, MakeConvexSupportShape(second),
                                                     second.worldAabb);
    }
    if (second.shapeType == Scene::ColliderShapeType::Heightfield) {
        const std::optional<Math::Penetration> swapped = ComputeConvexVsHeightfieldPenetration(
            second, MakeConvexSupportShape(first), first.worldAabb);
        if (!swapped.has_value()) {
            return std::nullopt;
        }
        return Math::Penetration{-swapped->axis, swapped->depth};
    }

    const ConvexSupportShape firstShape = MakeConvexSupportShape(first);
    const ConvexSupportShape secondShape = MakeConvexSupportShape(second);
    const std::optional<EpaContact> contact = ComputePrimitivePairEpa(firstShape, secondShape);
    if (!contact.has_value()) {
        return std::nullopt;
    }
    return Math::Penetration{contact->normal, contact->depth};
}

std::optional<Math::RayHit> SweepConvexShapes(const Math::Ray& ray,
                                              const ConvexSupportShape& movingShape,
                                              const ConvexSupportShape& targetShape,
                                              const float maxDistance) noexcept {
    if (!Math::IsFinite(ray.origin) || !Math::IsFinite(ray.direction) ||
        !std::isfinite(maxDistance) || maxDistance < 0.0F) {
        return std::nullopt;
    }
    const float dirLenSq = Math::LengthSquared(ray.direction);
    if (!std::isfinite(dirLenSq) || dirLenSq <= 1.0e-12F) {
        return std::nullopt;
    }
    const Math::Vector3 unitDir = ray.direction * (1.0F / std::sqrt(dirLenSq));
    const Math::Vector3 deltaOffset = movingShape.center - ray.origin;

    const auto shapeAtDistance = [&](const float t) noexcept {
        ConvexSupportShape shifted = movingShape;
        const Math::Vector3 disp = ray.origin + ray.direction * t - movingShape.center;
        shifted.center = movingShape.center + disp;
        shifted.segmentStart += disp;
        shifted.segmentEnd += disp;
        for (Math::Vector3& pv : shifted.prismVertices) {
            pv += disp;
        }
        return shifted;
    };

    float t = 0.0F;
    float prevT = 0.0F;
    Math::Vector3 lastSeparatingNormal{};
    constexpr float kHitEpsilon = 1.0e-5F;
    for (std::size_t iter = 0U; iter < 64U; ++iter) {
        const ConvexSupportShape moved = shapeAtDistance(t);
        const GjkClosestResult gjk = GjkIntersectOrDistance(moved, targetShape, true);
        if (!gjk.intersecting && Math::LengthSquared(gjk.normal) > 1.0e-8F) {
            lastSeparatingNormal = gjk.normal;
        }
        if (gjk.intersecting || gjk.distance <= kHitEpsilon) {
            if (iter == 0U && gjk.intersecting) {
                return Math::RayHit{0.0F, {}};
            }
            float hitT = t;
            if (gjk.intersecting && iter > 0U) {
                float low = prevT;
                float high = t;
                for (int b = 0; b < 10; ++b) {
                    const float mid = 0.5F * (low + high);
                    const ConvexSupportShape probeShape = shapeAtDistance(mid);
                    const GjkClosestResult probe = GjkIntersectOrDistance(probeShape, targetShape, true);
                    if (probe.intersecting) {
                        high = mid;
                    } else {
                        low = mid;
                        if (Math::LengthSquared(probe.normal) > 1.0e-8F) {
                            lastSeparatingNormal = probe.normal;
                        }
                    }
                }
                hitT = low;
            }
            const Math::Vector3 hitNormal =
                Math::LengthSquared(lastSeparatingNormal) > 1.0e-8F
                    ? -lastSeparatingNormal
                    : SafeNormalizeOr(-unitDir, Math::Vector3{0.0F, 1.0F, 0.0F});
            return Math::RayHit{std::min(hitT, maxDistance), hitNormal};
        }

        // `gjk.normal` points from `moved` -> `target`, separating the two convex sets.
        const float closingRate = Math::Dot(ray.direction, gjk.normal);
        if (closingRate <= 1.0e-6F) {
            return std::nullopt;
        }
        prevT = t;
        const float advance = std::max(kHitEpsilon * 0.5F, gjk.distance / closingRate);
        t += advance;
        if (!std::isfinite(t) || t > maxDistance) {
            return std::nullopt;
        }
    }
    (void)deltaOffset;
    return std::nullopt;
}

std::optional<Math::RayHit> IntersectRayColliderEntry(const Math::Ray& ray,
                                                      const ColliderWorldAabb& collider,
                                                      const float maxDistance) noexcept {
    if (!Math::IntersectRay(ray, collider.worldAabb, maxDistance).has_value()) {
        return std::nullopt;
    }
    switch (collider.shapeType) {
    case Scene::ColliderShapeType::Sphere:
        return IntersectRaySphere(ray, Math::Sphere{collider.GetShapeOrigin(), collider.shapeRadius},
                                  maxDistance);
    case Scene::ColliderShapeType::Capsule:
        return IntersectRayCapsule(ray, collider.shapeSegmentStart, collider.shapeSegmentEnd,
                                   collider.shapeRadius, maxDistance);
    case Scene::ColliderShapeType::Box:
        return IntersectRayOrientedBox(
            ray,
            Math::OrientedBox{collider.GetShapeOrigin(), collider.shapeHalfExtents,
                              collider.shapeRotation},
            maxDistance);
    case Scene::ColliderShapeType::Cylinder: {
        const Math::Quaternion rot = SafeNormalizeRotation(collider.shapeRotation);
        Math::Quaternion inv{};
        if (!Math::TryInverse(rot, inv)) {
            inv = {};
        }
        const Math::Ray localRay{Math::RotateVector(inv, ray.origin - collider.GetShapeOrigin()),
                                 Math::RotateVector(inv, ray.direction)};
        const std::optional<Math::RayHit> localHit = IntersectRayCylinderLocal(
            localRay, collider.shapeRadius, collider.shapeHeight * 0.5F, maxDistance);
        if (!localHit.has_value()) {
            return std::nullopt;
        }
        return Math::RayHit{localHit->distance, Math::RotateVector(rot, localHit->normal)};
    }
    case Scene::ColliderShapeType::ConvexHull: {
        const ConvexSupportShape target = MakeConvexSupportShape(collider);
        ConvexSupportShape pointRay{};
        pointRay.kind = ConvexPrimitiveKind::Sphere;
        pointRay.center = ray.origin;
        pointRay.radius = 0.0F;
        return SweepConvexShapes(ray, pointRay, target, maxDistance);
    }
    case Scene::ColliderShapeType::Compound: {
        const Math::Vector3 origin = collider.GetShapeOrigin();
        const Math::Quaternion rot = SafeNormalizeRotation(collider.shapeRotation);
        std::optional<Math::RayHit> best;
        float currentMax = maxDistance;
        for (const Scene::CompoundChildCollider& child : collider.shapeCompoundChildren) {
            const Math::Quaternion childRot =
                Math::Multiply(rot, SafeNormalizeRotation(child.localRotation));
            const Math::Vector3 childOrigin = origin + Math::RotateVector(rot, child.localPosition);
            std::optional<Math::RayHit> hit;
            switch (child.shapeType) {
            case Scene::ColliderShapeType::Sphere:
                hit = IntersectRaySphere(ray, Math::Sphere{childOrigin, child.radius}, currentMax);
                break;
            case Scene::ColliderShapeType::Capsule: {
                const float half = std::max(0.0F, child.height * 0.5F - child.radius);
                const Math::Vector3 offset = Math::RotateVector(childRot, {0.0F, half, 0.0F});
                hit = IntersectRayCapsule(ray, childOrigin - offset, childOrigin + offset,
                                          child.radius, currentMax);
                break;
            }
            case Scene::ColliderShapeType::Cylinder: {
                Math::Quaternion inv{};
                if (!Math::TryInverse(childRot, inv)) {
                    inv = {};
                }
                const Math::Ray localRay{Math::RotateVector(inv, ray.origin - childOrigin),
                                         Math::RotateVector(inv, ray.direction)};
                hit = IntersectRayCylinderLocal(localRay, child.radius, child.height * 0.5F,
                                                currentMax);
                if (hit.has_value()) {
                    hit->normal = Math::RotateVector(childRot, hit->normal);
                }
                break;
            }
            case Scene::ColliderShapeType::Box:
            default:
                hit = IntersectRayOrientedBox(
                    ray, Math::OrientedBox{childOrigin, child.halfExtents, childRot}, currentMax);
                break;
            }
            if (hit.has_value() && (!best.has_value() || hit->distance < best->distance)) {
                best = hit;
                currentMax = hit->distance;
            }
        }
        return best;
    }
    case Scene::ColliderShapeType::Heightfield: {
        float minY = 0.0F;
        float maxY = 0.0F;
        if (!ComputeHeightfieldBounds(collider.shapeHeightfield, minY, maxY)) {
            return std::nullopt;
        }
        const Math::Quaternion rot = SafeNormalizeRotation(collider.shapeRotation);
        Math::Quaternion inv{};
        if (!Math::TryInverse(rot, inv)) {
            inv = {};
        }
        const Math::Ray localRay{Math::RotateVector(inv, ray.origin - collider.GetShapeOrigin()),
                                 Math::RotateVector(inv, ray.direction)};
        const auto& hf = collider.shapeHeightfield;
        const float halfSpanX = 0.5F * static_cast<float>(hf.columns - 1U) * hf.cellSizeX;
        const float halfSpanZ = 0.5F * static_cast<float>(hf.rows - 1U) * hf.cellSizeZ;
        const Math::Aabb localAabb{Math::Vector3{-halfSpanX, minY - 1.0e-4F, -halfSpanZ},
                                   Math::Vector3{halfSpanX, maxY + 1.0e-4F, halfSpanZ}};
        if (!IntersectRayUnitBoxLocal(localRay, (localAabb.max - localAabb.min) * 0.5F, maxDistance)
                 .has_value()) {
            // Shift check around localAabb center
            Math::Ray shifted = localRay;
            shifted.origin -= localAabb.GetCenter();
            if (!Math::IntersectRay(shifted,
                                    Math::Aabb::FromCenterExtents({}, localAabb.GetExtents()),
                                    maxDistance)
                     .has_value()) {
                return std::nullopt;
            }
        }

        std::optional<Math::RayHit> best;
        float currentMax = maxDistance;
        for (std::uint32_t row = 0U; row + 1U < hf.rows; ++row) {
            for (std::uint32_t col = 0U; col + 1U < hf.columns; ++col) {
                const float x0 = static_cast<float>(col) * hf.cellSizeX - halfSpanX;
                const float x1 = x0 + hf.cellSizeX;
                const float z0 = static_cast<float>(row) * hf.cellSizeZ - halfSpanZ;
                const float z1 = z0 + hf.cellSizeZ;
                const float y00 = hf.heights[static_cast<std::size_t>(row) * hf.columns + col];
                const float y10 = hf.heights[static_cast<std::size_t>(row) * hf.columns + col + 1U];
                const float y01 =
                    hf.heights[static_cast<std::size_t>(row + 1U) * hf.columns + col];
                const float y11 =
                    hf.heights[static_cast<std::size_t>(row + 1U) * hf.columns + col + 1U];
                const Math::Vector3 v00{x0, y00, z0};
                const Math::Vector3 v10{x1, y10, z0};
                const Math::Vector3 v01{x0, y01, z1};
                const Math::Vector3 v11{x1, y11, z1};
                const Math::Aabb cellAabb{
                    Math::Vector3{x0, std::min({y00, y10, y01, y11}) - 1.0e-4F, z0},
                    Math::Vector3{x1, std::max({y00, y10, y01, y11}) + 1.0e-4F, z1}};
                if (!Math::IntersectRay(localRay, cellAabb, currentMax).has_value()) {
                    continue;
                }
                if (const auto h0 =
                        IntersectRayTriangleDoubleSided(localRay, v00, v01, v10, currentMax);
                    h0.has_value()) {
                    best = h0;
                    currentMax = h0->distance;
                }
                if (const auto h1 =
                        IntersectRayTriangleDoubleSided(localRay, v10, v01, v11, currentMax);
                    h1.has_value()) {
                    best = h1;
                    currentMax = h1->distance;
                }
            }
        }
        if (!best.has_value()) {
            return std::nullopt;
        }
        return Math::RayHit{best->distance, Math::RotateVector(rot, best->normal)};
    }
    }
    return std::nullopt;
}

std::optional<Math::RayHit> SweepConvexVsCollider(const Math::Ray& ray,
                                                  const ConvexSupportShape& movingShape,
                                                  const ColliderWorldAabb& targetCollider,
                                                  const float maxDistance) noexcept {
    if (targetCollider.shapeType == Scene::ColliderShapeType::Compound) {
        const Math::Vector3 origin = targetCollider.GetShapeOrigin();
        const Math::Quaternion rot = SafeNormalizeRotation(targetCollider.shapeRotation);
        std::optional<Math::RayHit> best;
        float currentMax = maxDistance;
        for (const Scene::CompoundChildCollider& child : targetCollider.shapeCompoundChildren) {
            const ConvexSupportShape childShape = MakeCompoundChildSupportShape(child, origin, rot);
            const std::optional<Math::RayHit> hit =
                SweepConvexShapes(ray, movingShape, childShape, currentMax);
            if (hit.has_value() && (!best.has_value() || hit->distance < best->distance)) {
                best = hit;
                currentMax = hit->distance;
            }
        }
        return best;
    }

    if (targetCollider.shapeType == Scene::ColliderShapeType::Heightfield) {
        const Math::Aabb startAabb = ComputeConvexShapeWorldAabb(movingShape);
        const Math::Vector3 sweepDelta = ray.direction * maxDistance;
        const Math::Aabb endAabb{startAabb.min + sweepDelta, startAabb.max + sweepDelta};
        const Math::Aabb sweptAabb{VecMin(startAabb.min, endAabb.min),
                                   VecMax(startAabb.max, endAabb.max)};
        std::uint32_t colMin = 0U;
        std::uint32_t colMax = 0U;
        std::uint32_t rowMin = 0U;
        std::uint32_t rowMax = 0U;
        if (!ComputeHeightfieldCellRangeForAabb(targetCollider, sweptAabb, colMin, colMax, rowMin,
                                                rowMax)) {
            return std::nullopt;
        }
        const Math::Vector3 worldUp = Math::RotateVector(
            SafeNormalizeRotation(targetCollider.shapeRotation), {0.0F, 1.0F, 0.0F});
        std::optional<Math::RayHit> best;
        float currentMax = maxDistance;
        for (std::uint32_t row = rowMin; row <= rowMax; ++row) {
            for (std::uint32_t col = colMin; col <= colMax; ++col) {
                const Math::Vector3 v00 = HeightfieldWorldVertex(targetCollider, col, row);
                const Math::Vector3 v10 = HeightfieldWorldVertex(targetCollider, col + 1U, row);
                const Math::Vector3 v01 = HeightfieldWorldVertex(targetCollider, col, row + 1U);
                const Math::Vector3 v11 = HeightfieldWorldVertex(targetCollider, col + 1U, row + 1U);

                const ConvexSupportShape p0 = MakeTrianglePrismShape(v00, v01, v10, worldUp);
                if (const auto h0 = SweepConvexShapes(ray, movingShape, p0, currentMax);
                    h0.has_value() && (!best.has_value() || h0->distance < best->distance)) {
                    best = h0;
                    currentMax = h0->distance;
                }
                const ConvexSupportShape p1 = MakeTrianglePrismShape(v10, v01, v11, worldUp);
                if (const auto h1 = SweepConvexShapes(ray, movingShape, p1, currentMax);
                    h1.has_value() && (!best.has_value() || h1->distance < best->distance)) {
                    best = h1;
                    currentMax = h1->distance;
                }
            }
        }
        return best;
    }

    return SweepConvexShapes(ray, movingShape, MakeConvexSupportShape(targetCollider), maxDistance);
}

void AppendColliderPairManifolds(const ColliderWorldAabb& first, const ColliderWorldAabb& second,
                                 std::vector<ContactManifold>& outManifolds) {
    if (first.shapeType == Scene::ColliderShapeType::Compound) {
        const Math::Vector3 firstOrigin = first.GetShapeOrigin();
        const Math::Quaternion firstRot = SafeNormalizeRotation(first.shapeRotation);
        for (const Scene::CompoundChildCollider& child : first.shapeCompoundChildren) {
            const ConvexSupportShape childShape =
                MakeCompoundChildSupportShape(child, firstOrigin, firstRot);
            if (second.shapeType == Scene::ColliderShapeType::Compound) {
                const Math::Vector3 secondOrigin = second.GetShapeOrigin();
                const Math::Quaternion secondRot = SafeNormalizeRotation(second.shapeRotation);
                for (const Scene::CompoundChildCollider& secondChild :
                     second.shapeCompoundChildren) {
                    const ConvexSupportShape secondChildShape = MakeCompoundChildSupportShape(
                        secondChild, secondOrigin, secondRot);
                    if (const auto contact = ComputePrimitivePairEpa(childShape, secondChildShape);
                        contact.has_value()) {
                        outManifolds.push_back(BuildConvexContactManifold(
                            first.entity, childShape, second.entity, secondChildShape, *contact));
                    }
                }
            } else if (second.shapeType == Scene::ColliderShapeType::Heightfield) {
                std::uint32_t cMin = 0U, cMax = 0U, rMin = 0U, rMax = 0U;
                if (!ComputeHeightfieldCellRangeForAabb(second, ComputeConvexShapeWorldAabb(childShape),
                                                        cMin, cMax, rMin, rMax)) {
                    continue;
                }
                const Math::Vector3 worldUp = Math::RotateVector(
                    SafeNormalizeRotation(second.shapeRotation), {0.0F, 1.0F, 0.0F});
                const auto& hf = second.shapeHeightfield;
                for (std::uint32_t row = rMin; row <= rMax; ++row) {
                    for (std::uint32_t col = cMin; col <= cMax; ++col) {
                        const Math::Vector3 v00 = HeightfieldWorldVertex(second, col, row);
                        const Math::Vector3 v10 = HeightfieldWorldVertex(second, col + 1U, row);
                        const Math::Vector3 v01 = HeightfieldWorldVertex(second, col, row + 1U);
                        const Math::Vector3 v11 = HeightfieldWorldVertex(second, col + 1U, row + 1U);
                        const bool exterior =
                            (col == 0U || col == hf.columns - 2U || row == 0U || row == hf.rows - 2U);
                        if (const auto c0 = TestConvexVsHeightfieldTriangle(
                                childShape, v00, v01, v10, worldUp, exterior);
                            c0.has_value()) {
                            EpaContact swapped{-c0->normal, c0->depth, c0->pointOnSecond, c0->pointOnFirst};
                            outManifolds.push_back(BuildConvexContactManifold(
                                first.entity, childShape, second.entity,
                                MakeTrianglePrismShape(v00, v01, v10, worldUp), swapped));
                        }
                        if (const auto c1 = TestConvexVsHeightfieldTriangle(
                                childShape, v10, v01, v11, worldUp, exterior);
                            c1.has_value()) {
                            EpaContact swapped{-c1->normal, c1->depth, c1->pointOnSecond, c1->pointOnFirst};
                            outManifolds.push_back(BuildConvexContactManifold(
                                first.entity, childShape, second.entity,
                                MakeTrianglePrismShape(v10, v01, v11, worldUp), swapped));
                        }
                    }
                }
            } else {
                const ConvexSupportShape secondShape = MakeConvexSupportShape(second);
                if (const auto contact = ComputePrimitivePairEpa(childShape, secondShape);
                    contact.has_value()) {
                    outManifolds.push_back(BuildConvexContactManifold(
                        first.entity, childShape, second.entity, secondShape, *contact));
                }
            }
        }
        return;
    }

    if (second.shapeType == Scene::ColliderShapeType::Compound) {
        const Math::Vector3 secondOrigin = second.GetShapeOrigin();
        const Math::Quaternion secondRot = SafeNormalizeRotation(second.shapeRotation);
        const ConvexSupportShape firstShape = MakeConvexSupportShape(first);
        for (const Scene::CompoundChildCollider& secondChild : second.shapeCompoundChildren) {
            const ConvexSupportShape secondChildShape =
                MakeCompoundChildSupportShape(secondChild, secondOrigin, secondRot);
            if (const auto contact = ComputePrimitivePairEpa(firstShape, secondChildShape);
                contact.has_value()) {
                outManifolds.push_back(BuildConvexContactManifold(
                    first.entity, firstShape, second.entity, secondChildShape, *contact));
            }
        }
        return;
    }

    if (first.shapeType == Scene::ColliderShapeType::Heightfield &&
        second.shapeType == Scene::ColliderShapeType::Heightfield) {
        return;
    }
    if (first.shapeType == Scene::ColliderShapeType::Heightfield) {
        const ConvexSupportShape secondShape = MakeConvexSupportShape(second);
        std::uint32_t cMin = 0U, cMax = 0U, rMin = 0U, rMax = 0U;
        if (!ComputeHeightfieldCellRangeForAabb(first, second.worldAabb, cMin, cMax, rMin, rMax)) {
            return;
        }
        const Math::Vector3 worldUp =
            Math::RotateVector(SafeNormalizeRotation(first.shapeRotation), {0.0F, 1.0F, 0.0F});
        const auto& hf = first.shapeHeightfield;
        for (std::uint32_t row = rMin; row <= rMax; ++row) {
            for (std::uint32_t col = cMin; col <= cMax; ++col) {
                const Math::Vector3 v00 = HeightfieldWorldVertex(first, col, row);
                const Math::Vector3 v10 = HeightfieldWorldVertex(first, col + 1U, row);
                const Math::Vector3 v01 = HeightfieldWorldVertex(first, col, row + 1U);
                const Math::Vector3 v11 = HeightfieldWorldVertex(first, col + 1U, row + 1U);
                const bool exterior =
                    (col == 0U || col == hf.columns - 2U || row == 0U || row == hf.rows - 2U);
                if (const auto c0 = TestConvexVsHeightfieldTriangle(secondShape, v00, v01, v10,
                                                                   worldUp, exterior);
                    c0.has_value()) {
                    outManifolds.push_back(BuildConvexContactManifold(
                        first.entity, MakeTrianglePrismShape(v00, v01, v10, worldUp), second.entity,
                        secondShape, *c0));
                }
                if (const auto c1 = TestConvexVsHeightfieldTriangle(secondShape, v10, v01, v11,
                                                                   worldUp, exterior);
                    c1.has_value()) {
                    outManifolds.push_back(BuildConvexContactManifold(
                        first.entity, MakeTrianglePrismShape(v10, v01, v11, worldUp), second.entity,
                        secondShape, *c1));
                }
            }
        }
        return;
    }

    if (second.shapeType == Scene::ColliderShapeType::Heightfield) {
        const ConvexSupportShape firstShape = MakeConvexSupportShape(first);
        std::uint32_t cMin = 0U, cMax = 0U, rMin = 0U, rMax = 0U;
        if (!ComputeHeightfieldCellRangeForAabb(second, first.worldAabb, cMin, cMax, rMin, rMax)) {
            return;
        }
        const Math::Vector3 worldUp =
            Math::RotateVector(SafeNormalizeRotation(second.shapeRotation), {0.0F, 1.0F, 0.0F});
        const auto& hf = second.shapeHeightfield;
        for (std::uint32_t row = rMin; row <= rMax; ++row) {
            for (std::uint32_t col = cMin; col <= cMax; ++col) {
                const Math::Vector3 v00 = HeightfieldWorldVertex(second, col, row);
                const Math::Vector3 v10 = HeightfieldWorldVertex(second, col + 1U, row);
                const Math::Vector3 v01 = HeightfieldWorldVertex(second, col, row + 1U);
                const Math::Vector3 v11 = HeightfieldWorldVertex(second, col + 1U, row + 1U);
                const bool exterior =
                    (col == 0U || col == hf.columns - 2U || row == 0U || row == hf.rows - 2U);
                if (const auto c0 = TestConvexVsHeightfieldTriangle(firstShape, v00, v01, v10,
                                                                   worldUp, exterior);
                    c0.has_value()) {
                    EpaContact swapped{-c0->normal, c0->depth, c0->pointOnSecond, c0->pointOnFirst};
                    outManifolds.push_back(BuildConvexContactManifold(
                        first.entity, firstShape, second.entity,
                        MakeTrianglePrismShape(v00, v01, v10, worldUp), swapped));
                }
                if (const auto c1 = TestConvexVsHeightfieldTriangle(firstShape, v10, v01, v11,
                                                                   worldUp, exterior);
                    c1.has_value()) {
                    EpaContact swapped{-c1->normal, c1->depth, c1->pointOnSecond, c1->pointOnFirst};
                    outManifolds.push_back(BuildConvexContactManifold(
                        first.entity, firstShape, second.entity,
                        MakeTrianglePrismShape(v10, v01, v11, worldUp), swapped));
                }
            }
        }
        return;
    }

    if (first.shapeType == Scene::ColliderShapeType::Box &&
        second.shapeType == Scene::ColliderShapeType::Box) {
        const auto pen = ComputeOrientedBoxOrientedBoxPenetration(
            first.GetShapeOrigin(), first.shapeHalfExtents, first.shapeRotation,
            second.GetShapeOrigin(), second.shapeHalfExtents, second.shapeRotation);
        if (pen.has_value()) {
            outManifolds.push_back(BuildBoxBoxManifold(
                first.entity, first.GetShapeOrigin(), first.shapeHalfExtents, first.shapeRotation,
                second.entity, second.GetShapeOrigin(), second.shapeHalfExtents,
                second.shapeRotation, *pen));
        }
        return;
    }

    const ConvexSupportShape firstShape = MakeConvexSupportShape(first);
    const ConvexSupportShape secondShape = MakeConvexSupportShape(second);
    if (const auto contact = ComputePrimitivePairEpa(firstShape, secondShape); contact.has_value()) {
        outManifolds.push_back(
            BuildConvexContactManifold(first.entity, firstShape, second.entity, secondShape, *contact));
    }
    (void)&MakeBoxSupportShape;
}

} // namespace AE::Physics::Detail
