// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
//
// Texture-streaming residency planner — the decision engine that answers "which mip level should
// each texture keep resident this frame?" from screen-space coverage and a global texel budget.
// Deliberately free of any device/filesystem dependency so the policy is exhaustively
// unit-testable on every host; the renderer feeds it live inputs and drives the actual mip
// uploads from the result.

#include <cstdint>
#include <span>
#include <vector>

namespace AE::Render {

/// Per-texture input for one planning step.
struct TextureResidencyRequest {
    /// Base-mip dimensions (level 0). Zero disables the texture (planned to its smallest mip).
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    /// Total mip levels the texture has (>= 1).
    std::uint32_t mipLevels = 1;
    /// Largest on-screen extent of the texture in pixels this frame (0 => not visible).
    float screenSizePixels = 0.0F;
    /// Priority weight (>0). Higher keeps the texture sharper when the texel budget is tight.
    float importance = 1.0F;
    /// Current residency (0 = full resolution). Drives hysteresis so residency does not thrash.
    std::uint32_t currentResidentMip = 0;
};

/// Global planning parameters.
struct TextureResidencyConfig {
    /// Global mip bias. Positive = blurrier / less memory, negative = sharper.
    float lodBias = 0.0F;
    /// Fraction by which the on-screen size must exceed 2x the current mip's resolution before a
    /// sharper level is promoted (prevents oscillation around a boundary).
    float upgradeThreshold = 0.25F;
    /// Fraction by which the on-screen size must fall below half the current mip's resolution
    /// before a blurrier level is demoted.
    float demoteThreshold = 0.25F;
    /// Total resident texels allowed across all textures. 0 = unlimited.
    std::uint64_t texelBudget = 0;
};

/// Resident texel count of a `width`x`height` texture at `mipLevel` (each dimension clamped to
/// at least 1 texel, matching mip-chain semantics).
[[nodiscard]] std::uint64_t ResidentTexelCount(std::uint32_t width, std::uint32_t height,
                                               std::uint32_t mipLevel) noexcept;

/// Plans the resident mip level for every request (result is index-aligned with `requests`).
/// Each texture moves at most one mip step toward its coverage-implied target per call (so
/// residency converges without thrash), then, if the total exceeds `texelBudget`, the
/// least-important textures are demoted until the budget is met. Pure and deterministic.
[[nodiscard]] std::vector<std::uint32_t> PlanTextureResidency(
    std::span<const TextureResidencyRequest> requests, const TextureResidencyConfig& config);

} // namespace AE::Render
