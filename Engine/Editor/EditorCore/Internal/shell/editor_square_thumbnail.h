// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "editor_image_file.h"

namespace AE::Editor {

/// A picture made into a `size` x `size` square thumbnail, the same way whatever its shape:
///  - the largest centred square of the picture is taken (a wide or tall picture loses its sides, it is never
///    stretched),
///  - shrunk by averaging the pixels each result pixel covers (no aliasing), or enlarged smoothly,
///  - with the corners rounded by `cornerRadius` pixels (0: square corners), antialiased through the alpha.
///  - and, when `outlineArgb` has an alpha, a one-pixel outline drawn just inside the rounded edge (over the picture's
///    own edge pixels, so the picture is not shrunk or covered beyond that one ring).
/// The result is always exactly `size` x `size`, or empty when `source` is not a picture or `size` is below 1.
[[nodiscard]] ImageArgb MakeSquareThumbnail(const ImageArgb& source, int size, float cornerRadius = 0.0F, std::uint32_t outlineArgb = 0U);

} // namespace AE::Editor
