#include "emulator/cpu/x86/Arm64Jit.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace ogx::cpu::x86;

namespace {

int Fail(int code, const char* message) {
    std::cerr << "Stage 3K failure " << code << ": " << message << '\n';
    return code;
}

bool ContainsWord(const std::vector<uint32_t>& words, uint32_t expected) {
    for (uint32_t word : words) if (word == expected) return true;
    return false;
}

bool Emit(const DecodedBlock& block) {
    std::vector<uint32_t> words;
    return Arm64Jit::EmitAArch64(block, &words) && !words.empty()
            && ContainsWord(words, 0xD63F0200U) // BLR X16 helper call
            && words.front() == 0xA9BF7BFDU;
}

}  // namespace

int main() {
    GuestMemory memory(0x1000U, 0x5000U);

    // Register ALU and immediate-group coverage, followed by a short Jcc block end.
    const std::array<uint8_t, 32> aluProgram{
        0xB8U, 0x10U, 0x00U, 0x00U, 0x00U, // MOV EAX, 16
        0xBBU, 0x03U, 0x00U, 0x00U, 0x00U, // MOV EBX, 3
        0x01U, 0xD8U,                     // ADD EAX, EBX
        0x83U, 0xE8U, 0x01U,              // SUB EAX, 1
        0x21U, 0xD8U,                     // AND EAX, EBX
        0x09U, 0xD8U,                     // OR EAX, EBX
        0x31U, 0xD8U,                     // XOR EAX, EBX
        0x39U, 0xD8U,                     // CMP EAX, EBX
        0x85U, 0xC0U,                     // TEST EAX, EAX
        0x74U, 0x02U,                     // JZ +2 (terminal)
        0x90U, 0x90U
    };
    if (!memory.WriteBytes(0x1000U, aluProgram.data(), aluProgram.size()))
        return Fail(1, "write register ALU program");

    DecodedBlock aluBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1000U, 24U, &aluBlock))
        return Fail(2, "decode expanded register ALU block");
    if (aluBlock.operations.size() != 10U || aluBlock.guestEnd != 0x101BU)
        return Fail(3, "ALU block count and branch boundary");
    if (aluBlock.operations[2].code != JitOpCode::AluRegReg32
            || aluBlock.operations[2].alu != JitAluOperation::Add
            || aluBlock.operations[3].alu != JitAluOperation::Sub
            || aluBlock.operations[4].alu != JitAluOperation::And
            || aluBlock.operations[5].alu != JitAluOperation::Or
            || aluBlock.operations[6].alu != JitAluOperation::Xor
            || aluBlock.operations[7].alu != JitAluOperation::Compare
            || aluBlock.operations[8].alu != JitAluOperation::Test)
        return Fail(4, "ALU opcode lowering metadata");
    if (aluBlock.operations.back().code != JitOpCode::JccRel8
            || aluBlock.operations.back().condition != 4U
            || aluBlock.operations.back().immediate != 0x101DU)
        return Fail(5, "short conditional branch target and condition");
    if (!Emit(aluBlock)) return Fail(6, "emit ARM64 words for ALU and Jcc block");

    // Register MOV encodings and sign-extended imm8 are decoded separately.
    const std::array<uint8_t, 14> moveProgram{
        0x89U, 0xD8U,                         // MOV EAX, EBX
        0x8BU, 0xD1U,                         // MOV EDX, ECX
        0x83U, 0xC0U, 0xFFU,                  // ADD EAX, -1
        0x81U, 0xC3U, 0x44U, 0x33U, 0x22U, 0x11U, // ADD EBX, 0x11223344
        0x90U
    };
    if (!memory.WriteBytes(0x1100U, moveProgram.data(), moveProgram.size()))
        return Fail(7, "write MOV and imm8 program");
    DecodedBlock moveBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1100U, 8U, &moveBlock)
            || moveBlock.operations.size() != 5U)
        return Fail(8, "decode register MOV and sign-extended immediate");
    if (moveBlock.operations[0].code != JitOpCode::MovRegReg32
            || moveBlock.operations[0].reg != 0U
            || moveBlock.operations[0].sourceReg != 3U
            || moveBlock.operations[1].reg != 2U
            || moveBlock.operations[1].sourceReg != 1U
            || moveBlock.operations[2].immediate != 0xFFFFFFFFU
            || moveBlock.operations[3].alu != JitAluOperation::Add
            || moveBlock.operations[3].immediate != 0x11223344U)
        return Fail(9, "MOV register fields and 81/83 immediate decoding");
    if (!Emit(moveBlock)) return Fail(10, "emit ARM64 words for register MOV block");

    // Absolute memory MOV operations use the bounded GuestMemory helpers.
    const std::array<uint8_t, 11> memoryProgram{
        0xA1U, 0x00U, 0x20U, 0x00U, 0x00U, // MOV EAX, [0x2000]
        0xA3U, 0x04U, 0x20U, 0x00U, 0x00U, // MOV [0x2004], EAX (terminal store)
        0x90U
    };
    if (!memory.WriteBytes(0x1200U, memoryProgram.data(), memoryProgram.size()))
        return Fail(11, "write absolute memory MOV program");
    DecodedBlock memoryBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1200U, 8U, &memoryBlock)
            || memoryBlock.operations.size() != 2U
            || memoryBlock.guestEnd != 0x120AU)
        return Fail(12, "decode absolute memory load/store block boundary");
    if (memoryBlock.operations[0].code != JitOpCode::MovRegAbsMem32
            || memoryBlock.operations[0].immediate != 0x2000U
            || memoryBlock.operations[1].code != JitOpCode::MovAbsMemReg32
            || memoryBlock.operations[1].immediate != 0x2004U)
        return Fail(13, "absolute memory MOV addresses");
    if (!Emit(memoryBlock)) return Fail(14, "emit ARM64 words for GuestMemory helper block");

    const std::array<uint8_t, 12> modRmMemoryProgram{
        0x8BU, 0x0DU, 0x00U, 0x20U, 0x00U, 0x00U, // MOV ECX,[0x2000]
        0x89U, 0x0DU, 0x08U, 0x20U, 0x00U, 0x00U  // MOV [0x2008],ECX
    };
    if (!memory.WriteBytes(0x1300U, modRmMemoryProgram.data(), modRmMemoryProgram.size()))
        return Fail(15, "write ModRM absolute memory program");
    DecodedBlock modRmBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1300U, 8U, &modRmBlock)
            || modRmBlock.operations.size() != 2U
            || modRmBlock.operations[0].reg != 1U
            || modRmBlock.operations[1].reg != 1U
            || modRmBlock.guestEnd != 0x130CU)
        return Fail(16, "decode ModRM absolute memory forms");

    std::vector<uint32_t> shortJmpWords;
    const std::array<uint8_t, 2> shortJmp{0xEBU, 0xFCU};
    if (!memory.WriteBytes(0x1380U, shortJmp.data(), shortJmp.size()))
        return Fail(17, "write short JMP");
    DecodedBlock shortJmpBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1380U, 8U, &shortJmpBlock)
            || shortJmpBlock.operations.size() != 1U
            || shortJmpBlock.operations[0].code != JitOpCode::JmpRel8
            || shortJmpBlock.operations[0].immediate != 0x137EU
            || !Arm64Jit::EmitAArch64(shortJmpBlock, &shortJmpWords)
            || shortJmpWords.empty())
        return Fail(18, "short JMP target and emission");

    // Near conditional and unconditional relative branches terminate a block.
    const std::array<uint8_t, 6> nearJcc{0x0FU, 0x85U, 0xFCU, 0xFFU, 0xFFU, 0xFFU};
    if (!memory.WriteBytes(0x1400U, nearJcc.data(), nearJcc.size()))
        return Fail(19, "write near Jcc");
    DecodedBlock nearJccBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1400U, 8U, &nearJccBlock)
            || nearJccBlock.operations.size() != 1U
            || nearJccBlock.operations[0].code != JitOpCode::JccRel32
            || nearJccBlock.operations[0].condition != 5U
            || nearJccBlock.operations[0].immediate != 0x1402U
            || nearJccBlock.guestEnd != 0x1406U)
        return Fail(20, "near Jcc displacement and termination");
    if (!Emit(nearJccBlock)) return Fail(21, "emit ARM64 near Jcc block");

    const std::array<uint8_t, 5> nearJmp{0xE9U, 0x05U, 0x00U, 0x00U, 0x00U};
    if (!memory.WriteBytes(0x1500U, nearJmp.data(), nearJmp.size()))
        return Fail(22, "write near JMP");
    DecodedBlock nearJmpBlock{};
    if (!Arm64Jit::DecodeBlock(memory, 0x1500U, 8U, &nearJmpBlock)
            || nearJmpBlock.operations.size() != 1U
            || nearJmpBlock.operations[0].code != JitOpCode::JmpRel32
            || nearJmpBlock.operations[0].immediate != 0x150AU)
        return Fail(23, "near JMP target");
    std::vector<uint32_t> nearJmpWords;
    if (!Arm64Jit::EmitAArch64(nearJmpBlock, &nearJmpWords)
            || nearJmpWords.empty() || nearJmpWords.front() != 0xA9BF7BFDU
            || nearJmpWords.back() != 0xD65F03C0U)
        return Fail(24, "emit ARM64 near JMP block");

    // Unsupported SIB addressing and unmapped absolute locations must fall back.
    const std::array<uint8_t, 3> sibProgram{0x8BU, 0x04U, 0x8DU};
    if (!memory.WriteBytes(0x1600U, sibProgram.data(), sibProgram.size()))
        return Fail(25, "write unsupported SIB program");
    DecodedBlock unsupported{};
    if (Arm64Jit::DecodeBlock(memory, 0x1600U, 8U, &unsupported))
        return Fail(26, "unsupported SIB addressing is declined");

    const std::array<uint8_t, 5> outOfRange{0xA1U, 0x00U, 0xF0U, 0x00U, 0x00U};
    if (!memory.WriteBytes(0x1700U, outOfRange.data(), outOfRange.size()))
        return Fail(27, "write out-of-range memory program");
    if (Arm64Jit::DecodeBlock(memory, 0x1700U, 8U, &unsupported))
        return Fail(28, "out-of-range absolute memory access is declined");

    // End-to-end engine fallback regression. On non-AArch64 hosts this executes
    // through the unchanged interpreter; on Android ARM64 the translated path
    // should produce the same state before the HLT boundary.
    const std::array<uint8_t, 31> executionProgram{
        0xB8U, 0x05U, 0x00U, 0x00U, 0x00U, // MOV EAX,5
        0xBBU, 0x03U, 0x00U, 0x00U, 0x00U, // MOV EBX,3
        0x01U, 0xD8U,                     // ADD EAX,EBX -> 8
        0x83U, 0xE8U, 0x03U,              // SUB EAX,3 -> 5
        0x83U, 0xF8U, 0x05U,              // CMP EAX,5 (ZF=1)
        0x75U, 0x02U,                     // JNZ +2 (not taken)
        0xA3U, 0x00U, 0x50U, 0x00U, 0x00U, // MOV [0x5000],EAX
        0xA1U, 0x00U, 0x50U, 0x00U, 0x00U, // MOV EAX,[0x5000]
        0xF4U                              // HLT
    };
    if (!memory.WriteBytes(0x4000U, executionProgram.data(), executionProgram.size()))
        return Fail(29, "write CPU engine micro-program");
    CpuState state{};
    state.Reset(0x4000U, 0x5FF0U);
    CpuExecutionEngine engine{};
    const RunResult run = engine.Run(state, memory, 16U);
    uint32_t storedValue = 0U;
    if (!memory.Read32(0x5000U, &storedValue))
        return Fail(30, "read back guest memory after interpreter execution");
    if (run.status != StepStatus::Halted || !state.halted
            || state.Reg(Gpr::Eax) != 5U || state.Reg(Gpr::Ebx) != 3U
            || storedValue != 5U || state.eip != 0x401FU
            || run.instructionsExecuted != 9U)
        return Fail(31, "execution engine matches expected guest state and branch semantics");
#if !defined(__aarch64__)
    if (run.jitInstructionsExecuted != 0U
            || run.interpreterInstructionsExecuted != run.instructionsExecuted)
        return Fail(32, "host correctly reports interpreter-only execution");
#endif

    // All previously documented JIT cache caps remain intentionally bounded.
    const JitConfig smallConfig{};
    if (smallConfig.maximumCachedBlocks != 16U
            || smallConfig.maximumCacheBytes != 128U * 1024U
            || smallConfig.maximumBlockInstructions != 24U)
        return Fail(33, "low-memory default JIT limits remain unchanged");

    std::cout << "Stage 3K: 33 checks passed.\n";
    return 0;
}
