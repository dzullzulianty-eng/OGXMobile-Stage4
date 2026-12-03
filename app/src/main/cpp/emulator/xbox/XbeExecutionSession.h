#pragma once

#include "KernelHle.h"
#include "GuestThreadScheduler.h"
#include "GuestPaging.h"
#include "GuestExceptionDispatcher.h"
#include "XbeLoader.h"
#include "../cpu/x86/CpuState.h"
#include "../cpu/x86/X86Interpreter.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace ogx::xbox {

enum class XbeSessionStatus : uint8_t {
    Ready,
    InvalidImage,
    NonExecutableEntryPoint,
    KernelImportFailure,
    GuestMemoryLimit,
    NotPrepared,
    Yielded,
    Halted,
    UnsupportedKernelCall,
    CpuFault
};

struct XbeExecutionOptions {
    size_t initialStackBytes = 256U * 1024U;
    size_t maximumStackBytes = 1024U * 1024U;
    KernelHleOptions kernel{};
};

struct XbeSessionResult {
    XbeSessionStatus status = XbeSessionStatus::NotPrepared;
    std::string message;
    uint32_t entryPoint = 0U;
    uint32_t stackBase = 0U;
    uint32_t stackTop = 0U;
    uint32_t stackBytes = 0U;
    uint32_t kernelImportCount = 0U;
    uint32_t pageDirectoryBase = 0U;

    bool IsReady() const noexcept { return status == XbeSessionStatus::Ready; }
};

struct XbeRunResult {
    XbeSessionStatus status = XbeSessionStatus::NotPrepared;
    std::string message;
    size_t instructionsExecuted = 0U;
    uint32_t eip = 0U;
    ogx::cpu::x86::StepStatus cpuStatus = ogx::cpu::x86::StepStatus::Executed;
};

/**
 * A bounded XBE-to-interpreter execution bootstrap.
 *
 * It maps the XBE before construction, resolves kernel thunks, reserves a small
 * guest stack, seeds the x86 CPU at the decoded executable entry point and runs
 * instruction-budgeted slices. It is not a complete Xbox boot environment:
 * TLS callbacks, startup structures, full kernel services, paging, IDT delivery,
 * device initialization and graphics/audio subsystems are deliberately absent.
 */
class XbeExecutionSession final {
public:
    explicit XbeExecutionSession(XbeExecutionOptions options = {});
    ~XbeExecutionSession();

    XbeSessionResult Prepare(XbeLoadResult&& image);
    XbeRunResult RunSlice(size_t instructionBudget);

    bool IsPrepared() const noexcept { return prepared_; }
    bool IsHalted() const noexcept { return halted_; }
    const ogx::cpu::x86::CpuState& Cpu() const noexcept {
        const auto* current = scheduler_.CurrentCpu();
        return current != nullptr ? *current : cpu_;
    }
    const GuestThreadScheduler& Scheduler() const noexcept { return scheduler_; }
    const KernelHle& Kernel() const noexcept { return kernel_; }
    const GuestPaging* Paging() const noexcept { return paging_.get(); }
    const GuestVirtualAddressAllocator* VirtualAllocator() const noexcept { return virtualAllocator_.get(); }
    const XbeLoadResult* Image() const noexcept { return image_.IsSuccess() ? &image_ : nullptr; }

    static const char* StatusName(XbeSessionStatus status) noexcept;

private:
    XbeExecutionOptions options_;
    XbeLoadResult image_;
    KernelHle kernel_;
    ogx::cpu::x86::X86Interpreter interpreter_;
    ogx::cpu::x86::CpuState cpu_;
    GuestThreadScheduler scheduler_;
    std::unique_ptr<GuestPaging> paging_;
    std::unique_ptr<GuestVirtualAddressAllocator> virtualAllocator_;
    GuestExceptionDispatcher exceptionDispatcher_;
    GuestAllocation stackAllocation_;
    bool prepared_ = false;
    bool halted_ = false;
};

}  // namespace ogx::xbox
