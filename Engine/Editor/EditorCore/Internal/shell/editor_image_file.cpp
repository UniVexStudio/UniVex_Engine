// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_image_file.h"

#include "bmp_metadata.h"
#include "jpeg_metadata.h"
#include "png_metadata.h"
#include "tga_metadata.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace AE::Editor {
namespace {

/// RGBA8 bytes (as the decoders return them) to PRISM's ARGB words.
[[nodiscard]] std::optional<ImageArgb> FromRgba8(const std::uint32_t width, const std::uint32_t height, const std::vector<std::byte>& rgba,
                                                 const int maxSide) {
    if (width == 0U || height == 0U || width > static_cast<std::uint32_t>(maxSide) || height > static_cast<std::uint32_t>(maxSide)) {
        return std::nullopt;
    }
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (rgba.size() < count * 4U) {
        return std::nullopt;
    }
    ImageArgb image;
    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    image.pixels.resize(count);
    for (std::size_t i = 0U; i < count; ++i) {
        const auto r = static_cast<std::uint32_t>(std::to_integer<unsigned>(rgba[i * 4U + 0U]));
        const auto g = static_cast<std::uint32_t>(std::to_integer<unsigned>(rgba[i * 4U + 1U]));
        const auto b = static_cast<std::uint32_t>(std::to_integer<unsigned>(rgba[i * 4U + 2U]));
        const auto a = static_cast<std::uint32_t>(std::to_integer<unsigned>(rgba[i * 4U + 3U]));
        image.pixels[i] = (a << 24U) | (r << 16U) | (g << 8U) | b;
    }
    return image;
}

} // namespace

std::optional<ImageArgb> LoadImageFileArgb(const std::filesystem::path& file, const std::uintmax_t maxBytes, const int maxSide) {
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(file, error);
    if (error || size == 0U || size > maxBytes) {
        return std::nullopt;
    }
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return std::nullopt;
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        return std::nullopt;
    }
    std::string extension = file.extension().generic_string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".png") {
        Asset::PngRgba8Image image;
        return Asset::DecodePngRgba8Image(bytes, image) ? FromRgba8(image.width, image.height, image.pixels, maxSide) : std::nullopt;
    }
    if (extension == ".jpg" || extension == ".jpeg") {
        Asset::JpegRgba8Image image;
        return Asset::DecodeJpegRgba8Image(bytes, image) ? FromRgba8(image.width, image.height, image.pixels, maxSide) : std::nullopt;
    }
    if (extension == ".bmp") {
        Asset::BmpRgba8Image image;
        return Asset::DecodeBmpRgba8Image(bytes, image) ? FromRgba8(image.width, image.height, image.pixels, maxSide) : std::nullopt;
    }
    if (extension == ".tga") {
        Asset::TgaRgba8Image image;
        return Asset::DecodeTgaRgba8Image(bytes, image) ? FromRgba8(image.width, image.height, image.pixels, maxSide) : std::nullopt;
    }
    return std::nullopt;
}

} // namespace AE::Editor
