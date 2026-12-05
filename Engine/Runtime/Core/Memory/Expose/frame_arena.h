// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "i_allocator.h"
#include "linear_arena.h"

namespace AE::Memory {

/// Double-buffered growable transient per-frame linear allocator.
/// Each frame alternates between two primary linear slabs so allocations produced for the
/// current frame's render/packet snapshot remain valid across frame pipelining while the other
/// buffer resets cleanly on `BeginFrame()`. Oversized spikes chain overflow slabs that recycle on
/// the next use of that buffer slot.
class FrameArena final : public IAllocator {
public:
    static constexpr std::size_t kBufferCount = 2U;
    static constexpr std::size_t kDefaultPrimaryCapacityBytes = 512U * 1024U;

    explicit FrameArena(std::size_t primaryCapacityBytes = kDefaultPrimaryCapacityBytes);

    FrameArena(const FrameArena&) = delete;
    FrameArena& operator=(const FrameArena&) = delete;

    /// Advances to the next double-buffer slot and resets its linear offset (and drops overflow slabs).
    void BeginFrame() noexcept;

    [[nodiscard]] void* Allocate(std::size_t sizeBytes, std::size_t alignment,
                                 const char* sourceFile, int sourceLine) override;
    void Deallocate(void* pointer) override;

    [[nodiscard]] std::size_t GetAllocatedBytes() const noexcept override;
    [[nodiscard]] std::size_t GetPeakBytes() const noexcept;
    [[nodiscard]] std::size_t GetActiveBufferIndex() const noexcept { return m_activeBuffer; }
    [[nodiscard]] std::size_t GetPrimaryCapacityBytes() const noexcept {
        return m_primaryCapacityBytes;
    }

private:
    struct FrameSlot final {
        explicit FrameSlot(std::size_t capacityBytes) : primary(capacityBytes) {}
        LinearArena primary;
        std::vector<std::unique_ptr<LinearArena>> overflow;
        std::size_t totalAllocatedThisFrame = 0U;
    };

    mutable std::mutex m_mutex;
    std::array<std::unique_ptr<FrameSlot>, kBufferCount> m_slots;
    std::size_t m_primaryCapacityBytes = kDefaultPrimaryCapacityBytes;
    std::size_t m_activeBuffer = 0U;
    std::size_t m_peakBytes = 0U;
};

} // namespace AE::Memory
