#include "XbeLoader.h"

#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <utility>

namespace ogx::xbox {
namespace {

constexpr uint32_t kHeaderBaseAddressOffset = 0x104U;
constexpr uint32_t kHeaderSizeOfHeadersOffset = 0x108U;
constexpr uint32_t kHeaderSizeOfImageOffset = 0x10CU;
constexpr uint32_t kHeaderSizeOfImageHeaderOffset = 0x110U;
constexpr uint32_t kHeaderTimestampOffset = 0x114U;
constexpr uint32_t kHeaderCertificateAddressOffset = 0x118U;
constexpr uint32_t kHeaderSectionCountOffset = 0x11CU;
constexpr uint32_t kHeaderSectionHeadersAddressOffset = 0x120U;
constexpr uint32_t kHeaderInitFlagsOffset = 0x124U;
constexpr uint32_t kHeaderEntryPointOffset = 0x128U;
constexpr uint32_t kHeaderTlsDirectoryOffset = 0x12CU;
constexpr uint32_t kHeaderStackSizeOffset = 0x130U;
constexpr uint32_t kHeaderKernelThunkOffset = 0x158U;
constexpr uint32_t kHeaderNonKernelImportOffset = 0x15CU;
constexpr uint32_t kHeaderLibraryVersionCountOffset = 0x160U;
constexpr uint32_t kHeaderLibraryVersionAddressOffset = 0x164U;
constexpr uint32_t kHeaderKernelLibraryVersionOffset = 0x168U;
constexpr uint32_t kHeaderXapiLibraryVersionOffset = 0x16CU;
constexpr uint32_t kHeaderLogoBitmapAddressOffset = 0x170U;
constexpr uint32_t kHeaderLogoBitmapSizeOffset = 0x174U;

constexpr uint32_t kEntryPointXorRetail = 0xA8FC57ABU;
constexpr uint32_t kEntryPointXorDebug = 0x94859D4BU;
constexpr uint32_t kEntryPointXorBeta = 0xE682F45BU;
constexpr uint32_t kKernelThunkXorRetail = 0x5B6D40B6U;
constexpr uint32_t kKernelThunkXorDebug = 0xEFB1F152U;
constexpr uint32_t kKernelThunkXorBeta = 0x46437DCDU;
constexpr uint32_t kXbeCertificateMinimumSize = 0x5CU;
constexpr uint32_t kXbeTlsDirectorySize = 24U;
constexpr uint32_t kXbeLibraryVersionRecordSize = 16U;
constexpr uint32_t kXbeCertificateTitleOffset = 0x0CU;
constexpr uint32_t kXbeCertificateTitleChars = 40U;
constexpr size_t kMaximumSectionNameBytes = 32U;

bool Fits(size_t offset, size_t length, size_t total) noexcept {
    return offset <= total && length <= total - offset;
}

bool ReadLe32(std::span<const uint8_t> bytes, size_t offset, uint32_t* value) noexcept {
    if (value == nullptr || !Fits(offset, sizeof(uint32_t), bytes.size())) return false;
    *value = static_cast<uint32_t>(bytes[offset])
            | (static_cast<uint32_t>(bytes[offset + 1U]) << 8U)
            | (static_cast<uint32_t>(bytes[offset + 2U]) << 16U)
            | (static_cast<uint32_t>(bytes[offset + 3U]) << 24U);
    return true;
}

bool IsRangeInside(uint32_t address, uint32_t size,
                   uint32_t rangeBase, uint32_t rangeSize) noexcept {
    const uint64_t end = static_cast<uint64_t>(address) + size;
    const uint64_t rangeEnd = static_cast<uint64_t>(rangeBase) + rangeSize;
    return address >= rangeBase && end <= rangeEnd && end >= address;
}

bool ReadGuestAsciiZ(const ogx::cpu::x86::GuestMemory& memory,
                     uint32_t address, std::string* output,
                     size_t maximumLength) {
    if (output == nullptr || !memory.Contains(address, 1U)) return false;
    output->clear();
    for (size_t index = 0U; index < maximumLength; ++index) {
        uint8_t character = 0U;
        const uint64_t current = static_cast<uint64_t>(address) + index;
        if (current > std::numeric_limits<uint32_t>::max()
                || !memory.Read8(static_cast<uint32_t>(current), &character)) return false;
        if (character == 0U) return true;
        if (character < 0x20U || character > 0x7EU) return false;
        output->push_back(static_cast<char>(character));
    }
    return false;
}

XbeLoadResult Failure(XbeLoadStatus status, const char* message) {
    XbeLoadResult result;
    result.status = status;
    result.message = message;
    return result;
}

struct XorCandidate {
    uint32_t key;
    XbeBuildFlavor flavor;
};

constexpr std::array<XorCandidate, 3> kEntryPointKeys{{
    {kEntryPointXorRetail, XbeBuildFlavor::Retail},
    {kEntryPointXorDebug, XbeBuildFlavor::Debug},
    {kEntryPointXorBeta, XbeBuildFlavor::Beta}
}};

constexpr std::array<XorCandidate, 3> kKernelThunkKeys{{
    {kKernelThunkXorRetail, XbeBuildFlavor::Retail},
    {kKernelThunkXorDebug, XbeBuildFlavor::Debug},
    {kKernelThunkXorBeta, XbeBuildFlavor::Beta}
}};

}  // namespace

bool XbeSection::Contains(uint32_t address, size_t length) const noexcept {
    if (address < virtualAddress) return false;
    const uint64_t relative = static_cast<uint64_t>(address) - virtualAddress;
    return relative <= virtualSize && length <= static_cast<size_t>(virtualSize - relative);
}

bool XbeLoadResult::IsMapped(uint32_t address, size_t length) const noexcept {
    return memory != nullptr && memory->Contains(address, length);
}

bool XbeLoadResult::IsExecutable(uint32_t address, size_t length) const noexcept {
    return std::any_of(sections.begin(), sections.end(), [address, length](const XbeSection& section) {
        return section.IsExecutable() && section.Contains(address, length);
    });
}

bool XbeLoadResult::IsWritable(uint32_t address, size_t length) const noexcept {
    return std::any_of(sections.begin(), sections.end(), [address, length](const XbeSection& section) {
        return section.IsWritable() && section.Contains(address, length);
    });
}

XbeLoadResult XbeLoader::Load(std::span<const uint8_t> file,
                              const XbeLoadOptions& options) {
    if (file.empty()) return Failure(XbeLoadStatus::EmptyInput, "Input XBE is empty.");
    if (file.size() < kXbeHeaderMinimumSize)
        return Failure(XbeLoadStatus::TruncatedHeader, "XBE header is shorter than 0x178 bytes.");
    if (file[0] != 'X' || file[1] != 'B' || file[2] != 'E' || file[3] != 'H')
        return Failure(XbeLoadStatus::BadMagic, "XBE magic must be XBEH.");

    XbeMetadata metadata;
    uint32_t sectionHeadersAddress = 0U;
    if (!ReadLe32(file, kHeaderBaseAddressOffset, &metadata.baseAddress)
            || !ReadLe32(file, kHeaderSizeOfHeadersOffset, &metadata.sizeOfHeaders)
            || !ReadLe32(file, kHeaderSizeOfImageOffset, &metadata.sizeOfImage)
            || !ReadLe32(file, kHeaderSizeOfImageHeaderOffset, &metadata.sizeOfImageHeader)
            || !ReadLe32(file, kHeaderTimestampOffset, &metadata.timestamp)
            || !ReadLe32(file, kHeaderCertificateAddressOffset, &metadata.certificateAddress)
            || !ReadLe32(file, kHeaderSectionCountOffset, &metadata.sectionCount)
            || !ReadLe32(file, kHeaderSectionHeadersAddressOffset, &sectionHeadersAddress)
            || !ReadLe32(file, kHeaderInitFlagsOffset, &metadata.initializationFlags)
            || !ReadLe32(file, kHeaderEntryPointOffset, &metadata.encodedEntryPoint)
            || !ReadLe32(file, kHeaderTlsDirectoryOffset, &metadata.tlsDirectoryAddress)
            || !ReadLe32(file, kHeaderStackSizeOffset, &metadata.stackSize)
            || !ReadLe32(file, kHeaderKernelThunkOffset, &metadata.encodedKernelThunkAddress)
            || !ReadLe32(file, kHeaderNonKernelImportOffset, &metadata.nonKernelImportDirectoryAddress)
            || !ReadLe32(file, kHeaderLibraryVersionCountOffset, &metadata.libraryVersionCount)
            || !ReadLe32(file, kHeaderLibraryVersionAddressOffset, &metadata.libraryVersionAddress)
            || !ReadLe32(file, kHeaderKernelLibraryVersionOffset, &metadata.kernelLibraryVersionAddress)
            || !ReadLe32(file, kHeaderXapiLibraryVersionOffset, &metadata.xapiLibraryVersionAddress)
            || !ReadLe32(file, kHeaderLogoBitmapAddressOffset, &metadata.logoBitmapAddress)
            || !ReadLe32(file, kHeaderLogoBitmapSizeOffset, &metadata.logoBitmapSize)) {
        return Failure(XbeLoadStatus::TruncatedHeader, "One or more fixed XBE header fields are truncated.");
    }

    if (metadata.baseAddress == 0U || (metadata.baseAddress & 0xFFFU) != 0U
            || metadata.sizeOfImageHeader < kXbeHeaderMinimumSize
            || metadata.sizeOfHeaders < metadata.sizeOfImageHeader
            || metadata.sizeOfHeaders > file.size()
            || metadata.sizeOfImage < metadata.sizeOfHeaders
            || metadata.sectionCount == 0U || metadata.sectionCount > options.maximumSections
            || options.maximumImageBytes == 0U
            || metadata.sizeOfImage > options.maximumImageBytes) {
        return Failure(metadata.sizeOfImage > options.maximumImageBytes
                        ? XbeLoadStatus::ImageTooLarge : XbeLoadStatus::InvalidHeader,
                metadata.sizeOfImage > options.maximumImageBytes
                        ? "XBE image exceeds the configured memory budget."
                        : "XBE header sizes, base address or section count are invalid.");
    }

    const uint64_t imageEnd = static_cast<uint64_t>(metadata.baseAddress) + metadata.sizeOfImage;
    if (imageEnd > (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL))
        return Failure(XbeLoadStatus::InvalidHeader, "XBE virtual image range wraps the 32-bit address space.");

    const uint64_t sectionTableSize = static_cast<uint64_t>(metadata.sectionCount) * kXbeSectionHeaderSize;
    if (sectionHeadersAddress < metadata.baseAddress) {
        return Failure(XbeLoadStatus::InvalidSectionTable, "Section-header VA is below the XBE image base.");
    }
    const uint64_t sectionTableOffset64 = static_cast<uint64_t>(sectionHeadersAddress) - metadata.baseAddress;
    if (sectionTableOffset64 > std::numeric_limits<size_t>::max())
        return Failure(XbeLoadStatus::InvalidSectionTable, "Section-header offset overflows host size.");
    const size_t sectionTableOffset = static_cast<size_t>(sectionTableOffset64);
    if (!Fits(sectionTableOffset, static_cast<size_t>(sectionTableSize), metadata.sizeOfHeaders)
            || !Fits(sectionTableOffset, static_cast<size_t>(sectionTableSize), file.size())) {
        return Failure(XbeLoadStatus::InvalidSectionTable,
                "Section-header array is not fully contained in the XBE headers and file.");
    }

    XbeLoadResult result;
    result.metadata = metadata;
    result.sections.reserve(metadata.sectionCount);

    for (uint32_t index = 0U; index < metadata.sectionCount; ++index) {
        const size_t offset = sectionTableOffset + static_cast<size_t>(index) * kXbeSectionHeaderSize;
        XbeSection section;
        if (!ReadLe32(file, offset + 0x00U, &section.flags)
                || !ReadLe32(file, offset + 0x04U, &section.virtualAddress)
                || !ReadLe32(file, offset + 0x08U, &section.virtualSize)
                || !ReadLe32(file, offset + 0x0CU, &section.rawAddress)
                || !ReadLe32(file, offset + 0x10U, &section.rawSize)
                || !ReadLe32(file, offset + 0x14U, &section.nameAddress)
                || !ReadLe32(file, offset + 0x18U, &section.referenceCount)
                || !ReadLe32(file, offset + 0x1CU, &section.headSharedPageReferenceAddress)
                || !ReadLe32(file, offset + 0x20U, &section.tailSharedPageReferenceAddress)) {
            return Failure(XbeLoadStatus::InvalidSectionTable, "A section header is truncated.");
        }
        if (section.virtualSize == 0U || section.rawSize > section.virtualSize
                || !IsRangeInside(section.virtualAddress, section.virtualSize,
                                  metadata.baseAddress, metadata.sizeOfImage)
                || !Fits(section.rawAddress, section.rawSize, file.size())
                || (section.rawSize != 0U && section.rawAddress < metadata.sizeOfHeaders)
                || (section.nameAddress != 0U
                    && !IsRangeInside(section.nameAddress, 1U, metadata.baseAddress, metadata.sizeOfImage))) {
            return Failure(XbeLoadStatus::InvalidSection, "Section range, raw payload or name pointer is invalid.");
        }
        if (static_cast<uint64_t>(section.virtualAddress)
                < static_cast<uint64_t>(metadata.baseAddress) + metadata.sizeOfHeaders) {
            return Failure(XbeLoadStatus::OverlappingSections, "A section overlaps the mapped XBE header region.");
        }
        for (const XbeSection& existing : result.sections) {
            const uint64_t a0 = section.virtualAddress;
            const uint64_t a1 = a0 + section.virtualSize;
            const uint64_t b0 = existing.virtualAddress;
            const uint64_t b1 = b0 + existing.virtualSize;
            if (a0 < b1 && b0 < a1)
                return Failure(XbeLoadStatus::OverlappingSections, "XBE virtual sections overlap.");
        }
        result.sections.push_back(std::move(section));
    }

    try {
        result.memory = std::make_unique<ogx::cpu::x86::GuestMemory>(
                metadata.baseAddress, metadata.sizeOfImage);
    } catch (const std::exception&) {
        return Failure(XbeLoadStatus::ImageTooLarge, "Could not allocate the bounded XBE guest-memory image.");
    }

    if (!result.memory->WriteBytes(metadata.baseAddress, file.data(), metadata.sizeOfHeaders))
        return Failure(XbeLoadStatus::InvalidHeader, "Could not map XBE header bytes into guest memory.");

    for (const XbeSection& section : result.sections) {
        if (section.rawSize != 0U
                && !result.memory->WriteBytes(section.virtualAddress,
                        file.data() + section.rawAddress, section.rawSize)) {
            return Failure(XbeLoadStatus::InvalidSection, "Could not copy a section payload into guest memory.");
        }
        // GuestMemory is zero-initialized, so VirtualSize - RawSize is the zero-fill tail.
    }

    // Section names are virtual pointers and are resolved only after all sections have been mapped.
    for (XbeSection& section : result.sections) {
        if (section.nameAddress != 0U) {
            if (!ReadGuestAsciiZ(*result.memory, section.nameAddress,
                                 &section.name, kMaximumSectionNameBytes)) {
                return Failure(XbeLoadStatus::InvalidSection, "Section name pointer is not a bounded ASCII string.");
            }
        }
    }

    bool entryResolved = false;
    for (const XorCandidate& candidate : kEntryPointKeys) {
        const uint32_t decoded = metadata.encodedEntryPoint ^ candidate.key;
        const auto executable = std::find_if(result.sections.begin(), result.sections.end(),
                [decoded](const XbeSection& section) {
                    return section.IsExecutable() && section.Contains(decoded, 1U);
                });
        if (executable != result.sections.end()) {
            result.metadata.entryPoint = decoded;
            result.metadata.entryPointXorKey = candidate.key;
            result.metadata.buildFlavor = candidate.flavor;
            entryResolved = true;
            break;
        }
    }
    if (!entryResolved)
        return Failure(XbeLoadStatus::InvalidEntryPoint,
                "No supported retail/debug/beta XOR key resolves the entry point inside an executable section.");

    if (metadata.encodedKernelThunkAddress != 0U) {
        for (const XorCandidate& candidate : kKernelThunkKeys) {
            const uint32_t decoded = metadata.encodedKernelThunkAddress ^ candidate.key;
            if (result.memory->Contains(decoded, sizeof(uint32_t))) {
                result.metadata.kernelThunkAddress = decoded;
                result.metadata.kernelThunkXorKey = candidate.key;
                if (result.metadata.buildFlavor == XbeBuildFlavor::Unknown)
                    result.metadata.buildFlavor = candidate.flavor;
                break;
            }
        }
    }

    if (metadata.tlsDirectoryAddress != 0U
            && !result.memory->Contains(metadata.tlsDirectoryAddress, kXbeTlsDirectorySize)) {
        return Failure(XbeLoadStatus::InvalidHeader,
                "TLS directory pointer does not identify a complete mapped 24-byte structure.");
    }
    if (metadata.nonKernelImportDirectoryAddress != 0U
            && !result.memory->Contains(metadata.nonKernelImportDirectoryAddress, sizeof(uint32_t))) {
        return Failure(XbeLoadStatus::InvalidHeader,
                "Non-kernel import directory pointer is outside the mapped image.");
    }
    if (metadata.logoBitmapAddress != 0U || metadata.logoBitmapSize != 0U) {
        if (metadata.logoBitmapAddress == 0U || metadata.logoBitmapSize == 0U
                || !result.memory->Contains(metadata.logoBitmapAddress, metadata.logoBitmapSize)) {
            return Failure(XbeLoadStatus::InvalidHeader,
                    "Logo bitmap address/size does not identify a bounded mapped range.");
        }
    }
    if (metadata.kernelLibraryVersionAddress != 0U
            && !result.memory->Contains(metadata.kernelLibraryVersionAddress, kXbeLibraryVersionRecordSize)) {
        return Failure(XbeLoadStatus::InvalidHeader, "Kernel library-version pointer is outside the mapped image.");
    }
    if (metadata.xapiLibraryVersionAddress != 0U
            && !result.memory->Contains(metadata.xapiLibraryVersionAddress, kXbeLibraryVersionRecordSize)) {
        return Failure(XbeLoadStatus::InvalidHeader, "XAPI library-version pointer is outside the mapped image.");
    }

    if (metadata.certificateAddress != 0U) {
        uint32_t certificateSize = 0U;
        if (!result.memory->Read32(metadata.certificateAddress, &certificateSize)
                || certificateSize < kXbeCertificateMinimumSize
                || !result.memory->Contains(metadata.certificateAddress, certificateSize)) {
            return Failure(XbeLoadStatus::InvalidCertificate,
                    "Certificate address or declared certificate size is outside the mapped image.");
        }
        uint32_t titleId = 0U;
        if (!result.memory->Read32(metadata.certificateAddress + 0x08U, &titleId))
            return Failure(XbeLoadStatus::InvalidCertificate, "Certificate title ID is truncated.");
        result.metadata.certificateTitleId = titleId;
        for (uint32_t index = 0U; index < kXbeCertificateTitleChars; ++index) {
            uint16_t character = 0U;
            const uint64_t address = static_cast<uint64_t>(metadata.certificateAddress)
                    + kXbeCertificateTitleOffset + index * sizeof(uint16_t);
            if (address + sizeof(uint16_t) > static_cast<uint64_t>(metadata.certificateAddress) + certificateSize
                    || address > std::numeric_limits<uint32_t>::max()
                    || !result.memory->Read16(static_cast<uint32_t>(address), &character)) {
                return Failure(XbeLoadStatus::InvalidCertificate, "Certificate title is truncated.");
            }
            if (character == 0U) break;
            result.metadata.certificateTitle.push_back(static_cast<char16_t>(character));
        }
    }

    if (metadata.libraryVersionCount > options.maximumLibraryVersions)
        return Failure(XbeLoadStatus::InvalidHeader, "XBE library-version count exceeds the configured parser limit.");
    if (metadata.libraryVersionCount != 0U) {
        const uint64_t versionBytes = static_cast<uint64_t>(metadata.libraryVersionCount)
                * kXbeLibraryVersionRecordSize;
        if (metadata.libraryVersionAddress == 0U || versionBytes > std::numeric_limits<size_t>::max()
                || !result.memory->Contains(metadata.libraryVersionAddress, static_cast<size_t>(versionBytes))) {
            return Failure(XbeLoadStatus::InvalidHeader, "XBE library-version table is outside the mapped image.");
        }
    }

    // Apply the XBE section flags as a guest page-access policy only after all
    // loader metadata has been validated and copied. Header bytes are readable
    // but never writable/executable; section page permissions are the union of
    // the section's read/write/execute attributes at 4 KiB granularity.
    if (!result.memory->SetDefaultAccess(ogx::cpu::x86::GuestAccessNone)
            || !result.memory->GrantRangeAccess(metadata.baseAddress, metadata.sizeOfHeaders,
                    ogx::cpu::x86::GuestAccessRead)) {
        return Failure(XbeLoadStatus::InvalidHeader,
                "Could not establish read-only XBE header page permissions.");
    }
    for (const XbeSection& section : result.sections) {
        uint8_t access = ogx::cpu::x86::GuestAccessRead;
        if (section.IsWritable()) access |= ogx::cpu::x86::GuestAccessWrite;
        if (section.IsExecutable()) access |= ogx::cpu::x86::GuestAccessExecute;
        if (!result.memory->GrantRangeAccess(section.virtualAddress, section.virtualSize, access)) {
            return Failure(XbeLoadStatus::InvalidSection,
                    "Could not apply validated 4 KiB XBE section permissions.");
        }
    }

    result.status = XbeLoadStatus::Success;
    result.message = "XBE headers and sections mapped with 4 KiB read/write/execute page permissions; full Xbox paging is not implemented.";
    return result;
}

const char* XbeLoadStatusName(XbeLoadStatus status) noexcept {
    switch (status) {
        case XbeLoadStatus::Success: return "Success";
        case XbeLoadStatus::EmptyInput: return "EmptyInput";
        case XbeLoadStatus::TruncatedHeader: return "TruncatedHeader";
        case XbeLoadStatus::BadMagic: return "BadMagic";
        case XbeLoadStatus::InvalidHeader: return "InvalidHeader";
        case XbeLoadStatus::ImageTooLarge: return "ImageTooLarge";
        case XbeLoadStatus::InvalidSectionTable: return "InvalidSectionTable";
        case XbeLoadStatus::InvalidSection: return "InvalidSection";
        case XbeLoadStatus::OverlappingSections: return "OverlappingSections";
        case XbeLoadStatus::InvalidEntryPoint: return "InvalidEntryPoint";
        case XbeLoadStatus::InvalidCertificate: return "InvalidCertificate";
    }
    return "Unknown";
}

const char* XbeBuildFlavorName(XbeBuildFlavor flavor) noexcept {
    switch (flavor) {
        case XbeBuildFlavor::Retail: return "Retail";
        case XbeBuildFlavor::Debug: return "Debug";
        case XbeBuildFlavor::Beta: return "Beta";
        case XbeBuildFlavor::Unknown: return "Unknown";
    }
    return "Unknown";
}

}  // namespace ogx::xbox
