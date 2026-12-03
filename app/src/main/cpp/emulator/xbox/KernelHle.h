#pragma once

#include "XbeLoader.h"
#include "GuestMemoryAllocator.h"
#include "KernelDispatcher.h"
#include "GuestThreadScheduler.h"
#include "../cpu/x86/X86Interpreter.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <map>
#include <string>
#include <vector>

namespace ogx::xbox {

constexpr uint32_t kKernelThunkTrapBase = 0xFE000000U;
constexpr uint32_t kXboxKernelMaximumOrdinal = 366U;
constexpr uint32_t kXboxKernelMaximumImports = 366U;

enum class KernelImportKind : uint8_t { Function, Data };
enum class KernelCallConvention : uint8_t { Stdcall, Fastcall };
enum class KernelService : uint8_t {
    Unsupported,
    ExAllocatePool,
    ExAllocatePoolWithTag,
    ExFreePool,
    MmAllocateContiguousMemory,
    MmFreeContiguousMemory,
    KeGetCurrentIrql,
    KeQueryPerformanceCounter,
    KeQueryPerformanceFrequency,
    KeQuerySystemTime,
    KeRaiseIrqlToDpcLevel,
    KeRaiseIrqlToSynchLevel,
    KeStallExecutionProcessor,
    KfRaiseIrql,
    KfLowerIrql,
    KeInitializeEvent, KeInitializeSemaphore, KeInitializeMutant,
    KeSetEvent, KeResetEvent, KeReleaseSemaphore, KeReleaseMutant,
    KeWaitForSingleObject, PsCreateSystemThread, PsTerminateSystemThread
};

enum class KernelHleStatus : uint8_t {
    Success,
    MissingImageMemory,
    MissingThunkTable,
    MisalignedThunkTable,
    InvalidThunkTable,
    UnterminatedThunkTable,
    InvalidOrdinal,
    UnsupportedDataExport,
    GuestMemoryLimit,
    GuestMemoryFault
};

struct KernelHleOptions {
    size_t kernelDataPageBytes = 4096U;
    uint32_t maximumImports = kXboxKernelMaximumImports;
    uint64_t performanceFrequency = 1000000ULL;
    uint64_t systemTimeBase100ns = 116444736000000000ULL; // 1970-01-01 in NT 100 ns units
    uint32_t timeIncrement100ns = 10000U;                 // deterministic 1 ms guest tick policy
    uint32_t maximumStallMicroseconds = 500000U;
    uint32_t maximumGuestAllocationBytes = 16U * 1024U * 1024U;
    uint32_t maximumSingleAllocationBytes = 4U * 1024U * 1024U;
    size_t maximumLiveAllocations = 512U;
    size_t maximumGuestThreads = 8U;
    uint32_t guestThreadStackBytes = 64U * 1024U;
    uint8_t psCreateSystemThreadStackArgumentBytes = 20U; // staged Xbox runtime profile; configurable 20/24 cleanup
};

struct KernelImportInfo {
    uint32_t slotAddress = 0U;
    uint32_t originalValue = 0U;
    uint32_t resolvedValue = 0U;
    uint32_t ordinal = 0U;
    uint32_t slotIndex = 0U;
    uint32_t dataOffset = 0U;
    uint8_t stackArgumentBytes = 0U;
    KernelImportKind kind = KernelImportKind::Function;
    KernelCallConvention convention = KernelCallConvention::Stdcall;
    KernelService service = KernelService::Unsupported;
    std::string name;
    bool implemented = false;
};

struct KernelHleInstallResult {
    KernelHleStatus status = KernelHleStatus::InvalidThunkTable;
    std::string message;
    uint32_t importCount = 0U;
    uint32_t functionCount = 0U;
    uint32_t dataCount = 0U;
    uint32_t implementedFunctionCount = 0U;
    uint32_t stubbedFunctionCount = 0U;
    uint32_t dataBaseAddress = 0U;

    bool IsSuccess() const noexcept { return status == KernelHleStatus::Success; }
};

/** A bounded Xbox kernel HLE bridge for XBE ordinal imports.
 *
 * Function thunk slots are replaced by synthetic trap VAs. The x86 interpreter
 * calls Dispatch() when EIP reaches one of those VAs. Implemented services are
 * intentionally a small deterministic subset; known but unsupported services
 * stop with UnsupportedKernelCall rather than returning fabricated values.
 * Data exports are classified separately and only mapped when a compatible
 * guest representation is provided.
 */
class KernelHle final : public ogx::cpu::x86::ExternalCallDispatcher {
public:
    explicit KernelHle(KernelHleOptions options = {});

    // Clears HLE state while the owning GuestMemory is still alive. Session
    // owners call this before replacing or destroying the XBE image.
    void Reset() noexcept;
    KernelHleInstallResult Install(XbeLoadResult& image);
    bool IsInstalled() const noexcept { return memory_ != nullptr && installed_; }
    const std::vector<KernelImportInfo>& Imports() const noexcept { return imports_; }
    uint64_t VirtualPerformanceCounter() const noexcept { return virtualPerformanceCounter_; }
    bool AllocateGuestMemory(uint32_t bytes, uint32_t alignment,
                             GuestAllocation* allocation) noexcept;
    bool FreeGuestMemory(uint32_t address) noexcept;
    GuestMemoryAllocatorStats MemoryStats() const noexcept;
    GuestMemoryAllocator* Allocator() noexcept { return allocator_.get(); }
    bool AttachScheduler(GuestThreadScheduler* scheduler) noexcept;
    void OnThreadTerminated(uint32_t threadId) noexcept;

    bool OwnsAddress(uint32_t address) const noexcept override;
    ogx::cpu::x86::StepResult Dispatch(ogx::cpu::x86::CpuState& state,
                                       ogx::cpu::x86::GuestMemory& memory) override;

    static const char* StatusName(KernelHleStatus status) noexcept;
    static const char* ServiceName(KernelService service) noexcept;

private:
    bool UpdateDataExports() noexcept;
    bool WriteSystemTime(uint32_t address, uint64_t value) noexcept;

    KernelHleOptions options_;
    ogx::cpu::x86::GuestMemory* memory_ = nullptr;
    bool installed_ = false;
    uint32_t dataBaseAddress_ = 0U;
    uint32_t keInterruptTimeAddress_ = 0U;
    uint32_t keSystemTimeAddress_ = 0U;
    uint32_t keTickCountAddress_ = 0U;
    uint32_t keTimeIncrementAddress_ = 0U;
    uint32_t debuggerEnabledAddress_ = 0U;
    uint32_t debuggerNotPresentAddress_ = 0U;
    uint64_t virtualPerformanceCounter_ = 0U;
    std::vector<KernelImportInfo> imports_;
    std::unique_ptr<GuestMemoryAllocator> allocator_;
    std::unique_ptr<KernelDispatcher> dispatcher_;
    GuestThreadScheduler* scheduler_ = nullptr;
    std::map<uint32_t, GuestAllocation> threadStacks_;
};

}  // namespace ogx::xbox
