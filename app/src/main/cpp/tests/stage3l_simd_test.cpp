#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/cpu/x86/Arm64Jit.h"

#include <array>
#include <cstdint>
#include <iostream>

using namespace ogx::cpu::x86;

namespace {

int Fail(int code, const char* message) {
    std::cerr << "Stage 3L failure " << code << ": " << message << '\n';
    return code;
}


}  // namespace

int main() {
    GuestMemory memory(0x1000U, 0x3000U);
    const std::array<uint8_t, 38> program{
        0x0FU, 0x6FU, 0x06U,             // MOVQ mm0,[esi]
        0x0FU, 0x6FU, 0x4EU, 0x08U,      // MOVQ mm1,[esi+8]
        0x0FU, 0xEFU, 0xC1U,             // PXOR mm0,mm1
        0x0FU, 0x7FU, 0x46U, 0x40U,      // MOVQ [esi+64],mm0
        0x0FU, 0x77U,                    // EMMS
        0x0FU, 0x10U, 0x06U,             // MOVUPS xmm0,[esi]
        0x0FU, 0x28U, 0x4EU, 0x10U,      // MOVAPS xmm1,[esi+16]
        0x0FU, 0x57U, 0xC1U,             // XORPS xmm0,xmm1
        0x0FU, 0x11U, 0x46U, 0x20U,      // MOVUPS [esi+32],xmm0
        0xF3U, 0x0FU, 0x10U, 0x56U, 0x30U, // MOVSS xmm2,[esi+48]
        0xF3U, 0x0FU, 0x11U             // truncated intentionally below
    };
    // Append the remaining MOVSS ModRM/displacement and an HLT boundary.
    if (!memory.WriteBytes(0x1000U, program.data(), program.size()))
        return Fail(1, "write MMX/SSE instruction sequence");
    const std::array<uint8_t, 3> tail{0x56U, 0x34U, 0xF4U};
    if (!memory.WriteBytes(0x1026U, tail.data(), tail.size()))
        return Fail(2, "write MOVSS store and HLT tail");

    std::array<uint8_t, 80> data{};
    for (unsigned byte = 0U; byte < 16U; ++byte) {
        data[byte] = static_cast<uint8_t>(0x10U + byte);
        data[16U + byte] = static_cast<uint8_t>(0xA0U + byte);
    }
    data[48] = 0x00U; data[49] = 0x00U; data[50] = 0x80U; data[51] = 0x3FU; // 1.0f bit pattern
    if (!memory.WriteBytes(0x2000U, data.data(), data.size()))
        return Fail(3, "initialize guest SIMD data");

    CpuState state{};
    state.Reset(0x1000U, 0x3FF0U);
    state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    state.Reg(Gpr::Esi) = 0x2000U;
    X86Interpreter interpreter;

    for (unsigned index = 0U; index < 11U; ++index) {
        const StepResult result = interpreter.Step(state, memory);
        if (result.status != StepStatus::Executed)
            return Fail(4, "MMX/SSE micro-program instruction failed");
    }
    const StepResult halt = interpreter.Step(state, memory);
    if (halt.status != StepStatus::Halted || !state.halted)
        return Fail(5, "SIMD program reaches HLT through the existing interpreter");
    state.halted = false; // Continue isolated instruction tests after the HLT assertion.

    std::array<uint8_t, 8> expectedMmx{};
    for (unsigned byte = 0U; byte < expectedMmx.size(); ++byte)
        expectedMmx[byte] = static_cast<uint8_t>(data[byte] ^ data[8U + byte]);
    std::array<uint8_t, 8> storedMmx{};
    if (!memory.ReadBytes(0x2040U, storedMmx.data(), storedMmx.size()) || storedMmx != expectedMmx)
        return Fail(6, "MMX MOVQ/PXOR result stored to guest memory");
    if (state.x87.tagWord != 0xFFFFU)
        return Fail(7, "EMMS marks all x87/MMX registers empty");
    for (X87Tag tag : state.x87.tags) if (tag != X87Tag::Empty)
        return Fail(8, "EMMS empties every x87 register tag");

    // Verify packed SSE XORPS output (A XOR B) and scalar MOVSS transfer.
    std::array<uint8_t, 16> expectedXmm{};
    for (unsigned byte = 0U; byte < 16U; ++byte)
        expectedXmm[byte] = static_cast<uint8_t>(data[byte] ^ data[16U + byte]);
    std::array<uint8_t, 16> storedXmm{};
    if (!memory.ReadBytes(0x2020U, storedXmm.data(), storedXmm.size()) || storedXmm != expectedXmm)
        return Fail(9, "MOVUPS/MOVAPS/XORPS path produces expected 128-bit data");
    if (state.xmm[2][0] != 0x00U || state.xmm[2][1] != 0x00U
            || state.xmm[2][2] != 0x80U || state.xmm[2][3] != 0x3FU)
        return Fail(10, "MOVSS transfers low scalar lane");
    for (unsigned byte = 4U; byte < 16U; ++byte)
        if (state.xmm[2][byte] != 0U) return Fail(11, "memory MOVSS zeroes upper XMM lanes");

    uint32_t scalarStored = 0U;
    if (!memory.Read32(0x2034U, &scalarStored) || scalarStored != 0x3F800000U)
        return Fail(12, "MOVSS memory store writes the low 32-bit scalar");

    // MOVSS register-to-register preserves destination upper lanes.
    state.xmm[3].fill(0x5AU);
    const std::array<uint8_t, 4> movssRegister{0xF3U,0x0FU,0x10U,0xDAU}; // MOVSS xmm3,xmm2
    if (!memory.WriteBytes(0x1100U, movssRegister.data(), movssRegister.size()))
        return Fail(13, "write register MOVSS test");
    state.eip = 0x1100U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(14, "execute register MOVSS");
    for (unsigned byte = 0U; byte < 4U; ++byte)
        if (state.xmm[3][byte] != state.xmm[2][byte]) return Fail(15, "register MOVSS copies low lane");
    for (unsigned byte = 4U; byte < 16U; ++byte)
        if (state.xmm[3][byte] != 0x5AU) return Fail(16, "register MOVSS preserves upper lanes");

    // MMX writes are visible through the aliased physical x87 Binary80 images.
    const std::array<uint8_t, 3> mmxAliasProgram{0x0FU,0x6FU,0x06U};
    if (!memory.WriteBytes(0x11C0U, mmxAliasProgram.data(), mmxAliasProgram.size()))
        return Fail(17, "write MMX/x87 alias test");
    state.Reg(Gpr::Esi) = 0x2300U;
    const std::array<uint8_t, 8> aliasInput{0x11U,0x22U,0x33U,0x44U,0x55U,0x66U,0x77U,0x88U};
    if (!memory.WriteBytes(0x2300U, aliasInput.data(), aliasInput.size()))
        return Fail(18, "write MMX/x87 alias input");
    state.eip = 0x11C0U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed
            || state.x87.tags[0] != X87Tag::Valid
            || state.x87.binary80Registers[0][8] != 0xFFU
            || state.x87.binary80Registers[0][9] != 0xFFU)
        return Fail(19, "MMX register maps to the x87 physical register image");

    const auto runMmxBinary = [&](uint8_t opcode,
                                  const std::array<uint8_t, 8>& lhs,
                                  const std::array<uint8_t, 8>& rhs,
                                  const std::array<uint8_t, 8>& expected) {
        const std::array<uint8_t, 11> code{
            0x0FU,0x6FU,0x06U, 0x0FU,opcode,0x46U,0x08U, 0x0FU,0x7FU,0x46U,0x10U
        };
        if (!memory.WriteBytes(0x1300U, code.data(), code.size())
                || !memory.WriteBytes(0x2400U, lhs.data(), lhs.size())
                || !memory.WriteBytes(0x2408U, rhs.data(), rhs.size())) return false;
        state.Reset(0x1300U, 0x3FF0U);
        state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
        state.Reg(Gpr::Esi) = 0x2400U;
        for (unsigned instruction = 0U; instruction < 3U; ++instruction)
            if (interpreter.Step(state, memory).status != StepStatus::Executed) return false;
        std::array<uint8_t, 8> actual{};
        return memory.ReadBytes(0x2410U, actual.data(), actual.size()) && actual == expected;
    };
    const std::array<uint8_t, 8> mmxLeft{1U,2U,3U,4U,5U,6U,7U,8U};
    const std::array<uint8_t, 8> mmxRight{1U,4U,0U,4U,0xFFU,6U,10U,8U};
    if (!runMmxBinary(0xFCU, mmxLeft, mmxRight, {2U,6U,3U,8U,4U,12U,17U,16U}))
        return Fail(20, "PADDB wraps independently in each byte lane");
    if (!runMmxBinary(0xF8U, mmxLeft, mmxRight, {0U,0xFEU,3U,0U,6U,0U,0xFDU,0U}))
        return Fail(21, "PSUBB wraps independently in each byte lane");
    if (!runMmxBinary(0xF9U, mmxLeft, mmxRight, {0x00U,0xFEU,0x03U,0x00U,0x06U,0xFFU,0xFDU,0xFFU}))
        return Fail(22, "PSUBW wraps independently in each word lane");
    if (!runMmxBinary(0xFAU, mmxLeft, mmxRight, {0x00U,0xFEU,0x02U,0x00U,0x06U,0xFFU,0xFCU,0xFFU}))
        return Fail(23, "PSUBD wraps independently in each dword lane");
    const std::array<uint8_t, 8> equalWords{1U,2U,3U,4U,5U,6U,8U,7U};
    if (!runMmxBinary(0x75U, mmxLeft, equalWords, {0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0U,0U}))
        return Fail(24, "PCMPEQW generates per-word equality masks");
    const std::array<uint8_t, 8> equalDwords{1U,2U,3U,4U,5U,6U,7U,8U};
    if (!runMmxBinary(0x76U, mmxLeft, equalDwords, {0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0xFFU}))
        return Fail(25, "PCMPEQD generates per-dword equality masks");
    if (!runMmxBinary(0xFEU, mmxLeft, mmxRight, {2U,6U,3U,8U,4U,13U,17U,16U}))
        return Fail(26, "PADDD wraps independently in each dword lane");
    if (!runMmxBinary(0x74U, mmxLeft, mmxRight, {0xFFU,0U,0U,0xFFU,0U,0xFFU,0U,0xFFU}))
        return Fail(27, "PCMPEQB generates per-byte all-ones equality masks");
    if (!runMmxBinary(0xDBU, mmxLeft, mmxRight, {1U,0U,0U,4U,5U,6U,2U,8U}))
        return Fail(28, "PAND applies bitwise AND to all 64 bits");
    if (!runMmxBinary(0xEBU, mmxLeft, mmxRight, {1U,6U,3U,4U,0xFFU,6U,15U,8U}))
        return Fail(29, "POR applies bitwise OR to all 64 bits");

    // Exercise the SSE bitwise instructions independently of XORPS.
    state.xmm[0].fill(0xF0U);
    state.xmm[1].fill(0x0FU);
    const std::array<uint8_t, 3> andps{0x0FU,0x54U,0xC1U};
    if (!memory.WriteBytes(0x11D0U, andps.data(), andps.size()))
        return Fail(30, "write ANDPS test");
    state.eip = 0x11D0U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(31, "execute ANDPS");
    for (uint8_t byte : state.xmm[0]) if (byte != 0U)
        return Fail(32, "ANDPS performs bitwise lane masking");

    state.xmm[0].fill(0xF0U);
    const std::array<uint8_t, 3> orps{0x0FU,0x56U,0xC1U};
    if (!memory.WriteBytes(0x11E0U, orps.data(), orps.size()))
        return Fail(33, "write ORPS test");
    state.eip = 0x11E0U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(34, "execute ORPS");
    for (uint8_t byte : state.xmm[0]) if (byte != 0xFFU)
        return Fail(35, "ORPS performs bitwise lane combination");

    // Check packed word addition independently (modulo 2^16 per lane).
    const std::array<uint8_t, 8> addLeft{0xFFU,0xFFU,0xFFU,0x7FU,0x01U,0x00U,0x10U,0x00U};
    const std::array<uint8_t, 8> addRight{0x01U,0x00U,0x01U,0x00U,0xFFU,0xFFU,0x05U,0x00U};
    if (!memory.WriteBytes(0x2200U, addLeft.data(), addLeft.size())
            || !memory.WriteBytes(0x2208U, addRight.data(), addRight.size()))
        return Fail(36, "initialize packed word add vectors");
    const std::array<uint8_t, 11> paddwProgram{0x0FU,0x6FU,0x06U,0x0FU,0xFDU,0x46U,0x08U,0x0FU,0x7FU,0x46U,0x10U};
    if (!memory.WriteBytes(0x1200U, paddwProgram.data(), paddwProgram.size()))
        return Fail(37, "write PADDW test");
    state.Reg(Gpr::Esi) = 0x2200U;
    state.eip = 0x1200U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed
            || interpreter.Step(state, memory).status != StepStatus::Executed
            || interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(38, "execute MOVQ, PADDW and MOVQ store");
    const std::array<uint8_t, 8> expectedAdd{0x00U,0x00U,0x00U,0x80U,0x00U,0x00U,0x15U,0x00U};
    std::array<uint8_t, 8> storedAdd{};
    if (!memory.ReadBytes(0x2210U, storedAdd.data(), storedAdd.size()) || storedAdd != expectedAdd)
        return Fail(39, "PADDW wraps independently in each 16-bit lane");

    // Aligned MOVAPS must fault on an unaligned memory operand and leave EIP unchanged.
    const std::array<uint8_t, 4> misalignedMovaps{0x0FU,0x28U,0x46U,0x01U};
    if (!memory.WriteBytes(0x1120U, misalignedMovaps.data(), misalignedMovaps.size()))
        return Fail(40, "write misaligned MOVAPS test");
    state.Reg(Gpr::Esi) = 0x2100U;
    state.eip = 0x1120U;
    const StepResult alignment = interpreter.Step(state, memory);
    if (alignment.status != StepStatus::GeneralProtectionFault || state.eip != 0x1120U)
        return Fail(41, "misaligned MOVAPS raises guest #GP without committing EIP");

    // MOVUPS accepts the same unaligned address.
    const std::array<uint8_t, 4> unalignedMovups{0x0FU,0x10U,0x46U,0x01U};
    if (!memory.WriteBytes(0x1140U, unalignedMovups.data(), unalignedMovups.size()))
        return Fail(42, "write unaligned MOVUPS test");
    state.eip = 0x1140U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(43, "MOVUPS accepts an unaligned memory operand");

    // Stage 3M now executes deterministic SSE1 packed arithmetic.
    const std::array<uint8_t, 3> addps{0x0FU,0x58U,0xC1U};
    if (!memory.WriteBytes(0x1160U, addps.data(), addps.size()))
        return Fail(44, "write ADDPS regression test");
    state.xmm[0].fill(0U);
    state.xmm[1].fill(0U);
    state.eip = 0x1160U;
    if (interpreter.Step(state, memory).status != StepStatus::Executed)
        return Fail(45, "ADDPS is handled by the deterministic SSE interpreter");

    const std::array<uint8_t, 4> movdqa{0x66U,0x0FU,0x6FU,0xC1U};
    if (!memory.WriteBytes(0x1180U, movdqa.data(), movdqa.size()))
        return Fail(46, "write SSE2 MOVDQA test");
    state.eip = 0x1180U;
    if (interpreter.Step(state, memory).status != StepStatus::UnsupportedInstruction)
        return Fail(47, "SSE2 MOVDQA is not misdecoded as MMX");

    // Bounds checking for a vector read that crosses GuestMemory's end.
    const std::array<uint8_t, 4> outOfRangeMovups{0x0FU,0x10U,0x06U,0x00U};
    if (!memory.WriteBytes(0x11A0U, outOfRangeMovups.data(), 3U))
        return Fail(48, "write vector bounds test");
    state.Reg(Gpr::Esi) = 0x3FF8U;
    state.eip = 0x11A0U;
    if (interpreter.Step(state, memory).status != StepStatus::MemoryFault)
        return Fail(49, "SSE vector access uses checked GuestMemory bounds");

    // The execution engine must decline SIMD JIT translation and preserve the interpreter path.
    const std::array<uint8_t, 6> simdFallback{0x0FU,0x6FU,0x06U,0x0FU,0x77U,0xF4U};
    if (!memory.WriteBytes(0x1500U, simdFallback.data(), simdFallback.size()))
        return Fail(50, "write SIMD execution-engine fallback program");
    CpuState fallbackState{};
    fallbackState.Reset(0x1500U, 0x3FF0U);
    fallbackState.Reg(Gpr::Esi) = 0x2300U;
    ogx::cpu::x86::CpuExecutionEngine executionEngine{};
    const auto fallbackRun = executionEngine.Run(fallbackState, memory, 4U);
    if (fallbackRun.status != StepStatus::Halted || fallbackRun.instructionsExecuted != 3U
            || fallbackRun.jitInstructionsExecuted != 0U
            || fallbackRun.interpreterInstructionsExecuted != 3U
            || fallbackState.x87.tagWord != 0xFFFFU)
        return Fail(51, "SIMD opcodes safely execute through interpreter fallback");

    // The reset state is architectural x86 default MXCSR and zeroed XMM registers.
    CpuState reset{};
    reset.Reset();
    if (reset.mxcsr != 0x1F80U) return Fail(52, "MXCSR reset value");
    for (const auto& xmm : reset.xmm)
        for (uint8_t byte : xmm) if (byte != 0U) return Fail(53, "XMM reset state");

    std::cout << "Stage 3L: 53 checks passed.\n";
    return 0;
}
