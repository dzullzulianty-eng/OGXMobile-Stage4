#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

using namespace ogx::cpu::x86;

namespace {
int failures = 0;
int assertions = 0;

void Check(bool condition, const std::string& message) {
    ++assertions;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void Load(GuestMemory& memory, uint32_t address, std::initializer_list<uint8_t> bytes) {
    Check(memory.WriteBytes(address, bytes.begin(), bytes.size()), "Guest program is installed");
}

StepResult RunOne(GuestMemory& memory, CpuState& state, StepStatus expected,
                  const std::string& label) {
    X86Interpreter cpu;
    const StepResult result = cpu.Step(state, memory);
    Check(result.status == expected, label + " returns expected status");
    return result;
}

void TestRegisterBitOperations() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {0x0FU, 0xA3U, 0xC8U}); // BT EAX, ECX
    CpuState state;
    state.Reset(0x1000U, 0x5FF0U);
    state.Reg(Gpr::Eax) = 0x80U;
    state.Reg(Gpr::Ecx) = 7U;
    state.eflags = flag::Reserved;
    RunOne(memory, state, StepStatus::Executed, "BT register");
    Check(state.TestFlag(flag::Carry), "BT copies selected bit into CF");
    Check(state.Reg(Gpr::Eax) == 0x80U, "BT does not modify destination");
    Check((state.eflags & (flag::Zero | flag::Sign | flag::Overflow)) == 0U,
          "BT leaves undefined arithmetic flags unchanged");

    state.eip = 0x1010U;
    Load(memory, 0x1010U, {0x0FU, 0xABU, 0xC8U}); // BTS EAX, ECX
    state.Reg(Gpr::Eax) = 1U;
    state.Reg(Gpr::Ecx) = 5U;
    state.eflags = flag::Reserved;
    RunOne(memory, state, StepStatus::Executed, "BTS register");
    Check(state.Reg(Gpr::Eax) == 0x21U, "BTS sets selected bit");
    Check(!state.TestFlag(flag::Carry), "BTS reports old zero bit through CF");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x0FU, 0xB3U, 0xC8U}); // BTR EAX, ECX
    state.Reg(Gpr::Eax) = 0x21U;
    state.Reg(Gpr::Ecx) = 5U;
    RunOne(memory, state, StepStatus::Executed, "BTR register");
    Check(state.Reg(Gpr::Eax) == 1U && state.TestFlag(flag::Carry),
          "BTR clears bit and reports previous value");

    state.eip = 0x1030U;
    Load(memory, 0x1030U, {0x0FU, 0xBBU, 0xC8U}); // BTC EAX, ECX
    state.Reg(Gpr::Eax) = 1U;
    state.Reg(Gpr::Ecx) = 0U;
    RunOne(memory, state, StepStatus::Executed, "BTC register");
    Check(state.Reg(Gpr::Eax) == 0U && state.TestFlag(flag::Carry),
          "BTC toggles bit and reports previous value");
}

void TestMemoryBitOffsetsAndImmediateForms() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {0x0FU, 0xA3U, 0x0DU, 0x04U, 0x13U, 0x00U, 0x00U});
    memory.Write32(0x1300U, 0x80000000U);
    CpuState state;
    state.Reset(0x1000U, 0x5FF0U);
    state.Reg(Gpr::Ecx) = 0xFFFFFFFFU; // Signed bit index -1 selects previous dword bit 31.
    RunOne(memory, state, StepStatus::Executed, "BT memory with negative register index");
    Check(state.TestFlag(flag::Carry), "negative memory bit index addresses preceding operand-sized element");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x0FU, 0xABU, 0x0DU, 0x00U, 0x14U, 0x00U, 0x00U});
    state.Reg(Gpr::Ecx) = 32U;
    memory.Write32(0x1404U, 0U);
    RunOne(memory, state, StepStatus::Executed, "BTS memory with positive register index");
    uint32_t value = 0U;
    Check(memory.Read32(0x1404U, &value) && value == 1U,
          "memory bit index 32 selects bit zero in the next dword");

    state.eip = 0x1040U;
    Load(memory, 0x1040U, {0x0FU, 0xBAU, 0xE8U, 0x20U}); // BTS EAX, 32 immediate
    state.Reg(Gpr::Eax) = 0U;
    RunOne(memory, state, StepStatus::Executed, "BTS immediate register form");
    Check(state.Reg(Gpr::Eax) == 1U, "immediate bit index is reduced modulo register width");

    state.eip = 0x1048U;
    Load(memory, 0x1048U, {0x0FU, 0xBAU, 0xF0U, 0x00U}); // BTR EAX,0 (/6)
    state.Reg(Gpr::Eax) = 1U;
    RunOne(memory, state, StepStatus::Executed, "BTR immediate");
    Check(state.Reg(Gpr::Eax) == 0U && state.TestFlag(flag::Carry),
          "BTR immediate clears selected bit and reports old bit");

    state.eip = 0x104CU;
    Load(memory, 0x104CU, {0x0FU, 0xBAU, 0xF8U, 0x00U}); // BTC EAX,0 (/7)
    state.Reg(Gpr::Eax) = 0U;
    RunOne(memory, state, StepStatus::Executed, "BTC immediate");
    Check(state.Reg(Gpr::Eax) == 1U && !state.TestFlag(flag::Carry),
          "BTC immediate toggles selected bit and reports old bit");

    state.eip = 0x1050U;
    Load(memory, 0x1050U, {0x0FU, 0xBAU, 0xC0U, 0x00U}); // /0 reserved
    const CpuState before = state;
    RunOne(memory, state, StepStatus::InvalidOpcode, "reserved immediate bit group");
    Check(state.eip == before.eip && state.gpr == before.gpr && state.eflags == before.eflags,
          "reserved immediate bit group does not mutate guest state");
}

void TestBitScanAndByteSwap() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {0x0FU, 0xBCU, 0xC8U}); // BSF ECX, EAX
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);
    state.Reg(Gpr::Eax) = 0x00000120U;
    state.Reg(Gpr::Ecx) = 0xDEADBEEFU;
    RunOne(memory, state, StepStatus::Executed, "BSF");
    Check(state.Reg(Gpr::Ecx) == 5U && !state.TestFlag(flag::Zero),
          "BSF writes index of least significant set bit and clears ZF");

    state.eip = 0x1010U;
    Load(memory, 0x1010U, {0x0FU, 0xBDU, 0xC8U}); // BSR ECX, EAX
    state.Reg(Gpr::Eax) = 0x00000120U;
    RunOne(memory, state, StepStatus::Executed, "BSR");
    Check(state.Reg(Gpr::Ecx) == 8U && !state.TestFlag(flag::Zero),
          "BSR writes index of most significant set bit and clears ZF");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x0FU, 0xBCU, 0xC8U});
    state.Reg(Gpr::Eax) = 0U;
    state.Reg(Gpr::Ecx) = 0xCAFEBABEU;
    const uint32_t oldEcx = state.Reg(Gpr::Ecx);
    RunOne(memory, state, StepStatus::Executed, "BSF zero source");
    Check(state.Reg(Gpr::Ecx) == oldEcx && state.TestFlag(flag::Zero),
          "BSF zero source sets ZF and leaves destination unchanged");

    state.eip = 0x1028U;
    Load(memory, 0x1028U, {0x0FU, 0xBDU, 0xC8U}); // BSR ECX,EAX, zero source
    state.Reg(Gpr::Eax) = 0U;
    state.Reg(Gpr::Ecx) = 0x13579BDFU;
    RunOne(memory, state, StepStatus::Executed, "BSR zero source");
    Check(state.Reg(Gpr::Ecx) == 0x13579BDFU && state.TestFlag(flag::Zero),
          "BSR zero source sets ZF and leaves destination unchanged");

    state.eip = 0x1030U;
    Load(memory, 0x1030U, {0x0FU, 0xC8U}); // BSWAP EAX
    state.Reg(Gpr::Eax) = 0x12345678U;
    state.eflags = flag::Reserved | flag::Carry | flag::Zero;
    const uint32_t flagsBeforeBswap = state.eflags;
    RunOne(memory, state, StepStatus::Executed, "BSWAP");
    Check(state.Reg(Gpr::Eax) == 0x78563412U, "BSWAP reverses register byte order");
    Check(state.eflags == flagsBeforeBswap, "BSWAP does not modify EFLAGS");

    state.eip = 0x1040U;
    Load(memory, 0x1040U, {0x66U, 0x0FU, 0xC8U});
    const CpuState beforeInvalidBswap = state;
    RunOne(memory, state, StepStatus::InvalidOpcode, "16-bit BSWAP encoding");
    Check(state.eip == beforeInvalidBswap.eip && state.gpr == beforeInvalidBswap.gpr
                  && state.eflags == beforeInvalidBswap.eflags,
          "invalid 16-bit BSWAP leaves CPU state unchanged");
}

void TestSetccAndCmovcc() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {0x0FU, 0x94U, 0xC0U}); // SETZ AL
    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.Reg(Gpr::Eax) = 0x12345600U;
    state.eflags |= flag::Zero;
    RunOne(memory, state, StepStatus::Executed, "SETZ AL");
    Check(state.Reg(Gpr::Eax) == 0x12345601U, "SETcc writes one byte without changing upper EAX bits");

    state.eip = 0x1010U;
    Load(memory, 0x1010U, {0x0FU, 0x44U, 0xC8U}); // CMOVZ ECX, EAX
    state.Reg(Gpr::Eax) = 0x11223344U;
    state.Reg(Gpr::Ecx) = 0xAABBCCDDU;
    state.eflags |= flag::Zero;
    RunOne(memory, state, StepStatus::Executed, "CMOVZ true");
    Check(state.Reg(Gpr::Ecx) == 0x11223344U, "CMOVcc copies source when condition is true");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x0FU, 0x45U, 0x0DU, 0x00U, 0x90U, 0x00U, 0x00U}); // CMOVNZ ECX,[0x9000]
    state.eflags |= flag::Zero;
    state.Reg(Gpr::Ecx) = 0x55667788U;
    const CpuState before = state;
    RunOne(memory, state, StepStatus::MemoryFault, "CMOVcc false memory source still faults");
    Check(state.eip == before.eip && state.Reg(Gpr::Ecx) == before.Reg(Gpr::Ecx),
          "faulting CMOVcc leaves destination and EIP unchanged");
}

void TestDoubleShift() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {0x0FU, 0xA4U, 0xC8U, 0x04U}); // SHLD EAX, ECX, 4
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);
    state.Reg(Gpr::Eax) = 0x12345678U;
    state.Reg(Gpr::Ecx) = 0xABCDEF01U;
    const uint32_t expectedLeft = (0x12345678U << 4U) | (0xABCDEF01U >> 28U);
    RunOne(memory, state, StepStatus::Executed, "SHLD immediate");
    Check(state.Reg(Gpr::Eax) == expectedLeft && state.TestFlag(flag::Carry),
          "SHLD combines destination and source and updates CF");

    state.eip = 0x1010U;
    Load(memory, 0x1010U, {0x0FU, 0xACU, 0xC8U, 0x04U}); // SHRD EAX, ECX, 4
    state.Reg(Gpr::Eax) = 0x12345678U;
    state.Reg(Gpr::Ecx) = 0xABCDEF01U;
    const uint32_t expectedRight = (0x12345678U >> 4U) | (0xABCDEF01U << 28U);
    RunOne(memory, state, StepStatus::Executed, "SHRD immediate");
    Check(state.Reg(Gpr::Eax) == expectedRight, "SHRD combines source and destination in reverse direction");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x0FU, 0xA5U, 0xC8U}); // SHLD EAX, ECX, CL
    state.Reg(Gpr::Eax) = 0x80000001U;
    state.Reg(Gpr::Ecx) = 0x80000001U;
    RunOne(memory, state, StepStatus::Executed, "SHLD CL count");
    Check(state.Reg(Gpr::Eax) == 0x00000003U && state.TestFlag(flag::Carry),
          "SHLD CL form masks count and shifts in source high bit");

    state.eip = 0x1030U;
    Load(memory, 0x1030U, {0x66U, 0x0FU, 0xA4U, 0xC8U, 0x11U}); // 16-bit count 17 is undefined
    state.Reg(Gpr::Eax) = 0x11223344U;
    state.Reg(Gpr::Ecx) = 0x55667788U;
    const CpuState before = state;
    RunOne(memory, state, StepStatus::UnsupportedInstruction, "SHLD count exceeds 16-bit operand");
    Check(state.eip == before.eip && state.gpr == before.gpr && state.eflags == before.eflags,
          "unsupported oversized SHLD does not mutate state");

    state.eip = 0x1040U;
    Load(memory, 0x1040U, {0x66U, 0x0FU, 0xA4U, 0xC8U, 0x04U}); // SHLD AX,CX,4
    state.Reg(Gpr::Eax) = 0xAAAA1234U;
    state.Reg(Gpr::Ecx) = 0xBBBBABCDU;
    RunOne(memory, state, StepStatus::Executed, "16-bit SHLD");
    Check(state.Reg(Gpr::Eax) == 0xAAAA234AU,
          "16-bit SHLD merges source and destination and preserves upper EAX");

    state.eip = 0x1050U;
    Load(memory, 0x1050U, {0x66U, 0x0FU, 0xACU, 0xC8U, 0x04U}); // SHRD AX,CX,4
    state.Reg(Gpr::Eax) = 0xAAAA1234U;
    state.Reg(Gpr::Ecx) = 0xBBBBABCDU;
    RunOne(memory, state, StepStatus::Executed, "16-bit SHRD");
    Check(state.Reg(Gpr::Eax) == 0xAAAAD123U,
          "16-bit SHRD merges source and destination and preserves upper EAX");

    state.eip = 0x1060U;
    Load(memory, 0x1060U, {0x0FU, 0xA4U, 0xC8U, 0x00U}); // SHLD count zero
    state.Reg(Gpr::Eax) = 0x12345678U;
    state.Reg(Gpr::Ecx) = 0x87654321U;
    state.eflags = flag::Reserved | flag::Carry | flag::Zero | flag::Overflow;
    const CpuState zeroCountBefore = state;
    RunOne(memory, state, StepStatus::Executed, "SHLD zero count");
    Check(state.Reg(Gpr::Eax) == zeroCountBefore.Reg(Gpr::Eax)
                  && state.eflags == zeroCountBefore.eflags,
          "zero-count SHLD leaves destination and flags unchanged");
}

bool ExpectedCondition(uint8_t condition, uint32_t eflags) {
    const bool cf = (eflags & flag::Carry) != 0U;
    const bool pf = (eflags & flag::Parity) != 0U;
    const bool zf = (eflags & flag::Zero) != 0U;
    const bool sf = (eflags & flag::Sign) != 0U;
    const bool of = (eflags & flag::Overflow) != 0U;
    switch (condition & 0x0FU) {
        case 0x0U: return of;
        case 0x1U: return !of;
        case 0x2U: return cf;
        case 0x3U: return !cf;
        case 0x4U: return zf;
        case 0x5U: return !zf;
        case 0x6U: return cf || zf;
        case 0x7U: return !cf && !zf;
        case 0x8U: return sf;
        case 0x9U: return !sf;
        case 0xAU: return pf;
        case 0xBU: return !pf;
        case 0xCU: return sf != of;
        case 0xDU: return sf == of;
        case 0xEU: return zf || (sf != of);
        default: return !zf && (sf == of);
    }
}

void TestAllSetccConditions() {
    GuestMemory memory(0x1000U, 0x5000U);
    X86Interpreter cpu;
    for (uint8_t condition = 0U; condition < 16U; ++condition) {
        const uint32_t instructionAddress = 0x1000U + static_cast<uint32_t>(condition) * 3U;
        const std::array<uint8_t, 3> instruction = {
            0x0FU, static_cast<uint8_t>(0x90U + condition), 0xC0U // SETcc AL
        };
        Check(memory.WriteBytes(instructionAddress, instruction.data(), instruction.size()),
              "SETcc condition test instruction installed");
        for (uint32_t combination = 0U; combination < 32U; ++combination) {
            uint32_t flags = flag::Reserved;
            if ((combination & 1U) != 0U) flags |= flag::Carry;
            if ((combination & 2U) != 0U) flags |= flag::Parity;
            if ((combination & 4U) != 0U) flags |= flag::Zero;
            if ((combination & 8U) != 0U) flags |= flag::Sign;
            if ((combination & 16U) != 0U) flags |= flag::Overflow;

            CpuState state;
            state.Reset(instructionAddress, 0x5FF0U);
            state.eflags = flags;
            state.Reg(Gpr::Eax) = 0x123456AAU;
            const StepResult result = cpu.Step(state, memory);
            Check(result.status == StepStatus::Executed,
                  "SETcc opcode " + std::to_string(condition) + " executes");
            const uint32_t expected = ExpectedCondition(condition, flags) ? 1U : 0U;
            Check((state.Reg(Gpr::Eax) & 0xFFU) == expected,
                  "SETcc opcode " + std::to_string(condition)
                          + " matches condition truth table combination " + std::to_string(combination));
            Check((state.Reg(Gpr::Eax) & 0xFFFFFF00U) == 0x12345600U,
                  "SETcc preserves upper GPR bits");
        }
    }
}

void TestThreeOperandImul() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {0x0FU, 0xAFU, 0xC8U}); // IMUL ECX, EAX
    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.Reg(Gpr::Eax) = 3U;
    state.Reg(Gpr::Ecx) = 0xFFFFFFFBU; // -5
    RunOne(memory, state, StepStatus::Executed, "IMUL two operand");
    Check(state.Reg(Gpr::Ecx) == 0xFFFFFFF1U, "two-operand IMUL produces signed -15");
    Check(!state.TestFlag(flag::Carry) && !state.TestFlag(flag::Overflow),
          "two-operand IMUL clears CF/OF when product fits signed destination");

    state.eip = 0x1010U;
    Load(memory, 0x1010U, {0x69U, 0xC8U, 0xFFU, 0xFFU, 0xFFU, 0xFFU}); // IMUL ECX,EAX,-1
    state.Reg(Gpr::Eax) = 0x12345678U;
    RunOne(memory, state, StepStatus::Executed, "IMUL three operand imm32");
    Check(state.Reg(Gpr::Ecx) == 0xEDCBA988U, "imm32 IMUL sign-extends and truncates result correctly");

    state.eip = 0x1020U;
    Load(memory, 0x1020U, {0x6BU, 0xC8U, 0xFEU}); // IMUL ECX,EAX,-2
    state.Reg(Gpr::Eax) = 9U;
    RunOne(memory, state, StepStatus::Executed, "IMUL sign-extended imm8");
    Check(state.Reg(Gpr::Ecx) == 0xFFFFFFEEU, "imm8 IMUL sign extends before multiplication");

    state.eip = 0x1030U;
    Load(memory, 0x1030U, {0x0FU, 0xAFU, 0xC8U});
    state.Reg(Gpr::Eax) = 0x7FFFFFFFU;
    state.Reg(Gpr::Ecx) = 2U;
    RunOne(memory, state, StepStatus::Executed, "IMUL overflow");
    Check(state.Reg(Gpr::Ecx) == 0xFFFFFFFEU
                    && state.TestFlag(flag::Carry) && state.TestFlag(flag::Overflow),
          "IMUL sets CF and OF when signed product cannot fit destination width");

    state.eip = 0x1040U;
    Load(memory, 0x1040U, {0x66U, 0x6BU, 0xC8U, 0xFEU}); // IMUL CX,AX,-2
    state.Reg(Gpr::Eax) = 7U;
    state.Reg(Gpr::Ecx) = 0x12340000U;
    RunOne(memory, state, StepStatus::Executed, "16-bit IMUL imm8");
    Check(state.Reg(Gpr::Ecx) == 0x1234FFF2U, "16-bit IMUL preserves upper half of destination register");
}

}  // namespace

int main() {
    TestRegisterBitOperations();
    TestMemoryBitOffsetsAndImmediateForms();
    TestBitScanAndByteSwap();
    TestSetccAndCmovcc();
    TestAllSetccConditions();
    TestDoubleShift();
    TestThreeOperandImul();

    if (failures != 0) {
        std::cerr << failures << " Stage 3D CPU test(s) failed across " << assertions << " assertions.\n";
        return 1;
    }
    std::cout << "All Stage 3D x86 bit/conditional/double-shift/IMUL tests passed ("
              << assertions << " assertions).\n";
    return 0;
}
