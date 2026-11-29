// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
#include <cstdint>
namespace AE::Window {
inline constexpr std::uint32_t kMaximumDisplayModeAxis = 16384U;
inline constexpr std::uint32_t kMaximumDisplayModeRefreshRate = 1000U;
struct DisplayModeDesc final {
    std::uint32_t width = 1920U;
    std::uint32_t height = 1080U;
    std::uint32_t refreshRateHz = 0U;
};
/// Validates one caller-owned display-mode descriptor; zero refresh requests backend/default mode.
[[nodiscard]] bool ValidateDisplayModeDesc(const DisplayModeDesc& desc) noexcept;
} // namespace AE::Window
