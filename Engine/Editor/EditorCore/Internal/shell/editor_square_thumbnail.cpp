// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_square_thumbnail.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace AE::Editor {
namespace {

struct Premultiplied {
    float r = 0.0F;
    float g = 0.0F;
    float b = 0.0F;
    float a = 0.0F;
};

[[nodiscard]] Premultiplied Unpack(const std::uint32_t argb) noexcept {
    const float a = static_cast<float>((argb >> 24U) & 0xFFU) / 255.0F;
    return Premultiplied{static_cast<float>((argb >> 16U) & 0xFFU) * a, static_cast<float>((argb >> 8U) & 0xFFU) * a,
                         static_cast<float>(argb & 0xFFU) * a, a};
}

[[nodiscard]] std::uint32_t Pack(const Premultiplied& p, const float coverage) noexcept {
    const float a = std::clamp(p.a * coverage, 0.0F, 1.0F);
    if (p.a <= 0.0F || a <= 0.0F) {
        return 0U;
    }
    const auto channel = [&](const float value) {
        return static_cast<std::uint32_t>(std::clamp(std::lround(value / p.a), 0L, 255L));
    };
    return (static_cast<std::uint32_t>(std::lround(a * 255.0F)) << 24U) | (channel(p.r) << 16U) | (channel(p.g) << 8U) | channel(p.b);
}

/// How much of the pixel at `(x, y)` (its centre) lies inside a `size` square with corners rounded by `radius`, the square
/// drawn `inset` pixels smaller on every side (a rounded-box distance, so the edge is antialiased on the straight sides too).
[[nodiscard]] float BoxCoverage(const int x, const int y, const int size, const float radius, const float inset) noexcept {
    const float half = static_cast<float>(size) * 0.5F;
    const float boxHalf = half - inset;
    const float r = std::clamp(radius - inset, 0.0F, std::max(0.0F, boxHalf));
    const float qx = std::fabs(static_cast<float>(x) + 0.5F - half) - (boxHalf - r);
    const float qy = std::fabs(static_cast<float>(y) + 0.5F - half) - (boxHalf - r);
    const float outside = std::sqrt(std::max(qx, 0.0F) * std::max(qx, 0.0F) + std::max(qy, 0.0F) * std::max(qy, 0.0F));
    const float distance = outside + std::min(std::max(qx, qy), 0.0F) - r;   // negative inside
    return std::clamp(0.5F - distance, 0.0F, 1.0F);
}

} // namespace

ImageArgb MakeSquareThumbnail(const ImageArgb& source, const int size, const float cornerRadius, const std::uint32_t outlineArgb) {
    if (!source.Valid() || size < 1) {
        return {};
    }
    const int side = std::min(source.width, source.height);
    const int x0 = (source.width - side) / 2;
    const int y0 = (source.height - side) / 2;
    const float radius = std::clamp(cornerRadius, 0.0F, static_cast<float>(size) * 0.5F);
    const float scale = static_cast<float>(side) / static_cast<float>(size);   // source pixels per result pixel
    const float outlineAlpha = static_cast<float>((outlineArgb >> 24U) & 0xFFU) / 255.0F;

    ImageArgb out;
    out.width = size;
    out.height = size;
    out.pixels.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(size));
    const auto at = [&](const int sx, const int sy) {
        return Unpack(source.pixels[static_cast<std::size_t>(y0 + sy) * static_cast<std::size_t>(source.width) + static_cast<std::size_t>(x0 + sx)]);
    };

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            Premultiplied sum;
            if (scale > 1.0F) {
                // Shrinking: the mean of the source rectangle this pixel covers, edge pixels weighted by their share.
                const float left = static_cast<float>(x) * scale;
                const float right = left + scale;
                const float top = static_cast<float>(y) * scale;
                const float bottom = top + scale;
                float weightSum = 0.0F;
                const int sx0 = static_cast<int>(std::floor(left));
                const int sx1 = std::min(side - 1, static_cast<int>(std::ceil(right)) - 1);
                const int sy0 = static_cast<int>(std::floor(top));
                const int sy1 = std::min(side - 1, static_cast<int>(std::ceil(bottom)) - 1);
                for (int sy = sy0; sy <= sy1; ++sy) {
                    const float wy = std::min(bottom, static_cast<float>(sy + 1)) - std::max(top, static_cast<float>(sy));
                    for (int sx = sx0; sx <= sx1; ++sx) {
                        const float wx = std::min(right, static_cast<float>(sx + 1)) - std::max(left, static_cast<float>(sx));
                        const float weight = wx * wy;
                        const Premultiplied p = at(sx, sy);
                        sum.r += p.r * weight;
                        sum.g += p.g * weight;
                        sum.b += p.b * weight;
                        sum.a += p.a * weight;
                        weightSum += weight;
                    }
                }
                if (weightSum > 0.0F) {
                    sum.r /= weightSum;
                    sum.g /= weightSum;
                    sum.b /= weightSum;
                    sum.a /= weightSum;
                }
            } else {
                // Enlarging (or 1:1): bilinear between the four source pixels around the centre.
                const float fx = (static_cast<float>(x) + 0.5F) * scale - 0.5F;
                const float fy = (static_cast<float>(y) + 0.5F) * scale - 0.5F;
                const int ix = static_cast<int>(std::floor(fx));
                const int iy = static_cast<int>(std::floor(fy));
                const float tx = fx - static_cast<float>(ix);
                const float ty = fy - static_cast<float>(iy);
                const auto clampTo = [&](const int v) { return std::clamp(v, 0, side - 1); };
                const Premultiplied p00 = at(clampTo(ix), clampTo(iy));
                const Premultiplied p10 = at(clampTo(ix + 1), clampTo(iy));
                const Premultiplied p01 = at(clampTo(ix), clampTo(iy + 1));
                const Premultiplied p11 = at(clampTo(ix + 1), clampTo(iy + 1));
                const auto lerp = [&](const float a, const float b, const float c, const float d) {
                    return (a * (1.0F - tx) + b * tx) * (1.0F - ty) + (c * (1.0F - tx) + d * tx) * ty;
                };
                sum.r = lerp(p00.r, p10.r, p01.r, p11.r);
                sum.g = lerp(p00.g, p10.g, p01.g, p11.g);
                sum.b = lerp(p00.b, p10.b, p01.b, p11.b);
                sum.a = lerp(p00.a, p10.a, p01.a, p11.a);
            }
            const float outer = BoxCoverage(x, y, size, radius, 0.0F);
            if (outlineAlpha > 0.0F) {
                // The ring: what is inside the edge but not inside the edge one pixel in. The outline is laid over the
                // picture with that weight; over an empty corner it leaves only the ring's own (antialiased) alpha.
                const float ring = std::clamp(outer - BoxCoverage(x, y, size, radius, 1.0F), 0.0F, 1.0F) * outlineAlpha;
                const std::uint32_t base = Pack(sum, outer);
                const float baseA = static_cast<float>((base >> 24U) & 0xFFU) / 255.0F;
                const auto mix = [&](const unsigned shift) {
                    const float b = static_cast<float>((base >> shift) & 0xFFU);
                    const float o = static_cast<float>((outlineArgb >> shift) & 0xFFU);
                    const float a = ring + baseA * (1.0F - ring);
                    return a <= 0.0F ? 0U : static_cast<std::uint32_t>(std::clamp(std::lround((o * ring + b * baseA * (1.0F - ring)) / a), 0L, 255L));
                };
                const float a = ring + baseA * (1.0F - ring);
                out.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)] =
                    (static_cast<std::uint32_t>(std::lround(std::clamp(a, 0.0F, 1.0F) * 255.0F)) << 24U) | (mix(16U) << 16U) | (mix(8U) << 8U) | mix(0U);
            } else {
                out.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)] = Pack(sum, outer);
            }
        }
    }
    return out;
}

} // namespace AE::Editor
