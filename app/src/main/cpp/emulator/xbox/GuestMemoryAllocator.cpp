#include "GuestMemoryAllocator.h"

#include <algorithm>
#include <limits>

namespace ogx::xbox {
namespace {
constexpr uint32_t kPoolAlignment = 16U;
constexpr uint32_t kPage = static_cast<uint32_t>(ogx::cpu::x86::kGuestPageBytes);

bool IsPowerOfTwo(uint32_t value) noexcept { return value != 0U && (value & (value - 1U)) == 0U; }
uint64_t AlignUp(uint64_t value, uint32_t alignment) noexcept {
    const uint64_t mask = static_cast<uint64_t>(alignment) - 1ULL;
    return (value + mask) & ~mask;
}
}  // namespace

GuestMemoryAllocator::GuestMemoryAllocator(ogx::cpu::x86::GuestMemory& memory,
        uint32_t arenaBase, uint32_t capacityBytes, size_t maximumAllocations)
    : memory_(memory), base_(arenaBase), capacity_(capacityBytes),
      maximumAllocations_(maximumAllocations) {
    const uint64_t memoryEnd = static_cast<uint64_t>(memory_.Base()) + memory_.Size();
    const uint64_t arenaEnd = static_cast<uint64_t>(base_) + capacity_;
    valid_ = capacity_ >= kPage && (base_ % kPage) == 0U
            && maximumAllocations_ != 0U
            && base_ >= memoryEnd
            && arenaEnd <= (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL);
    if (valid_) freeBlocks_.push_back({base_, capacity_});
}

bool GuestMemoryAllocator::EnsureBacking(uint32_t endAddress) noexcept {
    if (endAddress < memory_.Base()) return false;
    const uint64_t needed = static_cast<uint64_t>(endAddress) - memory_.Base();
    if (needed > std::numeric_limits<size_t>::max()) return false;
    if (needed > memory_.Size() && !memory_.GrowTo(static_cast<size_t>(needed))) return false;
    const uint64_t currentEnd = static_cast<uint64_t>(memory_.Base()) + memory_.Size();
    committedBytes_ = static_cast<uint32_t>(std::min<uint64_t>(currentEnd > base_ ? currentEnd - base_ : 0U, capacity_));
    return true;
}

bool GuestMemoryAllocator::Allocate(uint32_t requestedBytes, uint32_t alignment,
                                    GuestAllocation* allocation) noexcept {
    if (!valid_ || allocation == nullptr || requestedBytes == 0U
            || active_.size() >= maximumAllocations_) return false;
    if (!IsPowerOfTwo(alignment) || alignment < kPoolAlignment || alignment > 65536U) return false;

    for (size_t index = 0U; index < freeBlocks_.size(); ++index) {
        const FreeBlock block = freeBlocks_[index];
        const uint64_t alignedAddress = AlignUp(block.address, alignment);
        const uint64_t rawEnd = alignedAddress + requestedBytes;
        const uint64_t reservedEnd = AlignUp(rawEnd, kPoolAlignment);
        const uint64_t blockEnd = static_cast<uint64_t>(block.address) + block.bytes;
        if (alignedAddress > std::numeric_limits<uint32_t>::max()
                || reservedEnd > blockEnd || reservedEnd > static_cast<uint64_t>(base_) + capacity_) continue;
        const uint32_t address = static_cast<uint32_t>(alignedAddress);
        const uint32_t reservedBytes = static_cast<uint32_t>(reservedEnd - alignedAddress);
        const uint32_t prefixBytes = address - block.address;
        const uint32_t suffixAddress = static_cast<uint32_t>(reservedEnd);
        const uint32_t suffixBytes = static_cast<uint32_t>(blockEnd - reservedEnd);
        std::vector<FreeBlock> updatedFreeBlocks;
        try {
            updatedFreeBlocks = freeBlocks_;
            updatedFreeBlocks.erase(updatedFreeBlocks.begin() + static_cast<std::ptrdiff_t>(index));
            if (prefixBytes != 0U) updatedFreeBlocks.push_back({block.address, prefixBytes});
            if (suffixBytes != 0U) updatedFreeBlocks.push_back({suffixAddress, suffixBytes});
            std::sort(updatedFreeBlocks.begin(), updatedFreeBlocks.end(),
                    [](const FreeBlock& lhs, const FreeBlock& rhs) { return lhs.address < rhs.address; });
        } catch (...) {
            return false;
        }
        if (!EnsureBacking(suffixAddress)) return false;
        if (!memory_.GrantRangeAccess(address, reservedBytes,
                ogx::cpu::x86::GuestAccessReadWrite)
                || !memory_.ClearRange(address, reservedBytes)) return false;

        const GuestAllocation created{address, requestedBytes, reservedBytes, alignment};
        try {
            const auto inserted = active_.emplace(address, created);
            if (!inserted.second) {
                // The block is still represented as free in freeBlocks_. Revoke
                // only pages that are now wholly free; this allocation may share
                // a 4 KiB page with another live sub-page allocation.
                RevokeFullyFreePages();
                return false;
            }
        } catch (...) {
            RevokeFullyFreePages();
            return false;
        }
        freeBlocks_.swap(updatedFreeBlocks);
        usedBytes_ += reservedBytes;
        *allocation = created;
        return true;
    }
    return false;
}

bool GuestMemoryAllocator::BuildFreeListWithBlock(uint32_t address, uint32_t bytes,
        std::vector<FreeBlock>* output) const noexcept {
    if (output == nullptr || bytes == 0U) return false;
    try {
        std::vector<FreeBlock> candidate = freeBlocks_;
        candidate.push_back({address, bytes});
        std::sort(candidate.begin(), candidate.end(),
                [](const FreeBlock& lhs, const FreeBlock& rhs) { return lhs.address < rhs.address; });
        std::vector<FreeBlock> merged;
        merged.reserve(candidate.size());
        for (const FreeBlock& block : candidate) {
            if (!merged.empty()) {
                FreeBlock& previous = merged.back();
                const uint64_t previousEnd = static_cast<uint64_t>(previous.address) + previous.bytes;
                if (previousEnd > block.address) return false; // Never merge overlapping ranges.
                if (previousEnd == block.address) {
                    if (block.bytes > std::numeric_limits<uint32_t>::max() - previous.bytes) return false;
                    previous.bytes += block.bytes;
                    continue;
                }
            }
            merged.push_back(block);
        }
        output->swap(merged);
        return true;
    } catch (...) {
        return false;
    }
}

void GuestMemoryAllocator::RevokeFullyFreePages() noexcept {
    // Revoke pages only when a complete 4 KiB page is covered by a coalesced
    // free block. This also handles small allocations that share a page: the
    // page becomes inaccessible after the final sub-page allocation is freed.
    for (const FreeBlock& block : freeBlocks_) {
        const uint64_t blockStart = block.address;
        const uint64_t blockEnd = blockStart + block.bytes;
        const uint64_t firstPage = (blockStart + kPage - 1U)
                & ~static_cast<uint64_t>(kPage - 1U);
        const uint64_t lastPageEnd = blockEnd & ~static_cast<uint64_t>(kPage - 1U);
        for (uint64_t page = firstPage; page < lastPageEnd; page += kPage) {
            if (page <= std::numeric_limits<uint32_t>::max()
                    && memory_.Contains(static_cast<uint32_t>(page), 1U)) {
                (void)memory_.SetRangeAccess(static_cast<uint32_t>(page), 1U,
                        ogx::cpu::x86::GuestAccessNone);
            }
        }
    }
}

bool GuestMemoryAllocator::Free(uint32_t guestAddress) noexcept {
    return FreeBatch(&guestAddress, 1U);
}

bool GuestMemoryAllocator::FreeBatch(const uint32_t* guestAddresses, size_t count) noexcept {
    if (!valid_ || guestAddresses == nullptr || count == 0U || count > active_.size()) return false;
    std::vector<uint32_t> orderedAddresses;
    std::vector<GuestAllocation> allocations;
    std::vector<FreeBlock> candidate;
    std::vector<FreeBlock> merged;
    uint64_t totalBytes = 0U;
    try {
        orderedAddresses.assign(guestAddresses, guestAddresses + count);
        std::sort(orderedAddresses.begin(), orderedAddresses.end());
        if (std::adjacent_find(orderedAddresses.begin(), orderedAddresses.end())
                != orderedAddresses.end()) return false;
        allocations.reserve(count);
        candidate = freeBlocks_;
        for (uint32_t address : orderedAddresses) {
            const auto found = active_.find(address);
            if (found == active_.end()) return false;
            const GuestAllocation allocation = found->second;
            if (!memory_.Contains(allocation.address, allocation.reservedBytes)
                    || !memory_.CheckAccess(allocation.address, allocation.reservedBytes,
                            ogx::cpu::x86::GuestAccessReadWrite)) return false;
            if (allocation.reservedBytes > std::numeric_limits<uint32_t>::max() - totalBytes)
                return false;
            totalBytes += allocation.reservedBytes;
            allocations.push_back(allocation);
            candidate.push_back({allocation.address, allocation.reservedBytes});
        }
        std::sort(candidate.begin(), candidate.end(),
                [](const FreeBlock& lhs, const FreeBlock& rhs) { return lhs.address < rhs.address; });
        merged.reserve(candidate.size());
        for (const FreeBlock& block : candidate) {
            if (block.bytes == 0U) return false;
            if (!merged.empty()) {
                FreeBlock& previous = merged.back();
                const uint64_t previousEnd = static_cast<uint64_t>(previous.address) + previous.bytes;
                if (previousEnd > block.address) return false;
                if (previousEnd == block.address) {
                    if (block.bytes > std::numeric_limits<uint32_t>::max() - previous.bytes) return false;
                    previous.bytes += block.bytes;
                    continue;
                }
            }
            merged.push_back(block);
        }
    } catch (...) { return false; }

    // All vector/map allocations and access checks are complete before guest
    // storage is cleared. In the single-vCPU runtime no guest can race this commit.
    for (const GuestAllocation& allocation : allocations) {
        if (!memory_.ClearRange(allocation.address, allocation.reservedBytes)) return false;
    }
    for (uint32_t address : orderedAddresses) active_.erase(address);
    usedBytes_ -= static_cast<uint32_t>(totalBytes);
    freeBlocks_.swap(merged);
    RevokeFullyFreePages();
    return true;
}

bool GuestMemoryAllocator::Owns(uint32_t guestAddress) const noexcept {
    return active_.find(guestAddress) != active_.end();
}

GuestMemoryAllocatorStats GuestMemoryAllocator::Stats() const noexcept {
    return {base_, capacity_, committedBytes_, usedBytes_, active_.size()};
}

}  // namespace ogx::xbox
