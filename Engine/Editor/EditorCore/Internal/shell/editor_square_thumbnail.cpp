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

/// How much of the pixel at `(x, y)` (its centre) lies inside a `size` square with corners rounded by `radius`.
[[nodiscard]] float CornerCoverage(const int x, const int y, const int size, const float radius) noexcept {
    if (radius <= 0.0F) {
        return 1.0F;
    }
    const float half = static_cast<float>(size) * 0.5F;
    const float px = std::fabs(static_cast<float>(x) + 0.5F - half) - (half - radius);
    const float py = std::fabs(static_cast<float>(y) + 0.5F - half) - (half - radius);
    if (px <= 0.0F || py <= 0.0F) {
        return 1.0F;
    }
    const float distance = std::sqrt(px * px + py * py) - radius;   // negative inside the rounded corner
    return std::clamp(0.5F - distance, 0.0F, 1.0F);
}

} // namespace

ImageArgb MakeSquareThumbnail(const ImageArgb& source, const int size, const float cornerRadius) {
    if (!source.Valid() || size < 1) {
        return {};
    }
    const int side = std::min(source.width, source.height);
    const int x0 = (source.width - side) / 2;
    const int y0 = (source.height - side) / 2;
    const float radius = std::clamp(cornerRadius, 0.0F, static_cast<float>(size) * 0.5F);
    const float scale = static_cast<float>(side) / static_cast<float>(size);   // source pixels per result pixel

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
            out.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)] =
                Pack(sum, CornerCoverage(x, y, size, radius));
        }
    }
    return out;
}

} // namespace AE::Editor
