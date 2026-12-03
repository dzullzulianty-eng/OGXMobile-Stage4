#include "emulator/cpu/x86/CpuState.h"
#include "emulator/cpu/x86/GuestMemory.h"
#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/xbox/GuestMemoryAllocator.h"
#include "emulator/xbox/GuestThreadScheduler.h"
#include "emulator/xbox/KernelHle.h"
#include "emulator/xbox/XbeExecutionSession.h"
#include "emulator/xbox/XbeLoader.h"

#include <algorithm>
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
    for (unsigned i = 0U; i < 4U; ++i) (*bytes)[offset + i] = static_cast<uint8_t>(value >> (i * 8U));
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

    Put32(&file, 0x200U, 0x06U); // .text: read + execute
    Put32(&file, 0x204U, kText);
    Put32(&file, 0x208U, 0x100U);
    Put32(&file, 0x20CU, 0x500U);
    Put32(&file, 0x210U, 0x100U);
    Put32(&file, 0x214U, kBase + 0x280U);

    Put32(&file, 0x238U, 0x01U); // .data: read + write
    Put32(&file, 0x23CU, kData);
    Put32(&file, 0x240U, 0x200U);
    Put32(&file, 0x244U, 0x600U);
    Put32(&file, 0x248U, 0x100U);
    Put32(&file, 0x24CU, kBase + 0x288U);
    PutAscii(&file, 0x280U, ".text");
    PutAscii(&file, 0x288U, ".data");

    // MOV EAX, 42; HLT diagnostic entry sequence.
    file[0x500U] = 0xB8U;
    Put32(&file, 0x501U, 42U);
    file[0x505U] = 0xF4U;

    const std::array<uint32_t, 6> imports{
        0x8000000EU, // 14 ExAllocatePool
        0x8000000FU, // 15 ExAllocatePoolWithTag
        0x80000011U, // 17 ExFreePool
        0x800000A5U, // 165 MmAllocateContiguousMemory
        0x800000ABU, // 171 MmFreeContiguousMemory
        0U
    };
    for (size_t i = 0U; i < imports.size(); ++i) Put32(&file, 0x640U + i * 4U, imports[i]);
    return file;
}

int Fail(unsigned check, const std::string& message) {
    std::cerr << "FAIL | Stage 4D check " << check << ": " << message << '\n';
    return static_cast<int>(check);
}

const KernelImportInfo* FindImport(const KernelHle& kernel, uint32_t ordinal) {
    for (const auto& import : kernel.Imports()) if (import.ordinal == ordinal) return &import;
    return nullptr;
}

StepResult Invoke(KernelHle& kernel, X86Interpreter& interpreter, CpuState& cpu,
                  GuestMemory& memory, uint32_t trap, uint32_t stack,
                  std::initializer_list<uint32_t> args) {
    cpu.eip = trap;
    cpu.halted = false;
    cpu.pendingException = false;
    cpu.Reg(Gpr::Esp) = stack;
    uint32_t address = stack;
    const uint32_t returnAddress = kText;
    if (!memory.Write32(address, returnAddress))
        return {StepStatus::KernelCallFault, trap, 0U, "test return address write failed"};
    address += 4U;
    for (uint32_t value : args) {
        if (!memory.Write32(address, value))
            return {StepStatus::KernelCallFault, trap, 0U, "test argument write failed"};
        address += 4U;
    }
    return interpreter.Step(cpu, memory, &kernel);
}

}  // namespace

int main() {
    unsigned check = 1U;

    // Page permission enforcement and instruction-fetch distinction.
    GuestMemory protectedMemory(0x10000U, 0x4000U);
    if (!protectedMemory.SetDefaultAccess(GuestAccessNone)
            || !protectedMemory.SetRangeAccess(0x10000U, 0x1000U, GuestAccessRead)
            || !protectedMemory.SetRangeAccess(0x11000U, 0x1000U, GuestAccessReadExecute)
            || !protectedMemory.SetRangeAccess(0x12000U, 0x1000U, GuestAccessReadWrite))
        return Fail(check, "page permission map can be initialized");
    ++check;
    uint8_t opcode = 0U;
    if (protectedMemory.Fetch8(0x10000U, &opcode) || !protectedMemory.Read8(0x10000U, &opcode))
        return Fail(check, "read-only header page is readable but non-executable");
    ++check;
    if (!protectedMemory.CheckAccess(0x11000U, 1U, GuestAccessExecute)
            || protectedMemory.Write8(0x11000U, 0x90U)
            || !protectedMemory.Write8(0x12000U, 0x5AU))
        return Fail(check, "code page is RX and data page is RW");
    ++check;
    if (protectedMemory.Read8(0x13000U, &opcode)
            || protectedMemory.Fetch8(0x12000U, &opcode)
            || protectedMemory.Write8(0x10000U, 1U))
        return Fail(check, "unmapped, NX and read-only violations are rejected");
    ++check;
    if (protectedMemory.SetRangeAccess(0x13FF0U, 0x40U, GuestAccessReadWrite)
            || protectedMemory.CheckAccess(0x13FF0U, 0x40U, GuestAccessRead))
        return Fail(check, "cross-page range permission update rejects out-of-window access");
    ++check;
    GuestMemory fetchGuard(0x30000U, 0x1000U);
    const uint8_t haltOpcode = 0xF4U;
    if (!fetchGuard.Write8(0x30000U, haltOpcode)
            || !fetchGuard.SetRangeAccess(0x30000U, 0x1000U, GuestAccessRead))
        return Fail(check, "non-executable fetch guard fixture initializes");
    CpuState fetchCpu;
    fetchCpu.Reset(0x30000U, 0x30FF0U);
    X86Interpreter fetchInterpreter;
    if (fetchInterpreter.Step(fetchCpu, fetchGuard).status != StepStatus::MemoryFault
            || fetchCpu.halted || fetchCpu.eip != 0x30000U)
        return Fail(check, "interpreter rejects instruction fetch from a readable but non-executable page");
    ++check;

    // Allocator bounds, alignment, reuse, zeroing and double-free rejection.
    GuestMemory allocatorMemory(0x20000U, 0x1000U);
    if (!allocatorMemory.SetDefaultAccess(GuestAccessNone))
        return Fail(check, "allocator backing begins inaccessible");
    ++check;
    GuestMemoryAllocator allocator(allocatorMemory, 0x21000U, 0x10000U, 8U);
    GuestAllocation a, b, contiguous;
    if (!allocator.IsValid() || !allocator.Allocate(33U, 16U, &a)
            || !allocator.Allocate(64U, 16U, &b) || a.address % 16U != 0U
            || b.address < a.address + a.reservedBytes)
        return Fail(check, "bounded pool allocator performs aligned first-fit allocations");
    ++check;
    if (!allocatorMemory.CheckAccess(a.address, a.requestedBytes, GuestAccessReadWrite)
            || allocatorMemory.CheckAccess(a.address, 1U, GuestAccessExecute)
            || !allocatorMemory.Write32(a.address, 0xAABBCCDDU))
        return Fail(check, "pool pages are read/write and non-executable");
    ++check;
    const uint32_t releasedPage = a.address & ~0xFFFU;
    if (!allocator.Free(a.address) || allocator.Free(a.address)
            || !allocator.Free(b.address))
        return Fail(check, "allocator rejects double free and coalesces releases");
    if (allocatorMemory.CheckAccess(releasedPage, 1U, GuestAccessRead))
        return Fail(check, "fully free allocator pages become inaccessible");
    ++check;
    uint32_t clearedValue = 0xFFFFFFFFU;
    if (!allocator.Allocate(64U, 16U, &a) || !allocatorMemory.Read32(a.address, &clearedValue)
            || clearedValue != 0U)
        return Fail(check, "reused pool allocation is cleared");
    ++check;
    if (!allocator.Allocate(8193U, 4096U, &contiguous)
            || contiguous.address % 4096U != 0U || contiguous.reservedBytes % 16U != 0U)
        return Fail(check, "contiguous guest allocation honors page alignment");
    ++check;
    if (allocator.Allocate(0U, 16U, &b) || allocator.Allocate(0x20000U, 16U, &b)
            || allocator.Free(0x12345678U))
        return Fail(check, "zero, oversized, and foreign guest allocations are rejected");
    ++check;

    // Cooperative scheduler preserves complete CPU state and skips blocked/terminated contexts.
    GuestThreadScheduler scheduler(3U);
    CpuState mainCpu;
    mainCpu.Reset(0x1000U, 0x8FF0U);
    mainCpu.Reg(Gpr::Eax) = 0x1111U;
    if (!scheduler.InitializeMain(mainCpu, 0x8000U, 0x1000U))
        return Fail(check, "main guest context initializes");
    ++check;
    CpuState workerCpu;
    workerCpu.Reset(0x2000U, 0x9FF0U);
    workerCpu.Reg(Gpr::Ebx) = 0x2222U;
    uint32_t workerId = 0U;
    if (!scheduler.RegisterRunnable(workerCpu, 0x9000U, 0x1000U, &workerId)
            || scheduler.RunnableCount() != 2U)
        return Fail(check, "additional runnable context is registered within the cap");
    ++check;
    scheduler.CurrentCpu()->Reg(Gpr::Eax) = 0x3333U;
    if (!scheduler.Yield() || scheduler.CurrentInfo() == nullptr
            || scheduler.CurrentInfo()->id != workerId
            || scheduler.CurrentCpu()->Reg(Gpr::Ebx) != 0x2222U)
        return Fail(check, "round-robin yield selects the next saved CPU context");
    ++check;
    scheduler.CurrentCpu()->Reg(Gpr::Edx) = 0x4444U;
    scheduler.AccountInstructions(7U);
    if (!scheduler.Yield() || scheduler.CurrentCpu()->Reg(Gpr::Eax) != 0x3333U)
        return Fail(check, "switching back restores the main CPU registers");
    ++check;
    if (!scheduler.BlockCurrent() || scheduler.CurrentInfo()->id != workerId
            || !scheduler.Unblock(1U) || !scheduler.Yield() || scheduler.CurrentInfo()->id != 1U)
        return Fail(check, "blocking and unblocking contexts preserve round-robin scheduling");
    ++check;
    const auto threadSnapshot = scheduler.Snapshot();
    if (threadSnapshot.empty() || threadSnapshot[1].instructionsExecuted != 7U
            || !scheduler.TerminateCurrent() || scheduler.CurrentInfo()->id != workerId
            || scheduler.RunnableCount() != 1U)
        return Fail(check, "instruction accounting and terminated-context scheduling are correct");
    ++check;

    GuestThreadScheduler soloScheduler(1U);
    if (!soloScheduler.InitializeMain(mainCpu, 0x8000U, 0x1000U)
            || !soloScheduler.BlockCurrent() || soloScheduler.HasRunnable()
            || soloScheduler.CurrentCpu() != nullptr
            || !soloScheduler.Unblock(1U) || soloScheduler.CurrentInfo() == nullptr
            || !soloScheduler.TerminateCurrent() || soloScheduler.HasRunnable())
        return Fail(check, "single-thread block/unblock/terminate transitions report success without a runnable peer");
    ++check;

    // XBE loader applies section flags, allocator-backed stack, and pool HLE exports.
    auto file = MakeXbe();
    auto image = XbeLoader::Load(file);
    if (!image.IsSuccess()) return Fail(check, "Stage 4D XBE fixture loads: " + image.message);
    ++check;
    if (!image.memory->CheckAccess(kText, 1U, GuestAccessExecute)
            || image.memory->CheckAccess(kText, 1U, GuestAccessWrite)
            || !image.memory->CheckAccess(kData, 1U, GuestAccessReadWrite)
            || image.memory->CheckAccess(kData, 1U, GuestAccessExecute))
        return Fail(check, "XBE .text and .data flags are enforced by GuestMemory");
    ++check;

    auto readOnlyThunkImage = XbeLoader::Load(file);
    if (!readOnlyThunkImage.IsSuccess()
            || !readOnlyThunkImage.memory->SetRangeAccess(kData, 0x1000U, GuestAccessRead))
        return Fail(check, "read-only import-table fixture can be prepared");
    KernelHle readOnlyThunkKernel;
    const auto readOnlyInstall = readOnlyThunkKernel.Install(readOnlyThunkImage);
    uint32_t readOnlyTrap = 0U;
    if (!readOnlyInstall.IsSuccess()
            || !readOnlyThunkImage.memory->Read32(kThunk, &readOnlyTrap)
            || readOnlyTrap == 0U
            || readOnlyThunkImage.memory->CheckAccess(kThunk, 4U, GuestAccessWrite))
        return Fail(check, "loader-only thunk patch works without granting guest write access");
    ++check;

    XbeExecutionSession session;
    const auto prepared = session.Prepare(std::move(image));
    if (!prepared.IsReady() || prepared.stackBytes < 16U * 1024U
            || !session.Cpu().eip || session.Scheduler().ThreadCount() != 1U)
        return Fail(check, "session obtains a protected guest stack and main thread context");
    ++check;
    const auto run = session.RunSlice(16U);
    if (run.status != XbeSessionStatus::Halted || session.Cpu().Reg(Gpr::Eax) != 42U) {
        std::cerr << "DEBUG | session status=" << XbeExecutionSession::StatusName(run.status)
                  << " cpu=" << static_cast<unsigned>(run.cpuStatus)
                  << " eip=" << std::hex << session.Cpu().eip
                  << " eax=" << session.Cpu().Reg(Gpr::Eax)
                  << " result=" << run.message << std::dec << "\n";
        return Fail(check, "page-protected XBE entry executes MOV EAX,42; HLT");
    }
    ++check;

    auto poolImage = XbeLoader::Load(file);
    if (!poolImage.IsSuccess()) return Fail(check, "pool HLE fixture reloads");
    ++check;
    KernelHle kernel;
    const auto installed = kernel.Install(poolImage);
    if (!installed.IsSuccess() || installed.functionCount != 5U)
        return Fail(check, "pool and contiguous-memory kernel ordinals resolve");
    ++check;
    GuestAllocation stack;
    if (!kernel.AllocateGuestMemory(0x4000U, 4096U, &stack))
        return Fail(check, "kernel allocator reserves an explicit diagnostic call stack");
    ++check;
    CpuState callCpu;
    callCpu.Reset(kText, stack.address + stack.reservedBytes - 0x100U);
    X86Interpreter interpreter;

    const auto* allocatePool = FindImport(kernel, 14U);
    const auto* allocatePoolTag = FindImport(kernel, 15U);
    const auto* freePool = FindImport(kernel, 17U);
    const auto* allocateContiguous = FindImport(kernel, 165U);
    const auto* freeContiguous = FindImport(kernel, 171U);
    if (allocatePool == nullptr || allocatePoolTag == nullptr || freePool == nullptr
            || allocateContiguous == nullptr || freeContiguous == nullptr)
        return Fail(check, "all five memory export descriptors are present");
    ++check;

    auto step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            allocatePool->resolvedValue, stack.address + 0x100U, {0U, 0x180U});
    const uint32_t poolAddress = callCpu.Reg(Gpr::Eax);
    if (step.status != StepStatus::KernelCallExecuted || poolAddress == 0U
            || (poolAddress & 0xFU) != 0U
            || !poolImage.memory->CheckAccess(poolAddress, 0x180U, GuestAccessReadWrite)
            || poolImage.memory->CheckAccess(poolAddress, 1U, GuestAccessExecute))
        return Fail(check, "ExAllocatePool returns a bounded RW/NX guest allocation");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            freePool->resolvedValue, stack.address + 0x200U, {poolAddress});
    if (step.status != StepStatus::KernelCallExecuted || kernel.MemoryStats().activeAllocations != 1U)
        return Fail(check, "ExFreePool releases only the requested pool block");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            allocatePoolTag->resolvedValue, stack.address + 0x300U,
            {0U, 0x100U, 0x31474154U});
    const uint32_t taggedAddress = callCpu.Reg(Gpr::Eax);
    if (step.status != StepStatus::KernelCallExecuted || taggedAddress == 0U
            || (taggedAddress & 0xFU) != 0U)
        return Fail(check, "ExAllocatePoolWithTag accepts PoolType/size/tag and returns guest VA");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            allocateContiguous->resolvedValue, stack.address + 0x400U, {0x2000U});
    const uint32_t contiguousAddress = callCpu.Reg(Gpr::Eax);
    if (step.status != StepStatus::KernelCallExecuted || contiguousAddress == 0U
            || (contiguousAddress & 0xFFFU) != 0U)
        return Fail(check, "MmAllocateContiguousMemory returns page-aligned guest memory");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            freeContiguous->resolvedValue, stack.address + 0x500U, {contiguousAddress});
    if (step.status != StepStatus::KernelCallExecuted)
        return Fail(check, "MmFreeContiguousMemory releases its guest allocation");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            freePool->resolvedValue, stack.address + 0x600U, {taggedAddress});
    if (step.status != StepStatus::KernelCallExecuted
            || kernel.MemoryStats().activeAllocations != 1U)
        return Fail(check, "pool allocator retains only the explicitly owned diagnostic stack");
    ++check;

    step = Invoke(kernel, interpreter, callCpu, *poolImage.memory,
            allocatePool->resolvedValue, stack.address + 0x700U, {0U, 0xFFFFFFFFU});
    if (step.status != StepStatus::KernelCallExecuted || callCpu.Reg(Gpr::Eax) != 0U)
        return Fail(check, "oversized pool requests fail with NULL, not unbounded growth");
    ++check;

    std::cout << "PASS | Stage 4D guest page protection, XBE section rights, bounded pool allocator, "
                 "ExAllocatePool/WithTag/Free, contiguous allocation and cooperative CPU-context scheduler. "
              << check - 1U << " checks. Guest paging, Xbox dispatcher objects and PsCreateSystemThread ABI remain incomplete.\n";
    return 0;
}
