// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace AE::Editor {

/// A picture as PRISM draws it: 0xAARRGGBB words, straight (not premultiplied) alpha, row by row.
struct ImageArgb {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> pixels;

    [[nodiscard]] bool Valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }
};

/// Reads a PNG, JPEG, BMP or TGA file (by its extension) into pixels. Nothing when the file is missing,
/// larger than `maxBytes`, not that kind of picture, or has a side above `maxSide`.
[[nodiscard]] std::optional<ImageArgb> LoadImageFileArgb(const std::filesystem::path& file, std::uintmax_t maxBytes = 16U * 1024U * 1024U,
                                                         int maxSide = 8192);

} // namespace AE::Editor
