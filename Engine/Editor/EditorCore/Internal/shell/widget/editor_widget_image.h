// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "texture_asset.h"

#include <cstdint>
#include <vector>

namespace AE::Editor {

/// A picture ready for the Designer's canvas: packed 0xAARRGGBB pixels, as PRISM blits them, at most
/// `maxSide` pixels on its long side.
struct WidgetImagePixels {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> argb;

    [[nodiscard]] bool Empty() const noexcept { return width <= 0 || height <= 0 || argb.empty(); }
};

/// The 8-bit RGBA level 0 of `texture`, shown as a widget shows it: each pixel times `tint` (red,
/// green, blue, 0..255) and its alpha times `alpha` (0..1), and shrunk by whole steps until its long
/// side is at most `maxSide`. Empty for a texture the Designer cannot read here (compressed, 16-bit,
/// a wrong byte count).
[[nodiscard]] WidgetImagePixels MakeWidgetImagePixels(const Asset::TextureAsset& texture, int maxSide, const std::uint8_t tint[3],
                                                      float alpha);

} // namespace AE::Editor
