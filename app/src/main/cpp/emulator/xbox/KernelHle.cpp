#include "KernelHle.h"
#include "KernelDispatcher.h"
#include "GuestThreadScheduler.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace ogx::xbox {
namespace {

using ogx::cpu::x86::CpuState;
using ogx::cpu::x86::Gpr;
using ogx::cpu::x86::GuestMemory;
using ogx::cpu::x86::StepResult;
using ogx::cpu::x86::StepStatus;

constexpr uint32_t kDataPageAlignment = 0x1000U;
constexpr uint32_t kDispatchLevel = 2U;
constexpr uint32_t kSynchronizeLevel = 12U;
constexpr uint32_t kMaximumIrql = 31U;
constexpr uint32_t kThreadReturnTrampolineAddress = 0xFDF00000U;
constexpr uint32_t kStatusSuccess = 0U;
constexpr uint32_t kStatusPending = 0x00000103U;
constexpr uint32_t kStatusNotSupported = 0xC00000BBU;

struct ExportDescriptor {
    uint32_t ordinal;
    const char* name;
    KernelImportKind kind;
    KernelCallConvention convention;
    uint8_t stackArgumentBytes;
    KernelService service;
    bool implemented;
    uint32_t dataOffset;
};

constexpr std::array<ExportDescriptor, 31> kKnownExports{{
    {14U, "ExAllocatePool", KernelImportKind::Function, KernelCallConvention::Stdcall, 8U, KernelService::ExAllocatePool, true, 0U},
    {15U, "ExAllocatePoolWithTag", KernelImportKind::Function, KernelCallConvention::Stdcall, 12U, KernelService::ExAllocatePoolWithTag, true, 0U},
    {16U, "ExEventObjectType", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, false, 0U},
    {17U, "ExFreePool", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::ExFreePool, true, 0U},
    {22U, "ExMutantObjectType", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, false, 0U},
    {88U, "KdDebuggerEnabled", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x28U},
    {89U, "KdDebuggerNotPresent", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x2CU},
    {103U, "KeGetCurrentIrql", KernelImportKind::Function, KernelCallConvention::Stdcall, 0U, KernelService::KeGetCurrentIrql, true, 0U},
    {120U, "KeInterruptTime", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x00U},
    {126U, "KeQueryPerformanceCounter", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::KeQueryPerformanceCounter, true, 0U},
    {127U, "KeQueryPerformanceFrequency", KernelImportKind::Function, KernelCallConvention::Stdcall, 0U, KernelService::KeQueryPerformanceFrequency, true, 0U},
    {128U, "KeQuerySystemTime", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::KeQuerySystemTime, true, 0U},
    {129U, "KeRaiseIrqlToDpcLevel", KernelImportKind::Function, KernelCallConvention::Stdcall, 0U, KernelService::KeRaiseIrqlToDpcLevel, true, 0U},
    {130U, "KeRaiseIrqlToSynchLevel", KernelImportKind::Function, KernelCallConvention::Stdcall, 0U, KernelService::KeRaiseIrqlToSynchLevel, true, 0U},
    {151U, "KeStallExecutionProcessor", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::KeStallExecutionProcessor, true, 0U},
    {154U, "KeSystemTime", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x10U},
    {156U, "KeTickCount", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x20U},
    {157U, "KeTimeIncrement", KernelImportKind::Data, KernelCallConvention::Stdcall, 0U, KernelService::Unsupported, true, 0x24U},
    {160U, "KfRaiseIrql", KernelImportKind::Function, KernelCallConvention::Fastcall, 0U, KernelService::KfRaiseIrql, true, 0U},
    {165U, "MmAllocateContiguousMemory", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::MmAllocateContiguousMemory, true, 0U},
    {171U, "MmFreeContiguousMemory", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::MmFreeContiguousMemory, true, 0U},
    {108U, "KeInitializeEvent", KernelImportKind::Function, KernelCallConvention::Stdcall, 12U, KernelService::KeInitializeEvent, true, 0U},
    {110U, "KeInitializeMutant", KernelImportKind::Function, KernelCallConvention::Stdcall, 8U, KernelService::KeInitializeMutant, true, 0U},
    {112U, "KeInitializeSemaphore", KernelImportKind::Function, KernelCallConvention::Stdcall, 12U, KernelService::KeInitializeSemaphore, true, 0U},
    {131U, "KeReleaseMutant", KernelImportKind::Function, KernelCallConvention::Stdcall, 16U, KernelService::KeReleaseMutant, true, 0U},
    {132U, "KeReleaseSemaphore", KernelImportKind::Function, KernelCallConvention::Stdcall, 16U, KernelService::KeReleaseSemaphore, true, 0U},
    {138U, "KeResetEvent", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::KeResetEvent, true, 0U},
    {145U, "KeSetEvent", KernelImportKind::Function, KernelCallConvention::Stdcall, 12U, KernelService::KeSetEvent, true, 0U},
    {159U, "KeWaitForSingleObject", KernelImportKind::Function, KernelCallConvention::Stdcall, 20U, KernelService::KeWaitForSingleObject, true, 0U},
    {254U, "PsCreateSystemThread", KernelImportKind::Function, KernelCallConvention::Stdcall, 20U, KernelService::PsCreateSystemThread, true, 0U},
    {258U, "PsTerminateSystemThread", KernelImportKind::Function, KernelCallConvention::Stdcall, 4U, KernelService::PsTerminateSystemThread, true, 0U}
}};

constexpr ExportDescriptor kKfLowerIrql{
    161U, "KfLowerIrql", KernelImportKind::Function,
    KernelCallConvention::Fastcall, 0U, KernelService::KfLowerIrql, true, 0U
};

// Complete data-export ordinal set for the retail 1..366 kernel table. The six
// supported scalar/time exports are represented in kKnownExports above; every
// other data export is rejected before any thunk slot is modified. Keeping this
// classification explicit prevents a data address from being patched as code.
constexpr std::array<uint32_t, 26> kKnownUnsupportedDataOrdinals{{
    30U, 31U, 40U, 41U, 42U, 64U, 70U, 71U, 102U,
    162U, 164U, 240U, 245U, 249U, 259U, 321U, 322U,
    323U, 324U, 325U, 326U, 353U, 354U, 355U, 356U, 357U
}};

const ExportDescriptor* FindKnownExport(uint32_t ordinal) noexcept {
    if (ordinal == kKfLowerIrql.ordinal) return &kKfLowerIrql;
    const auto found = std::find_if(kKnownExports.begin(), kKnownExports.end(),
            [ordinal](const ExportDescriptor& descriptor) { return descriptor.ordinal == ordinal; });
    return found == kKnownExports.end() ? nullptr : &*found;
}

bool IsKnownUnsupportedData(uint32_t ordinal) noexcept {
    return std::find(kKnownUnsupportedDataOrdinals.begin(),
            kKnownUnsupportedDataOrdinals.end(), ordinal) != kKnownUnsupportedDataOrdinals.end();
}

StepResult KernelFault(uint32_t address, const char* message) {
    return StepResult{StepStatus::KernelCallFault, address, 0U, message};
}

bool IsInsideImageSection(const XbeLoadResult& image, uint32_t address, size_t length) noexcept {
    return std::any_of(image.sections.begin(), image.sections.end(),
            [address, length](const XbeSection& section) { return section.Contains(address, length); });
}

bool CounterTo100ns(uint64_t counter, uint64_t frequency, uint64_t* value) noexcept {
    if (frequency == 0U || value == nullptr) return false;
    constexpr uint64_t k100nsPerSecond = 10000000ULL;
    const uint64_t wholeSeconds = counter / frequency;
    const uint64_t remainder = counter % frequency;
    if (wholeSeconds > std::numeric_limits<uint64_t>::max() / k100nsPerSecond
            || remainder > std::numeric_limits<uint64_t>::max() / k100nsPerSecond)
        return false;
    const uint64_t whole100ns = wholeSeconds * k100nsPerSecond;
    const uint64_t fractional100ns = (remainder * k100nsPerSecond) / frequency;
    if (whole100ns > std::numeric_limits<uint64_t>::max() - fractional100ns) return false;
    *value = whole100ns + fractional100ns;
    return true;
}

}  // namespace

KernelHle::KernelHle(KernelHleOptions options) : options_(options) {
    if (options_.maximumImports == 0U || options_.maximumImports > kXboxKernelMaximumImports)
        options_.maximumImports = kXboxKernelMaximumImports;
    if (options_.performanceFrequency == 0U
            || options_.performanceFrequency > std::numeric_limits<uint64_t>::max() / 10000000ULL)
        options_.performanceFrequency = 1000000ULL;
    if (options_.timeIncrement100ns == 0U) options_.timeIncrement100ns = 10000U;
    options_.maximumGuestAllocationBytes = std::clamp<uint32_t>(
            options_.maximumGuestAllocationBytes, 4096U, 64U * 1024U * 1024U);
    options_.maximumSingleAllocationBytes = std::clamp<uint32_t>(
            options_.maximumSingleAllocationBytes, 4096U, options_.maximumGuestAllocationBytes);
    options_.maximumLiveAllocations = std::clamp<size_t>(options_.maximumLiveAllocations, 1U, 4096U);
    options_.maximumGuestThreads = std::clamp<size_t>(options_.maximumGuestThreads, 1U, 32U);
    options_.guestThreadStackBytes = std::clamp<uint32_t>(options_.guestThreadStackBytes, 16U * 1024U, 256U * 1024U);
    if (options_.psCreateSystemThreadStackArgumentBytes != 20U
            && options_.psCreateSystemThreadStackArgumentBytes != 24U)
        options_.psCreateSystemThreadStackArgumentBytes = 20U;
    if (options_.kernelDataPageBytes < kDataPageAlignment)
        options_.kernelDataPageBytes = kDataPageAlignment;
    if (options_.kernelDataPageBytes > 65536U)
        options_.kernelDataPageBytes = 65536U;
}

void KernelHle::Reset() noexcept {
    if (allocator_ != nullptr) {
        for (const auto& entry : threadStacks_) (void)allocator_->Free(entry.second.address);
    }
    threadStacks_.clear();
    installed_ = false;
    memory_ = nullptr;
    allocator_.reset();
    dispatcher_.reset();
    scheduler_ = nullptr;
    imports_.clear();
    dataBaseAddress_ = 0U;
    keInterruptTimeAddress_ = 0U;
    keSystemTimeAddress_ = 0U;
    keTickCountAddress_ = 0U;
    keTimeIncrementAddress_ = 0U;
    debuggerEnabledAddress_ = 0U;
    debuggerNotPresentAddress_ = 0U;
    virtualPerformanceCounter_ = 0U;
}

KernelHleInstallResult KernelHle::Install(XbeLoadResult& image) {
    KernelHleInstallResult result;
    Reset();
    try {
        dispatcher_ = std::make_unique<KernelDispatcher>();
    } catch (...) {
        result.status = KernelHleStatus::GuestMemoryLimit;
        result.message = "Could not allocate the bounded kernel dispatcher object table.";
        return result;
    }

    if (!image.IsSuccess() || image.memory == nullptr) {
        result.status = KernelHleStatus::MissingImageMemory;
        result.message = "A successfully mapped XBE image is required before kernel imports can be resolved.";
        return result;
    }
    if (image.metadata.kernelThunkAddress == 0U) {
        result.status = KernelHleStatus::MissingThunkTable;
        result.message = "The XBE has no decoded kernel thunk-table address.";
        return result;
    }
    if ((image.metadata.kernelThunkAddress & 3U) != 0U) {
        result.status = KernelHleStatus::MisalignedThunkTable;
        result.message = "The kernel thunk table must be DWORD-aligned.";
        return result;
    }

    GuestMemory& memory = *image.memory;
    std::vector<KernelImportInfo> pending;
    try {
        pending.reserve(options_.maximumImports);
    } catch (...) {
        result.status = KernelHleStatus::GuestMemoryLimit;
        result.message = "Could not reserve the bounded XBE kernel import table.";
        return result;
    }
    bool terminated = false;
    // maximumImports limits non-zero entries; inspect one extra DWORD for the
    // required zero terminator (so exactly N imports are valid when N == cap).
    for (uint32_t index = 0U; index <= options_.maximumImports; ++index) {
        const uint64_t slotAddress64 = static_cast<uint64_t>(image.metadata.kernelThunkAddress)
                + static_cast<uint64_t>(index) * sizeof(uint32_t);
        if (slotAddress64 > std::numeric_limits<uint32_t>::max()) {
            result.status = KernelHleStatus::InvalidThunkTable;
            result.message = "Kernel thunk slot address overflows the 32-bit guest address space.";
            return result;
        }
        const uint32_t slotAddress = static_cast<uint32_t>(slotAddress64);
        uint32_t raw = 0U;
        if (!IsInsideImageSection(image, slotAddress, sizeof(uint32_t))
                || !memory.Read32(slotAddress, &raw)) {
            result.status = KernelHleStatus::InvalidThunkTable;
            result.message = "Kernel thunk table is not fully contained in mapped guest memory or has no terminator.";
            return result;
        }
        if (raw == 0U) {
            terminated = true;
            break;
        }
        if ((raw & 0x80000000U) == 0U || (raw & 0x7FFF0000U) != 0U) {
            result.status = KernelHleStatus::InvalidThunkTable;
            result.message = "A kernel thunk entry must use the 0x80000000 | 16-bit ordinal encoding.";
            return result;
        }
        const uint32_t ordinal = raw & 0xFFFFU;
        if (ordinal == 0U || ordinal > kXboxKernelMaximumOrdinal) {
            result.status = KernelHleStatus::InvalidOrdinal;
            result.message = "Kernel thunk contains an ordinal outside the known Xbox kernel export range 1..366.";
            return result;
        }

        KernelImportInfo import;
        import.slotAddress = slotAddress;
        import.originalValue = raw;
        import.ordinal = ordinal;
        import.slotIndex = index;
        const ExportDescriptor* descriptor = FindKnownExport(ordinal);
        if (descriptor != nullptr) {
            import.name = descriptor->name;
            import.kind = descriptor->kind;
            import.convention = descriptor->convention;
            import.service = descriptor->service;
            import.stackArgumentBytes = descriptor->stackArgumentBytes;
            import.dataOffset = descriptor->dataOffset;
            import.implemented = descriptor->implemented;
            if (descriptor->kind == KernelImportKind::Data) {
                if (!descriptor->implemented) {
                    result.status = KernelHleStatus::UnsupportedDataExport;
                    result.message = std::string("Data export ") + descriptor->name
                            + " is recognized but has no safe guest data representation in this stage.";
                    return result;
                }
                import.resolvedValue = 0U; // Filled after the bounded kernel-data page is mapped.
            } else {
                const uint64_t trapAddress = static_cast<uint64_t>(kKernelThunkTrapBase)
                        + static_cast<uint64_t>(index) * sizeof(uint32_t);
                if (trapAddress > std::numeric_limits<uint32_t>::max()
                        || memory.Contains(static_cast<uint32_t>(trapAddress), 1U)) {
                    result.status = KernelHleStatus::InvalidThunkTable;
                    result.message = "Synthetic kernel trap VA overlaps guest RAM or wraps the address space.";
                    return result;
                }
                import.resolvedValue = static_cast<uint32_t>(trapAddress);
            }
        } else if (IsKnownUnsupportedData(ordinal)) {
            result.status = KernelHleStatus::UnsupportedDataExport;
            result.message = "The XBE imports a known kernel data export that is not yet represented by the HLE data page (ordinal "
                    + std::to_string(ordinal) + ").";
            return result;
        } else {
            import.name = "UnimplementedXboxKernelExport";
            import.kind = KernelImportKind::Function;
            import.convention = KernelCallConvention::Stdcall;
            import.service = KernelService::Unsupported;
            import.implemented = false;
            const uint64_t trapAddress = static_cast<uint64_t>(kKernelThunkTrapBase)
                    + static_cast<uint64_t>(index) * sizeof(uint32_t);
            if (trapAddress > std::numeric_limits<uint32_t>::max()
                    || memory.Contains(static_cast<uint32_t>(trapAddress), 1U)) {
                result.status = KernelHleStatus::InvalidThunkTable;
                result.message = "Synthetic kernel trap VA overlaps guest RAM or wraps the address space.";
                return result;
            }
            import.resolvedValue = static_cast<uint32_t>(trapAddress);
        }
        try {
            pending.push_back(std::move(import));
        } catch (...) {
            result.status = KernelHleStatus::GuestMemoryLimit;
            result.message = "Could not grow the bounded XBE kernel import table.";
            return result;
        }
    }

    if (!terminated) {
        result.status = KernelHleStatus::UnterminatedThunkTable;
        result.message = "Kernel thunk table has no zero terminator within the configured import limit.";
        return result;
    }

    const bool needsDataPage = std::any_of(pending.begin(), pending.end(),
            [](const KernelImportInfo& import) { return import.kind == KernelImportKind::Data; });
    if (needsDataPage) {
        const uint64_t oldEnd = static_cast<uint64_t>(memory.Base()) + memory.Size();
        const uint64_t alignedDataBase = (oldEnd + kDataPageAlignment - 1U)
                & ~static_cast<uint64_t>(kDataPageAlignment - 1U);
        const uint64_t newEnd = alignedDataBase + options_.kernelDataPageBytes;
        if (alignedDataBase > std::numeric_limits<uint32_t>::max()
                || newEnd > (static_cast<uint64_t>(kKernelThunkTrapBase) - 0x10000ULL)
                || newEnd > (static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL)) {
            result.status = KernelHleStatus::GuestMemoryLimit;
            result.message = "There is no safe guest VA range for the bounded kernel data page.";
            return result;
        }
        const size_t newSize = static_cast<size_t>(newEnd - memory.Base());
        if (!memory.GrowTo(newSize)) {
            result.status = KernelHleStatus::GuestMemoryLimit;
            result.message = "Could not grow guest memory by the bounded kernel data page.";
            return result;
        }

        dataBaseAddress_ = static_cast<uint32_t>(alignedDataBase);
        if (!memory.SetRangeAccess(dataBaseAddress_, options_.kernelDataPageBytes,
                ogx::cpu::x86::GuestAccessReadWrite)) {
            result.status = KernelHleStatus::GuestMemoryLimit;
            result.message = "Could not grant read/write access to the bounded kernel data page.";
            return result;
        }
        keInterruptTimeAddress_ = dataBaseAddress_ + 0x00U;
        keSystemTimeAddress_ = dataBaseAddress_ + 0x10U;
        keTickCountAddress_ = dataBaseAddress_ + 0x20U;
        keTimeIncrementAddress_ = dataBaseAddress_ + 0x24U;
        debuggerEnabledAddress_ = dataBaseAddress_ + 0x28U;
        debuggerNotPresentAddress_ = dataBaseAddress_ + 0x2CU;
    }

    for (KernelImportInfo& import : pending) {
        if (import.kind != KernelImportKind::Data) continue;
        const uint64_t dataAddress = static_cast<uint64_t>(dataBaseAddress_) + import.dataOffset;
        if (dataBaseAddress_ == 0U || dataAddress > std::numeric_limits<uint32_t>::max()
                || !memory.Contains(static_cast<uint32_t>(dataAddress), sizeof(uint32_t))) {
            result.status = KernelHleStatus::UnsupportedDataExport;
            result.message = "The classified data export does not fit inside the bounded HLE data page.";
            return result;
        }
        import.resolvedValue = static_cast<uint32_t>(dataAddress);
    }

    // Initialize HLE-owned guest data before patching any import slot.
    // Function-only XBE imports do not pay for an unused 4 KiB guest page.
    if (needsDataPage
            && (!memory.Write32(dataBaseAddress_ + 0x00U, 0U)
                || !memory.Write32(dataBaseAddress_ + 0x04U, 0U)
                || !memory.Write32(dataBaseAddress_ + 0x08U, 0U)
                || !memory.Write32(dataBaseAddress_ + 0x10U, 0U)
                || !memory.Write32(dataBaseAddress_ + 0x14U, 0U)
                || !memory.Write32(dataBaseAddress_ + 0x18U, 0U)
                || !memory.Write32(keTickCountAddress_, 0U)
                || !memory.Write32(keTimeIncrementAddress_, options_.timeIncrement100ns)
                || !memory.Write32(debuggerEnabledAddress_, 0U)
                || !memory.Write32(debuggerNotPresentAddress_, 1U))) {
        result.status = KernelHleStatus::GuestMemoryFault;
        result.message = "Could not initialize HLE-owned guest kernel data.";
        return result;
    }

    const uint64_t memoryEnd = static_cast<uint64_t>(memory.Base()) + memory.Size();
    const uint64_t allocatorBase64 = (memoryEnd + kDataPageAlignment - 1U)
            & ~static_cast<uint64_t>(kDataPageAlignment - 1U);
    const uint64_t safeGuestLimit = static_cast<uint64_t>(kKernelThunkTrapBase) - 0x10000ULL;
    if (allocatorBase64 > std::numeric_limits<uint32_t>::max()
            || allocatorBase64 >= safeGuestLimit) {
        result.status = KernelHleStatus::GuestMemoryLimit;
        result.message = "There is no safe guest VA range for the bounded kernel allocator.";
        return result;
    }
    const uint32_t allocatorCapacity = static_cast<uint32_t>(std::min<uint64_t>(
            options_.maximumGuestAllocationBytes, safeGuestLimit - allocatorBase64));
    try {
        allocator_ = std::make_unique<GuestMemoryAllocator>(memory,
                static_cast<uint32_t>(allocatorBase64), allocatorCapacity,
                options_.maximumLiveAllocations);
    } catch (...) {
        allocator_.reset();
    }
    if (allocator_ == nullptr || !allocator_->IsValid()) {
        result.status = KernelHleStatus::GuestMemoryLimit;
        result.message = "Could not initialize the bounded guest memory allocator.";
        return result;
    }

    // Resolve and validate every resource before patching any XBE thunk slot.
    // A failed install must leave the original import table intact so callers
    // can report the failure or retry without parsing synthetic trap VAs.
    size_t patchedCount = 0U;
    for (; patchedCount < pending.size(); ++patchedCount) {
        const KernelImportInfo& import = pending[patchedCount];
        if (!memory.LoaderPatch32(import.slotAddress, import.resolvedValue)) break;
    }
    if (patchedCount != pending.size()) {
        bool rollbackSucceeded = true;
        for (size_t index = 0U; index < patchedCount; ++index) {
            const KernelImportInfo& import = pending[index];
            rollbackSucceeded = memory.LoaderPatch32(import.slotAddress, import.originalValue)
                    && rollbackSucceeded;
        }
        allocator_.reset();
        result.status = KernelHleStatus::GuestMemoryFault;
        result.message = rollbackSucceeded
                ? "A kernel thunk could not be patched; all earlier thunk slots were restored."
                : "A kernel thunk patch failed and rollback was incomplete; the XBE image must be discarded.";
        return result;
    }

    imports_ = std::move(pending);
    memory_ = &memory;
    installed_ = true;
    if (!UpdateDataExports()) {
        bool rollbackSucceeded = true;
        for (const KernelImportInfo& import : imports_) {
            rollbackSucceeded = memory.LoaderPatch32(import.slotAddress, import.originalValue)
                    && rollbackSucceeded;
        }
        installed_ = false;
        memory_ = nullptr;
        imports_.clear();
        allocator_.reset();
        result.status = KernelHleStatus::GuestMemoryFault;
        result.message = rollbackSucceeded
                ? "Kernel data synchronization failed; the original XBE import table was restored."
                : "Kernel data synchronization and thunk rollback both failed; the XBE image must be discarded.";
        return result;
    }

    result.status = KernelHleStatus::Success;
    result.message = "Kernel import table parsed and patched with bounded HLE function traps and guest data exports.";
    result.importCount = static_cast<uint32_t>(imports_.size());
    result.dataBaseAddress = dataBaseAddress_;
    for (const KernelImportInfo& import : imports_) {
        if (import.kind == KernelImportKind::Data) {
            ++result.dataCount;
        } else {
            ++result.functionCount;
            if (import.implemented) ++result.implementedFunctionCount;
            else ++result.stubbedFunctionCount;
        }
    }
    return result;
}

bool KernelHle::OwnsAddress(uint32_t address) const noexcept {
    if (!installed_) return false;
    if (address == kThreadReturnTrampolineAddress) return scheduler_ != nullptr;
    return std::any_of(imports_.begin(), imports_.end(), [address](const KernelImportInfo& import) {
        return import.kind == KernelImportKind::Function && import.resolvedValue == address;
    });
}

bool KernelHle::WriteSystemTime(uint32_t address, uint64_t value) noexcept {
    if (memory_ == nullptr || !memory_->Contains(address, 12U)) return false;
    const uint32_t low = static_cast<uint32_t>(value & 0xFFFFFFFFULL);
    const uint32_t high = static_cast<uint32_t>(value >> 32U);
    // KSYSTEM_TIME readers sample High1/Low/High2 and retry if the high words
    // differ. Publish High2 first and High1 last to preserve that read protocol.
    return memory_->Write32(address + 0x08U, high)
            && memory_->Write32(address + 0x00U, low)
            && memory_->Write32(address + 0x04U, high);
}

bool KernelHle::AllocateGuestMemory(uint32_t bytes, uint32_t alignment,
                                    GuestAllocation* allocation) noexcept {
    return installed_ && allocator_ != nullptr && allocator_->Allocate(bytes, alignment, allocation);
}

bool KernelHle::FreeGuestMemory(uint32_t address) noexcept {
    return installed_ && allocator_ != nullptr && allocator_->Free(address);
}

GuestMemoryAllocatorStats KernelHle::MemoryStats() const noexcept {
    return allocator_ != nullptr ? allocator_->Stats() : GuestMemoryAllocatorStats{};
}

bool KernelHle::AttachScheduler(GuestThreadScheduler* scheduler) noexcept {
    if (!installed_) return false;
    scheduler_ = scheduler; // nullptr explicitly detaches a failed/ending session.
    return true;
}

void KernelHle::OnThreadTerminated(uint32_t threadId) noexcept {
    if (dispatcher_ != nullptr && memory_ != nullptr && scheduler_ != nullptr)
        dispatcher_->OnThreadTerminated(*memory_, *scheduler_, threadId);
    const auto found = threadStacks_.find(threadId);
    if (found == threadStacks_.end()) return;
    if (allocator_ != nullptr) (void)allocator_->Free(found->second.address);
    threadStacks_.erase(found);
}

bool KernelHle::UpdateDataExports() noexcept {
    if (memory_ == nullptr) return false;
    if (dataBaseAddress_ == 0U) return true; // No data export was imported by this XBE.

    // Counter units are performance-frequency ticks. Convert them to NT 100 ns
    // units without host floating point and with explicit overflow checks.
    uint64_t interruptTime = 0U;
    if (!CounterTo100ns(virtualPerformanceCounter_, options_.performanceFrequency, &interruptTime))
        return false;
    if (options_.systemTimeBase100ns > std::numeric_limits<uint64_t>::max() - interruptTime)
        return false;
    const uint64_t systemTime = options_.systemTimeBase100ns + interruptTime;
    const uint64_t tickCount64 = options_.timeIncrement100ns == 0U
            ? 0U : interruptTime / options_.timeIncrement100ns;
    if (tickCount64 > std::numeric_limits<uint32_t>::max()) return false;
    return WriteSystemTime(keInterruptTimeAddress_, interruptTime)
            && WriteSystemTime(keSystemTimeAddress_, systemTime)
            && memory_->Write32(keTickCountAddress_, static_cast<uint32_t>(tickCount64));
}

StepResult KernelHle::Dispatch(CpuState& state, GuestMemory& memory) {
    const uint32_t trapAddress = state.eip;
    if (installed_ && memory_ == &memory && trapAddress == kThreadReturnTrampolineAddress
            && scheduler_ != nullptr) {
        const uint32_t threadId = scheduler_->CurrentThreadId();
        (void)scheduler_->TerminateCurrent(state.Reg(Gpr::Eax));
        OnThreadTerminated(threadId);
        return StepResult{StepStatus::KernelCallExecuted, trapAddress, 0U,
                "Guest system-thread start routine returned through the emulator thread-exit trampoline."};
    }
    const auto found = std::find_if(imports_.begin(), imports_.end(), [trapAddress](const KernelImportInfo& item) {
        return item.kind == KernelImportKind::Function && item.resolvedValue == trapAddress;
    });
    if (!installed_ || memory_ != &memory || found == imports_.end())
        return KernelFault(trapAddress, "Kernel HLE dispatcher received an address outside its installed thunk map.");
    if (!found->implemented || found->service == KernelService::Unsupported) {
        return StepResult{StepStatus::UnsupportedKernelCall, trapAddress, 0U,
                (found->name + " (ordinal " + std::to_string(found->ordinal)
                    + ") is recognized but has no HLE implementation in Stage 4B.").c_str()};
    }

    const uint32_t stackPointer = state.Reg(Gpr::Esp);
    uint32_t returnAddress = 0U;
    if (!memory.Read32(stackPointer, &returnAddress) || !memory.Contains(returnAddress, 1U))
        return KernelFault(trapAddress, "Kernel call has an invalid return address or unmapped guest stack.");

    const uint8_t stackArgumentBytes = found->convention == KernelCallConvention::Fastcall
            ? 0U : found->stackArgumentBytes;
    std::array<uint32_t, 5> arguments{};
    const size_t argumentCount = static_cast<size_t>(stackArgumentBytes / 4U);
    if ((stackArgumentBytes % 4U) != 0U || argumentCount > arguments.size())
        return KernelFault(trapAddress, "Kernel HLE descriptor has an invalid stack-argument size.");
    for (size_t index = 0U; index < argumentCount; ++index) {
        const uint64_t argumentAddress = static_cast<uint64_t>(stackPointer) + 4ULL
                + static_cast<uint64_t>(index) * 4ULL;
        if (argumentAddress > std::numeric_limits<uint32_t>::max()
                || !memory.Read32(static_cast<uint32_t>(argumentAddress), &arguments[index]))
            return KernelFault(trapAddress, "Kernel call argument is outside mapped guest memory.");
    }
    const uint32_t firstArgument = arguments[0];

    // Validate every guest pointer and argument range before changing guest state.
    if (found->service == KernelService::KeQueryPerformanceCounter
            && firstArgument != 0U && !memory.Contains(firstArgument, 8U))
        return KernelFault(trapAddress, "KeQueryPerformanceCounter frequency output pointer is invalid.");
    if (found->service == KernelService::KeQuerySystemTime
            && (firstArgument == 0U || !memory.Contains(firstArgument, 8U)))
        return KernelFault(trapAddress, "KeQuerySystemTime requires a valid 64-bit output pointer.");
    if (found->service == KernelService::KeStallExecutionProcessor
            && firstArgument > options_.maximumStallMicroseconds)
        return KernelFault(trapAddress, "KeStallExecutionProcessor request exceeds the bounded virtual-stall limit.");
    if (found->service == KernelService::PsCreateSystemThread) {
        const uint32_t threadHandlePointer = arguments[0];
        const uint32_t threadIdPointer = arguments[1];
        const uint32_t startRoutine = arguments[2];
        const uint32_t debuggerThread = arguments[4];
        if (threadHandlePointer == 0U || !memory.Contains(threadHandlePointer, 4U)
                || !memory.CheckAccess(threadHandlePointer, 4U, ogx::cpu::x86::GuestAccessReadWrite)
                || (threadIdPointer != 0U && (!memory.Contains(threadIdPointer, 4U)
                    || !memory.CheckAccess(threadIdPointer, 4U, ogx::cpu::x86::GuestAccessReadWrite)))
                || !memory.Contains(startRoutine, 1U)
                || !memory.CheckAccess(startRoutine, 1U, ogx::cpu::x86::GuestAccessExecute)
                || debuggerThread > 1U || scheduler_ == nullptr || allocator_ == nullptr)
            return KernelFault(trapAddress, "PsCreateSystemThread arguments, output pointers, start routine or scheduler are invalid.");
        if (options_.psCreateSystemThreadStackArgumentBytes != 20U
                && options_.psCreateSystemThreadStackArgumentBytes != 24U)
            return KernelFault(trapAddress, "PsCreateSystemThread ABI stack cleanup profile is invalid.");
    }
    if (found->service == KernelService::KeWaitForSingleObject) {
        if (arguments[0] == 0U || arguments[1] > 5U || arguments[2] > 1U || arguments[3] > 1U)
            return KernelFault(trapAddress, "KeWaitForSingleObject has invalid object, wait-reason, wait-mode or alertable arguments.");
    }

    const uint8_t effectiveStackBytes = found->service == KernelService::PsCreateSystemThread
            ? options_.psCreateSystemThreadStackArgumentBytes : stackArgumentBytes;
    const uint64_t newStack = static_cast<uint64_t>(stackPointer) + 4ULL + effectiveStackBytes;
    if (newStack > std::numeric_limits<uint32_t>::max())
        return KernelFault(trapAddress, "Kernel stdcall stack adjustment wraps the guest address space.");

    const uint8_t oldIrql = state.currentIrql;
    uint32_t returnEax = state.Reg(Gpr::Eax);
    uint32_t returnEdx = state.Reg(Gpr::Edx);
    bool terminateCurrentThread = false;
    bool yieldAfterCall = false;
    if (virtualPerformanceCounter_ == std::numeric_limits<uint64_t>::max())
        return KernelFault(trapAddress, "Virtual performance counter reached its 64-bit limit.");
    uint64_t nextCounter = virtualPerformanceCounter_ + 1ULL;
    switch (found->service) {
        case KernelService::ExAllocatePool:
        case KernelService::ExAllocatePoolWithTag: {
            const uint32_t poolType = arguments[0];
            const uint32_t requestedBytes = arguments[1];
            (void)poolType; // Guest RAM is a single bounded pool until paging/nonpaged pools exist.
            (void)arguments[2]; // Pool tag is retained only for future diagnostics.
            if (requestedBytes == 0U || requestedBytes > options_.maximumSingleAllocationBytes
                    || allocator_ == nullptr) {
                returnEax = 0U;
                break;
            }
            GuestAllocation allocation;
            if (!allocator_->Allocate(requestedBytes, 16U, &allocation)) returnEax = 0U;
            else returnEax = allocation.address;
            break;
        }
        case KernelService::ExFreePool:
        case KernelService::MmFreeContiguousMemory:
            if (firstArgument == 0U || allocator_ == nullptr || !allocator_->Free(firstArgument))
                return KernelFault(trapAddress, "Pool free received a null, foreign, or already-freed guest allocation.");
            break;
        case KernelService::MmAllocateContiguousMemory: {
            const uint32_t requestedBytes = firstArgument;
            if (requestedBytes == 0U || requestedBytes > options_.maximumSingleAllocationBytes
                    || allocator_ == nullptr) {
                returnEax = 0U;
                break;
            }
            GuestAllocation allocation;
            if (!allocator_->Allocate(requestedBytes, kDataPageAlignment, &allocation)) returnEax = 0U;
            else returnEax = allocation.address;
            break;
        }
        case KernelService::KeGetCurrentIrql:
            returnEax = state.currentIrql;
            break;
        case KernelService::KeQueryPerformanceCounter:
            if (firstArgument != 0U) {
                const uint64_t frequency = options_.performanceFrequency;
                if (!memory.Write32(firstArgument, static_cast<uint32_t>(frequency & 0xFFFFFFFFULL))
                        || !memory.Write32(firstArgument + 4U, static_cast<uint32_t>(frequency >> 32U)))
                    return KernelFault(trapAddress, "Could not write the performance-frequency output pointer.");
            }
            returnEax = static_cast<uint32_t>(virtualPerformanceCounter_ & 0xFFFFFFFFULL);
            returnEdx = static_cast<uint32_t>(virtualPerformanceCounter_ >> 32U);
            break;
        case KernelService::KeQueryPerformanceFrequency:
            returnEax = static_cast<uint32_t>(options_.performanceFrequency & 0xFFFFFFFFULL);
            returnEdx = static_cast<uint32_t>(options_.performanceFrequency >> 32U);
            break;
        case KernelService::KeQuerySystemTime: {
            uint64_t interruptTime100ns = 0U;
            if (!CounterTo100ns(virtualPerformanceCounter_, options_.performanceFrequency,
                        &interruptTime100ns)
                    || options_.systemTimeBase100ns
                        > std::numeric_limits<uint64_t>::max() - interruptTime100ns)
                return KernelFault(trapAddress, "Virtual system time overflow in KeQuerySystemTime.");
            const uint64_t systemTime = options_.systemTimeBase100ns + interruptTime100ns;
            if (!memory.Write32(firstArgument, static_cast<uint32_t>(systemTime & 0xFFFFFFFFULL))
                    || !memory.Write32(firstArgument + 4U, static_cast<uint32_t>(systemTime >> 32U)))
                return KernelFault(trapAddress, "Could not write KeQuerySystemTime output.");
            break;
        }
        case KernelService::KeRaiseIrqlToDpcLevel:
            returnEax = oldIrql;
            state.currentIrql = static_cast<uint8_t>(std::max<uint32_t>(oldIrql, kDispatchLevel));
            break;
        case KernelService::KeRaiseIrqlToSynchLevel:
            returnEax = oldIrql;
            state.currentIrql = static_cast<uint8_t>(std::max<uint32_t>(oldIrql, kSynchronizeLevel));
            break;
        case KernelService::KeStallExecutionProcessor: {
            const uint64_t stallTicks = (static_cast<uint64_t>(firstArgument)
                    * options_.performanceFrequency) / 1000000ULL;
            if (nextCounter > std::numeric_limits<uint64_t>::max() - stallTicks)
                return KernelFault(trapAddress, "Virtual performance counter overflow during KeStallExecutionProcessor.");
            nextCounter += stallTicks;
            break;
        }
        case KernelService::KfRaiseIrql: {
            const uint32_t newIrql = state.Reg(Gpr::Ecx) & 0xFFU;
            if (newIrql > kMaximumIrql || newIrql < oldIrql)
                return KernelFault(trapAddress, "KfRaiseIrql received an invalid or lower IRQL.");
            returnEax = oldIrql;
            state.currentIrql = static_cast<uint8_t>(newIrql);
            break;
        }
        case KernelService::KfLowerIrql: {
            const uint32_t newIrql = state.Reg(Gpr::Ecx) & 0xFFU;
            if (newIrql > kMaximumIrql || newIrql > oldIrql)
                return KernelFault(trapAddress, "KfLowerIrql received an invalid or higher IRQL.");
            state.currentIrql = static_cast<uint8_t>(newIrql);
            break;
        }
        case KernelService::KeInitializeEvent: {
            if (dispatcher_ == nullptr || arguments[1] > 1U || arguments[2] > 1U
                    || !dispatcher_->InitializeEvent(memory, arguments[0],
                        static_cast<DispatcherObjectKind>(arguments[1]), arguments[2] != 0U))
                return KernelFault(trapAddress, "KeInitializeEvent rejected its type, state or guest object storage.");
            break;
        }
        case KernelService::KeInitializeSemaphore:
            if (dispatcher_ == nullptr || arguments[1] > 0x7FFFFFFFU || arguments[2] > 0x7FFFFFFFU
                    || !dispatcher_->InitializeSemaphore(memory, arguments[0],
                        static_cast<int32_t>(arguments[1]), static_cast<int32_t>(arguments[2])))
                return KernelFault(trapAddress, "KeInitializeSemaphore rejected its count, limit or guest object storage.");
            break;
        case KernelService::KeInitializeMutant:
            if (dispatcher_ == nullptr || arguments[1] > 1U || scheduler_ == nullptr
                    || !dispatcher_->InitializeMutant(memory, arguments[0],
                        scheduler_->CurrentThreadId(), arguments[1] != 0U))
                return KernelFault(trapAddress, "KeInitializeMutant rejected its owner or guest object storage.");
            break;
        case KernelService::KeSetEvent: {
            int32_t previous = 0;
            if (dispatcher_ == nullptr || scheduler_ == nullptr
                    || arguments[1] > 31U || arguments[2] > 1U
                    || !dispatcher_->SetEvent(memory, *scheduler_, arguments[0], &previous))
                return KernelFault(trapAddress, "KeSetEvent rejected its object, increment or wait arguments.");
            returnEax = static_cast<uint32_t>(previous);
            yieldAfterCall = arguments[2] == 0U; // Wait=TRUE must flow directly into KeWaitXxx without a scheduler switch.
            break;
        }
        case KernelService::KeResetEvent: {
            int32_t previous = 0;
            if (dispatcher_ == nullptr || !dispatcher_->ResetEvent(memory, arguments[0], &previous))
                return KernelFault(trapAddress, "KeResetEvent rejected its event object.");
            returnEax = static_cast<uint32_t>(previous);
            break;
        }
        case KernelService::KeReleaseSemaphore: {
            int32_t previous = 0;
            if (dispatcher_ == nullptr || scheduler_ == nullptr
                    || arguments[1] > 31U || arguments[2] > 0x7FFFFFFFU
                    || arguments[3] > 1U
                    || !dispatcher_->ReleaseSemaphore(memory, *scheduler_, arguments[0],
                        static_cast<int32_t>(arguments[2]), &previous))
                return KernelFault(trapAddress, "KeReleaseSemaphore rejected its object, adjustment or wait arguments.");
            returnEax = static_cast<uint32_t>(previous);
            yieldAfterCall = arguments[3] == 0U; // Wait=TRUE suppresses a context switch before the paired wait.
            break;
        }
        case KernelService::KeReleaseMutant: {
            int32_t previous = 0;
            // Xbox export ordering: Mutant, Increment, Abandoned, Wait.
            if (dispatcher_ == nullptr || arguments[1] > 31U || arguments[2] > 1U || arguments[3] > 1U
                    || scheduler_ == nullptr
                    || !dispatcher_->ReleaseMutant(memory, *scheduler_, arguments[0],
                        scheduler_->CurrentThreadId(), arguments[2] != 0U, &previous))
                return KernelFault(trapAddress, "KeReleaseMutant rejected the owner or its arguments.");
            returnEax = static_cast<uint32_t>(previous);
            yieldAfterCall = arguments[3] == 0U; // Wait=TRUE suppresses a context switch before the paired wait.
            break;
        }
        case KernelService::KeWaitForSingleObject: {
            if (arguments[4] != 0U) {
                returnEax = kStatusNotSupported; // finite timeout/relative-time conversion is not yet modelled
                break;
            }
            if (arguments[3] != 0U) {
                returnEax = kStatusNotSupported; // alertable/APC delivery is not part of this cooperative profile
                break;
            }
            if (dispatcher_ == nullptr || scheduler_ == nullptr)
                return KernelFault(trapAddress, "Dispatcher scheduler is not attached to the XBE execution session.");
            const DispatcherWaitResult waitResult = dispatcher_->WaitForSingleObject(memory,
                    *scheduler_, arguments[0]);
            if (waitResult == DispatcherWaitResult::Acquired) returnEax = kStatusSuccess;
            else if (waitResult == DispatcherWaitResult::AbandonedAcquired) returnEax = 0x00000080U;
            else if (waitResult == DispatcherWaitResult::Blocked) {
                returnEax = kStatusPending;
                // State/EIP/ESP below are saved into the blocked context. The
                // scheduler has already selected a different runnable thread.
            } else return KernelFault(trapAddress, "KeWaitForSingleObject rejected the dispatcher object or exhausted waiter capacity.");
            break;
        }
        case KernelService::PsCreateSystemThread: {
            if (scheduler_ == nullptr || allocator_ == nullptr)
                return KernelFault(trapAddress, "Thread scheduler or guest allocator is not attached.");
            // Output locations and the entry point are validated before allocating
            // or registering a thread, so a bad guest pointer cannot leave a
            // partially published handle or a runnable orphan thread.
            const uint32_t handleAddress = arguments[0];
            const uint32_t threadIdAddress = arguments[1];
            const uint32_t startRoutine = arguments[2];
            const bool outputPointersValid = handleAddress != 0U
                    && memory.Contains(handleAddress, sizeof(uint32_t))
                    && memory.CheckAccess(handleAddress, sizeof(uint32_t), ogx::cpu::x86::GuestAccessReadWrite)
                    && (threadIdAddress == 0U
                        || (memory.Contains(threadIdAddress, sizeof(uint32_t))
                            && memory.CheckAccess(threadIdAddress, sizeof(uint32_t), ogx::cpu::x86::GuestAccessReadWrite)
                            && (static_cast<uint64_t>(handleAddress) + sizeof(uint32_t) <= threadIdAddress
                                || static_cast<uint64_t>(threadIdAddress) + sizeof(uint32_t) <= handleAddress)));
            if (!outputPointersValid || !memory.Contains(startRoutine, 1U)
                    || !memory.CheckAccess(startRoutine, 1U, ogx::cpu::x86::GuestAccessExecute))
                return KernelFault(trapAddress,
                        "PsCreateSystemThread requires distinct writable output slots and an executable start routine.");
            if (scheduler_->ActiveThreadCount() >= options_.maximumGuestThreads
                    || scheduler_->ActiveThreadCount() >= scheduler_->MaximumThreads()) {
                returnEax = 0xC000009AU; // STATUS_INSUFFICIENT_RESOURCES
                break;
            }
            uint32_t oldHandle = 0U;
            uint32_t oldThreadId = 0U;
            if (!memory.Read32(handleAddress, &oldHandle)
                    || (threadIdAddress != 0U && !memory.Read32(threadIdAddress, &oldThreadId)))
                return KernelFault(trapAddress, "PsCreateSystemThread could not snapshot output slots.");

            GuestAllocation childStack;
            if (!allocator_->Allocate(options_.guestThreadStackBytes, kDataPageAlignment, &childStack)) {
                returnEax = 0xC000009AU; // STATUS_INSUFFICIENT_RESOURCES
                break;
            }
            const uint64_t stackTop64 = static_cast<uint64_t>(childStack.address) + childStack.reservedBytes;
            if (stackTop64 > std::numeric_limits<uint32_t>::max() || childStack.reservedBytes < 8U) {
                (void)allocator_->Free(childStack.address);
                returnEax = 0xC000009AU;
                break;
            }
            CpuState child = state;
            const uint32_t childStackTop = static_cast<uint32_t>(stackTop64 & ~0x0FULL);
            const uint32_t childEsp = childStackTop - 8U;
            if (!memory.Write32(childEsp, kThreadReturnTrampolineAddress)
                    || !memory.Write32(childEsp + 4U, arguments[3])) {
                (void)allocator_->Free(childStack.address);
                return KernelFault(trapAddress, "Could not initialize the guest system-thread stack frame.");
            }
            child.eip = startRoutine;
            child.Reg(Gpr::Esp) = childEsp;
            child.halted = false;
            child.pendingException = false;
            child.pendingExceptionVector = 0U;
            child.pendingExceptionEip = 0U;
            child.currentIrql = 0U;
            uint32_t childId = 0U;
            if (!scheduler_->RegisterRunnable(child, childStack.address,
                    childStack.reservedBytes, &childId)) {
                (void)allocator_->Free(childStack.address);
                returnEax = 0xC000009AU;
                break;
            }
            const uint32_t guestHandle = 0xE1000000U | (childId & 0x0000FFFFU);
            bool stackTracked = false;
            try {
                stackTracked = threadStacks_.emplace(childId, childStack).second;
            } catch (...) {
                stackTracked = false;
            }
            if (!stackTracked) {
                (void)scheduler_->TerminateThread(childId, 0xC000009AU);
                (void)allocator_->Free(childStack.address);
                returnEax = 0xC000009AU;
                break;
            }
            const bool outputsCommitted = memory.Write32(handleAddress, guestHandle)
                    && (threadIdAddress == 0U || memory.Write32(threadIdAddress, childId));
            if (!outputsCommitted) {
                // The memory is single-vCPU and was prevalidated. Still roll back
                // defensively if an embedding changes guest permissions mid-call.
                (void)memory.Write32(handleAddress, oldHandle);
                if (threadIdAddress != 0U) (void)memory.Write32(threadIdAddress, oldThreadId);
                (void)scheduler_->TerminateThread(childId, 0xC000000DU);
                OnThreadTerminated(childId);
                return KernelFault(trapAddress, "Could not commit PsCreateSystemThread output handles; outputs and thread resources were rolled back.");
            }
            returnEax = kStatusSuccess;
            break;
        }
        case KernelService::PsTerminateSystemThread:
            if (scheduler_ == nullptr)
                return KernelFault(trapAddress, "PsTerminateSystemThread has no attached scheduler.");
            returnEax = arguments[0];
            terminateCurrentThread = true;
            break;
        case KernelService::Unsupported:
            return StepResult{StepStatus::UnsupportedKernelCall, trapAddress, 0U,
                    "Xbox kernel export is not implemented."};
    }

    state.eip = returnAddress;
    state.Reg(Gpr::Esp) = static_cast<uint32_t>(newStack);
    state.Reg(Gpr::Eax) = returnEax;
    state.Reg(Gpr::Edx) = returnEdx;
    if (terminateCurrentThread && scheduler_ != nullptr) {
        const uint32_t threadId = scheduler_->CurrentThreadId();
        (void)scheduler_->TerminateCurrent(returnEax);
        OnThreadTerminated(threadId);
    }
    if (yieldAfterCall && scheduler_ != nullptr) (void)scheduler_->Yield();
    virtualPerformanceCounter_ = nextCounter;
    if (!UpdateDataExports())
        return KernelFault(trapAddress, "Kernel virtual clock could not update exported guest data.");
    return StepResult{StepStatus::KernelCallExecuted, trapAddress, 0U,
            (found->name + " HLE service executed.").c_str()};
}

const char* KernelHle::StatusName(KernelHleStatus status) noexcept {
    switch (status) {
        case KernelHleStatus::Success: return "Success";
        case KernelHleStatus::MissingImageMemory: return "MissingImageMemory";
        case KernelHleStatus::MissingThunkTable: return "MissingThunkTable";
        case KernelHleStatus::MisalignedThunkTable: return "MisalignedThunkTable";
        case KernelHleStatus::InvalidThunkTable: return "InvalidThunkTable";
        case KernelHleStatus::UnterminatedThunkTable: return "UnterminatedThunkTable";
        case KernelHleStatus::InvalidOrdinal: return "InvalidOrdinal";
        case KernelHleStatus::UnsupportedDataExport: return "UnsupportedDataExport";
        case KernelHleStatus::GuestMemoryLimit: return "GuestMemoryLimit";
        case KernelHleStatus::GuestMemoryFault: return "GuestMemoryFault";
    }
    return "Unknown";
}

const char* KernelHle::ServiceName(KernelService service) noexcept {
    switch (service) {
        case KernelService::Unsupported: return "Unsupported";
        case KernelService::ExAllocatePool: return "ExAllocatePool";
        case KernelService::ExAllocatePoolWithTag: return "ExAllocatePoolWithTag";
        case KernelService::ExFreePool: return "ExFreePool";
        case KernelService::MmAllocateContiguousMemory: return "MmAllocateContiguousMemory";
        case KernelService::MmFreeContiguousMemory: return "MmFreeContiguousMemory";
        case KernelService::KeGetCurrentIrql: return "KeGetCurrentIrql";
        case KernelService::KeQueryPerformanceCounter: return "KeQueryPerformanceCounter";
        case KernelService::KeQueryPerformanceFrequency: return "KeQueryPerformanceFrequency";
        case KernelService::KeQuerySystemTime: return "KeQuerySystemTime";
        case KernelService::KeRaiseIrqlToDpcLevel: return "KeRaiseIrqlToDpcLevel";
        case KernelService::KeRaiseIrqlToSynchLevel: return "KeRaiseIrqlToSynchLevel";
        case KernelService::KeStallExecutionProcessor: return "KeStallExecutionProcessor";
        case KernelService::KfRaiseIrql: return "KfRaiseIrql";
        case KernelService::KfLowerIrql: return "KfLowerIrql";
        case KernelService::KeInitializeEvent: return "KeInitializeEvent";
        case KernelService::KeInitializeSemaphore: return "KeInitializeSemaphore";
        case KernelService::KeInitializeMutant: return "KeInitializeMutant";
        case KernelService::KeSetEvent: return "KeSetEvent";
        case KernelService::KeResetEvent: return "KeResetEvent";
        case KernelService::KeReleaseSemaphore: return "KeReleaseSemaphore";
        case KernelService::KeReleaseMutant: return "KeReleaseMutant";
        case KernelService::KeWaitForSingleObject: return "KeWaitForSingleObject";
        case KernelService::PsCreateSystemThread: return "PsCreateSystemThread";
        case KernelService::PsTerminateSystemThread: return "PsTerminateSystemThread";
    }
    return "Unknown";
}

}  // namespace ogx::xbox
