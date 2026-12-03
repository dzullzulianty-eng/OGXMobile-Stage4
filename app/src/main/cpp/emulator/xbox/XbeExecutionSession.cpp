#include "XbeExecutionSession.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace ogx::xbox {
namespace {

constexpr uint64_t kStackPageAlignment = 0x1000ULL;
constexpr uint64_t kMinimumStackBytes = 16U * 1024U;
constexpr uint64_t kDefaultMaximumStackBytes = 1024U * 1024U;

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

XbeRunResult RunFailure(XbeSessionStatus status, const ogx::cpu::x86::StepResult& step,
                        size_t count) {
    XbeRunResult result;
    result.status = status;
    result.message = step.message.empty() ? "Guest CPU stopped on an unsupported or faulting condition." : step.message;
    result.instructionsExecuted = count;
    result.eip = step.instructionAddress;
    result.cpuStatus = step.status;
    return result;
}

}  // namespace

XbeExecutionSession::XbeExecutionSession(XbeExecutionOptions options)
    : options_(std::move(options)), kernel_(options_.kernel),
      scheduler_(options_.kernel.maximumGuestThreads) {
    if (options_.maximumStackBytes < kMinimumStackBytes)
        options_.maximumStackBytes = static_cast<size_t>(kDefaultMaximumStackBytes);
    options_.maximumStackBytes = static_cast<size_t>(std::min<uint64_t>(
            options_.maximumStackBytes, kDefaultMaximumStackBytes));
    if (options_.initialStackBytes < kMinimumStackBytes)
        options_.initialStackBytes = static_cast<size_t>(kMinimumStackBytes);
    if (options_.initialStackBytes > options_.maximumStackBytes)
        options_.initialStackBytes = options_.maximumStackBytes;
}

XbeExecutionSession::~XbeExecutionSession() {
    virtualAllocator_.reset();
    paging_.reset();
    if (stackAllocation_.address != 0U)
        (void)kernel_.FreeGuestMemory(stackAllocation_.address);
    stackAllocation_ = {};
    kernel_.Reset();
    scheduler_.Reset();
}

XbeSessionResult XbeExecutionSession::Prepare(XbeLoadResult&& image) {
    prepared_ = false;
    halted_ = false;
    virtualAllocator_.reset();
    paging_.reset();
    if (stackAllocation_.address != 0U)
        (void)kernel_.FreeGuestMemory(stackAllocation_.address);
    stackAllocation_ = {};
    kernel_.Reset();
    scheduler_.Reset();
    XbeSessionResult result;
    image_ = std::move(image);
    if (!image_.IsSuccess() || image_.memory == nullptr) {
        result.status = XbeSessionStatus::InvalidImage;
        result.message = "A successfully parsed and mapped XBE is required.";
        return result;
    }
    if (!image_.IsExecutable(image_.metadata.entryPoint, 1U)
            || !image_.memory->CheckAccess(image_.metadata.entryPoint, 1U,
                    ogx::cpu::x86::GuestAccessExecute)) {
        result.status = XbeSessionStatus::NonExecutableEntryPoint;
        result.message = "The decoded XBE entry point is not inside an executable guest page.";
        return result;
    }

    const KernelHleInstallResult kernelResult = kernel_.Install(image_);
    if (!kernelResult.IsSuccess()) {
        result.status = XbeSessionStatus::KernelImportFailure;
        result.message = std::string("Kernel imports could not be prepared: ") + kernelResult.message;
        return result;
    }

    const uint64_t stackBytes = AlignUp(options_.initialStackBytes, kStackPageAlignment);
    if (stackBytes > options_.maximumStackBytes || stackBytes > std::numeric_limits<uint32_t>::max()) {
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "Requested guest stack exceeds the configured stack limit.";
        return result;
    }
    GuestAllocation preparedStack;
    if (!kernel_.AllocateGuestMemory(static_cast<uint32_t>(stackBytes),
            static_cast<uint32_t>(kStackPageAlignment), &preparedStack)) {
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "Could not allocate the bounded guest stack from the kernel guest allocator.";
        return result;
    }
    const auto releasePreparedStack = [&]() noexcept {
        (void)kernel_.AttachScheduler(nullptr);
        scheduler_.Reset();
        if (preparedStack.address != 0U) {
            (void)kernel_.FreeGuestMemory(preparedStack.address);
            preparedStack = {};
        }
    };

    auto& memory = *image_.memory;
    const uint64_t stackTop64 = static_cast<uint64_t>(preparedStack.address)
            + preparedStack.reservedBytes;
    if (stackTop64 > std::numeric_limits<uint32_t>::max()
            || stackTop64 <= preparedStack.address
            || !memory.CheckAccess(preparedStack.address, preparedStack.reservedBytes,
                    ogx::cpu::x86::GuestAccessReadWrite)) {
        releasePreparedStack();
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "The allocated guest stack did not receive a valid read/write page mapping.";
        return result;
    }

    const uint32_t stackBase = preparedStack.address;
    const uint32_t stackTop = static_cast<uint32_t>(stackTop64 & ~0xFULL);
    cpu_.Reset(image_.metadata.entryPoint, stackTop);
    if (!scheduler_.InitializeMain(cpu_, stackBase, preparedStack.reservedBytes)) {
        releasePreparedStack();
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "The main guest thread context could not be initialized.";
        return result;
    }
    if (!kernel_.AttachScheduler(&scheduler_)) {
        releasePreparedStack();
        result.status = XbeSessionStatus::KernelImportFailure;
        result.message = "Kernel HLE could not attach the XBE guest scheduler.";
        return result;
    }
    try {
        paging_ = std::make_unique<GuestPaging>(memory, *kernel_.Allocator());
    } catch (...) { paging_.reset(); }
    uint32_t pageDirectory = 0U;
    if (paging_ == nullptr || !paging_->CreateAddressSpace(&pageDirectory)) {
        paging_.reset();
        releasePreparedStack();
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "Could not create the bounded 32-bit guest page-directory context.";
        return result;
    }
    try {
        virtualAllocator_ = std::make_unique<GuestVirtualAddressAllocator>(memory,
                *kernel_.Allocator(), *paging_, pageDirectory, 0x70000000U, 16U * 1024U * 1024U);
    } catch (...) { virtualAllocator_.reset(); }
    if (virtualAllocator_ == nullptr || !virtualAllocator_->IsValid()) {
        virtualAllocator_.reset();
        paging_.reset();
        releasePreparedStack();
        result.status = XbeSessionStatus::GuestMemoryLimit;
        result.message = "Could not initialize the guest virtual-address allocator.";
        return result;
    }
    stackAllocation_ = preparedStack;
    preparedStack = {};
    cpu_.cr3 = pageDirectory;
    if (auto* mainCpu = scheduler_.CurrentCpu()) mainCpu->cr3 = pageDirectory;

    prepared_ = true;
    result.status = XbeSessionStatus::Ready;
    result.message = "XBE image, kernel imports, page-protected guest memory, bounded stack and cooperative main-thread context are prepared. Xbox TLS/startup, full dispatcher ABI, transparent paging, preemptive scheduling and device initialization are still incomplete; staged cooperative guest-thread creation is available.";
    result.entryPoint = image_.metadata.entryPoint;
    result.stackBase = stackBase;
    result.stackTop = stackTop;
    result.stackBytes = stackAllocation_.reservedBytes;
    result.kernelImportCount = kernelResult.importCount;
    result.pageDirectoryBase = pageDirectory;
    return result;
}

XbeRunResult XbeExecutionSession::RunSlice(size_t instructionBudget) {
    XbeRunResult result;
    if (!prepared_ || image_.memory == nullptr) {
        result.status = XbeSessionStatus::NotPrepared;
        result.message = "Prepare() must succeed before guest CPU execution.";
        return result;
    }
    if (halted_) {
        result.status = XbeSessionStatus::Halted;
        result.message = "All registered guest threads have terminated or halted.";
        result.eip = Cpu().eip;
        result.cpuStatus = ogx::cpu::x86::StepStatus::Halted;
        return result;
    }
    if (instructionBudget == 0U) {
        result.status = XbeSessionStatus::Yielded;
        result.message = "Instruction budget is zero; no guest instruction was executed.";
        result.eip = Cpu().eip;
        return result;
    }

    for (size_t count = 0U; count < instructionBudget; ++count) {
        ogx::cpu::x86::CpuState* activeCpu = scheduler_.CurrentCpu();
        if (activeCpu == nullptr) {
            const auto snapshot = scheduler_.Snapshot();
            const bool allTerminated = !snapshot.empty() && std::all_of(snapshot.begin(), snapshot.end(),
                    [](const GuestThreadInfo& thread) { return thread.state == GuestThreadState::Terminated; });
            halted_ = allTerminated;
            result.status = halted_ ? XbeSessionStatus::Halted : XbeSessionStatus::Yielded;
            result.message = halted_ ? "All guest threads have terminated." : "All remaining guest threads are blocked; the session is waiting for a dispatcher event or external wake-up.";
            result.eip = cpu_.eip;
            return result;
        }
        const ogx::cpu::x86::StepResult step = interpreter_.Step(*activeCpu, *image_.memory, &kernel_);
        scheduler_.AccountInstructions(1U);
        cpu_ = *activeCpu;
        if (step.status == ogx::cpu::x86::StepStatus::Halted) {
            const uint32_t haltedEip = activeCpu->eip;
            const uint32_t haltedThreadId = scheduler_.CurrentThreadId();
            kernel_.OnThreadTerminated(haltedThreadId);
            (void)scheduler_.TerminateCurrent();
            result.instructionsExecuted = count + 1U;
            result.cpuStatus = step.status;
            if (!scheduler_.HasRunnable()) {
                halted_ = true;
                result.status = XbeSessionStatus::Halted;
                result.message = "All registered guest threads reached HLT or terminated.";
                result.eip = haltedEip;
            } else {
                result.status = XbeSessionStatus::Yielded;
                result.message = "Current guest thread halted; scheduler selected another runnable context.";
                result.eip = Cpu().eip;
            }
            return result;
        }
        if ((step.status == ogx::cpu::x86::StepStatus::DeviceNotAvailable
                || step.status == ogx::cpu::x86::StepStatus::SimdExceptionPending
                || step.status == ogx::cpu::x86::StepStatus::FpuExceptionPending)
                && activeCpu->pendingException) {
            const ExceptionDeliveryStatus delivery = exceptionDispatcher_.DeliverPending(*activeCpu, *image_.memory);
            if (delivery == ExceptionDeliveryStatus::Delivered) {
                cpu_ = *activeCpu;
                continue; // Re-enter the guest exception handler at the loaded IDT gate.
            }
            const XbeSessionStatus status = XbeSessionStatus::CpuFault;
            XbeRunResult failure;
            failure.status = status;
            failure.message = "Guest exception delivery failed: IDT/GDT entry is missing, invalid, or needs an unsupported privilege transition.";
            failure.instructionsExecuted = count + 1U;
            failure.eip = activeCpu->pendingExceptionEip;
            failure.cpuStatus = step.status;
            return failure;
        }
        if (step.status != ogx::cpu::x86::StepStatus::Executed
                && step.status != ogx::cpu::x86::StepStatus::KernelCallExecuted) {
            const XbeSessionStatus status = step.status == ogx::cpu::x86::StepStatus::UnsupportedKernelCall
                    ? XbeSessionStatus::UnsupportedKernelCall : XbeSessionStatus::CpuFault;
            return RunFailure(status, step, count);
        }
    }

    (void)scheduler_.Yield();
    result.status = XbeSessionStatus::Yielded;
    result.message = "Guest CPU slice exhausted its instruction budget; cooperative scheduler saved and yielded the current context.";
    result.instructionsExecuted = instructionBudget;
    result.eip = Cpu().eip;
    result.cpuStatus = ogx::cpu::x86::StepStatus::Executed;
    return result;
}

const char* XbeExecutionSession::StatusName(XbeSessionStatus status) noexcept {
    switch (status) {
        case XbeSessionStatus::Ready: return "Ready";
        case XbeSessionStatus::InvalidImage: return "InvalidImage";
        case XbeSessionStatus::NonExecutableEntryPoint: return "NonExecutableEntryPoint";
        case XbeSessionStatus::KernelImportFailure: return "KernelImportFailure";
        case XbeSessionStatus::GuestMemoryLimit: return "GuestMemoryLimit";
        case XbeSessionStatus::NotPrepared: return "NotPrepared";
        case XbeSessionStatus::Yielded: return "Yielded";
        case XbeSessionStatus::Halted: return "Halted";
        case XbeSessionStatus::UnsupportedKernelCall: return "UnsupportedKernelCall";
        case XbeSessionStatus::CpuFault: return "CpuFault";
    }
    return "Unknown";
}

}  // namespace ogx::xbox
