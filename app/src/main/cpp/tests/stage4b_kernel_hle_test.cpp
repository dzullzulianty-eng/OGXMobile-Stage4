#include "emulator/xbox/KernelHle.h"
#include "emulator/xbox/XbeExecutionSession.h"
#include "emulator/xbox/XbeLoader.h"
#include "emulator/cpu/x86/CpuState.h"
#include "emulator/cpu/x86/GuestMemory.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using ogx::xbox::KernelHle;
using ogx::xbox::KernelHleOptions;
using ogx::xbox::KernelHleStatus;
using ogx::xbox::XbeLoadResult;
using ogx::xbox::XbeExecutionSession;
using ogx::xbox::XbeSessionResult;
using ogx::xbox::XbeRunResult;
using ogx::xbox::XbeSessionStatus;
using ogx::xbox::XbeLoader;
using ogx::cpu::x86::CpuState;
using ogx::cpu::x86::Gpr;
using ogx::cpu::x86::GuestMemory;
using ogx::cpu::x86::StepStatus;
using ogx::cpu::x86::X86Interpreter;

namespace {

constexpr uint32_t kBase = 0x00010000U;
constexpr uint32_t kRetailEntryXor = 0xA8FC57ABU;
constexpr uint32_t kRetailThunkXor = 0x5B6D40B6U;
constexpr uint32_t kTextVa = kBase + 0x1000U;
constexpr uint32_t kDataVa = kBase + 0x2000U;
constexpr uint32_t kThunkVa = kDataVa + 0x40U;
constexpr uint32_t kReturnVa = kTextVa + 6U;
constexpr uint32_t kTestStack = kBase + 0x3FF0U;

void Put32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value) {
    (*bytes)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*bytes)[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    (*bytes)[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    (*bytes)[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
}

void PutAscii(std::vector<uint8_t>* bytes, size_t offset, const char* value) {
    size_t index = 0U;
    while (value[index] != '\0') {
        (*bytes)[offset + index] = static_cast<uint8_t>(value[index]);
        ++index;
    }
    (*bytes)[offset + index] = 0U;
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
    Put32(&file, 0x128U, kTextVa ^ kRetailEntryXor);
    Put32(&file, 0x158U, kThunkVa ^ kRetailThunkXor);

    // Executable .text section.
    Put32(&file, 0x200U, 0x06U);
    Put32(&file, 0x204U, kTextVa);
    Put32(&file, 0x208U, 0x100U);
    Put32(&file, 0x20CU, 0x500U);
    Put32(&file, 0x210U, 0x100U);
    Put32(&file, 0x214U, kBase + 0x280U);

    // Writable .data section containing the kernel thunk table.
    Put32(&file, 0x238U, 0x01U);
    Put32(&file, 0x23CU, kDataVa);
    Put32(&file, 0x240U, 0x200U);
    Put32(&file, 0x244U, 0x600U);
    Put32(&file, 0x248U, 0x100U);
    Put32(&file, 0x24CU, kBase + 0x288U);
    PutAscii(&file, 0x280U, ".text");
    PutAscii(&file, 0x288U, ".data");

    // CALL DWORD PTR [kernel thunk slot 0] ; HLT
    file[0x500U] = 0xFFU;
    file[0x501U] = 0x15U;
    Put32(&file, 0x502U, kThunkVa);
    file[0x506U] = 0xF4U;

    // Imports: KeGetCurrentIrql, KeQueryPerformanceFrequency,
    // KeQueryPerformanceCounter, KeQuerySystemTime, IRQL raise/lower,
    // stall, and supported guest data exports. Zero terminates the array.
    const std::array<uint32_t, 10> imports{
        0x80000067U, // 103 KeGetCurrentIrql
        0x8000007FU, // 127 KeQueryPerformanceFrequency
        0x8000007EU, // 126 KeQueryPerformanceCounter
        0x80000080U, // 128 KeQuerySystemTime
        0x80000081U, // 129 KeRaiseIrqlToDpcLevel
        0x80000082U, // 130 KeRaiseIrqlToSynchLevel
        0x80000097U, // 151 KeStallExecutionProcessor
        0x800000A0U, // 160 KfRaiseIrql
        0x800000A1U, // 161 KfLowerIrql
        0x8000009CU  // 156 KeTickCount
    };
    for (size_t i = 0U; i < imports.size(); ++i)
        Put32(&file, 0x640U + i * 4U, imports[i]);
    Put32(&file, 0x640U + imports.size() * 4U, 0U);
    return file;
}

int Fail(unsigned check, const std::string& message) {
    std::cerr << "FAIL | Stage 4B check " << check << ": " << message << '\n';
    return static_cast<int>(check);
}

const ogx::xbox::KernelImportInfo* FindImport(const KernelHle& kernel, uint32_t ordinal) {
    for (const auto& import : kernel.Imports())
        if (import.ordinal == ordinal) return &import;
    return nullptr;
}

StepStatus Invoke(KernelHle& kernel, X86Interpreter& interpreter, CpuState& cpu,
                  GuestMemory& memory, uint32_t trap, uint32_t stack,
                  uint32_t argument = 0U, bool hasArgument = false) {
    cpu.eip = trap;
    cpu.halted = false;
    cpu.pendingException = false;
    cpu.Reg(Gpr::Esp) = stack;
    memory.Write32(stack, kReturnVa);
    if (hasArgument) memory.Write32(stack + 4U, argument);
    return interpreter.Step(cpu, memory, &kernel).status;
}

}  // namespace

int main() {
    unsigned check = 1U;
    const auto file = MakeXbe();
    XbeLoadResult image = XbeLoader::Load(file);
    if (!image.IsSuccess()) return Fail(check, "synthetic XBE fixture loads");
    ++check;

    KernelHle kernel;
    const auto installed = kernel.Install(image);
    if (!installed.IsSuccess())
        return Fail(check, std::string("kernel HLE install: ") + installed.message);
    // This direct-dispatch unit test uses a reserved test-only stack page. Real
    // execution sessions obtain their stack from the bounded guest allocator.
    if (!image.memory->SetRangeAccess(kBase + 0x3000U, 0x1000U,
            ogx::cpu::x86::GuestAccessReadWrite))
        return Fail(check, "test stack page receives explicit read/write permission");
    if (installed.importCount != 10U || installed.functionCount != 9U
            || installed.dataCount != 1U || installed.implementedFunctionCount != 9U
            || installed.stubbedFunctionCount != 0U)
        return Fail(check, "import report counts are deterministic");
    ++check;

    const auto* irqlImport = FindImport(kernel, 103U);
    const auto* frequencyImport = FindImport(kernel, 127U);
    const auto* counterImport = FindImport(kernel, 126U);
    const auto* systemTimeImport = FindImport(kernel, 128U);
    const auto* raiseDpcImport = FindImport(kernel, 129U);
    const auto* raiseSyncImport = FindImport(kernel, 130U);
    const auto* stallImport = FindImport(kernel, 151U);
    const auto* fastRaiseImport = FindImport(kernel, 160U);
    const auto* fastLowerImport = FindImport(kernel, 161U);
    const auto* tickImport = FindImport(kernel, 156U);
    if (irqlImport == nullptr || frequencyImport == nullptr || counterImport == nullptr
            || systemTimeImport == nullptr || raiseDpcImport == nullptr || raiseSyncImport == nullptr
            || stallImport == nullptr || fastRaiseImport == nullptr || fastLowerImport == nullptr
            || tickImport == nullptr)
        return Fail(check, "all fixture imports were resolved");
    ++check;

    uint32_t patched = 0U;
    if (!image.memory->Read32(kThunkVa, &patched) || patched != irqlImport->resolvedValue
            || !kernel.OwnsAddress(patched))
        return Fail(check, "function thunk patched to a unique synthetic trap VA");
    ++check;
    if (!image.memory->Read32(tickImport->slotAddress, &patched)
            || patched != tickImport->resolvedValue || !image.memory->Contains(patched, 4U)
            || patched == 0U)
        return Fail(check, "data export thunk patched to a guest data address");
    ++check;

    CpuState cpu;
    cpu.Reset(kTextVa, kTestStack);
    X86Interpreter interpreter;
    const auto callInstruction = interpreter.Step(cpu, *image.memory, &kernel);
    if (callInstruction.status != StepStatus::Executed || cpu.eip != irqlImport->resolvedValue)
        return Fail(check, "guest indirect CALL reaches the HLE trap VA");
    ++check;
    const auto irqlDispatch = interpreter.Step(cpu, *image.memory, &kernel);
    if (irqlDispatch.status != StepStatus::KernelCallExecuted || cpu.eip != kReturnVa
            || cpu.Reg(Gpr::Esp) != kTestStack || cpu.Reg(Gpr::Eax) != 0U)
        return Fail(check, "KeGetCurrentIrql returns through stdcall and restores the stack");
    ++check;
    if (interpreter.Step(cpu, *image.memory, &kernel).status != StepStatus::Halted)
        return Fail(check, "guest resumes at the instruction after CALL");
    ++check;

    const uint32_t frequencyOutput = kBase + 0x3000U;
    if (Invoke(kernel, interpreter, cpu, *image.memory, counterImport->resolvedValue,
            kTestStack, frequencyOutput, true) != StepStatus::KernelCallExecuted)
        return Fail(check, "KeQueryPerformanceCounter dispatches");
    uint32_t frequencyLow = 0U;
    uint32_t frequencyHigh = 0U;
    if (!image.memory->Read32(frequencyOutput, &frequencyLow)
            || !image.memory->Read32(frequencyOutput + 4U, &frequencyHigh)
            || frequencyLow != 1000000U || frequencyHigh != 0U
            || cpu.Reg(Gpr::Eax) != 1U || cpu.Reg(Gpr::Edx) != 0U
            || cpu.Reg(Gpr::Esp) != kTestStack + 8U)
        return Fail(check, "performance counter writes frequency and returns EDX:EAX");
    ++check;

    if (Invoke(kernel, interpreter, cpu, *image.memory, frequencyImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted
            || cpu.Reg(Gpr::Eax) != 1000000U || cpu.Reg(Gpr::Edx) != 0U)
        return Fail(check, "KeQueryPerformanceFrequency returns the configured virtual frequency");
    ++check;

    const uint32_t systemTimeOutput = kBase + 0x3010U;
    if (Invoke(kernel, interpreter, cpu, *image.memory, systemTimeImport->resolvedValue,
            kTestStack, systemTimeOutput, true) != StepStatus::KernelCallExecuted)
        return Fail(check, "KeQuerySystemTime dispatches");
    uint32_t systemLow = 0U;
    uint32_t systemHigh = 0U;
    if (!image.memory->Read32(systemTimeOutput, &systemLow)
            || !image.memory->Read32(systemTimeOutput + 4U, &systemHigh)
            || systemLow == 0U || systemHigh == 0U)
        return Fail(check, "KeQuerySystemTime writes a 64-bit NT epoch-based virtual time");
    ++check;

    if (Invoke(kernel, interpreter, cpu, *image.memory, raiseDpcImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted
            || cpu.Reg(Gpr::Eax) != 0U || cpu.currentIrql != 2U)
        return Fail(check, "KeRaiseIrqlToDpcLevel returns old IRQL and raises to DISPATCH_LEVEL");
    ++check;
    if (Invoke(kernel, interpreter, cpu, *image.memory, raiseSyncImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted
            || cpu.Reg(Gpr::Eax) != 2U || cpu.currentIrql != 12U)
        return Fail(check, "KeRaiseIrqlToSynchLevel raises monotonically to SYNCH_LEVEL");
    ++check;

    cpu.Reg(Gpr::Ecx) = 1U;
    if (Invoke(kernel, interpreter, cpu, *image.memory, fastLowerImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted || cpu.currentIrql != 1U)
        return Fail(check, "KfLowerIrql lowers the synchronization level using ECX");
    ++check;
    cpu.Reg(Gpr::Ecx) = 3U;
    if (Invoke(kernel, interpreter, cpu, *image.memory, fastRaiseImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted
            || cpu.Reg(Gpr::Eax) != 1U || cpu.currentIrql != 3U)
        return Fail(check, "KfRaiseIrql uses ECX fastcall argument and returns previous IRQL");
    ++check;
    cpu.Reg(Gpr::Ecx) = 1U;
    if (Invoke(kernel, interpreter, cpu, *image.memory, fastLowerImport->resolvedValue,
            kTestStack) != StepStatus::KernelCallExecuted || cpu.currentIrql != 1U)
        return Fail(check, "KfLowerIrql restores the prior lower IRQL");
    ++check;

    const uint64_t counterBeforeStall = kernel.VirtualPerformanceCounter();
    if (Invoke(kernel, interpreter, cpu, *image.memory, stallImport->resolvedValue,
            kTestStack, 2500U, true) != StepStatus::KernelCallExecuted
            || kernel.VirtualPerformanceCounter() < counterBeforeStall + 2500ULL)
        return Fail(check, "KeStallExecutionProcessor advances virtual time without blocking host thread");
    uint32_t tickCountAfterStall = 0U;
    if (!image.memory->Read32(tickImport->resolvedValue, &tickCountAfterStall)
            || tickCountAfterStall < 2U)
        return Fail(check, "KeTickCount data export follows the virtual 100 ns time base");
    ++check;

    const uint64_t counterBeforeFault = kernel.VirtualPerformanceCounter();
    const uint32_t oldEip = kReturnVa;
    cpu.eip = irqlImport->resolvedValue;
    cpu.Reg(Gpr::Esp) = kTestStack;
    image.memory->Write32(kTestStack, oldEip);
    const StepStatus invalidCall = interpreter.Step(cpu, *image.memory, &kernel).status;
    if (invalidCall != StepStatus::KernelCallExecuted)
        return Fail(check, "implemented import remains callable after virtual clock changes");
    ++check;
    if (kernel.VirtualPerformanceCounter() <= counterBeforeFault)
        return Fail(check, "virtual time changes deterministically after a kernel service call");
    ++check;

    // A recognized but not yet implemented export must stop safely and leave the call frame intact.
    auto unsupportedFile = file;
    Put32(&unsupportedFile, 0x640U, 0x80000008U); // DbgPrint is a function, not a data export.
    XbeLoadResult unsupportedImage = XbeLoader::Load(unsupportedFile);
    KernelHle unsupportedKernel;
    const auto unsupportedInstall = unsupportedKernel.Install(unsupportedImage);
    if (!unsupportedInstall.IsSuccess()) return Fail(check, "unsupported function import still gets a safe trap mapping");
    ++check;
    CpuState unsupportedCpu;
    unsupportedCpu.Reset(kTextVa, kTestStack);
    const auto* debugImport = FindImport(unsupportedKernel, 8U);
    unsupportedCpu.eip = debugImport->resolvedValue;
    unsupportedImage.memory->Write32(kTestStack, kReturnVa);
    const StepStatus unsupportedStatus = interpreter.Step(unsupportedCpu, *unsupportedImage.memory,
            &unsupportedKernel).status;
    if (unsupportedStatus != StepStatus::UnsupportedKernelCall
            || unsupportedCpu.eip != debugImport->resolvedValue
            || unsupportedCpu.Reg(Gpr::Esp) != kTestStack)
        return Fail(check, "unsupported function reports a stable fault without corrupting guest state");
    ++check;

    // Function-only imports must not allocate an unused guest data page. The
    // import cap counts non-zero entries and still permits the following terminator.
    auto functionOnlyFile = file;
    Put32(&functionOnlyFile, 0x644U, 0U);
    XbeLoadResult functionOnlyImage = XbeLoader::Load(functionOnlyFile);
    const size_t functionOnlyMemoryBefore = functionOnlyImage.memory->Size();
    KernelHleOptions oneImportOptions;
    oneImportOptions.maximumImports = 1U;
    KernelHle functionOnlyKernel(oneImportOptions);
    const auto functionOnlyInstall = functionOnlyKernel.Install(functionOnlyImage);
    if (!functionOnlyInstall.IsSuccess() || functionOnlyInstall.importCount != 1U
            || functionOnlyInstall.dataBaseAddress != 0U
            || functionOnlyImage.memory->Size() != functionOnlyMemoryBefore)
        return Fail(check, "one function import plus terminator succeeds without allocating kernel data RAM");
    ++check;

    // Every data ordinal published by the kernel export manifest is classified
    // as data. Unsupported layouts must fail closed, never become function traps.
    constexpr std::array<uint32_t, 28> unsupportedDataOrdinals{{
        16U, 22U, 30U, 31U, 40U, 41U, 42U, 64U, 70U, 71U, 102U,
        162U, 164U, 240U, 245U, 249U, 259U, 321U, 322U,
        323U, 324U, 325U, 326U, 353U, 354U, 355U, 356U, 357U
    }};
    for (uint32_t ordinal : unsupportedDataOrdinals) {
        auto dataFile = file;
        Put32(&dataFile, 0x640U, 0x80000000U | ordinal);
        XbeLoadResult dataImage = XbeLoader::Load(dataFile);
        KernelHle dataKernel;
        const auto dataInstall = dataKernel.Install(dataImage);
        if (dataInstall.status != KernelHleStatus::UnsupportedDataExport) {
            return Fail(check, "known data ordinal " + std::to_string(ordinal)
                    + " is rejected as data rather than misclassified as a function");
        }
    }
    ++check;

    // Recognized data exports without a real backing structure fail closed and do not patch thunks.
    auto dataUnsupportedFile = file;
    Put32(&dataUnsupportedFile, 0x640U, 0x80000010U); // ExEventObjectType
    XbeLoadResult dataUnsupportedImage = XbeLoader::Load(dataUnsupportedFile);
    uint32_t beforeDataPatch = 0U;
    dataUnsupportedImage.memory->Read32(kThunkVa, &beforeDataPatch);
    KernelHle dataUnsupportedKernel;
    const auto dataUnsupported = dataUnsupportedKernel.Install(dataUnsupportedImage);
    uint32_t afterDataPatch = 0U;
    dataUnsupportedImage.memory->Read32(kThunkVa, &afterDataPatch);
    if (dataUnsupported.status != KernelHleStatus::UnsupportedDataExport
            || beforeDataPatch != afterDataPatch)
        return Fail(check, "unsupported data export rejected transactionally without thunk patching");
    ++check;

    auto invalidOrdinalFile = file;
    Put32(&invalidOrdinalFile, 0x640U, 0x80000170U); // 368, above ordinal cap 366.
    XbeLoadResult invalidOrdinalImage = XbeLoader::Load(invalidOrdinalFile);
    KernelHle invalidOrdinalKernel;
    if (invalidOrdinalKernel.Install(invalidOrdinalImage).status != KernelHleStatus::InvalidOrdinal)
        return Fail(check, "ordinal above the known export range is rejected");
    ++check;

    auto malformedFile = file;
    Put32(&malformedFile, 0x640U, 0x00000067U); // Missing bit 31.
    XbeLoadResult malformedImage = XbeLoader::Load(malformedFile);
    KernelHle malformedKernel;
    if (malformedKernel.Install(malformedImage).status != KernelHleStatus::InvalidThunkTable)
        return Fail(check, "thunk encoding without unresolved-import high bit is rejected");
    ++check;

    auto missingTableFile = file;
    Put32(&missingTableFile, 0x158U, 0U);
    XbeLoadResult missingTableImage = XbeLoader::Load(missingTableFile);
    KernelHle missingTableKernel;
    if (missingTableKernel.Install(missingTableImage).status != KernelHleStatus::MissingThunkTable)
        return Fail(check, "XBE without a kernel thunk table reports a clear status");
    ++check;

    auto misalignedFile = file;
    Put32(&misalignedFile, 0x158U, (kThunkVa + 1U) ^ kRetailThunkXor);
    XbeLoadResult misalignedImage = XbeLoader::Load(misalignedFile);
    KernelHle misalignedKernel;
    if (misalignedKernel.Install(misalignedImage).status != KernelHleStatus::MisalignedThunkTable)
        return Fail(check, "misaligned thunk table pointer is rejected");
    ++check;

    auto headerThunkFile = file;
    Put32(&headerThunkFile, 0x158U, (kBase + 0x20U) ^ kRetailThunkXor);
    XbeLoadResult headerThunkImage = XbeLoader::Load(headerThunkFile);
    KernelHle headerThunkKernel;
    if (headerThunkKernel.Install(headerThunkImage).status != KernelHleStatus::InvalidThunkTable)
        return Fail(check, "thunk table must reside inside a mapped XBE section, not just flat guest memory");
    ++check;

    // End-to-end diagnostic path: XBE parse/map -> kernel thunk patch -> CPU
    // seeded at the XBE entry point -> CALL HLE -> return -> HLT.
    XbeLoadResult sessionImage = XbeLoader::Load(file);
    XbeExecutionSession session;
    const XbeSessionResult sessionPrepared = session.Prepare(std::move(sessionImage));
    if (!sessionPrepared.IsReady() || sessionPrepared.entryPoint != kTextVa
            || sessionPrepared.stackTop <= sessionPrepared.stackBase)
        return Fail(check, "XBE execution session prepares mapped entry point, kernel imports and bounded stack");
    ++check;
    const XbeRunResult sessionRun = session.RunSlice(8U);
    if (sessionRun.status != XbeSessionStatus::Halted || sessionRun.instructionsExecuted != 3U
            || session.Cpu().Reg(Gpr::Eax) != 0U
            || session.Cpu().Reg(Gpr::Esp) != sessionPrepared.stackTop)
        return Fail(check, "entry-point execution slice calls HLE, returns to guest and reaches HLT");
    ++check;

    GuestMemory growMemory(0x1000U, 0x100U);
    const auto generationBeforeGrow = growMemory.Generation();
    if (!growMemory.GrowTo(0x200U) || growMemory.Size() != 0x200U
            || growMemory.Generation() != generationBeforeGrow + 1U
            || !growMemory.Contains(0x1100U, 0x100U))
        return Fail(check, "GuestMemory bounded GrowTo extends the address window and bumps generation");
    ++check;

    std::cout << "PASS | Stage 4B Xbox kernel HLE: " << (check - 1U)
              << " focused checks; synthetic XBE imports patched and dispatched through x86 interpreter.\n";
    return 0;
}
