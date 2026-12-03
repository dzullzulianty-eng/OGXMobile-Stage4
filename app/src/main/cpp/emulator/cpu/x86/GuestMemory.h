#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ogx::cpu::x86 {

constexpr size_t kGuestPageBytes = 4096U;

enum GuestAccess : uint8_t {
    GuestAccessNone = 0U,
    GuestAccessRead = 1U << 0U,
    GuestAccessWrite = 1U << 1U,
    GuestAccessExecute = 1U << 2U,
    GuestAccessReadWrite = GuestAccessRead | GuestAccessWrite,
    GuestAccessReadExecute = GuestAccessRead | GuestAccessExecute,
    GuestAccessReadWriteExecute = GuestAccessRead | GuestAccessWrite | GuestAccessExecute
};

/** A bounded contiguous 32-bit guest VA window with optional 4 KiB page permissions.
 *  The default constructor policy remains RWX for legacy CPU unit tests. XBE images
 *  switch to an explicit policy after mapping: headers/data are non-executable and
 *  writable sections are distinguished from code and read-only sections.
 */
class GuestMemory {
public:
    GuestMemory(uint32_t guestBase, size_t byteSize);

    uint32_t Base() const noexcept { return guestBase_; }
    size_t Size() const noexcept { return bytes_.size(); }
    bool GrowTo(size_t newByteSize) noexcept;
    uint64_t Generation() const noexcept { return generation_; }
    bool Contains(uint32_t address, size_t length = 1U) const noexcept;

    // Access policy is tracked per 4 KiB page relative to the page-aligned guest base.
    // SetDefaultAccess changes existing pages and the policy for future GrowTo pages.
    bool SetDefaultAccess(uint8_t access) noexcept;
    bool SetRangeAccess(uint32_t address, size_t length, uint8_t access) noexcept;
    bool GrantRangeAccess(uint32_t address, size_t length, uint8_t access) noexcept;
    bool CheckAccess(uint32_t address, size_t length, uint8_t required) const noexcept;
    uint8_t AccessAt(uint32_t address) const noexcept;

    bool Read8(uint32_t address, uint8_t* value) const noexcept;
    bool Read16(uint32_t address, uint16_t* value) const noexcept;
    bool Read32(uint32_t address, uint32_t* value) const noexcept;
    bool ReadBytes(uint32_t address, void* destination, size_t length) const noexcept;
    bool Fetch8(uint32_t address, uint8_t* value) const noexcept;
    bool Fetch16(uint32_t address, uint16_t* value) const noexcept;
    bool Fetch32(uint32_t address, uint32_t* value) const noexcept;

    bool Write8(uint32_t address, uint8_t value) noexcept;
    bool Write16(uint32_t address, uint16_t value) noexcept;
    bool Write32(uint32_t address, uint32_t value) noexcept;
    // Emulator-loader patch access: bounds-checked but independent of guest page
    // write permission. Never use this for guest CPU stores.
    bool LoaderPatch32(uint32_t address, uint32_t value) noexcept;
    bool WriteBytes(uint32_t address, const void* source, size_t length) noexcept;
    bool ClearRange(uint32_t address, size_t length) noexcept;

private:
    bool OffsetOf(uint32_t address, size_t length, size_t* offset) const noexcept;
    bool PagesOf(uint32_t address, size_t length, size_t* first, size_t* last) const noexcept;

    uint32_t guestBase_;
    std::vector<uint8_t> bytes_;
    std::vector<uint8_t> pageAccess_;
    uint8_t defaultAccess_ = GuestAccessReadWriteExecute;
    uint64_t generation_ = 0U;
};

}  // namespace ogx::cpu::x86
