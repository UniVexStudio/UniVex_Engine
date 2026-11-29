// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "ui_embedded_font.h"

#include <array>
#include "ui_font_ttf_bytes.inc"

namespace AE::UI {

std::span<const std::uint8_t> GetEmbeddedUIFontBytes() noexcept {
    return std::span<const std::uint8_t>{ae_ui_runtime_font_ttf_bytes};
}

} // namespace AE::UI
