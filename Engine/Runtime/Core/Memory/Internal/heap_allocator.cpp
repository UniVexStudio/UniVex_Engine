// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "heap_allocator.h"

#include <new>

#include "engine_assert.h"
#include "alignment_utils.h"

namespace AE::Memory {

HeapAllocator::HeapAllocator(IMemoryTracker* tracker, std::string_view allocatorTag)
    : m_tracker(tracker), m_allocatorTag(allocatorTag) {}

void* HeapAllocator::Allocate(std::size_t sizeBytes, std::size_t alignment,
                                     const char* sourceFile, int sourceLine) {
    AE_ASSERT(IsValidAlignment(alignment));

    void* const pointer = ::operator new(sizeBytes, std::align_val_t{alignment});
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_outstandingAllocations.emplace(pointer, OutstandingAllocation{sizeBytes, alignment});
        m_allocatedBytes += sizeBytes;
    }

    if (m_tracker != nullptr) {
        m_tracker->RecordAllocation(pointer, sizeBytes, alignment, m_allocatorTag, sourceFile,
                                        sourceLine);
    }
    return pointer;
}

void HeapAllocator::Deallocate(void* pointer) {
    if (pointer == nullptr) {
        return;
    }

    OutstandingAllocation metadata{};
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        const auto outstandingIt = m_outstandingAllocations.find(pointer);
        AE_ASSERT(outstandingIt != m_outstandingAllocations.end());
        if (outstandingIt == m_outstandingAllocations.end()) {
            AE_ERROR("HeapAllocator: Deallocate called with a pointer this allocator never allocated "
                       "(double-free or wrong-allocator bug)");
            return;
        }

        metadata = outstandingIt->second;
        m_outstandingAllocations.erase(outstandingIt);
        m_allocatedBytes -= metadata.sizeBytes;
    }

    // Report the deallocation to the tracker before actually freeing the memory: passing
    // `pointer` to RecordDeallocation() after ::operator delete() has run trips
    // -Wuse-after-free under optimization, even though only the address value (never the
    // pointee) is used past that point.
    if (m_tracker != nullptr) {
        m_tracker->RecordDeallocation(pointer);
    }

    ::operator delete(pointer, std::align_val_t{metadata.alignment});
}

std::size_t HeapAllocator::GetAllocatedBytes() const {
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_allocatedBytes;
}

} // namespace AE::Memory
