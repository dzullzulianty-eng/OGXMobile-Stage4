#pragma once

#include "../cpu/x86/GuestMemory.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace ogx::xbox {

constexpr uint32_t kXbeHeaderMinimumSize = 0x178U;
constexpr uint32_t kXbeSectionHeaderSize = 0x38U;
constexpr uint32_t kXbeSectionWritable = 1U << 0U;
constexpr uint32_t kXbeSectionPreload = 1U << 1U;
constexpr uint32_t kXbeSectionExecutable = 1U << 2U;
constexpr size_t kXbeDefaultImageLimitBytes = 64U * 1024U * 1024U;

enum class XbeBuildFlavor : uint8_t { Unknown, Retail, Debug, Beta };

enum class XbeLoadStatus : uint8_t {
    Success,
    EmptyInput,
    TruncatedHeader,
    BadMagic,
    InvalidHeader,
    ImageTooLarge,
    InvalidSectionTable,
    InvalidSection,
    OverlappingSections,
    InvalidEntryPoint,
    InvalidCertificate
};

struct XbeSection {
    uint32_t flags = 0U;
    uint32_t virtualAddress = 0U;
    uint32_t virtualSize = 0U;
    uint32_t rawAddress = 0U;
    uint32_t rawSize = 0U;
    uint32_t nameAddress = 0U;
    uint32_t referenceCount = 0U;
    uint32_t headSharedPageReferenceAddress = 0U;
    uint32_t tailSharedPageReferenceAddress = 0U;
    std::string name;

    bool IsWritable() const noexcept { return (flags & kXbeSectionWritable) != 0U; }
    bool IsExecutable() const noexcept { return (flags & kXbeSectionExecutable) != 0U; }
    bool Contains(uint32_t address, size_t length = 1U) const noexcept;
};

struct XbeMetadata {
    uint32_t baseAddress = 0U;
    uint32_t sizeOfHeaders = 0U;
    uint32_t sizeOfImage = 0U;
    uint32_t sizeOfImageHeader = 0U;
    uint32_t timestamp = 0U;
    uint32_t certificateAddress = 0U;
    uint32_t initializationFlags = 0U;
    uint32_t encodedEntryPoint = 0U;
    uint32_t entryPoint = 0U;
    uint32_t entryPointXorKey = 0U;
    XbeBuildFlavor buildFlavor = XbeBuildFlavor::Unknown;
    uint32_t tlsDirectoryAddress = 0U;
    uint32_t stackSize = 0U;
    uint32_t encodedKernelThunkAddress = 0U;
    uint32_t kernelThunkAddress = 0U;
    uint32_t kernelThunkXorKey = 0U;
    uint32_t nonKernelImportDirectoryAddress = 0U;
    uint32_t libraryVersionCount = 0U;
    uint32_t libraryVersionAddress = 0U;
    uint32_t kernelLibraryVersionAddress = 0U;
    uint32_t xapiLibraryVersionAddress = 0U;
    uint32_t logoBitmapAddress = 0U;
    uint32_t logoBitmapSize = 0U;
    uint32_t certificateTitleId = 0U;
    std::u16string certificateTitle;
    uint32_t sectionCount = 0U;
};

struct XbeLoadOptions {
    size_t maximumImageBytes = kXbeDefaultImageLimitBytes;
    uint32_t maximumSections = 96U;
    uint32_t maximumLibraryVersions = 128U;
};

struct XbeLoadResult {
    XbeLoadStatus status = XbeLoadStatus::InvalidHeader;
    std::string message;
    XbeMetadata metadata;
    std::vector<XbeSection> sections;
    std::unique_ptr<ogx::cpu::x86::GuestMemory> memory;

    bool IsSuccess() const noexcept { return status == XbeLoadStatus::Success && memory != nullptr; }
    bool IsMapped(uint32_t address, size_t length = 1U) const noexcept;
    bool IsExecutable(uint32_t address, size_t length = 1U) const noexcept;
    bool IsWritable(uint32_t address, size_t length = 1U) const noexcept;
};

/** Bounded parser/mapper for Original Xbox XBE images.
 *
 * The loader maps the legacy XBE header and section payloads into the bounded
 * guest-memory substrate, zero-fills virtual tails, then applies 4 KiB page
 * access policy derived from section flags. This is software page protection;
 * it is separate from the still-explicit CR3/page-table model in GuestPaging.
 */
class XbeLoader {
public:
    static XbeLoadResult Load(std::span<const uint8_t> file,
                              const XbeLoadOptions& options = {});
};

const char* XbeLoadStatusName(XbeLoadStatus status) noexcept;
const char* XbeBuildFlavorName(XbeBuildFlavor flavor) noexcept;

}  // namespace ogx::xbox
