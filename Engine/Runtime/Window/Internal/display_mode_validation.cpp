// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "display_mode_validation.h"
namespace AE::Window {
bool ValidateDisplayModeDesc(const DisplayModeDesc& desc) noexcept {
    return desc.width > 0U && desc.width <= kMaximumDisplayModeAxis && desc.height > 0U &&
           desc.height <= kMaximumDisplayModeAxis && desc.refreshRateHz <= kMaximumDisplayModeRefreshRate;
}
} // namespace AE::Window
