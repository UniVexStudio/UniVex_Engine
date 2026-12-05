// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "texture_residency_planner.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>

namespace AE::Render {

namespace {

[[nodiscard]] std::uint32_t ShrinkToMip(const std::uint32_t dimension, const std::uint32_t mipLevel) noexcept {
    // A mip chain halves each level and never goes below 1 texel per dimension.
    return mipLevel >= 32U ? 1U : std::max<std::uint32_t>(1U, dimension >> mipLevel);
}

[[nodiscard]] std::uint32_t ClampMip(const std::uint32_t mipLevel, const std::uint32_t mipLevels) noexcept {
    return std::min(mipLevel, mipLevels == 0U ? 0U : mipLevels - 1U);
}

} // namespace

std::uint64_t ResidentTexelCount(const std::uint32_t width, const std::uint32_t height,
                                 const std::uint32_t mipLevel) noexcept {
    return static_cast<std::uint64_t>(ShrinkToMip(width, mipLevel)) *
           static_cast<std::uint64_t>(ShrinkToMip(height, mipLevel));
}

std::vector<std::uint32_t> PlanTextureResidency(std::span<const TextureResidencyRequest> requests,
                                                const TextureResidencyConfig& config) {
    std::vector<std::uint32_t> planned(requests.size(), 0U);
    const float lodScale = std::exp2(config.lodBias);

    for (std::size_t i = 0; i < requests.size(); ++i) {
        const TextureResidencyRequest& request = requests[i];
        const std::uint32_t mipLevels = std::max<std::uint32_t>(1U, request.mipLevels);
        const std::uint32_t current = ClampMip(request.currentResidentMip, mipLevels);
        const std::uint64_t baseExtent = std::max(request.width, request.height);

        if (baseExtent == 0U || request.screenSizePixels <= 0.0F || request.importance <= 0.0F) {
            planned[i] = mipLevels - 1U; // invisible/invalid: keep only the smallest level
            continue;
        }

        // Positive lodBias makes the texture appear smaller on screen, so a coarser resident level
        // satisfies coverage (blurrier / less memory). Importance scales the opposite way.
        float effectiveScreen = request.screenSizePixels * request.importance / lodScale;
        if (effectiveScreen < 1.0F) {
            effectiveScreen = 1.0F;
        }

        const float sizeAtCurrent = static_cast<float>(ShrinkToMip(static_cast<std::uint32_t>(baseExtent), current));
        std::uint32_t desired = current;

        // Undersampled: the texture covers far more pixels than the current level provides.
        if (current > 0U && effectiveScreen >= sizeAtCurrent * 2.0F * (1.0F + config.upgradeThreshold)) {
            desired = current - 1U;
        } else if (current + 1U < mipLevels &&
                   effectiveScreen <= sizeAtCurrent * 0.5F / (1.0F + config.demoteThreshold)) {
            desired = current + 1U; // oversampled: a smaller level is enough
        }
        planned[i] = desired;
    }

    if (config.texelBudget == 0U || requests.empty()) {
        return planned;
    }

    auto totalTexels = [&]() {
        std::uint64_t sum = 0U;
        for (std::size_t i = 0; i < requests.size(); ++i) {
            sum += ResidentTexelCount(requests[i].width, requests[i].height, planned[i]);
        }
        return sum;
    };

    std::uint64_t resident = totalTexels();
    if (resident <= config.texelBudget) {
        return planned;
    }

    // Demote the least-important textures first (ties: already-blurriest first) until within budget.
    std::vector<std::size_t> order(requests.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t lhs, const std::size_t rhs) {
        if (requests[lhs].importance != requests[rhs].importance) {
            return requests[lhs].importance < requests[rhs].importance;
        }
        return planned[lhs] > planned[rhs];
    });

    bool demotedAny = true;
    while (resident > config.texelBudget && demotedAny) {
        demotedAny = false;
        for (const std::size_t index : order) {
            const std::uint32_t mipLevels = std::max<std::uint32_t>(1U, requests[index].mipLevels);
            if (planned[index] + 1U >= mipLevels) {
                continue;
            }
            resident -= ResidentTexelCount(requests[index].width, requests[index].height, planned[index]);
            ++planned[index];
            resident += ResidentTexelCount(requests[index].width, requests[index].height, planned[index]);
            demotedAny = true;
            if (resident <= config.texelBudget) {
                break;
            }
        }
    }
    return planned;
}

} // namespace AE::Render
