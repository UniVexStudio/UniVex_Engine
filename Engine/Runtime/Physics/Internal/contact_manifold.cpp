// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "convex_narrow_phase.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>

namespace AE::Physics::Detail {
namespace {

constexpr std::size_t kMaxPolyVerts = 32U;

struct Polygon3D final {
    std::array<Math::Vector3, kMaxPolyVerts> verts{};
    std::size_t count = 0U;
    Math::Vector3 normal{};
};

[[nodiscard]] Math::Quaternion SafeNormQuat(const Math::Quaternion& q) noexcept {
    Math::Quaternion out{};
    if (Math::TryNormalize(q, out)) {
        return out;
    }
    return {};
}

[[nodiscard]] Math::Vector3 SafeNormVec(const Math::Vector3& v,
                                        const Math::Vector3& fallback) noexcept {
    const float lenSq = Math::LengthSquared(v);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12F) {
        return fallback;
    }
    return v * (1.0F / std::sqrt(lenSq));
}

void BuildOrthonormalBasis(const Math::Vector3& normal, Math::Vector3& outT1,
                           Math::Vector3& outT2) noexcept {
    const Math::Vector3 helper =
        std::fabs(normal.y) < 0.9F ? Math::Vector3{0.0F, 1.0F, 0.0F}
                                   : Math::Vector3{1.0F, 0.0F, 0.0F};
    outT1 = SafeNormVec(Math::Cross(helper, normal), Math::Vector3{1.0F, 0.0F, 0.0F});
    outT2 = SafeNormVec(Math::Cross(normal, outT1), Math::Vector3{0.0F, 0.0F, 1.0F});
}

[[nodiscard]] std::uint32_t PackFeatureId(const std::uint32_t tagA, const std::uint32_t tagB,
                                          const std::uint32_t index) noexcept {
    return ((tagA & 0xFFU) << 24U) | ((tagB & 0xFFFFU) << 8U) | (index & 0xFFU);
}

[[nodiscard]] Polygon3D ExtractBoxFace(const Math::Vector3& center,
                                       const Math::Vector3& halfExtents,
                                       const Math::Quaternion& rotation,
                                       const Math::Vector3& outwardWorldDir,
                                       std::uint32_t& outFaceIndex) noexcept {
    const Math::Quaternion rot = SafeNormQuat(rotation);
    const std::array<Math::Vector3, 3U> axes{{
        Math::RotateVector(rot, Math::Vector3{1.0F, 0.0F, 0.0F}),
        Math::RotateVector(rot, Math::Vector3{0.0F, 1.0F, 0.0F}),
        Math::RotateVector(rot, Math::Vector3{0.0F, 0.0F, 1.0F}),
    }};
    const std::array<float, 3U> extents{{halfExtents.x, halfExtents.y, halfExtents.z}};

    std::size_t bestAxis = 0U;
    float bestAbsDot = -1.0F;
    float bestSign = 1.0F;
    for (std::size_t i = 0U; i < 3U; ++i) {
        const float d = Math::Dot(axes[i], outwardWorldDir);
        const float absD = std::fabs(d);
        if (absD > bestAbsDot) {
            bestAbsDot = absD;
            bestAxis = i;
            bestSign = d >= 0.0F ? 1.0F : -1.0F;
        }
    }

    const std::size_t uIdx = (bestAxis + 1U) % 3U;
    const std::size_t vIdx = (bestAxis + 2U) % 3U;
    const Math::Vector3 faceNormal = axes[bestAxis] * bestSign;
    const Math::Vector3 faceCenter = center + faceNormal * extents[bestAxis];
    const Math::Vector3 uVec = axes[uIdx] * extents[uIdx];
    const Math::Vector3 vVec = axes[vIdx] * extents[vIdx];

    Polygon3D poly{};
    poly.normal = faceNormal;
    poly.count = 4U;
    // CCW winding when viewed along +faceNormal when cross(u, v) aligns with normal; adjust order if needed.
    if (Math::Dot(Math::Cross(uVec, vVec), faceNormal) >= 0.0F) {
        poly.verts[0] = faceCenter - uVec - vVec;
        poly.verts[1] = faceCenter + uVec - vVec;
        poly.verts[2] = faceCenter + uVec + vVec;
        poly.verts[3] = faceCenter - uVec + vVec;
    } else {
        poly.verts[0] = faceCenter - uVec - vVec;
        poly.verts[1] = faceCenter - uVec + vVec;
        poly.verts[2] = faceCenter + uVec + vVec;
        poly.verts[3] = faceCenter + uVec - vVec;
    }
    outFaceIndex = static_cast<std::uint32_t>(bestAxis * 2U + (bestSign > 0.0F ? 0U : 1U));
    return poly;
}

[[nodiscard]] Polygon3D ExtractSupportPolygon(const ConvexSupportShape& shape,
                                              const Math::Vector3& outwardDir) noexcept {
    Polygon3D poly{};
    const Math::Vector3 dir = SafeNormVec(outwardDir, Math::Vector3{0.0F, 1.0F, 0.0F});
    poly.normal = dir;

    switch (shape.kind) {
    case ConvexPrimitiveKind::Sphere: {
        poly.verts[0] = shape.center + dir * shape.radius;
        poly.count = 1U;
        return poly;
    }
    case ConvexPrimitiveKind::Capsule: {
        const Math::Vector3 seg = shape.segmentEnd - shape.segmentStart;
        const float lenSq = Math::LengthSquared(seg);
        if (lenSq > 1.0e-8F) {
            const Math::Vector3 axis = seg * (1.0F / std::sqrt(lenSq));
            if (std::fabs(Math::Dot(axis, dir)) < 0.25F) {
                poly.verts[0] = shape.segmentStart + dir * shape.radius;
                poly.verts[1] = shape.segmentEnd + dir * shape.radius;
                poly.count = 2U;
                return poly;
            }
        }
        poly.verts[0] = SupportPoint(shape, dir);
        poly.count = 1U;
        return poly;
    }
    case ConvexPrimitiveKind::Box: {
        std::uint32_t unusedFace = 0U;
        return ExtractBoxFace(shape.center, shape.halfExtents, shape.rotation, dir, unusedFace);
    }
    case ConvexPrimitiveKind::Cylinder: {
        const Math::Quaternion rot = SafeNormQuat(shape.rotation);
        const Math::Vector3 axis = Math::RotateVector(rot, Math::Vector3{0.0F, 1.0F, 0.0F});
        const float halfH = shape.height * 0.5F;
        const float align = Math::Dot(axis, dir);
        if (std::fabs(align) > 0.985F) {
            const float sign = align >= 0.0F ? 1.0F : -1.0F;
            const Math::Vector3 capNormal = axis * sign;
            const Math::Vector3 capCenter = shape.center + capNormal * halfH;
            Math::Vector3 t1{};
            Math::Vector3 t2{};
            BuildOrthonormalBasis(capNormal, t1, t2);
            constexpr std::size_t kCapSegments = 8U;
            for (std::size_t k = 0U; k < kCapSegments; ++k) {
                const float angle = (2.0F * std::numbers::pi_v<float> * static_cast<float>(k)) /
                                    static_cast<float>(kCapSegments);
                poly.verts[k] = capCenter + (t1 * std::cos(angle) + t2 * std::sin(angle)) * shape.radius;
            }
            poly.count = kCapSegments;
            poly.normal = capNormal;
            return poly;
        }
        if (std::fabs(align) < 0.25F) {
            const Math::Vector3 radial = SafeNormVec(dir - axis * align, {1.0F, 0.0F, 0.0F});
            const Math::Vector3 radialOffset = radial * shape.radius;
            const Math::Vector3 axialOffset = axis * halfH;
            poly.verts[0] = shape.center - axialOffset + radialOffset;
            poly.verts[1] = shape.center + axialOffset + radialOffset;
            poly.count = 2U;
            return poly;
        }
        poly.verts[0] = SupportPoint(shape, dir);
        poly.count = 1U;
        return poly;
    }
    case ConvexPrimitiveKind::ConvexHull: {
        if (shape.hullPoints.empty()) {
            poly.verts[0] = shape.center;
            poly.count = 1U;
            return poly;
        }
        const Math::Quaternion rot = SafeNormQuat(shape.rotation);
        std::array<Math::Vector3, kMaxPolyVerts> candidates{};
        float maxProj = -std::numeric_limits<float>::infinity();
        float maxAbsCoord = 1.0F;
        for (const Math::Vector3& lp : shape.hullPoints) {
            const Math::Vector3 wp = shape.center + Math::RotateVector(rot, lp);
            maxProj = std::max(maxProj, Math::Dot(wp, dir));
            maxAbsCoord = std::max({maxAbsCoord, std::fabs(lp.x), std::fabs(lp.y), std::fabs(lp.z)});
        }
        const float tol = 1.0e-3F * maxAbsCoord;
        std::size_t candCount = 0U;
        for (const Math::Vector3& lp : shape.hullPoints) {
            const Math::Vector3 wp = shape.center + Math::RotateVector(rot, lp);
            if (Math::Dot(wp, dir) >= maxProj - tol && candCount < candidates.size()) {
                bool duplicate = false;
                for (std::size_t j = 0U; j < candCount; ++j) {
                    if (Math::LengthSquared(wp - candidates[j]) <= 1.0e-8F) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    candidates[candCount++] = wp;
                }
            }
        }
        if (candCount <= 2U) {
            for (std::size_t i = 0U; i < candCount; ++i) {
                poly.verts[i] = candidates[i];
            }
            poly.count = candCount;
            return poly;
        }
        Math::Vector3 centroid{};
        for (std::size_t i = 0U; i < candCount; ++i) {
            centroid += candidates[i];
        }
        centroid = centroid * (1.0F / static_cast<float>(candCount));
        Math::Vector3 t1{};
        Math::Vector3 t2{};
        BuildOrthonormalBasis(dir, t1, t2);
        std::array<float, kMaxPolyVerts> angles{};
        std::array<std::size_t, kMaxPolyVerts> order{};
        for (std::size_t i = 0U; i < candCount; ++i) {
            const Math::Vector3 d = candidates[i] - centroid;
            angles[i] = std::atan2(Math::Dot(d, t2), Math::Dot(d, t1));
            order[i] = i;
        }
        std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(candCount),
                  [&angles](std::size_t a, std::size_t b) { return angles[a] < angles[b]; });
        for (std::size_t i = 0U; i < candCount; ++i) {
            poly.verts[i] = candidates[order[i]];
        }
        poly.count = candCount;
        return poly;
    }
    case ConvexPrimitiveKind::TrianglePrism: {
        // Check if outwardDir faces the top triangle (vertices 0,1,2).
        const Math::Vector3 topN = SafeNormVec(
            Math::Cross(shape.prismVertices[1] - shape.prismVertices[0],
                        shape.prismVertices[2] - shape.prismVertices[0]),
            dir);
        if (Math::Dot(topN, dir) > 0.7F) {
            poly.verts[0] = shape.prismVertices[0];
            poly.verts[1] = shape.prismVertices[1];
            poly.verts[2] = shape.prismVertices[2];
            poly.count = 3U;
            poly.normal = topN;
            return poly;
        }
        poly.verts[0] = SupportPoint(shape, dir);
        poly.count = 1U;
        return poly;
    }
    }
    return poly;
}

std::size_t ClipPolygonAgainstPlane(std::span<const Math::Vector3> inVerts,
                                    const Math::Vector3& planePoint,
                                    const Math::Vector3& planeOutwardNormal,
                                    std::array<Math::Vector3, kMaxPolyVerts>& outVerts) noexcept {
    if (inVerts.empty()) {
        return 0U;
    }
    std::size_t outCount = 0U;
    Math::Vector3 prev = inVerts.back();
    float prevDist = Math::Dot(planeOutwardNormal, prev - planePoint);
    for (const Math::Vector3& curr : inVerts) {
        const float currDist = Math::Dot(planeOutwardNormal, curr - planePoint);
        const bool currInside = currDist <= 1.0e-5F;
        const bool prevInside = prevDist <= 1.0e-5F;
        if (currInside != prevInside) {
            const float denom = prevDist - currDist;
            const float t = std::fabs(denom) > 1.0e-12F ? std::clamp(prevDist / denom, 0.0F, 1.0F) : 0.0F;
            if (outCount < kMaxPolyVerts) {
                outVerts[outCount++] = prev + (curr - prev) * t;
            }
        }
        if (currInside && outCount < kMaxPolyVerts) {
            outVerts[outCount++] = curr;
        }
        prev = curr;
        prevDist = currDist;
    }
    return outCount;
}

std::size_t ClipSegmentAgainstPolygonPlanes(const Math::Vector3& segA, const Math::Vector3& segB,
                                            const Polygon3D& refPoly,
                                            std::array<Math::Vector3, kMaxPolyVerts>& outVerts) noexcept {
    if (refPoly.count < 3U) {
        outVerts[0] = segA;
        outVerts[1] = segB;
        return 2U;
    }
    Math::Vector3 refCentroid{};
    for (std::size_t i = 0U; i < refPoly.count; ++i) {
        refCentroid += refPoly.verts[i];
    }
    refCentroid = refCentroid * (1.0F / static_cast<float>(refPoly.count));

    float tMin = 0.0F;
    float tMax = 1.0F;
    const Math::Vector3 d = segB - segA;

    for (std::size_t i = 0U; i < refPoly.count; ++i) {
        const Math::Vector3& p0 = refPoly.verts[i];
        const Math::Vector3& p1 = refPoly.verts[(i + 1U) % refPoly.count];
        Math::Vector3 sideN = Math::Cross(p1 - p0, refPoly.normal);
        const float lenSq = Math::LengthSquared(sideN);
        if (lenSq <= 1.0e-12F) {
            continue;
        }
        sideN = sideN * (1.0F / std::sqrt(lenSq));
        if (Math::Dot(sideN, refCentroid - p0) > 0.0F) {
            sideN = -sideN;
        }
        const float num = -Math::Dot(sideN, segA - p0);
        const float den = Math::Dot(sideN, d);
        if (std::fabs(den) <= 1.0e-8F) {
            if (num < -1.0e-5F) {
                return 0U;
            }
            continue;
        }
        const float t = num / den;
        if (den > 0.0F) {
            tMax = std::min(tMax, t);
        } else {
            tMin = std::max(tMin, t);
        }
        if (tMin > tMax + 1.0e-5F) {
            return 0U;
        }
    }

    tMin = std::clamp(tMin, 0.0F, 1.0F);
    tMax = std::clamp(tMax, 0.0F, 1.0F);
    outVerts[0] = segA + d * tMin;
    if (std::fabs(tMax - tMin) <= 1.0e-5F) {
        return 1U;
    }
    outVerts[1] = segA + d * tMax;
    return 2U;
}

void ReduceToFourContactPoints(std::span<const ContactPoint> candidates, ContactManifold& manifold) noexcept {
    if (candidates.empty()) {
        manifold.pointCount = 0U;
        return;
    }
    if (candidates.size() <= ContactManifold::kMaximumContactPoints) {
        for (std::size_t i = 0U; i < candidates.size(); ++i) {
            manifold.points[i] = candidates[i];
        }
        manifold.pointCount = candidates.size();
        return;
    }

    // 1) Deepest penetration point.
    std::size_t i0 = 0U;
    for (std::size_t i = 1U; i < candidates.size(); ++i) {
        if (candidates[i].penetrationDepth > candidates[i0].penetrationDepth) {
            i0 = i;
        }
    }

    // 2) Point farthest from i0.
    std::size_t i1 = i0;
    float maxDistSq = -1.0F;
    for (std::size_t i = 0U; i < candidates.size(); ++i) {
        const float d2 = Math::LengthSquared(candidates[i].worldPointB - candidates[i0].worldPointB);
        if (d2 > maxDistSq) {
            maxDistSq = d2;
            i1 = i;
        }
    }

    // 3) Point forming largest triangle area with (i0, i1).
    std::size_t i2 = i0;
    float maxAreaSq = -1.0F;
    const Math::Vector3 edge01 = candidates[i1].worldPointB - candidates[i0].worldPointB;
    for (std::size_t i = 0U; i < candidates.size(); ++i) {
        if (i == i0 || i == i1) {
            continue;
        }
        const float areaSq =
            Math::LengthSquared(Math::Cross(edge01, candidates[i].worldPointB - candidates[i0].worldPointB));
        if (areaSq > maxAreaSq) {
            maxAreaSq = areaSq;
            i2 = i;
        }
    }

    // 4) Point farthest from the centroid / opposite side of triangle (i0, i1, i2).
    std::size_t i3 = i0;
    float maxFourthDistSq = -1.0F;
    const Math::Vector3 triCenter = (candidates[i0].worldPointB + candidates[i1].worldPointB +
                                     candidates[i2].worldPointB) *
                                    (1.0F / 3.0F);
    for (std::size_t i = 0U; i < candidates.size(); ++i) {
        if (i == i0 || i == i1 || i == i2) {
            continue;
        }
        const float minEdgeDistSq = std::min({
            Math::LengthSquared(candidates[i].worldPointB - candidates[i0].worldPointB),
            Math::LengthSquared(candidates[i].worldPointB - candidates[i1].worldPointB),
            Math::LengthSquared(candidates[i].worldPointB - candidates[i2].worldPointB),
        });
        const float score =
            minEdgeDistSq + Math::LengthSquared(candidates[i].worldPointB - triCenter);
        if (score > maxFourthDistSq) {
            maxFourthDistSq = score;
            i3 = i;
        }
    }

    std::array<std::size_t, 4U> chosen{i0, i1, i2, i3};
    std::size_t uniqueCount = 0U;
    for (std::size_t idx = 0U; idx < 4U; ++idx) {
        const std::size_t candIdx = chosen[idx];
        bool seen = false;
        for (std::size_t k = 0U; k < uniqueCount; ++k) {
            if (Math::LengthSquared(manifold.points[k].worldPointB - candidates[candIdx].worldPointB) <=
                1.0e-8F) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            manifold.points[uniqueCount++] = candidates[candIdx];
        }
    }
    manifold.pointCount = uniqueCount;
}

void ClosestEdgePoints(const Math::Vector3& a0, const Math::Vector3& a1, const Math::Vector3& b0,
                       const Math::Vector3& b1, Math::Vector3& outA, Math::Vector3& outB) noexcept {
    const Math::Vector3 d1 = a1 - a0;
    const Math::Vector3 d2 = b1 - b0;
    const Math::Vector3 r = a0 - b0;
    const float a = Math::Dot(d1, d1);
    const float e = Math::Dot(d2, d2);
    const float f = Math::Dot(d2, r);
    float s = 0.0F;
    float t = 0.0F;
    if (a <= 1.0e-12F && e <= 1.0e-12F) {
        outA = a0;
        outB = b0;
        return;
    }
    if (a <= 1.0e-12F) {
        t = std::clamp(f / e, 0.0F, 1.0F);
    } else {
        const float c = Math::Dot(d1, r);
        if (e <= 1.0e-12F) {
            s = std::clamp(-c / a, 0.0F, 1.0F);
        } else {
            const float b = Math::Dot(d1, d2);
            const float denom = a * e - b * b;
            s = denom != 0.0F ? std::clamp((b * f - c * e) / denom, 0.0F, 1.0F) : 0.0F;
            t = (b * s + f) / e;
            if (t < 0.0F) {
                t = 0.0F;
                s = std::clamp(-c / a, 0.0F, 1.0F);
            } else if (t > 1.0F) {
                t = 1.0F;
                s = std::clamp((b - c) / a, 0.0F, 1.0F);
            }
        }
    }
    outA = a0 + d1 * s;
    outB = b0 + d2 * t;
}

void FindExtremeEdge(const Math::Vector3& center, const Math::Vector3& halfExtents,
                     const Math::Quaternion& rotation, const Math::Vector3& outwardDir,
                     Math::Vector3& outP0, Math::Vector3& outP1) noexcept {
    const Math::Quaternion rot = SafeNormQuat(rotation);
    const std::array<Math::Vector3, 3U> axes{{
        Math::RotateVector(rot, Math::Vector3{1.0F, 0.0F, 0.0F}),
        Math::RotateVector(rot, Math::Vector3{0.0F, 1.0F, 0.0F}),
        Math::RotateVector(rot, Math::Vector3{0.0F, 0.0F, 1.0F}),
    }};
    const std::array<float, 3U> extents{{halfExtents.x, halfExtents.y, halfExtents.z}};

    // Edge most perpendicular to `outwardDir` (smallest |dot|).
    std::size_t edgeAxis = 0U;
    float minAbsDot = std::numeric_limits<float>::infinity();
    for (std::size_t i = 0U; i < 3U; ++i) {
        const float ad = std::fabs(Math::Dot(axes[i], outwardDir));
        if (ad < minAbsDot) {
            minAbsDot = ad;
            edgeAxis = i;
        }
    }
    Math::Vector3 base = center;
    for (std::size_t i = 0U; i < 3U; ++i) {
        if (i == edgeAxis) {
            continue;
        }
        const float sign = Math::Dot(axes[i], outwardDir) >= 0.0F ? 1.0F : -1.0F;
        base += axes[i] * (sign * extents[i]);
    }
    const Math::Vector3 edgeSpan = axes[edgeAxis] * extents[edgeAxis];
    outP0 = base - edgeSpan;
    outP1 = base + edgeSpan;
}

[[nodiscard]] std::size_t ClipPolygonAgainstReferenceSidePlanes(
    const Polygon3D& refPoly, const Polygon3D& incPoly,
    std::array<Math::Vector3, kMaxPolyVerts>& outVerts) noexcept {
    if (refPoly.count < 3U || incPoly.count == 0U) {
        return 0U;
    }
    if (incPoly.count == 1U) {
        outVerts[0] = incPoly.verts[0];
        return 1U;
    }
    if (incPoly.count == 2U) {
        return ClipSegmentAgainstPolygonPlanes(incPoly.verts[0], incPoly.verts[1], refPoly, outVerts);
    }

    Math::Vector3 refCentroid{};
    for (std::size_t i = 0U; i < refPoly.count; ++i) {
        refCentroid += refPoly.verts[i];
    }
    refCentroid = refCentroid * (1.0F / static_cast<float>(refPoly.count));

    std::array<Math::Vector3, kMaxPolyVerts> bufA{};
    std::array<Math::Vector3, kMaxPolyVerts> bufB{};
    std::size_t count = incPoly.count;
    for (std::size_t i = 0U; i < count; ++i) {
        bufA[i] = incPoly.verts[i];
    }

    for (std::size_t i = 0U; i < refPoly.count; ++i) {
        const Math::Vector3& p0 = refPoly.verts[i];
        const Math::Vector3& p1 = refPoly.verts[(i + 1U) % refPoly.count];
        Math::Vector3 sideN = Math::Cross(p1 - p0, refPoly.normal);
        const float lenSq = Math::LengthSquared(sideN);
        if (lenSq <= 1.0e-12F) {
            continue;
        }
        sideN = sideN * (1.0F / std::sqrt(lenSq));
        if (Math::Dot(sideN, refCentroid - p0) > 0.0F) {
            sideN = -sideN;
        }
        count = ClipPolygonAgainstPlane(std::span<const Math::Vector3>(bufA.data(), count), p0, sideN,
                                          bufB);
        if (count == 0U) {
            return 0U;
        }
        bufA = bufB;
    }

    for (std::size_t i = 0U; i < count; ++i) {
        outVerts[i] = bufA[i];
    }
    return count;
}

} // namespace

ContactManifold BuildBoxBoxManifold(
    const Scene::Entity firstEntity, const Math::Vector3& firstCenter,
    const Math::Vector3& firstHalfExtents, const Math::Quaternion& firstRotation,
    const Scene::Entity secondEntity, const Math::Vector3& secondCenter,
    const Math::Vector3& secondHalfExtents, const Math::Quaternion& secondRotation,
    const Math::Penetration& penetration) noexcept {
    ContactManifold manifold{};
    manifold.first = firstEntity;
    manifold.second = secondEntity;
    manifold.normal = SafeNormVec(penetration.axis, Math::Vector3{0.0F, 1.0F, 0.0F});
    manifold.penetrationDepth = penetration.depth;

    std::uint32_t faceIdxA = 0U;
    std::uint32_t faceIdxB = 0U;
    const Polygon3D faceA =
        ExtractBoxFace(firstCenter, firstHalfExtents, firstRotation, manifold.normal, faceIdxA);
    const Polygon3D faceB =
        ExtractBoxFace(secondCenter, secondHalfExtents, secondRotation, -manifold.normal, faceIdxB);

    const float alignA = std::fabs(Math::Dot(faceA.normal, manifold.normal));
    const float alignB = std::fabs(Math::Dot(faceB.normal, -manifold.normal));

    if (alignA < 0.78F && alignB < 0.78F) {
        // Likely an edge-edge contact axis: produce exact closest segment points on supporting edges.
        Math::Vector3 a0{}, a1{}, b0{}, b1{}, cA{}, cB{};
        FindExtremeEdge(firstCenter, firstHalfExtents, firstRotation, manifold.normal, a0, a1);
        FindExtremeEdge(secondCenter, secondHalfExtents, secondRotation, -manifold.normal, b0, b1);
        ClosestEdgePoints(a0, a1, b0, b1, cA, cB);
        manifold.points[0] =
            ContactPoint{cA, cB, penetration.depth, 0.0F, 0.0F, 0.0F, PackFeatureId(1U, 0U, 0U)};
        manifold.pointCount = 1U;
        return manifold;
    }

    // Choose reference box: stronger normal alignment, breaking ties toward larger face perimeter.
    const auto faceSpanSq = [](const Polygon3D& p) {
        return Math::LengthSquared(p.verts[1] - p.verts[0]) +
               Math::LengthSquared(p.verts[2] - p.verts[1]);
    };
    const bool refIsFirst =
        (std::fabs(alignA - alignB) <= 0.02F) ? (faceSpanSq(faceA) >= faceSpanSq(faceB))
                                              : (alignA > alignB);

    const Polygon3D& refFace = refIsFirst ? faceA : faceB;
    const Polygon3D& incFace = refIsFirst ? faceB : faceA;

    std::array<Math::Vector3, kMaxPolyVerts> clipped{};
    const std::size_t clippedCount =
        ClipPolygonAgainstReferenceSidePlanes(refFace, incFace, clipped);

    std::array<ContactPoint, kMaxPolyVerts> candidates{};
    std::size_t candidateCount = 0U;
    const Math::Vector3& refPoint = refFace.verts[0];
    const Math::Vector3& refNormal = refFace.normal;

    for (std::size_t i = 0U; i < clippedCount; ++i) {
        const Math::Vector3& vInc = clipped[i];
        const float sep = Math::Dot(refNormal, vInc - refPoint);
        if (sep > 1.0e-3F) {
            continue;
        }
        const float depth = std::max(0.0F, -sep);
        const Math::Vector3 vRef = vInc - refNormal * sep;
        ContactPoint pt{};
        pt.worldPointA = refIsFirst ? vRef : vInc;
        pt.worldPointB = refIsFirst ? vInc : vRef;
        pt.penetrationDepth = depth > 0.0F ? depth : penetration.depth;
        pt.featureId = PackFeatureId(refIsFirst ? 2U : 3U, (faceIdxA << 4U) | faceIdxB,
                                     static_cast<std::uint32_t>(i));
        candidates[candidateCount++] = pt;
    }

    if (candidateCount > 0U) {
        ReduceToFourContactPoints(std::span<const ContactPoint>(candidates.data(), candidateCount),
                                  manifold);
        return manifold;
    }

    Math::Vector3 a0{}, a1{}, b0{}, b1{}, cA{}, cB{};
    FindExtremeEdge(firstCenter, firstHalfExtents, firstRotation, manifold.normal, a0, a1);
    FindExtremeEdge(secondCenter, secondHalfExtents, secondRotation, -manifold.normal, b0, b1);
    ClosestEdgePoints(a0, a1, b0, b1, cA, cB);
    manifold.points[0] =
        ContactPoint{cA, cB, penetration.depth, 0.0F, 0.0F, 0.0F, PackFeatureId(4U, 0U, 0U)};
    manifold.pointCount = 1U;
    return manifold;
}

ContactManifold BuildConvexContactManifold(const Scene::Entity firstEntity,
                                           const ConvexSupportShape& first,
                                           const Scene::Entity secondEntity,
                                           const ConvexSupportShape& second,
                                           const EpaContact& epaContact) noexcept {
    ContactManifold manifold{};
    manifold.first = firstEntity;
    manifold.second = secondEntity;
    manifold.normal = SafeNormVec(epaContact.normal, Math::Vector3{0.0F, 1.0F, 0.0F});
    manifold.penetrationDepth = epaContact.depth;

    if (first.kind == ConvexPrimitiveKind::Box && second.kind == ConvexPrimitiveKind::Box) {
        return BuildBoxBoxManifold(firstEntity, first.center, first.halfExtents, first.rotation,
                                   secondEntity, second.center, second.halfExtents, second.rotation,
                                   Math::Penetration{manifold.normal, epaContact.depth});
    }

    const Polygon3D polyA = ExtractSupportPolygon(first, manifold.normal);
    const Polygon3D polyB = ExtractSupportPolygon(second, -manifold.normal);

    if (polyA.count >= 2U && polyB.count >= 2U && (polyA.count >= 3U || polyB.count >= 3U)) {
        const bool refIsFirst = (polyA.count >= 3U && polyB.count < 3U) ||
                                (polyA.count >= 3U && polyB.count >= 3U &&
                                 polyA.count <= polyB.count);
        const Polygon3D& refPoly = refIsFirst ? polyA : polyB;
        const Polygon3D& incPoly = refIsFirst ? polyB : polyA;
        const Math::Vector3 refNormal = refIsFirst ? manifold.normal : -manifold.normal;
        Polygon3D orientedRef = refPoly;
        orientedRef.normal = refNormal;

        std::array<Math::Vector3, kMaxPolyVerts> clipped{};
        const std::size_t clippedCount =
            ClipPolygonAgainstReferenceSidePlanes(orientedRef, incPoly, clipped);
        if (clippedCount > 0U) {
            std::array<ContactPoint, kMaxPolyVerts> candidates{};
            std::size_t candidateCount = 0U;
            const Math::Vector3& refPlaneOrigin = refPoly.verts[0];
            for (std::size_t i = 0U; i < clippedCount; ++i) {
                const Math::Vector3& vInc = clipped[i];
                const float sep = Math::Dot(refNormal, vInc - refPlaneOrigin);
                if (sep > 1.0e-3F) {
                    continue;
                }
                const float depth = std::max(0.0F, -sep);
                const Math::Vector3 vRef = vInc - refNormal * sep;
                ContactPoint pt{};
                pt.worldPointA = refIsFirst ? vRef : vInc;
                pt.worldPointB = refIsFirst ? vInc : vRef;
                pt.penetrationDepth = depth > 1.0e-6F ? depth : epaContact.depth;
                pt.featureId = PackFeatureId(refIsFirst ? 5U : 6U,
                                             static_cast<std::uint32_t>(first.kind) << 4U |
                                                 static_cast<std::uint32_t>(second.kind),
                                             static_cast<std::uint32_t>(i));
                candidates[candidateCount++] = pt;
            }
            if (candidateCount > 0U) {
                ReduceToFourContactPoints(
                    std::span<const ContactPoint>(candidates.data(), candidateCount), manifold);
                return manifold;
            }
        }
    }

    manifold.points[0] = ContactPoint{epaContact.pointOnFirst, epaContact.pointOnSecond,
                                      epaContact.depth, 0.0F, 0.0F, 0.0F, 0U};
    manifold.pointCount = 1U;
    return manifold;
}

} // namespace AE::Physics::Detail
