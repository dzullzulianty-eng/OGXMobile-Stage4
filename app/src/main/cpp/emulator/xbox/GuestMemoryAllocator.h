#pragma once

#include "../cpu/x86/GuestMemory.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace ogx::xbox {

struct GuestAllocation {
    uint32_t address = 0U;
    uint32_t requestedBytes = 0U;
    uint32_t reservedBytes = 0U;
    uint32_t alignment = 0U;
    explicit operator bool() const noexcept { return address != 0U && reservedBytes != 0U; }
};

struct GuestMemoryAllocatorStats {
    uint32_t arenaBase = 0U;
    uint32_t arenaCapacityBytes = 0U;
    uint32_t committedBytes = 0U;
    uint32_t usedBytes = 0U;
    size_t activeAllocations = 0U;
};

/** Bounded first-fit guest VA allocator used by kernel pool and thread stacks.
 *  It uses 16-byte pool granularity and page alignment for contiguous blocks.
 *  The backing GuestMemory remains a contiguous host allocation and is grown lazily.
 */
class GuestMemoryAllocator final {
public:
    GuestMemoryAllocator(ogx::cpu::x86::GuestMemory& memory,
                         uint32_t arenaBase, uint32_t capacityBytes,
                         size_t maximumAllocations = 512U);

    bool IsValid() const noexcept { return valid_; }
    bool Allocate(uint32_t requestedBytes, uint32_t alignment,
                  GuestAllocation* allocation) noexcept;
    bool Free(uint32_t guestAddress) noexcept;
    bool FreeBatch(const uint32_t* guestAddresses, size_t count) noexcept;
    bool Owns(uint32_t guestAddress) const noexcept;
    GuestMemoryAllocatorStats Stats() const noexcept;

private:
    struct FreeBlock { uint32_t address; uint32_t bytes; };
    bool BuildFreeListWithBlock(uint32_t address, uint32_t bytes,
                                std::vector<FreeBlock>* output) const noexcept;
    bool EnsureBacking(uint32_t endAddress) noexcept;
    void RevokeFullyFreePages() noexcept;

    ogx::cpu::x86::GuestMemory& memory_;
    uint32_t base_ = 0U;
    uint32_t capacity_ = 0U;
    size_t maximumAllocations_ = 0U;
    bool valid_ = false;
    uint32_t committedBytes_ = 0U;
    uint32_t usedBytes_ = 0U;
    std::vector<FreeBlock> freeBlocks_;
    std::map<uint32_t, GuestAllocation> active_;
};

}  // namespace ogx::xbox
