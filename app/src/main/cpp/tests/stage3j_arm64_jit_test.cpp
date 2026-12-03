#include "emulator/cpu/x86/Arm64Jit.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace ogx::cpu::x86;

namespace {

int Fail(int code, const char* message) {
    std::cerr << "Stage 3J failure " << code << ": " << message << '\n';
    return code;
}

bool Contains(const std::vector<uint32_t>& words, uint32_t expected) {
    for (uint32_t word : words) if (word == expected) return true;
    return false;
}

}  // namespace

int main() {
    GuestMemory memory(0x1000U, 0x4000U);
    const std::array<uint8_t, 64> program{
        0xB8U, 0x07U, 0x00U, 0x00U, 0x00U, // MOV EAX, 7
        0x05U, 0x05U, 0x00U, 0x00U, 0x00U, // ADD EAX, 5
        0x2DU, 0x02U, 0x00U, 0x00U, 0x00U, // SUB EAX, 2
        0x31U, 0xC9U,                     // XOR ECX, ECX
        0x90U,                            // NOP
        0xF4U                             // HLT (intentional interpreter boundary)
    };
    if (!memory.WriteBytes(0x1000U, program.data(), 19U))
        return Fail(1, "write test program");
    const uint64_t writtenGeneration = memory.Generation();
    if (writtenGeneration == 0U) return Fail(2, "guest writes increment generation");

    DecodedBlock block{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1000U, 24U, &block))
        return Fail(3, "decode supported basic block");
    if (block.operations.size() != 5U)
        return Fail(4, "block stops before unsupported HLT boundary");
    if (block.guestStart != 0x1000U || block.guestEnd != 0x1012U)
        return Fail(5, "decoded block guest address range");
    if (block.operations[0].code != JitOpCode::MovRegImm32
            || block.operations[0].reg != 0U || block.operations[0].immediate != 7U)
        return Fail(6, "MOV r32,imm32 decoded");
    if (block.operations[1].code != JitOpCode::AddEaxImm32
            || block.operations[1].immediate != 5U)
        return Fail(7, "ADD EAX,imm32 decoded");
    if (block.operations[2].code != JitOpCode::SubEaxImm32
            || block.operations[2].immediate != 2U)
        return Fail(8, "SUB EAX,imm32 decoded");
    if (block.operations[3].code != JitOpCode::XorRegReg
            || block.operations[3].reg != 1U)
        return Fail(9, "XOR ECX,ECX decoded");
    if (block.operations[4].code != JitOpCode::Nop)
        return Fail(10, "NOP decoded");

    std::vector<uint32_t> a64;
    if (!Arm64Jit::EmitAArch64(block, &a64))
        return Fail(11, "emit ARM64 machine code");
    if (a64.size() < 12U) return Fail(12, "emitted block has prologue/body/epilogue");
    if (a64.front() != 0xA9BF7BFDU || a64.back() != 0xD65F03C0U)
        return Fail(13, "AArch64 frame and return instructions");
    if (!Contains(a64, 0xD503201FU)) return Fail(14, "AArch64 NOP emitted");
    if (!Contains(a64, 0xD63F0200U)) return Fail(15, "absolute helper call uses BLR X16");
    if (!Contains(a64, 0x0B020023U)) return Fail(16, "ADD W3,W1,W2 emitted");
    if (!Contains(a64, 0x4B020023U)) return Fail(17, "SUB W3,W1,W2 emitted");
    if (!Contains(a64, 0x4A020023U)) return Fail(18, "EOR W3,W1,W1 emitted");

    // Unsupported instruction at the current EIP must not be consumed by the JIT.
    DecodedBlock unsupported{};
    if (Arm64Jit::DecodeBlock(memory, 0x1012U, 8U, &unsupported))
        return Fail(19, "HLT is not lowered by this JIT subset");

    // A truncated trailing instruction does not move the end of a prior block.
    GuestMemory shortMemory(0x2000U, 5U);
    const std::array<uint8_t, 5> truncated{0x90U, 0xB8U, 0x01U, 0x02U, 0x03U};
    if (!shortMemory.WriteBytes(0x2000U, truncated.data(), truncated.size()))
        return Fail(20, "write truncated program");
    DecodedBlock shortBlock{};
    if (!Arm64Jit::DecodeBlock(shortMemory, 0x2000U, 4U, &shortBlock)
            || shortBlock.operations.size() != 1U || shortBlock.guestEnd != 0x2001U)
        return Fail(21, "truncated next instruction leaves previous block end intact");

    // CPU engine uses the JIT on supported Android ARM64 devices and preserves
    // the established interpreter path on this host/when W^X JIT is unavailable.
    CpuState engineState{};
    engineState.Reset(0x1000U, 0x3FF0U);
    CpuExecutionEngine engine{};
    const RunResult run = engine.Run(engineState, memory, 16U);
    if (run.status != StepStatus::Halted || run.instructionsExecuted != 6U
            || (run.jitInstructionsExecuted + run.interpreterInstructionsExecuted) != 6U)
        return Fail(22, "execution engine runs translated/interpreter prefix then HLT fallback");
    if (engineState.Reg(Gpr::Eax) != 10U || engineState.Reg(Gpr::Ecx) != 0U)
        return Fail(23, "execution engine register state");
    if (engineState.eip != 0x1013U)
        return Fail(24, "execution engine final EIP after HLT");
    if (!engineState.TestFlag(flag::Zero))
        return Fail(25, "XOR updates zero flag through interpreter fallback");

    // The legacy Step API remains available and unchanged for existing callers.
    CpuState stepState{};
    stepState.Reset(0x1000U, 0x3FF0U);
    X86Interpreter interpreter;
    for (unsigned index = 0U; index < 5U; ++index) {
        if (interpreter.Step(stepState, memory).status != StepStatus::Executed)
            return Fail(26, "legacy interpreter still executes previous instruction set");
    }
    if (stepState.Reg(Gpr::Eax) != engineState.Reg(Gpr::Eax)
            || stepState.Reg(Gpr::Ecx) != engineState.Reg(Gpr::Ecx)
            || stepState.eip != 0x1012U)
        return Fail(27, "interpreter state matches execution engine prefix");

#if !defined(__aarch64__)
    if (Arm64Jit::RuntimeArchitectureSupported())
        return Fail(28, "host architecture capability reports accurately");
    if (run.jitInstructionsExecuted != 0U || run.interpreterInstructionsExecuted != 6U)
        return Fail(31, "non-ARM64 host reports interpreter fallback counts");
    Arm64Jit jit{};
    const JitResult unavailable = jit.TryExecute(stepState, memory, 8U);
    if (unavailable.status != JitStatus::Unavailable)
        return Fail(29, "non-ARM64 host safely declines native execution");
#endif

    // Any write invalidates translated-code generations conservatively.
    const uint64_t beforeWrite = memory.Generation();
    if (!memory.Write8(0x2000U, 0x90U) || memory.Generation() <= beforeWrite)
        return Fail(30, "guest code/data write advances cache generation");

    std::cout << "Stage 3J: 30 checks passed.\n";
    return 0;
}
