#include "GuestMemory.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace ogx::cpu::x86 {
namespace {
constexpr uint8_t kValidAccessMask = GuestAccessRead | GuestAccessWrite | GuestAccessExecute;
size_t PageCount(size_t bytes) noexcept {
    return bytes == 0U ? 0U : 1U + ((bytes - 1U) / kGuestPageBytes);
}
}  // namespace

GuestMemory::GuestMemory(uint32_t guestBase, size_t byteSize)
    : guestBase_(guestBase), bytes_(byteSize, 0U),
      pageAccess_(PageCount(byteSize), GuestAccessReadWriteExecute) {
    if (byteSize == 0U || byteSize > static_cast<size_t>(std::numeric_limits<uint32_t>::max()))
        throw std::invalid_argument("GuestMemory size must be between 1 byte and 4 GiB - 1.");
    const uint64_t end = static_cast<uint64_t>(guestBase_) + static_cast<uint64_t>(byteSize);
    if (end > (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL))
        throw std::invalid_argument("GuestMemory range wraps the 32-bit guest address space.");
}

bool GuestMemory::GrowTo(size_t newByteSize) noexcept {
    if (newByteSize < bytes_.size() || newByteSize == 0U
            || newByteSize > static_cast<size_t>(std::numeric_limits<uint32_t>::max())) return false;
    const uint64_t end = static_cast<uint64_t>(guestBase_) + static_cast<uint64_t>(newByteSize);
    if (end > (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL)) return false;
    if (newByteSize == bytes_.size()) return true;
    try {
        const size_t newPageCount = PageCount(newByteSize);
        // Reserve both backing vectors before changing either logical size so
        // an allocation failure cannot leave byte storage and page metadata
        // with different lengths.
        bytes_.reserve(newByteSize);
        pageAccess_.reserve(newPageCount);
        bytes_.resize(newByteSize, 0U);
        pageAccess_.resize(newPageCount, defaultAccess_);
        ++generation_;
        return true;
    } catch (...) {
        return false;
    }
}

bool GuestMemory::OffsetOf(uint32_t address, size_t length, size_t* offset) const noexcept {
    if (offset == nullptr || address < guestBase_) return false;
    const uint64_t relative = static_cast<uint64_t>(address) - guestBase_;
    if (relative > bytes_.size() || length > bytes_.size() - static_cast<size_t>(relative)) return false;
    *offset = static_cast<size_t>(relative);
    return true;
}

bool GuestMemory::PagesOf(uint32_t address, size_t length,
                          size_t* first, size_t* last) const noexcept {
    if (first == nullptr || last == nullptr || length == 0U) return false;
    size_t offset = 0U;
    if (!OffsetOf(address, length, &offset)) return false;
    const size_t end = offset + length - 1U;
    *first = offset / kGuestPageBytes;
    *last = end / kGuestPageBytes;
    return *last < pageAccess_.size();
}

bool GuestMemory::Contains(uint32_t address, size_t length) const noexcept {
    size_t ignored = 0U;
    return OffsetOf(address, length, &ignored);
}

bool GuestMemory::SetDefaultAccess(uint8_t access) noexcept {
    if ((access & ~kValidAccessMask) != 0U) return false;
    defaultAccess_ = access;
    std::fill(pageAccess_.begin(), pageAccess_.end(), access);
    ++generation_;
    return true;
}

bool GuestMemory::SetRangeAccess(uint32_t address, size_t length, uint8_t access) noexcept {
    if ((access & ~kValidAccessMask) != 0U) return false;
    if (length == 0U) return Contains(address, 0U);
    size_t first = 0U, last = 0U;
    if (!PagesOf(address, length, &first, &last)) return false;
    std::fill(pageAccess_.begin() + static_cast<std::ptrdiff_t>(first),
              pageAccess_.begin() + static_cast<std::ptrdiff_t>(last + 1U), access);
    ++generation_;
    return true;
}

bool GuestMemory::GrantRangeAccess(uint32_t address, size_t length, uint8_t access) noexcept {
    if ((access & ~kValidAccessMask) != 0U) return false;
    if (length == 0U) return Contains(address, 0U);
    size_t first = 0U, last = 0U;
    if (!PagesOf(address, length, &first, &last)) return false;
    for (size_t page = first; page <= last; ++page) pageAccess_[page] |= access;
    ++generation_;
    return true;
}

bool GuestMemory::CheckAccess(uint32_t address, size_t length, uint8_t required) const noexcept {
    if ((required & ~kValidAccessMask) != 0U || required == 0U) return false;
    if (length == 0U) return Contains(address, 0U);
    size_t first = 0U, last = 0U;
    if (!PagesOf(address, length, &first, &last)) return false;
    for (size_t page = first; page <= last; ++page) {
        if ((pageAccess_[page] & required) != required) return false;
    }
    return true;
}

uint8_t GuestMemory::AccessAt(uint32_t address) const noexcept {
    if (address < guestBase_) return GuestAccessNone;
    const uint64_t relative = static_cast<uint64_t>(address) - guestBase_;
    if (relative >= bytes_.size()) return GuestAccessNone;
    const size_t page = static_cast<size_t>(relative) / kGuestPageBytes;
    return page < pageAccess_.size() ? pageAccess_[page] : static_cast<uint8_t>(GuestAccessNone);
}

bool GuestMemory::Read8(uint32_t address, uint8_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 1U, &offset)
            || !CheckAccess(address, 1U, GuestAccessRead)) return false;
    *value = bytes_[offset];
    return true;
}

bool GuestMemory::Read16(uint32_t address, uint16_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 2U, &offset)
            || !CheckAccess(address, 2U, GuestAccessRead)) return false;
    *value = static_cast<uint16_t>(bytes_[offset])
            | static_cast<uint16_t>(static_cast<uint16_t>(bytes_[offset + 1U]) << 8U);
    return true;
}

bool GuestMemory::Read32(uint32_t address, uint32_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 4U, &offset)
            || !CheckAccess(address, 4U, GuestAccessRead)) return false;
    *value = static_cast<uint32_t>(bytes_[offset])
            | (static_cast<uint32_t>(bytes_[offset + 1U]) << 8U)
            | (static_cast<uint32_t>(bytes_[offset + 2U]) << 16U)
            | (static_cast<uint32_t>(bytes_[offset + 3U]) << 24U);
    return true;
}

bool GuestMemory::ReadBytes(uint32_t address, void* destination, size_t length) const noexcept {
    size_t offset = 0U;
    if ((destination == nullptr && length != 0U) || !OffsetOf(address, length, &offset)
            || (length != 0U && !CheckAccess(address, length, GuestAccessRead))) return false;
    if (length != 0U) std::memcpy(destination, bytes_.data() + offset, length);
    return true;
}

bool GuestMemory::Fetch8(uint32_t address, uint8_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 1U, &offset)
            || !CheckAccess(address, 1U, GuestAccessExecute)) return false;
    *value = bytes_[offset];
    return true;
}

bool GuestMemory::Fetch16(uint32_t address, uint16_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 2U, &offset)
            || !CheckAccess(address, 2U, GuestAccessExecute)) return false;
    *value = static_cast<uint16_t>(bytes_[offset])
            | static_cast<uint16_t>(static_cast<uint16_t>(bytes_[offset + 1U]) << 8U);
    return true;
}

bool GuestMemory::Fetch32(uint32_t address, uint32_t* value) const noexcept {
    size_t offset = 0U;
    if (value == nullptr || !OffsetOf(address, 4U, &offset)
            || !CheckAccess(address, 4U, GuestAccessExecute)) return false;
    *value = static_cast<uint32_t>(bytes_[offset])
            | (static_cast<uint32_t>(bytes_[offset + 1U]) << 8U)
            | (static_cast<uint32_t>(bytes_[offset + 2U]) << 16U)
            | (static_cast<uint32_t>(bytes_[offset + 3U]) << 24U);
    return true;
}

bool GuestMemory::Write8(uint32_t address, uint8_t value) noexcept {
    size_t offset = 0U;
    if (!OffsetOf(address, 1U, &offset) || !CheckAccess(address, 1U, GuestAccessWrite)) return false;
    bytes_[offset] = value;
    ++generation_;
    return true;
}

bool GuestMemory::Write16(uint32_t address, uint16_t value) noexcept {
    size_t offset = 0U;
    if (!OffsetOf(address, 2U, &offset) || !CheckAccess(address, 2U, GuestAccessWrite)) return false;
    bytes_[offset] = static_cast<uint8_t>(value & 0xFFU);
    bytes_[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    ++generation_;
    return true;
}

bool GuestMemory::Write32(uint32_t address, uint32_t value) noexcept {
    size_t offset = 0U;
    if (!OffsetOf(address, 4U, &offset) || !CheckAccess(address, 4U, GuestAccessWrite)) return false;
    bytes_[offset] = static_cast<uint8_t>(value & 0xFFU);
    bytes_[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    bytes_[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    bytes_[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    ++generation_;
    return true;
}

bool GuestMemory::LoaderPatch32(uint32_t address, uint32_t value) noexcept {
    size_t offset = 0U;
    if (!OffsetOf(address, 4U, &offset)) return false;
    bytes_[offset] = static_cast<uint8_t>(value & 0xFFU);
    bytes_[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    bytes_[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    bytes_[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    ++generation_;
    return true;
}

bool GuestMemory::WriteBytes(uint32_t address, const void* source, size_t length) noexcept {
    size_t offset = 0U;
    if ((source == nullptr && length != 0U) || !OffsetOf(address, length, &offset)
            || (length != 0U && !CheckAccess(address, length, GuestAccessWrite))) return false;
    if (length != 0U) {
        std::memcpy(bytes_.data() + offset, source, length);
        ++generation_;
    }
    return true;
}

bool GuestMemory::ClearRange(uint32_t address, size_t length) noexcept {
    size_t offset = 0U;
    if (!OffsetOf(address, length, &offset)
            || (length != 0U && !CheckAccess(address, length, GuestAccessWrite))) return false;
    if (length != 0U) {
        std::memset(bytes_.data() + offset, 0, length);
        ++generation_;
    }
    return true;
}

}  // namespace ogx::cpu::x86
