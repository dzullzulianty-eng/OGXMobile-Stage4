#include "emulator/cpu/x86/CpuState.h"
#include "emulator/cpu/x86/GuestMemory.h"
#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/xbox/GuestExceptionDispatcher.h"
#include "emulator/xbox/GuestMemoryAllocator.h"
#include "emulator/xbox/GuestPaging.h"
#include "emulator/xbox/GuestThreadScheduler.h"
#include "emulator/xbox/KernelDispatcher.h"
#include "emulator/xbox/KernelHle.h"
#include "emulator/xbox/XbeLoader.h"
#include "emulator/xbox/XbeExecutionSession.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace ogx::cpu::x86;
using namespace ogx::xbox;

namespace {
constexpr uint32_t kBase = 0x00010000U;
constexpr uint32_t kText = kBase + 0x1000U;
constexpr uint32_t kData = kBase + 0x2000U;
constexpr uint32_t kThunk = kData + 0x40U;
constexpr uint32_t kEntryXorRetail = 0xA8FC57ABU;
constexpr uint32_t kThunkXorRetail = 0x5B6D40B6U;

void Put32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value) {
    for (unsigned i = 0U; i < 4U; ++i)
        (*bytes)[offset + i] = static_cast<uint8_t>(value >> (i * 8U));
}
void PutAscii(std::vector<uint8_t>* bytes, size_t offset, const char* value) {
    size_t i = 0U;
    while (value[i] != '\0') { (*bytes)[offset + i] = static_cast<uint8_t>(value[i]); ++i; }
    (*bytes)[offset + i] = 0U;
}
std::vector<uint8_t> MakeXbe() {
    std::vector<uint8_t> file(0x700U, 0U);
    file[0] = 'X'; file[1] = 'B'; file[2] = 'E'; file[3] = 'H';
    Put32(&file, 0x104U, kBase);
    Put32(&file, 0x108U, 0x500U);
    Put32(&file, 0x10CU, 0x4000U);
    Put32(&file, 0x110U, 0x178U);
    Put32(&file, 0x11CU, 2U);
    Put32(&file, 0x120U, kBase + 0x200U);
    Put32(&file, 0x128U, kText ^ kEntryXorRetail);
    Put32(&file, 0x158U, kThunk ^ kThunkXorRetail);
    Put32(&file, 0x200U, 0x06U);
    Put32(&file, 0x204U, kText);
    Put32(&file, 0x208U, 0x100U);
    Put32(&file, 0x20CU, 0x500U);
    Put32(&file, 0x210U, 0x100U);
    Put32(&file, 0x214U, kBase + 0x280U);
    Put32(&file, 0x238U, 0x01U);
    Put32(&file, 0x23CU, kData);
    Put32(&file, 0x240U, 0x300U);
    Put32(&file, 0x244U, 0x600U);
    Put32(&file, 0x248U, 0x100U);
    Put32(&file, 0x24CU, kBase + 0x288U);
    PutAscii(&file, 0x280U, ".text");
    PutAscii(&file, 0x288U, ".data");
    file[0x500U] = 0xF4U; // HLT entry for thread startup test.
    const std::array<uint32_t, 11> imports{
        0x8000006CU, // KeInitializeEvent 108
        0x8000006EU, // KeInitializeMutant 110
        0x80000070U, // KeInitializeSemaphore 112
        0x80000083U, // KeReleaseMutant 131
        0x80000084U, // KeReleaseSemaphore 132
        0x8000008AU, // KeResetEvent 138
        0x80000091U, // KeSetEvent 145
        0x8000009FU, // KeWaitForSingleObject 159
        0x800000FEU, // PsCreateSystemThread 254
        0x80000102U, // PsTerminateSystemThread 258
        0U
    };
    for (size_t i = 0U; i < imports.size(); ++i) Put32(&file, 0x640U + i * 4U, imports[i]);
    return file;
}
std::vector<uint8_t> MakeNearKernelTrapLimitXbe() {
    std::vector<uint8_t> file = MakeXbe();
    constexpr uint32_t safeGuestLimit = kKernelThunkTrapBase - 0x10000U;
    constexpr uint32_t highBase = safeGuestLimit - 0x4000U;
    Put32(&file, 0x104U, highBase);
    Put32(&file, 0x120U, highBase + 0x200U);
    Put32(&file, 0x128U, (highBase + 0x1000U) ^ kEntryXorRetail);
    Put32(&file, 0x158U, (highBase + 0x2040U) ^ kThunkXorRetail);
    Put32(&file, 0x204U, highBase + 0x1000U);
    Put32(&file, 0x214U, highBase + 0x280U);
    Put32(&file, 0x23CU, highBase + 0x2000U);
    Put32(&file, 0x24CU, highBase + 0x288U);
    return file;
}
int Fail(unsigned check, const std::string& message) {
    std::cerr << "FAIL | Stage 4E check " << check << ": " << message << '\n';
    return static_cast<int>(check);
}
const KernelImportInfo* FindImport(const KernelHle& kernel, uint32_t ordinal) {
    for (const auto& import : kernel.Imports()) if (import.ordinal == ordinal) return &import;
    return nullptr;
}
}

int main() {
    unsigned check = 1U;

    // Dispatcher notification/synchronization event, semaphore and mutant semantics.
    GuestMemory dispatcherMemory(0x1000U, 0x20000U);
    GuestThreadScheduler scheduler(4U);
    CpuState mainCpu; mainCpu.Reset(0x1000U, 0x4FF0U);
    CpuState workerCpu; workerCpu.Reset(0x1100U, 0x5FF0U);
    uint32_t workerId = 0U;
    if (!scheduler.InitializeMain(mainCpu, 0x4000U, 0x1000U)
            || !scheduler.RegisterRunnable(workerCpu, 0x5000U, 0x1000U, &workerId))
        return Fail(check, "main and worker contexts initialize");
    ++check;
    KernelDispatcher dispatcher(16U, 8U);
    if (!dispatcher.InitializeEvent(dispatcherMemory, 0x6000U,
            DispatcherObjectKind::NotificationEvent, false))
        return Fail(check, "notification event initializes in writable guest memory");
    ++check;
    if (dispatcher.WaitForSingleObject(dispatcherMemory, scheduler, 0x6000U)
            != DispatcherWaitResult::Blocked || scheduler.CurrentThreadId() != workerId)
        return Fail(check, "wait blocks current thread and schedules the worker");
    ++check;
    int32_t previousEvent = -1;
    if (!dispatcher.SetEvent(dispatcherMemory, scheduler, 0x6000U, &previousEvent)
            || previousEvent != 0U || scheduler.Snapshot()[0].state != GuestThreadState::Runnable
            || scheduler.Snapshot()[0].waitObjectAddress != 0U)
        return Fail(check, "notification event wakes waiter and clears its wait-object link");
    ++check;
    if (!dispatcher.InitializeEvent(dispatcherMemory, 0x6010U,
            DispatcherObjectKind::SynchronizationEvent, true)
            || dispatcher.WaitForSingleObject(dispatcherMemory, scheduler, 0x6010U)
                    != DispatcherWaitResult::Acquired)
        return Fail(check, "signaled synchronization event is acquired immediately");
    DispatcherObjectSnapshot objectSnapshot;
    if (!dispatcher.Snapshot(0x6010U, &objectSnapshot) || objectSnapshot.signalState != 0)
        return Fail(check, "synchronization event auto-resets after one successful wait");
    ++check;
    if (!dispatcher.InitializeSemaphore(dispatcherMemory, 0x6020U, 1, 3)
            || dispatcher.WaitForSingleObject(dispatcherMemory, scheduler, 0x6020U)
                    != DispatcherWaitResult::Acquired
            || !dispatcher.Snapshot(0x6020U, &objectSnapshot) || objectSnapshot.signalState != 0)
        return Fail(check, "semaphore wait consumes one signal count");
    uint8_t semaphoreSize = 0U;
    uint32_t guestSemaphoreSignalState = 0xFFFFFFFFU;
    uint32_t guestSemaphoreLimit = 0U;
    if (!dispatcherMemory.Read8(0x6022U, &semaphoreSize) || semaphoreSize != 5U
            || !dispatcherMemory.Read32(0x6024U, &guestSemaphoreSignalState)
            || guestSemaphoreSignalState != 0U
            || !dispatcherMemory.Read32(0x6030U, &guestSemaphoreLimit)
            || guestSemaphoreLimit != 3U)
        return Fail(check, "semaphore header mirrors consumed SignalState and preserves the configured limit");
    ++check;
    int32_t previousCount = -1;
    if (!dispatcher.ReleaseSemaphore(dispatcherMemory, scheduler, 0x6020U, 2, &previousCount)
            || previousCount != 0 || !dispatcher.Snapshot(0x6020U, &objectSnapshot)
            || objectSnapshot.signalState != 2
            || dispatcher.ReleaseSemaphore(dispatcherMemory, scheduler, 0x6020U, 2, nullptr))
        return Fail(check, "semaphore release increases count within the configured limit");
    ++check;
    const uint32_t currentId = scheduler.CurrentThreadId();
    if (!dispatcher.InitializeMutant(dispatcherMemory, 0x6040U, currentId, true)
            || dispatcher.WaitForSingleObject(dispatcherMemory, scheduler, 0x6040U)
                    != DispatcherWaitResult::Acquired
            || !dispatcher.Snapshot(0x6040U, &objectSnapshot) || objectSnapshot.recursion != 2U)
        return Fail(check, "mutant supports recursive ownership by the current thread");
    uint8_t mutantSize = 0U;
    if (!dispatcherMemory.Read8(0x6042U, &mutantSize) || mutantSize != 8U)
        return Fail(check, "mutant dispatcher header advertises eight ULONG units");
    ++check;
    int32_t previousMutant = -1;
    if (!dispatcher.ReleaseMutant(dispatcherMemory, scheduler, 0x6040U,
            currentId, false, &previousMutant)
            || !dispatcher.Snapshot(0x6040U, &objectSnapshot) || objectSnapshot.recursion != 1U
            || !dispatcher.ReleaseMutant(dispatcherMemory, scheduler, 0x6040U,
                currentId, false, nullptr)
            || !dispatcher.Snapshot(0x6040U, &objectSnapshot) || objectSnapshot.ownerThreadId != 0U)
        return Fail(check, "mutant recursive release returns to an unowned signaled state");
    ++check;
    uint8_t headerType = 0U, headerAbsolute = 0xFFU, headerSize = 0U, headerInserted = 0xFFU;
    if (!dispatcherMemory.Read8(0x6000U, &headerType)
            || !dispatcherMemory.Read8(0x6001U, &headerAbsolute)
            || !dispatcherMemory.Read8(0x6002U, &headerSize)
            || !dispatcherMemory.Read8(0x6003U, &headerInserted)
            || headerType != static_cast<uint8_t>(DispatcherObjectKind::NotificationEvent)
            || headerAbsolute != 0U || headerSize != 4U || headerInserted != 0U)
        return Fail(check, "guest dispatcher header uses Type/Absolute/Size/Inserted byte order");
    ++check;
    KernelDispatcher boundedDispatcher(1U, 1U);
    if (!boundedDispatcher.InitializeEvent(dispatcherMemory, 0x6080U,
                DispatcherObjectKind::NotificationEvent, false)
            || boundedDispatcher.InitializeEvent(dispatcherMemory, 0x6090U,
                DispatcherObjectKind::NotificationEvent, false)
            || boundedDispatcher.ObjectCount() != 1U)
        return Fail(check, "dispatcher enforces its configured object-count limit");
    ++check;
    const uint32_t abandonedMutantAddress = 0x6060U;
    if (!dispatcher.InitializeMutant(dispatcherMemory, abandonedMutantAddress, workerId, true)
            || !scheduler.Yield() || scheduler.CurrentThreadId() != 1U
            || dispatcher.WaitForSingleObject(dispatcherMemory, scheduler, abandonedMutantAddress)
                    != DispatcherWaitResult::Blocked
            || scheduler.CurrentThreadId() != workerId
            || !scheduler.TerminateCurrent(0xDEADU))
        return Fail(check, "waiter blocks behind mutant owner before owner termination");
    dispatcher.OnThreadTerminated(dispatcherMemory, scheduler, workerId);
    if (scheduler.CurrentThreadId() != 1U || scheduler.CurrentCpu() == nullptr
            || scheduler.CurrentCpu()->Reg(Gpr::Eax) != 0x00000080U
            || !dispatcher.Snapshot(abandonedMutantAddress, &objectSnapshot)
            || objectSnapshot.ownerThreadId != 1U || objectSnapshot.recursion != 1U)
        return Fail(check, "terminated mutant owner wakes waiter with STATUS_ABANDONED_0 and transfers ownership");
    ++check;
    {
        GuestThreadScheduler recyclingScheduler(2U);
        CpuState recyclingMain; recyclingMain.Reset(0x1200U, 0x7FF0U);
        CpuState firstWorker; firstWorker.Reset(0x1300U, 0x8FF0U);
        CpuState secondWorker; secondWorker.Reset(0x1400U, 0x9FF0U);
        uint32_t firstWorkerId = 0U;
        uint32_t secondWorkerId = 0U;
        if (!recyclingScheduler.InitializeMain(recyclingMain, 0x7000U, 0x1000U)
                || !recyclingScheduler.RegisterRunnable(firstWorker, 0x8000U, 0x1000U, &firstWorkerId)
                || !recyclingScheduler.Yield()
                || recyclingScheduler.CurrentThreadId() != firstWorkerId
                || !recyclingScheduler.TerminateCurrent(0U)
                || !recyclingScheduler.RegisterRunnable(secondWorker, 0x9000U, 0x1000U, &secondWorkerId)
                || secondWorkerId == firstWorkerId
                || recyclingScheduler.ThreadCount() != 2U
                || recyclingScheduler.ActiveThreadCount() != 2U
                || recyclingScheduler.MaximumThreads() != 2U)
            return Fail(check, "scheduler reuses terminated slots without growing or invalidating active CPU contexts");
    }
    ++check;
    {
        GuestThreadScheduler restartScheduler(1U);
        CpuState firstMain; firstMain.Reset(kText, 0xA000U);
        CpuState restartedWorker; restartedWorker.Reset(kText + 4U, 0xB000U);
        uint32_t restartedId = 0U;
        if (!restartScheduler.InitializeMain(firstMain, 0x9000U, 0x1000U)
                || !restartScheduler.TerminateCurrent(0U)
                || restartScheduler.CurrentCpu() != nullptr
                || !restartScheduler.RegisterRunnable(restartedWorker, 0xA000U, 0x1000U, &restartedId)
                || restartScheduler.CurrentCpu() == nullptr
                || restartScheduler.CurrentThreadId() != restartedId)
            return Fail(check, "scheduler selects a recycled thread when all prior threads have terminated");
    }
    ++check;

    // 32-bit non-PAE CR3/page directory/page table and bounded virtual VA allocator.
    GuestMemory pagingMemory(0x1000U, 0x1000U);
    if (!pagingMemory.SetDefaultAccess(GuestAccessNone))
        return Fail(check, "paging backing begins inaccessible");
    ++check;
    GuestMemoryAllocator physicalAllocator(pagingMemory, 0x2000U, 0x30000U, 128U);
    GuestPaging paging(pagingMemory, physicalAllocator);
    uint32_t cr3 = 0U;
    if (!physicalAllocator.IsValid() || !paging.CreateAddressSpace(&cr3)
            || (cr3 & 0xFFFU) != 0U || !paging.ValidateCr3(cr3))
        return Fail(check, "page directory creation returns an aligned valid CR3");
    ++check;
    GuestVirtualAddressAllocator virtualAllocator(pagingMemory, physicalAllocator,
            paging, cr3, 0x70000000U, 0x10000U);
    uint32_t virtualAddress = 0U;
    if (!virtualAllocator.IsValid() || !virtualAllocator.Allocate(5000U, false, true, &virtualAddress)
            || virtualAddress != 0x70000000U || paging.MappingCount(cr3) != 2U)
        return Fail(check, "virtual allocator maps two 4 KiB guest pages for a 5000-byte allocation");
    ++check;
    GuestPagingContext pagingContext{cr3, 3U, true, true, false};
    uint32_t physicalAddress = 0U;
    if (paging.Translate(pagingContext, virtualAddress + 0x123U,
            GuestPagingAccess::Read, &physicalAddress) != GuestPagingStatus::Success
            || (physicalAddress & 0xFFFU) != 0x123U
            || paging.Translate(pagingContext, virtualAddress,
                GuestPagingAccess::Write, &physicalAddress) != GuestPagingStatus::ProtectionViolation)
        return Fail(check, "page walk translates linear offset and enforces read-only user PTE");
    ++check;
    GuestPagingContext invalidPrivilege = pagingContext;
    invalidPrivilege.cpl = 4U;
    if (paging.Translate(invalidPrivilege, virtualAddress, GuestPagingAccess::Read,
            &physicalAddress) != GuestPagingStatus::InvalidParameter)
        return Fail(check, "page walker rejects an invalid CPL instead of treating it as supervisor mode");
    ++check;
    if (!pagingMemory.Write32(cr3 + 4U, 0x00402087U))
        return Fail(check, "large-page reserved-bit fixture writes the directory entry");
    GuestPagingContext pseContext{cr3, 0U, true, true, true};
    if (paging.Translate(pseContext, 0x00400000U, GuestPagingAccess::Read,
            &physicalAddress) != GuestPagingStatus::UnsupportedLargePage)
        return Fail(check, "non-PAE PSE walker rejects reserved 4 MiB PDE bits when PSE-36 is not modelled");
    ++check;
    if (!virtualAllocator.Free(virtualAddress)
            || paging.Translate(pagingContext, virtualAddress,
                GuestPagingAccess::Read, &physicalAddress) != GuestPagingStatus::PageNotPresent
            || virtualAllocator.ActiveAllocations() != 0U)
        return Fail(check, "virtual free clears PTEs and releases mapped physical frames");
    ++check;
    uint32_t reusedVirtualAddress = 0U;
    if (!virtualAllocator.Allocate(0x1000U, true, false, &reusedVirtualAddress)
            || reusedVirtualAddress != virtualAddress
            || !virtualAllocator.Free(reusedVirtualAddress))
        return Fail(check, "virtual free-list coalescing allows deterministic address reuse");
    ++check;
    {
        GuestMemory teardownMemory(0x1000U, 0x1000U);
        if (!teardownMemory.SetDefaultAccess(GuestAccessNone))
            return Fail(check, "teardown memory begins inaccessible");
        GuestMemoryAllocator teardownPhysical(teardownMemory, 0x2000U, 0x30000U, 32U);
        GuestPaging teardownPaging(teardownMemory, teardownPhysical);
        uint32_t teardownCr3 = 0U;
        uint32_t teardownVa = 0U;
        if (!teardownPaging.CreateAddressSpace(&teardownCr3))
            return Fail(check, "teardown page directory initializes");
        {
            GuestVirtualAddressAllocator teardownVirtual(teardownMemory, teardownPhysical,
                    teardownPaging, teardownCr3, 0x71000000U, 0x4000U);
            if (!teardownVirtual.IsValid()
                    || !teardownVirtual.Allocate(0x1000U, true, false, &teardownVa)
                    || !teardownPaging.UnmapPage(teardownCr3, teardownVa))
                return Fail(check, "teardown fixture corrupts a PTE after a successful virtual allocation");
        }
        if (teardownPhysical.Stats().activeAllocations != 2U)
            return Fail(check, "virtual allocator destructor avoids an infinite retry and releases an already-unmapped orphaned frame");
    }
    ++check;

    // CR0/CR3 and LGDT/LIDT/SGDT/SIDT interpreter instructions.
    GuestMemory instructionMemory(0x1000U, 0x5000U);
    const std::array<uint8_t, 17> descriptorProgram{
        0x0FU, 0x22U, 0xD8U,                         // MOV CR3,EAX
        0x0FU, 0x01U, 0x15U, 0x00U, 0x11U, 0x00U, 0x00U, // LGDT [0x1100]
        0x0FU, 0x01U, 0x1DU, 0x08U, 0x11U, 0x00U, 0x00U  // LIDT [0x1108]
    };
    if (!instructionMemory.WriteBytes(0x1000U, descriptorProgram.data(), descriptorProgram.size())
            || !instructionMemory.Write16(0x1100U, 0x003FU)
            || !instructionMemory.Write32(0x1102U, 0x1200U)
            || !instructionMemory.Write16(0x1108U, 0x003FU)
            || !instructionMemory.Write32(0x110AU, 0x1300U))
        return Fail(check, "descriptor-instruction fixture initializes");
    ++check;
    CpuState controlCpu; controlCpu.Reset(0x1000U, 0x5FF0U); controlCpu.Reg(Gpr::Eax) = 0x2000U;
    X86Interpreter interpreter;
    if (interpreter.Step(controlCpu, instructionMemory).status != StepStatus::Executed
            || controlCpu.cr3 != 0x2000U
            || interpreter.Step(controlCpu, instructionMemory).status != StepStatus::Executed
            || controlCpu.gdtrBase != 0x1200U || controlCpu.gdtrLimit != 0x003FU
            || interpreter.Step(controlCpu, instructionMemory).status != StepStatus::Executed
            || controlCpu.idtrBase != 0x1300U || controlCpu.idtrLimit != 0x003FU)
        return Fail(check, "MOV CR3 and LGDT/LIDT update architectural control state");
    ++check;
    const std::array<uint8_t, 3> movCr0{0x0FU, 0x22U, 0xC0U};
    if (!instructionMemory.WriteBytes(0x1011U, movCr0.data(), movCr0.size()))
        return Fail(check, "MOV CR0 instruction fixture writes");
    controlCpu.eip = 0x1011U;
    controlCpu.Reg(Gpr::Eax) = kCr0Pe | kCr0Pg;
    if (interpreter.Step(controlCpu, instructionMemory).status != StepStatus::UnsupportedInstruction
            || (controlCpu.cr0 & kCr0Pg) != 0U)
        return Fail(check, "interpreter refuses to turn on CR0.PG before memory-bus paging integration");
    ++check;

    // Same-CPL flat 32-bit interrupt-gate delivery for pending #NM/#XM.
    GuestMemory exceptionMemory(0x1000U, 0x5000U);
    const uint8_t codeDescriptor[8] = {0xFFU,0xFFU,0U,0U,0U,0x9AU,0xCFU,0U};
    const uint8_t gate[8] = {0x00U,0x14U,0x08U,0U,0U,0x8EU,0U,0U};
    if (!exceptionMemory.WriteBytes(0x1208U, codeDescriptor, sizeof(codeDescriptor))
            || !exceptionMemory.WriteBytes(0x1338U, gate, sizeof(gate))
            || !exceptionMemory.Write8(0x1400U, 0xF4U))
        return Fail(check, "GDT/IDT flat code and interrupt gate fixtures initialize");
    ++check;
    CpuState exceptionCpu; exceptionCpu.Reset(0x1500U, 0x4FF0U);
    exceptionCpu.gdtrBase = 0x1200U; exceptionCpu.gdtrLimit = 0x003FU;
    exceptionCpu.idtrBase = 0x1300U; exceptionCpu.idtrLimit = 0x003FU;
    exceptionCpu.segmentSelectors[static_cast<size_t>(Segment::Cs)] = 0x08U;
    exceptionCpu.eflags |= flag::InterruptEnable;
    exceptionCpu.pendingException = true;
    exceptionCpu.pendingExceptionVector = 7U;
    exceptionCpu.pendingExceptionEip = 0x1500U;
    GuestExceptionDispatcher exceptionDispatcher;
    if (exceptionDispatcher.DeliverPending(exceptionCpu, exceptionMemory)
            != ExceptionDeliveryStatus::Delivered || exceptionCpu.eip != 0x1400U
            || exceptionCpu.pendingException
            || exceptionCpu.TestFlag(flag::InterruptEnable)
            || exceptionCpu.lastDeliveredExceptionVector != 7U)
        return Fail(check, "IDT vector 7 interrupt gate saves guest state and enters flat handler");
    ++check;
    uint32_t stackedEip = 0U, stackedCs = 0U, stackedFlags = 0U;
    if (!exceptionMemory.Read32(exceptionCpu.Reg(Gpr::Esp), &stackedEip)
            || !exceptionMemory.Read32(exceptionCpu.Reg(Gpr::Esp) + 4U, &stackedCs)
            || !exceptionMemory.Read32(exceptionCpu.Reg(Gpr::Esp) + 8U, &stackedFlags)
            || stackedEip != 0x1500U || stackedCs != 0x08U
            || (stackedFlags & flag::InterruptEnable) == 0U)
        return Fail(check, "exception frame contains return EIP, CS and original EFLAGS");
    ++check;
    exceptionCpu.pendingException = true;
    exceptionCpu.pendingExceptionVector = 19U;
    exceptionCpu.pendingExceptionEip = 0x1600U;
    if (exceptionDispatcher.DeliverPending(exceptionCpu, exceptionMemory)
            != ExceptionDeliveryStatus::MissingIdtEntry)
        return Fail(check, "missing IDT vector is reported without corrupting CPU state");
    ++check;
    exceptionCpu.pendingExceptionVector = 14U; // #PF pushes an architectural error code.
    const uint32_t beforeFaultEsp = exceptionCpu.Reg(Gpr::Esp);
    const uint32_t beforeFaultEip = exceptionCpu.eip;
    if (exceptionDispatcher.DeliverPending(exceptionCpu, exceptionMemory)
            != ExceptionDeliveryStatus::UnsupportedErrorCode
            || exceptionCpu.Reg(Gpr::Esp) != beforeFaultEsp || exceptionCpu.eip != beforeFaultEip
            || !exceptionCpu.pendingException)
        return Fail(check, "exception dispatcher refuses an error-code vector until the error code is modelled");
    ++check;
    CpuState stackFaultCpu; stackFaultCpu.Reset(0x1500U, 0x1008U);
    stackFaultCpu.gdtrBase = 0x1200U; stackFaultCpu.gdtrLimit = 0x003FU;
    stackFaultCpu.idtrBase = 0x1300U; stackFaultCpu.idtrLimit = 0x003FU;
    stackFaultCpu.segmentSelectors[static_cast<size_t>(Segment::Cs)] = 0x08U;
    stackFaultCpu.pendingException = true;
    stackFaultCpu.pendingExceptionVector = 7U;
    stackFaultCpu.pendingExceptionEip = 0x1500U;
    if (exceptionDispatcher.DeliverPending(stackFaultCpu, exceptionMemory)
            != ExceptionDeliveryStatus::StackFault
            || stackFaultCpu.eip != 0x1500U || stackFaultCpu.Reg(Gpr::Esp) != 0x1008U
            || !stackFaultCpu.pendingException)
        return Fail(check, "invalid exception stack rejects the frame transactionally without mutating CPU state");
    ++check;

    // Session-level thread capacity must match the normalized kernel HLE profile.
    {
        XbeExecutionOptions threadOptions;
        threadOptions.kernel.maximumGuestThreads = 12U;
        XbeExecutionSession configuredSession(threadOptions);
        if (configuredSession.Scheduler().MaximumThreads() != 12U)
            return Fail(check, "XBE session constructs its scheduler from the configured kernel thread budget");
    }
    ++check;
    {
        XbeExecutionOptions exhaustedOptions;
        exhaustedOptions.initialStackBytes = 16U * 1024U;
        exhaustedOptions.maximumStackBytes = 16U * 1024U;
        exhaustedOptions.kernel.maximumGuestAllocationBytes = 16U * 1024U;
        exhaustedOptions.kernel.maximumSingleAllocationBytes = 16U * 1024U;
        XbeExecutionSession exhaustedSession(exhaustedOptions);
        XbeLoadResult exhaustedImage = XbeLoader::Load(MakeXbe());
        const XbeSessionResult exhausted = exhaustedSession.Prepare(std::move(exhaustedImage));
        if (exhausted.status != XbeSessionStatus::GuestMemoryLimit
                || exhaustedSession.Kernel().MemoryStats().activeAllocations != 0U
                || exhaustedSession.Scheduler().ActiveThreadCount() != 0U
                || exhaustedSession.IsPrepared())
            return Fail(check, "failed XBE preparation releases its main stack and clears the invalid scheduler context when page-directory allocation exhausts the bounded pool");
    }
    ++check;
    {
        XbeExecutionSession reusableSession;
        XbeLoadResult firstImage = XbeLoader::Load(MakeXbe());
        const XbeSessionResult firstPrepare = reusableSession.Prepare(std::move(firstImage));
        if (!firstPrepare.IsReady() || !reusableSession.Kernel().IsInstalled()
                || reusableSession.Scheduler().ActiveThreadCount() != 1U)
            return Fail(check, "session lifecycle fixture prepares its first XBE and owns its main stack");
        XbeLoadResult invalidImage;
        const XbeSessionResult invalidPrepare = reusableSession.Prepare(std::move(invalidImage));
        if (invalidPrepare.status != XbeSessionStatus::InvalidImage
                || reusableSession.Kernel().IsInstalled()
                || reusableSession.Scheduler().ActiveThreadCount() != 0U
                || reusableSession.IsPrepared())
            return Fail(check, "re-prepare with an invalid image resets all kernel pointers and saved CPU contexts before replacing guest memory");
        XbeLoadResult retryImage = XbeLoader::Load(MakeXbe());
        const XbeSessionResult retryPrepare = reusableSession.Prepare(std::move(retryImage));
        if (!retryPrepare.IsReady() || !reusableSession.Kernel().IsInstalled()
                || reusableSession.Scheduler().ActiveThreadCount() != 1U)
            return Fail(check, "session can be safely prepared again after a failed image replacement");
    }
    ++check;

    // XBE kernel HLE thread creation and termination end-to-end.
    const std::vector<uint8_t> xbeBytes = MakeXbe();
    XbeLoadResult image = XbeLoader::Load(xbeBytes);
    if (!image.IsSuccess()) return Fail(check, "synthetic XBE with dispatcher/thread ordinals loads");
    ++check;
    {
        const std::vector<uint8_t> nearLimitBytes = MakeNearKernelTrapLimitXbe();
        XbeLoadResult nearLimitImage = XbeLoader::Load(nearLimitBytes);
        constexpr uint32_t safeGuestLimit = kKernelThunkTrapBase - 0x10000U;
        constexpr uint32_t highBase = safeGuestLimit - 0x4000U;
        const uint32_t nearLimitThunk = highBase + 0x2040U;
        uint32_t originalThunk = 0U;
        if (!nearLimitImage.IsSuccess()
                || !nearLimitImage.memory->Read32(nearLimitThunk, &originalThunk))
            return Fail(check, "near-kernel-trap XBE fixture loads before allocator failure is induced");
        KernelHleOptions constrainedOptions;
        KernelHle constrainedKernel(constrainedOptions);
        const KernelHleInstallResult failedInstall = constrainedKernel.Install(nearLimitImage);
        uint32_t thunkAfterFailure = 0U;
        if (failedInstall.status != KernelHleStatus::GuestMemoryLimit
                || !nearLimitImage.memory->Read32(nearLimitThunk, &thunkAfterFailure)
                || thunkAfterFailure != originalThunk)
            return Fail(check, "failed kernel allocator initialization leaves every XBE thunk slot unmodified");
    }
    ++check;
    KernelHle kernel;
    const KernelHleInstallResult installed = kernel.Install(image);
    if (!installed.IsSuccess()) return Fail(check, "kernel HLE resolves Stage 4E dispatcher and thread exports");
    ++check;
    GuestAllocation mainStack;
    if (!kernel.AllocateGuestMemory(0x4000U, 0x1000U, &mainStack))
        return Fail(check, "kernel allocates bounded main test stack");
    ++check;
    CpuState guestMain; guestMain.Reset(kText, mainStack.address + mainStack.reservedBytes - 0x10U);
    GuestThreadScheduler guestScheduler(4U);
    if (!guestScheduler.InitializeMain(guestMain, mainStack.address, mainStack.reservedBytes)
            || !kernel.AttachScheduler(&guestScheduler))
        return Fail(check, "main XBE thread context attaches to kernel HLE");
    ++check;
    const KernelImportInfo* initEvent = FindImport(kernel, 108U);
    const KernelImportInfo* setEvent = FindImport(kernel, 145U);
    const KernelImportInfo* waitObject = FindImport(kernel, 159U);
    const KernelImportInfo* createThread = FindImport(kernel, 254U);
    const KernelImportInfo* terminateThread = FindImport(kernel, 258U);
    if (initEvent == nullptr || setEvent == nullptr || waitObject == nullptr
            || createThread == nullptr || terminateThread == nullptr
            || !createThread->implemented || createThread->stackArgumentBytes != 20U)
        return Fail(check, "Stage 4E kernel imports resolve dispatcher and five-argument PsCreateSystemThread profile");
    ++check;

    auto InvokeHle = [&](CpuState& context, const KernelImportInfo& import,
                         uint32_t stack, const std::vector<uint32_t>& args,
                         uint32_t returnAddress) -> StepResult {
        if (!image.memory->Write32(stack, returnAddress))
            return {StepStatus::KernelCallFault, import.resolvedValue, 0U, "could not write HLE return address"};
        for (size_t i = 0U; i < args.size(); ++i) {
            if (!image.memory->Write32(stack + 4U + static_cast<uint32_t>(i) * 4U, args[i]))
                return {StepStatus::KernelCallFault, import.resolvedValue, 0U, "could not write HLE arguments"};
        }
        context.eip = import.resolvedValue;
        context.Reg(Gpr::Esp) = stack;
        return interpreter.Step(context, *image.memory, &kernel);
    };

    constexpr uint32_t eventObject = kData + 0x140U;
    CpuState* mainContext = guestScheduler.CurrentCpu();
    if (mainContext == nullptr
            || InvokeHle(*mainContext, *initEvent, mainStack.address + 0x80U,
                    {eventObject, 1U, 0U}, kText + 5U).status != StepStatus::KernelCallExecuted)
        return Fail(check, "KeInitializeEvent HLE creates a synchronization event in XBE writable data");
    ++check;

    const uint32_t callStack = mainStack.address + 0x100U;
    const uint32_t handleOut = kData + 0x100U;
    const uint32_t idOut = kData + 0x104U;
    mainContext = guestScheduler.CurrentCpu();
    if (mainContext == nullptr
            || InvokeHle(*mainContext, *createThread, callStack,
                    {handleOut, idOut, kText, 0x12345678U, 0U}, kText + 5U).status
                    != StepStatus::KernelCallExecuted
            || guestScheduler.ThreadCount() != 2U)
        return Fail(check, "PsCreateSystemThread HLE registers a runnable guest CPU context");
    ++check;
    {
        uint32_t beforeHandle = 0U;
        uint32_t beforeThreadId = 0U;
        if (!image.memory->Read32(handleOut, &beforeHandle)
                || !image.memory->Read32(idOut, &beforeThreadId))
            return Fail(check, "thread output slots can be snapshotted before invalid-call tests");
        mainContext = guestScheduler.CurrentCpu();
        const StepResult invalidStart = InvokeHle(*mainContext, *createThread,
                callStack + 0x40U, {handleOut, idOut, kData, 0xCAFEBABEU, 0U}, kText + 5U);
        uint32_t afterHandle = 0U;
        uint32_t afterThreadId = 0U;
        if (invalidStart.status != StepStatus::KernelCallFault
                || guestScheduler.ActiveThreadCount() != 2U
                || !image.memory->Read32(handleOut, &afterHandle)
                || !image.memory->Read32(idOut, &afterThreadId)
                || afterHandle != beforeHandle || afterThreadId != beforeThreadId)
            return Fail(check, "non-executable thread start routine is rejected without publishing outputs or an orphan thread");
    }
    ++check;
    {
        mainContext = guestScheduler.CurrentCpu();
        const StepResult overlappingOutputs = InvokeHle(*mainContext, *createThread,
                callStack + 0x80U, {handleOut, handleOut, kText, 0xCAFEBABEU, 0U}, kText + 5U);
        if (overlappingOutputs.status != StepStatus::KernelCallFault
                || guestScheduler.ActiveThreadCount() != 2U)
            return Fail(check, "overlapping thread handle and ID outputs are rejected before allocating a worker");
        mainContext = guestScheduler.CurrentCpu();
        if (mainContext == nullptr) return Fail(check, "main thread remains selected after invalid worker creation attempts");
        mainContext->eip = kText + 5U;
        mainContext->Reg(Gpr::Esp) = callStack + 24U;
    }
    ++check;
    if (mainContext != guestScheduler.CurrentCpu() || mainContext->eip != kText + 5U
            || mainContext->Reg(Gpr::Esp) != callStack + 24U)
        return Fail(check, "active interpreter CpuState reference stays stable across HLE thread registration");
    ++check;
    uint32_t threadHandle = 0U, threadId = 0U;
    if (!image.memory->Read32(handleOut, &threadHandle)
            || !image.memory->Read32(idOut, &threadId) || threadHandle == 0U || threadId == 0U)
        return Fail(check, "PsCreateSystemThread writes guest handle and thread ID outputs");
    ++check;
    if (!guestScheduler.Yield() || guestScheduler.CurrentInfo() == nullptr
            || guestScheduler.CurrentInfo()->id != threadId
            || guestScheduler.CurrentCpu()->eip != kText
            || guestScheduler.CurrentCpu()->Reg(Gpr::Esp) == 0U)
        return Fail(check, "scheduler selects new thread at start routine with its own stack");
    ++check;

    // Program the worker context to signal the parent's event and then call
    // PsTerminateSystemThread. The main thread will wait and be resumed by the
    // dispatcher's synchronization-event wakeup.
    CpuState* childContext = guestScheduler.CurrentCpu();
    const GuestThreadInfo* childInfo = guestScheduler.CurrentInfo();
    if (childContext == nullptr || childInfo == nullptr || childInfo->id != threadId)
        return Fail(check, "worker CPU context is selected for synchronization test");
    const uint32_t childCallStack = childInfo->stackBase + 0x100U;
    const uint32_t exitStatus = 0x0000CAFEU;
    if (!image.memory->Write32(childCallStack, kText + 5U)
            || !image.memory->Write32(childCallStack + 4U, eventObject)
            || !image.memory->Write32(childCallStack + 8U, 0U)
            || !image.memory->Write32(childCallStack + 12U, 1U))
        return Fail(check, "worker event-signal call frame initializes with Wait=TRUE");
    childContext->eip = setEvent->resolvedValue;
    childContext->Reg(Gpr::Esp) = childCallStack;
    if (!guestScheduler.Yield() || guestScheduler.CurrentThreadId() != 1U)
        return Fail(check, "scheduler returns to main thread before it waits");
    ++check;

    mainContext = guestScheduler.CurrentCpu();
    const uint32_t mainWaitStack = mainStack.address + 0x300U;
    if (mainContext == nullptr
            || InvokeHle(*mainContext, *waitObject, mainWaitStack,
                    {eventObject, 0U, 0U, 0U, 0U}, kText + 5U).status
                    != StepStatus::KernelCallExecuted
            || guestScheduler.CurrentThreadId() != threadId)
        return Fail(check, "KeWaitForSingleObject blocks main and dispatches the worker");
    ++check;

    childContext = guestScheduler.CurrentCpu();
    const StepResult workerSignalResult = childContext == nullptr
            ? StepResult{StepStatus::KernelCallFault, 0U, 0U, "no current CPU"}
            : interpreter.Step(*childContext, *image.memory, &kernel);
    const auto afterSignalThreads = guestScheduler.Snapshot();
    bool mainRunnableAfterSignal = false;
    for (const GuestThreadInfo& thread : afterSignalThreads)
        if (thread.id == 1U && thread.state == GuestThreadState::Runnable
                && thread.waitObjectAddress == 0U) mainRunnableAfterSignal = true;
    if (workerSignalResult.status != StepStatus::KernelCallExecuted
            || childContext == nullptr || childContext->eip != kText + 5U
            || guestScheduler.CurrentThreadId() != threadId || !mainRunnableAfterSignal)
        return Fail(check, "KeSetEvent Wait=TRUE wakes the main thread but suppresses the intermediate scheduler switch");
    ++check;
    constexpr uint32_t yieldEventObject = kData + 0x150U;
    const uint32_t yieldInitStack = childCallStack + 0x80U;
    childContext = guestScheduler.CurrentCpu();
    if (childContext == nullptr
            || InvokeHle(*childContext, *initEvent, yieldInitStack,
                    {yieldEventObject, 0U, 0U}, kText + 5U).status
                    != StepStatus::KernelCallExecuted)
        return Fail(check, "worker initializes a second event for Wait=FALSE scheduling coverage");
    const uint32_t yieldSetStack = childCallStack + 0xA0U;
    childContext = guestScheduler.CurrentCpu();
    if (childContext == nullptr
            || InvokeHle(*childContext, *setEvent, yieldSetStack,
                    {yieldEventObject, 0U, 0U}, kText + 5U).status
                    != StepStatus::KernelCallExecuted
            || guestScheduler.CurrentThreadId() != 1U)
        return Fail(check, "KeSetEvent Wait=FALSE permits the cooperative scheduler to switch to another runnable thread");
    ++check;
    if (!guestScheduler.Yield() || guestScheduler.CurrentThreadId() != threadId)
        return Fail(check, "worker resumes after the Wait=FALSE scheduler handoff");
    ++check;
    childContext = guestScheduler.CurrentCpu();
    const uint32_t terminateCallStack = childCallStack + 0xC0U;
    if (!image.memory->Write32(terminateCallStack, kText + 10U)
            || !image.memory->Write32(terminateCallStack + 4U, exitStatus))
        return Fail(check, "worker termination call frame initializes");
    childContext->eip = terminateThread->resolvedValue;
    childContext->Reg(Gpr::Esp) = terminateCallStack;
    if (interpreter.Step(*childContext, *image.memory, &kernel).status
                    != StepStatus::KernelCallExecuted
            || guestScheduler.CurrentThreadId() != 1U)
        return Fail(check, "PsTerminateSystemThread exits worker and scheduler resumes main");
    ++check;
    mainContext = guestScheduler.CurrentCpu();
    if (mainContext == nullptr || mainContext->Reg(Gpr::Eax) != 0U)
        return Fail(check, "dispatcher wake path returns STATUS_SUCCESS in the resumed thread's EAX");
    ++check;
    const auto guestThreads = guestScheduler.Snapshot();
    bool childTerminated = false;
    for (const GuestThreadInfo& thread : guestThreads)
        if (thread.id == threadId && thread.state == GuestThreadState::Terminated
                && thread.exitStatus == exitStatus) childTerminated = true;
    if (!childTerminated || kernel.MemoryStats().activeAllocations != 1U)
        return Fail(check, "terminated worker records exit status and releases its private guest stack");
    ++check;

    std::cout << "PASS | Stage 4E " << (check - 1U)
              << " checks: dispatcher events/semaphores/mutants, wait/wake, CR3/page-table walk, virtual VA allocator, LGDT/LIDT, IDT exception delivery and PsCreateSystemThread lifecycle.\n";
    return 0;
}
