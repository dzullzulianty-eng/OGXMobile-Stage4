#include "GuestPaging.h"

#include <limits>
#include <new>
#include <utility>

namespace ogx::xbox {
using ogx::cpu::x86::GuestMemory;

GuestPaging::GuestPaging(GuestMemory& memory, GuestMemoryAllocator& allocator) noexcept
    : memory_(memory), allocator_(allocator) {}

GuestPaging::~GuestPaging() { Reset(); }

GuestPaging::AddressSpace* GuestPaging::FindSpace(uint32_t cr3) noexcept {
    const auto found = spaces_.find(cr3 & 0xFFFFF000U);
    return found == spaces_.end() ? nullptr : &found->second;
}

const GuestPaging::AddressSpace* GuestPaging::FindSpace(uint32_t cr3) const noexcept {
    const auto found = spaces_.find(cr3 & 0xFFFFF000U);
    return found == spaces_.end() ? nullptr : &found->second;
}

bool GuestPaging::CreateAddressSpace(uint32_t* cr3) noexcept {
    if (cr3 == nullptr || spaces_.size() >= 16U) return false;
    GuestAllocation directory;
    if (!allocator_.Allocate(kPageBytes, kPageBytes, &directory)) return false;
    if (!memory_.ClearRange(directory.address, kPageBytes)) {
        (void)allocator_.Free(directory.address);
        return false;
    }
    AddressSpace space;
    space.cr3 = directory.address;
    space.directory = directory;
    try {
        const auto inserted = spaces_.emplace(space.cr3, std::move(space));
        if (!inserted.second) {
            (void)allocator_.Free(directory.address);
            return false;
        }
    } catch (...) {
        (void)allocator_.Free(directory.address);
        return false;
    }
    *cr3 = directory.address;
    return true;
}

bool GuestPaging::EnsurePageTable(AddressSpace& space, uint32_t directoryIndex,
                                  uint32_t* tableAddress) noexcept {
    if (tableAddress == nullptr || directoryIndex >= 1024U) return false;
    const auto found = space.pageTables.find(directoryIndex);
    if (found != space.pageTables.end()) {
        *tableAddress = found->second.address;
        return true;
    }
    GuestAllocation table;
    if (!allocator_.Allocate(kPageBytes, kPageBytes, &table)
            || !memory_.ClearRange(table.address, kPageBytes)) {
        if (table) (void)allocator_.Free(table.address);
        return false;
    }
    const uint32_t pdeAddress = space.cr3 + directoryIndex * 4U;
    if (!memory_.Write32(pdeAddress, table.address | kPresent | kWritable | kUser)) {
        (void)allocator_.Free(table.address);
        return false;
    }
    try {
        space.pageTables.emplace(directoryIndex, table);
    } catch (...) {
        (void)memory_.Write32(pdeAddress, 0U);
        (void)allocator_.Free(table.address);
        return false;
    }
    *tableAddress = table.address;
    return true;
}

bool GuestPaging::MapPage(uint32_t cr3, uint32_t linearBase, uint32_t physicalBase,
                          bool writable, bool user) noexcept {
    AddressSpace* space = FindSpace(cr3);
    if (space == nullptr || (linearBase & (kPageBytes - 1U)) != 0U
            || (physicalBase & (kPageBytes - 1U)) != 0U
            || !memory_.Contains(physicalBase, kPageBytes)
            || space->mappings.size() >= kMaxTrackedMappings
            || space->mappings.find(linearBase) != space->mappings.end()) return false;
    uint32_t tableAddress = 0U;
    const uint32_t directoryIndex = linearBase >> 22U;
    if (!EnsurePageTable(*space, directoryIndex, &tableAddress)) return false;
    const uint32_t pteAddress = tableAddress + ((linearBase >> 12U) & 0x3FFU) * 4U;
    const uint32_t flags = kPresent | (writable ? kWritable : 0U) | (user ? kUser : 0U);
    if (!memory_.Write32(pteAddress, physicalBase | flags)) return false;
    try {
        space->mappings.emplace(linearBase, GuestPageMapping{linearBase, physicalBase, writable, user});
    } catch (...) {
        (void)memory_.Write32(pteAddress, 0U);
        return false;
    }
    return true;
}

bool GuestPaging::UnmapPage(uint32_t cr3, uint32_t linearBase) noexcept {
    AddressSpace* space = FindSpace(cr3);
    if (space == nullptr || (linearBase & (kPageBytes - 1U)) != 0U) return false;
    const auto mapping = space->mappings.find(linearBase);
    if (mapping == space->mappings.end()) return false;
    const auto table = space->pageTables.find(linearBase >> 22U);
    if (table == space->pageTables.end()) return false;
    const uint32_t pteAddress = table->second.address + ((linearBase >> 12U) & 0x3FFU) * 4U;
    if (!memory_.Write32(pteAddress, 0U)) return false;
    space->mappings.erase(mapping);
    return true;
}

GuestPagingStatus GuestPaging::Translate(const GuestPagingContext& context,
        uint32_t linearAddress, GuestPagingAccess access, uint32_t* physicalAddress) const noexcept {
    if (physicalAddress == nullptr || context.cpl > 3U)
        return GuestPagingStatus::InvalidParameter;
    if (!context.pagingEnabled) {
        if (!memory_.Contains(linearAddress, 1U)) return GuestPagingStatus::PhysicalOutOfRange;
        *physicalAddress = linearAddress;
        return GuestPagingStatus::PagingDisabled;
    }
    if ((context.cr3 & 0x00000FE7U) != 0U || !ValidateCr3(context.cr3))
        return GuestPagingStatus::InvalidCr3;
    const uint32_t pdeAddress = (context.cr3 & 0xFFFFF000U) + ((linearAddress >> 22U) * 4U);
    uint32_t pde = 0U;
    if (!memory_.Read32(pdeAddress, &pde)) return GuestPagingStatus::PhysicalOutOfRange;
    if ((pde & kPresent) == 0U) return GuestPagingStatus::PageNotPresent;
    if ((pde & 0x80U) != 0U) {
        if (!context.pageSizeExtensions) return GuestPagingStatus::UnsupportedLargePage;
        // This model does not implement PSE-36. Bits 13..21 of a 4 MiB PDE
        // are reserved and must not be silently discarded from the physical base.
        if ((pde & 0x003FE000U) != 0U)
            return GuestPagingStatus::UnsupportedLargePage;
        const bool userPage = (pde & kUser) != 0U;
        const bool writable = (pde & kWritable) != 0U;
        const bool userMode = context.cpl == 3U;
        if (userMode && !userPage) return GuestPagingStatus::ProtectionViolation;
        if (access == GuestPagingAccess::Write && !writable
                && (userMode || context.writeProtect)) return GuestPagingStatus::ProtectionViolation;
        const uint32_t physical = (pde & 0xFFC00000U) | (linearAddress & 0x003FFFFFU);
        if (!memory_.Contains(physical, 1U)) return GuestPagingStatus::PhysicalOutOfRange;
        *physicalAddress = physical;
        return GuestPagingStatus::Success;
    }
    const uint32_t pteAddress = (pde & 0xFFFFF000U) + (((linearAddress >> 12U) & 0x3FFU) * 4U);
    uint32_t pte = 0U;
    if (!memory_.Read32(pteAddress, &pte)) return GuestPagingStatus::PhysicalOutOfRange;
    if ((pte & kPresent) == 0U) return GuestPagingStatus::PageNotPresent;
    const bool userPage = ((pde & kUser) != 0U) && ((pte & kUser) != 0U);
    const bool writable = ((pde & kWritable) != 0U) && ((pte & kWritable) != 0U);
    const bool userMode = context.cpl == 3U;
    if (userMode && !userPage) return GuestPagingStatus::ProtectionViolation;
    if (access == GuestPagingAccess::Write && !writable
            && (userMode || context.writeProtect)) return GuestPagingStatus::ProtectionViolation;
    const uint32_t physical = (pte & 0xFFFFF000U) | (linearAddress & 0xFFFU);
    if (!memory_.Contains(physical, 1U)) return GuestPagingStatus::PhysicalOutOfRange;
    *physicalAddress = physical;
    return GuestPagingStatus::Success;
}

bool GuestPaging::ValidateCr3(uint32_t cr3) const noexcept {
    const AddressSpace* space = FindSpace(cr3);
    return space != nullptr && (cr3 & 0xFFFFF000U) == space->directory.address
            && memory_.Contains(space->directory.address, kPageBytes)
            && memory_.CheckAccess(space->directory.address, kPageBytes,
                    ogx::cpu::x86::GuestAccessReadWrite);
}

bool GuestPaging::HasMapping(uint32_t cr3, uint32_t linearBase) const noexcept {
    const AddressSpace* space = FindSpace(cr3);
    return space != nullptr && (linearBase & (kPageBytes - 1U)) == 0U
            && space->mappings.find(linearBase) != space->mappings.end();
}

size_t GuestPaging::MappingCount(uint32_t cr3) const noexcept {
    const AddressSpace* space = FindSpace(cr3);
    return space != nullptr ? space->mappings.size() : 0U;
}

void GuestPaging::Reset() noexcept {
    for (auto& item : spaces_) {
        AddressSpace& space = item.second;
        for (const auto& table : space.pageTables) (void)allocator_.Free(table.second.address);
        if (space.directory) (void)allocator_.Free(space.directory.address);
    }
    spaces_.clear();
}


GuestVirtualAddressAllocator::GuestVirtualAddressAllocator(GuestMemory&,
        GuestMemoryAllocator& physicalAllocator, GuestPaging& paging,
        uint32_t cr3, uint32_t virtualBase, uint32_t capacityBytes) noexcept
    : physicalAllocator_(physicalAllocator), paging_(paging),
      cr3_(cr3), base_(virtualBase), capacity_(capacityBytes) {
    const uint64_t end = static_cast<uint64_t>(virtualBase) + capacityBytes;
    valid_ = capacityBytes >= GuestPaging::kPageBytes
            && (virtualBase & (GuestPaging::kPageBytes - 1U)) == 0U
            && (capacityBytes & (GuestPaging::kPageBytes - 1U)) == 0U
            && end <= (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL)
            && paging_.ValidateCr3(cr3_);
    if (valid_) {
        try { freeRanges_.emplace(base_, capacity_); }
        catch (...) { valid_ = false; freeRanges_.clear(); }
    }
}

GuestVirtualAddressAllocator::~GuestVirtualAddressAllocator() {
    // Teardown must never spin forever if a PTE was externally removed or the
    // address-space metadata was damaged. At this point the owning XBE session
    // is being destroyed and no guest instruction may run again, so perform a
    // best-effort unmap followed by one bounded physical free transaction.
    while (!active_.empty()) {
        auto current = active_.begin();
        const uint32_t linearBase = current->first;
        const Allocation& allocation = current->second;
        bool allMappingsRemoved = true;
        for (size_t index = 0U; index < allocation.frames.size(); ++index) {
            const uint64_t linear = static_cast<uint64_t>(linearBase)
                    + static_cast<uint64_t>(index) * GuestPaging::kPageBytes;
            if (linear > std::numeric_limits<uint32_t>::max()) {
                allMappingsRemoved = false;
                break;
            }
            const uint32_t guestPage = static_cast<uint32_t>(linear);
            if (!paging_.UnmapPage(cr3_, guestPage) && paging_.HasMapping(cr3_, guestPage)) {
                allMappingsRemoved = false;
                break;
            }
        }
        if (!allMappingsRemoved || (!allocation.frames.empty()
                && !physicalAllocator_.FreeBatch(allocation.frames.data(), allocation.frames.size()))) {
            // A corrupted allocator record is not safe to free speculatively.
            // Stop cleanup rather than dereferencing it repeatedly or spinning.
            break;
        }
        active_.erase(current);
    }
}

bool GuestVirtualAddressAllocator::Allocate(uint32_t bytes, bool writable, bool user,
                                             uint32_t* linearBase) noexcept {
    if (!valid_ || linearBase == nullptr || bytes == 0U || active_.size() >= 1024U) return false;
    const uint64_t rounded64 = (static_cast<uint64_t>(bytes) + GuestPaging::kPageBytes - 1U)
            & ~static_cast<uint64_t>(GuestPaging::kPageBytes - 1U);
    if (rounded64 == 0U || rounded64 > std::numeric_limits<uint32_t>::max()) return false;
    const uint32_t rounded = static_cast<uint32_t>(rounded64);
    for (auto freeIt = freeRanges_.begin(); freeIt != freeRanges_.end(); ++freeIt) {
        if (freeIt->second < rounded) continue;
        const uint32_t address = freeIt->first;
        const uint32_t remaining = freeIt->second - rounded;
        const uint32_t tailAddress = address + rounded;
        bool tailInserted = false;
        if (remaining != 0U) {
            try {
                tailInserted = freeRanges_.emplace(tailAddress, remaining).second;
            } catch (...) { return false; }
            if (!tailInserted) return false;
        }

        std::vector<uint32_t> frames;
        try { frames.reserve(rounded / GuestPaging::kPageBytes); }
        catch (...) {
            if (tailInserted) freeRanges_.erase(tailAddress);
            return false;
        }
        bool mapped = true;
        for (uint32_t offset = 0U; offset < rounded; offset += GuestPaging::kPageBytes) {
            GuestAllocation frame;
            if (!physicalAllocator_.Allocate(GuestPaging::kPageBytes,
                    GuestPaging::kPageBytes, &frame)) {
                mapped = false;
                break;
            }
            if (!paging_.MapPage(cr3_, address + offset, frame.address, writable, user)) {
                (void)physicalAllocator_.Free(frame.address);
                mapped = false;
                break;
            }
            frames.push_back(frame.address);
        }
        if (!mapped) {
            for (size_t i = 0U; i < frames.size(); ++i) {
                (void)paging_.UnmapPage(cr3_, address + static_cast<uint32_t>(i) * GuestPaging::kPageBytes);
                (void)physicalAllocator_.Free(frames[i]);
            }
            if (tailInserted) freeRanges_.erase(tailAddress);
            return false;
        }

        Allocation allocation;
        allocation.bytes = rounded;
        allocation.writable = writable;
        allocation.user = user;
        allocation.frames = std::move(frames);
        try {
            const auto inserted = active_.try_emplace(address);
            if (!inserted.second) {
                for (size_t i = 0U; i < allocation.frames.size(); ++i) {
                    (void)paging_.UnmapPage(cr3_, address + static_cast<uint32_t>(i) * GuestPaging::kPageBytes);
                    (void)physicalAllocator_.Free(allocation.frames[i]);
                }
                if (tailInserted) freeRanges_.erase(tailAddress);
                return false;
            }
            inserted.first->second = std::move(allocation);
        } catch (...) {
            for (size_t i = 0U; i < allocation.frames.size(); ++i) {
                (void)paging_.UnmapPage(cr3_, address + static_cast<uint32_t>(i) * GuestPaging::kPageBytes);
                (void)physicalAllocator_.Free(allocation.frames[i]);
            }
            if (tailInserted) freeRanges_.erase(tailAddress);
            return false;
        }

        // Commit the free-list split only after every page mapping and the
        // active-allocation record have been created successfully.
        freeRanges_.erase(freeIt);
        *linearBase = address;
        return true;
    }
    return false;
}

bool GuestVirtualAddressAllocator::Free(uint32_t linearBase) noexcept {
    const auto found = active_.find(linearBase);
    if (found == active_.end()) return false;
    const Allocation& allocation = found->second;
    if (allocation.frames.empty() || allocation.bytes != allocation.frames.size() * GuestPaging::kPageBytes)
        return false;
    for (uint32_t frame : allocation.frames) if (!physicalAllocator_.Owns(frame)) return false;

    // Reserve the returned VA range before touching any PTE or physical frame.
    // Once inserted, coalescing below is allocation-free and cannot fail.
    std::map<uint32_t, uint32_t>::iterator returnedRange;
    try {
        const auto inserted = freeRanges_.emplace(linearBase, allocation.bytes);
        if (!inserted.second) return false;
        returnedRange = inserted.first;
    } catch (...) { return false; }

    size_t unmapped = 0U;
    for (; unmapped < allocation.frames.size(); ++unmapped) {
        const uint32_t address = linearBase + static_cast<uint32_t>(unmapped) * GuestPaging::kPageBytes;
        if (!paging_.UnmapPage(cr3_, address)) break;
    }
    if (unmapped != allocation.frames.size()) {
        // Restore all mappings already removed. This path is only expected if
        // the internal page-table metadata has been corrupted.
        for (size_t i = 0U; i < unmapped; ++i) {
            (void)paging_.MapPage(cr3_, linearBase + static_cast<uint32_t>(i) * GuestPaging::kPageBytes,
                    allocation.frames[i], allocation.writable, allocation.user);
        }
        freeRanges_.erase(returnedRange);
        return false;
    }

    // Free all physical frames in one prevalidated allocator transaction. If
    // the allocator cannot commit, restore the old PTEs and keep this VA live.
    if (!physicalAllocator_.FreeBatch(allocation.frames.data(), allocation.frames.size())) {
        for (size_t i = 0U; i < allocation.frames.size(); ++i) {
            (void)paging_.MapPage(cr3_, linearBase + static_cast<uint32_t>(i) * GuestPaging::kPageBytes,
                    allocation.frames[i], allocation.writable, allocation.user);
        }
        freeRanges_.erase(returnedRange);
        return false;
    }
    active_.erase(found);

    auto merged = returnedRange;
    if (merged != freeRanges_.begin()) {
        auto previous = std::prev(merged);
        if (static_cast<uint64_t>(previous->first) + previous->second == merged->first) {
            previous->second += merged->second;
            freeRanges_.erase(merged);
            merged = previous;
        }
    }
    auto next = std::next(merged);
    if (next != freeRanges_.end()
            && static_cast<uint64_t>(merged->first) + merged->second == next->first) {
        merged->second += next->second;
        freeRanges_.erase(next);
    }
    return true;
}

}  // namespace ogx::xbox
