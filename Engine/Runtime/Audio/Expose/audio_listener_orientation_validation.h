// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "vector3.h"

namespace AE::Audio {

/// Validates the copied listener basis inputs used by AudioSystem. Both vectors must be finite
/// and have a finite, strictly positive squared length. This does not normalize the basis, enforce
/// orthogonality, or select an audio backend.
[[nodiscard]] bool IsAudioListenerOrientationValid(Math::Vector3 forward,
                                                       Math::Vector3 up) noexcept;

} // namespace AE::Audio
