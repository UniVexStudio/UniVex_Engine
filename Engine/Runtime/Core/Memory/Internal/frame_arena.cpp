// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "frame_arena.h"

#include <algorithm>
#include <utility>

#include "engine_assert.h"

namespace AE::Memory {

FrameArena::FrameArena(const std::size_t primaryCapacityBytes)
    : m_primaryCapacityBytes(std::max<std::size_t>(primaryCapacityBytes, 4096U)) {
    for (std::size_t i = 0U; i < kBufferCount; ++i) {
        m_slots[i] = std::make_unique<FrameSlot>(m_primaryCapacityBytes);
    }
}

void FrameArena::BeginFrame() noexcept {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_activeBuffer = (m_activeBuffer + 1U) % kBufferCount;
    FrameSlot& slot = *m_slots[m_activeBuffer];
    slot.primary.Reset();
    slot.overflow.clear();
    slot.totalAllocatedThisFrame = 0U;
}

void* FrameArena::Allocate(const std::size_t sizeBytes, const std::size_t alignment,
                           const char* /*sourceFile*/, const int /*sourceLine*/) {
    AE_ASSERT(IsValidAlignment(alignment));
    const std::size_t allocBytes = std::max<std::size_t>(sizeBytes, 1U);
    const std::lock_guard<std::mutex> lock(m_mutex);
    FrameSlot& slot = *m_slots[m_activeBuffer];

    if (void* const ptr = slot.primary.TryAllocate(allocBytes, alignment); ptr != nullptr) {
        slot.totalAllocatedThisFrame = slot.primary.GetAllocatedBytes();
        for (const auto& extra : slot.overflow) {
            slot.totalAllocatedThisFrame += extra->GetAllocatedBytes();
        }
        m_peakBytes = std::max(m_peakBytes, slot.totalAllocatedThisFrame);
        return ptr;
    }

    for (const auto& extra : slot.overflow) {
        if (void* const ptr = extra->TryAllocate(allocBytes, alignment); ptr != nullptr) {
            slot.totalAllocatedThisFrame += allocBytes;
            m_peakBytes = std::max(m_peakBytes, slot.totalAllocatedThisFrame);
            return ptr;
        }
    }

    const std::size_t newBlockCapacity =
        std::max(m_primaryCapacityBytes, allocBytes + alignment);
    auto slab = std::make_unique<LinearArena>(newBlockCapacity);
    void* const ptr = slab->TryAllocate(allocBytes, alignment);
    AE_ASSERT(ptr != nullptr);
    slot.overflow.push_back(std::move(slab));
    slot.totalAllocatedThisFrame = slot.primary.GetAllocatedBytes();
    for (const auto& extra : slot.overflow) {
        slot.totalAllocatedThisFrame += extra->GetAllocatedBytes();
    }
    m_peakBytes = std::max(m_peakBytes, slot.totalAllocatedThisFrame);
    return ptr;
}

void FrameArena::Deallocate(void* pointer) {
    if (pointer == nullptr) {
        return;
    }
    const std::lock_guard<std::mutex> lock(m_mutex);
    // Validate pointer belongs to one of the active or prior-frame buffers.
    bool owned = false;
    for (const auto& slot : m_slots) {
        if (slot->primary.OwnsPointer(pointer)) {
            owned = true;
            break;
        }
        for (const auto& extra : slot->overflow) {
            if (extra->OwnsPointer(pointer)) {
                owned = true;
                break;
            }
        }
        if (owned) {
            break;
        }
    }
    AE_ASSERT(owned);
    static_cast<void>(owned);
}

std::size_t FrameArena::GetAllocatedBytes() const noexcept {
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_slots[m_activeBuffer]->totalAllocatedThisFrame;
}

std::size_t FrameArena::GetPeakBytes() const noexcept {
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_peakBytes;
}

} // namespace AE::Memory
