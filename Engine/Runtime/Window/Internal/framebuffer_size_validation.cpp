// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "framebuffer_size_validation.h"

namespace AE::Window {

bool ValidateFramebufferSize(const int width, const int height, std::uint32_t& outWidth,
                               std::uint32_t& outHeight) noexcept {
    if (width <= 0 || height <= 0) {
        return false;
    }

    outWidth = static_cast<std::uint32_t>(width);
    outHeight = static_cast<std::uint32_t>(height);
    return true;
}

} // namespace AE::Window
