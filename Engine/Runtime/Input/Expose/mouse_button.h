// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

namespace AE::Input {

/// A mouse button. Deliberately minimal — Left/Right/Middle covers every near-term gameplay
/// need; extend (e.g. thumb buttons) when a real consumer needs it.
enum class MouseButton {
    Left,
    Right,
    Middle,

    Count, // Sentinel — array-sizes InputSystem's mouse-button-state storage. Not a real button.
};

} // namespace AE::Input
