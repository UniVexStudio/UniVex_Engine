// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_widget_image.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace AE::Editor {

WidgetImagePixels MakeWidgetImagePixels(const Asset::TextureAsset& texture, const int maxSide, const std::uint8_t tint[3], const float alpha) {
    WidgetImagePixels out;
    if (texture.format != Asset::TextureAssetFormat::RGBA8Unorm ||
        texture.payloadEncoding != Asset::TexturePayloadEncoding::RawPixels || texture.width == 0U || texture.height == 0U ||
        maxSide <= 0) {
        return out;
    }
    const std::size_t expected = static_cast<std::size_t>(texture.width) * static_cast<std::size_t>(texture.height) * 4U;
    if (texture.pixels.size() != expected) {
        return out;
    }
    // Whole steps: take every `step`-th pixel, so a big picture does not cost memory the canvas cannot show.
    const int longSide = static_cast<int>(std::max(texture.width, texture.height));
    const int step = std::max(1, (longSide + maxSide - 1) / maxSide);
    out.width = (static_cast<int>(texture.width) + step - 1) / step;
    out.height = (static_cast<int>(texture.height) + step - 1) / step;
    out.argb.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
    const float clampedAlpha = std::clamp(alpha, 0.0F, 1.0F);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            const std::byte* p = texture.pixels.data() + (static_cast<std::size_t>(y * step) * texture.width + static_cast<std::size_t>(x * step)) * 4U;
            const auto channel = [&](const int index, const std::uint8_t multiplier) {
                return static_cast<std::uint32_t>(static_cast<unsigned>(std::to_integer<unsigned>(p[index])) * multiplier / 255U);
            };
            const std::uint32_t r = channel(0, tint[0]);
            const std::uint32_t g = channel(1, tint[1]);
            const std::uint32_t b = channel(2, tint[2]);
            const std::uint32_t a = static_cast<std::uint32_t>(std::lround(static_cast<float>(std::to_integer<unsigned>(p[3])) * clampedAlpha));
            out.argb[static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width) + static_cast<std::size_t>(x)] =
                (a << 24U) | (r << 16U) | (g << 8U) | b;
        }
    }
    return out;
}

} // namespace AE::Editor
