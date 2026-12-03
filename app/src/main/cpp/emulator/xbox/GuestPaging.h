#pragma once

#include "GuestMemoryAllocator.h"
#include "../cpu/x86/GuestMemory.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace ogx::xbox {

enum class GuestPagingAccess : uint8_t { Read, Write, Execute };
enum class GuestPagingStatus : uint8_t {
    Success, PagingDisabled, InvalidCr3, PageNotPresent, ProtectionViolation,
    UnsupportedLargePage, PhysicalOutOfRange, InvalidParameter, ResourceLimit
};

struct GuestPagingContext {
    uint32_t cr3 = 0U;
    uint8_t cpl = 0U;
    bool pagingEnabled = true;
    bool writeProtect = true;
    bool pageSizeExtensions = false;
};

struct GuestPageMapping {
    uint32_t linearBase = 0U;
    uint32_t physicalBase = 0U;
    bool writable = false;
    bool user = false;
};

/** 32-bit non-PAE page-directory/page-table model, with 4 KiB pages only.
 *  The model is deliberately separate from GuestMemory's flat backing store;
 *  callers must explicitly translate linear addresses until the CPU memory bus
 *  is upgraded to route all guest accesses through this walker.
 */
class GuestPaging final {
public:
    static constexpr uint32_t kPageBytes = 4096U;
    static constexpr uint32_t kPresent = 1U;
    static constexpr uint32_t kWritable = 2U;
    static constexpr uint32_t kUser = 4U;
    static constexpr size_t kMaxTrackedMappings = 4096U;

    GuestPaging(ogx::cpu::x86::GuestMemory& memory,
                GuestMemoryAllocator& allocator) noexcept;
    ~GuestPaging();

    bool CreateAddressSpace(uint32_t* cr3) noexcept;
    bool MapPage(uint32_t cr3, uint32_t linearBase, uint32_t physicalBase,
                 bool writable, bool user) noexcept;
    bool UnmapPage(uint32_t cr3, uint32_t linearBase) noexcept;
    GuestPagingStatus Translate(const GuestPagingContext& context,
                                uint32_t linearAddress, GuestPagingAccess access,
                                uint32_t* physicalAddress) const noexcept;
    bool ValidateCr3(uint32_t cr3) const noexcept;
    bool HasMapping(uint32_t cr3, uint32_t linearBase) const noexcept;
    size_t MappingCount(uint32_t cr3) const noexcept;
    void Reset() noexcept;

private:
    struct AddressSpace {
        uint32_t cr3 = 0U;
        GuestAllocation directory{};
        std::map<uint32_t, GuestAllocation> pageTables;
        std::map<uint32_t, GuestPageMapping> mappings;
    };

    AddressSpace* FindSpace(uint32_t cr3) noexcept;
    const AddressSpace* FindSpace(uint32_t cr3) const noexcept;
    bool EnsurePageTable(AddressSpace& space, uint32_t directoryIndex,
                         uint32_t* tableAddress) noexcept;

    ogx::cpu::x86::GuestMemory& memory_;
    GuestMemoryAllocator& allocator_;
    std::map<uint32_t, AddressSpace> spaces_;
};


/** First-fit guest linear-address allocator backed by explicit page-table mappings. */
class GuestVirtualAddressAllocator final {
public:
    GuestVirtualAddressAllocator(ogx::cpu::x86::GuestMemory&,
            GuestMemoryAllocator& physicalAllocator, GuestPaging& paging,
            uint32_t cr3, uint32_t virtualBase, uint32_t capacityBytes) noexcept;
    ~GuestVirtualAddressAllocator();
    bool IsValid() const noexcept { return valid_; }
    bool Allocate(uint32_t bytes, bool writable, bool user, uint32_t* linearBase) noexcept;
    bool Free(uint32_t linearBase) noexcept;
    size_t ActiveAllocations() const noexcept { return active_.size(); }
    uint32_t Cr3() const noexcept { return cr3_; }
private:
    struct Allocation { uint32_t bytes = 0U; bool writable = false; bool user = false; std::vector<uint32_t> frames; };
    GuestMemoryAllocator& physicalAllocator_;
    GuestPaging& paging_;
    uint32_t cr3_ = 0U;
    uint32_t base_ = 0U;
    uint32_t capacity_ = 0U;
    bool valid_ = false;
    std::map<uint32_t, uint32_t> freeRanges_;
    std::map<uint32_t, Allocation> active_;
};

}  // namespace ogx::xbox
