#include "emulator/cpu/x86/X86Interpreter.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <initializer_list>
#include <string>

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
    const bool ok = memory.WriteBytes(address, bytes.begin(), bytes.size());
    Check(ok, "Guest test program/data is loaded");
}

StepResult Step(X86Interpreter& cpu, CpuState& state, GuestMemory& memory,
                StepStatus expected, const std::string& label) {
    const StepResult result = cpu.Step(state, memory);
    Check(result.status == expected, label + " returns expected status");
    return result;
}

void TestRotateAndShiftRegisterForms() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xC1U, 0xC0U, 0x01U,  // rol eax,1
        0xC1U, 0xC8U, 0x01U,  // ror eax,1
        0xC0U, 0xE0U, 0x01U,  // shl al,1
        0xD3U, 0xF8U,          // sar eax,cl
        0xC1U, 0xE8U, 0x01U   // shr eax,1
    });

    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.Reg(Gpr::Eax) = 0x80000001U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "ROL EAX,1");
    Check(state.Reg(Gpr::Eax) == 0x00000003U, "ROL rotates the high bit into bit zero");
    Check(state.TestFlag(flag::Carry), "ROL sets CF to the last bit rotated out");
    Check(state.TestFlag(flag::Overflow), "ROL count-one OF is MSB(result) XOR CF");

    Step(cpu, state, memory, StepStatus::Executed, "ROR EAX,1");
    Check(state.Reg(Gpr::Eax) == 0x80000001U, "ROR rotates bit zero into the sign bit");
    Check(state.TestFlag(flag::Carry), "ROR updates CF");

    state.Reg(Gpr::Eax) = 0xAABBCC80U;
    Step(cpu, state, memory, StepStatus::Executed, "SHL AL,1");
    Check(state.Reg(Gpr::Eax) == 0xAABBCC00U, "8-bit SHL changes AL and preserves upper EAX bits");
    Check(state.TestFlag(flag::Carry), "SHL records the high bit shifted out");
    Check(state.TestFlag(flag::Zero), "SHL updates ZF");
    Check(state.TestFlag(flag::Parity), "SHL updates even parity of the low result byte");

    state.Reg(Gpr::Ecx) = 4U;
    state.Reg(Gpr::Eax) = 0xF0000000U;
    Step(cpu, state, memory, StepStatus::Executed, "SAR EAX,CL");
    Check(state.Reg(Gpr::Eax) == 0xFF000000U, "SAR sign-extends a negative 32-bit value");

    state.Reg(Gpr::Eax) = 0x80000001U;
    Step(cpu, state, memory, StepStatus::Executed, "SHR EAX,1");
    Check(state.Reg(Gpr::Eax) == 0x40000000U, "SHR shifts zero into the sign bit");
    Check(state.TestFlag(flag::Carry) && state.TestFlag(flag::Overflow),
            "SHR count-one sets CF to bit zero and OF to the original sign bit");
}

void TestRotateThroughCarryAndZeroCount() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {
        0xD0U, 0xD0U,          // rcl al,1
        0xD0U, 0xD8U,          // rcr al,1
        0xC0U, 0xC0U, 0x08U,   // rol al,8 -> effective count zero
        0xC1U, 0xE0U, 0x00U    // shl eax,0
    });
    CpuState state;
    state.Reset(0x1000U, 0x10F0U);
    state.Reg(Gpr::Eax) = 0x12345680U;
    state.eflags |= flag::Carry;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "RCL AL,1");
    Check((state.Reg(Gpr::Eax) & 0xFFU) == 0x01U, "RCL inserts old CF into the low bit");
    Check(state.TestFlag(flag::Carry), "RCL moves old MSB into CF");

    state.Reg(Gpr::Eax) = 0x12345601U;
    state.eflags |= flag::Carry;
    Step(cpu, state, memory, StepStatus::Executed, "RCR AL,1");
    Check((state.Reg(Gpr::Eax) & 0xFFU) == 0x80U,
            "RCR inserts old CF into the high bit");
    Check(state.TestFlag(flag::Carry), "RCR moves old LSB into CF");

    const uint32_t flagsBeforeNoOp = state.eflags;
    Step(cpu, state, memory, StepStatus::Executed, "ROL AL,8");
    Check((state.Reg(Gpr::Eax) & 0xFFU) == 0x80U, "ROL count equal to operand width is a no-op");
    Check(state.eflags == flagsBeforeNoOp, "Zero effective rotate count preserves all flags");

    state.Reg(Gpr::Eax) = 0xA5A5A5A5U;
    state.eflags = flag::Reserved | flag::Carry | flag::Overflow | flag::Zero;
    const uint32_t beforeZeroShiftFlags = state.eflags;
    Step(cpu, state, memory, StepStatus::Executed, "SHL EAX,0");
    Check(state.Reg(Gpr::Eax) == 0xA5A5A5A5U, "Zero-count shift preserves the destination");
    Check(state.eflags == beforeZeroShiftFlags, "Zero-count shift preserves all flags");
}

void TestShiftMemoryOperandAndOversizedArithmeticShift() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {
        0xD1U, 0x25U, 0x00U, 0x20U, 0x00U, 0x00U, // shl dword ptr [2000],1
        0xC0U, 0xF8U, 0x0AU                    // sar al,10
    });
    Check(memory.Write32(0x2000U, 0x40000000U), "Shift memory operand is initialized");
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "SHL dword memory,1");
    uint32_t shifted = 0;
    Check(memory.Read32(0x2000U, &shifted) && shifted == 0x80000000U,
            "Group-2 shift updates a dword memory operand");
    Check(state.TestFlag(flag::Overflow), "SHL count-one OF is computed from sign and CF");

    state.Reg(Gpr::Eax) = 0x12345680U;
    state.eflags &= ~flag::Carry;
    Step(cpu, state, memory, StepStatus::Executed, "SAR AL,10");
    Check((state.Reg(Gpr::Eax) & 0xFFU) == 0xFFU,
            "SAR count greater than operand width fills with the sign bit");
    Check(!state.TestFlag(flag::Carry), "Undefined CF for an oversized shift is not fabricated");
}

void TestUnsignedAndSignedMultiply() {
    GuestMemory memory(0x1000U, 0x200U);
    Load(memory, 0x1000U, {
        0xF7U, 0xE3U,             // mul ebx
        0xF7U, 0xEBU,             // imul ebx
        0xF6U, 0xE3U,             // mul bl
        0x66U, 0xF7U, 0xEBU,     // imul bx
        0xF7U, 0xEBU,            // imul ebx (overflow case)
        0xF6U, 0xEBU,            // imul bl (overflow case)
        0x66U, 0xF7U, 0xE3U     // mul bx
    });
    CpuState state;
    state.Reset(0x1000U, 0x11F0U);
    X86Interpreter cpu;

    state.Reg(Gpr::Eax) = 0xFFFFFFFFU;
    state.Reg(Gpr::Ebx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "MUL EBX");
    Check(state.Reg(Gpr::Eax) == 0xFFFFFFFEU && state.Reg(Gpr::Edx) == 1U,
            "Unsigned dword MUL produces EDX:EAX");
    Check(state.TestFlag(flag::Carry) && state.TestFlag(flag::Overflow),
            "Unsigned MUL sets CF and OF when the high half is nonzero");

    state.Reg(Gpr::Eax) = 0xFFFFFFFEU;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "IMUL EBX");
    Check(state.Reg(Gpr::Eax) == 0xFFFFFFFAU && state.Reg(Gpr::Edx) == 0xFFFFFFFFU,
            "Signed dword IMUL stores the two's-complement product in EDX:EAX");
    Check(!state.TestFlag(flag::Carry) && !state.TestFlag(flag::Overflow),
            "Signed IMUL clears CF and OF when the product fits the destination width");

    state.Reg(Gpr::Eax) = 0x123400FFU;
    state.Reg(Gpr::Ebx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "MUL BL");
    Check(state.Reg(Gpr::Eax) == 0x123401FEU,
            "Unsigned byte MUL stores product in AX and preserves EAX above bit 15");

    state.Reg(Gpr::Eax) = 0x0000FFFEU;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "IMUL BX");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0xFFFAU
                    && (state.Reg(Gpr::Edx) & 0xFFFFU) == 0xFFFFU,
            "Signed word IMUL writes DX:AX");
    Check(!state.TestFlag(flag::Overflow), "Signed word IMUL reports a fitting product");

    state.Reg(Gpr::Eax) = 0x7FFFFFFFU;
    state.Reg(Gpr::Ebx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "IMUL EBX overflow");
    Check(state.Reg(Gpr::Eax) == 0xFFFFFFFEU && state.Reg(Gpr::Edx) == 0U,
            "Overflowing signed multiply still stores the low and high product halves");
    Check(state.TestFlag(flag::Carry) && state.TestFlag(flag::Overflow),
            "IMUL sets CF and OF when the signed result does not fit the low half");

    state.Reg(Gpr::Eax) = 0x12340080U;
    state.Reg(Gpr::Ebx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "IMUL BL overflow");
    Check(state.Reg(Gpr::Eax) == 0x1234FF00U,
            "Signed byte IMUL stores the 16-bit product in AX");
    Check(state.TestFlag(flag::Carry) && state.TestFlag(flag::Overflow),
            "Signed byte IMUL sets CF and OF when the product does not fit AL");

    state.Reg(Gpr::Eax) = 0x00001234U;
    state.Reg(Gpr::Ebx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "MUL BX");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0x2468U
                    && (state.Reg(Gpr::Edx) & 0xFFFFU) == 0U,
            "Unsigned word MUL writes the product to DX:AX");
    Check(!state.TestFlag(flag::Carry) && !state.TestFlag(flag::Overflow),
            "Unsigned word MUL clears CF and OF when the high half is zero");
}

void TestUnsignedAndSignedDivide() {
    GuestMemory memory(0x1000U, 0x200U);
    Load(memory, 0x1000U, {
        0xF6U, 0xF3U,             // div bl
        0x66U, 0xF7U, 0xF3U,      // div bx
        0xF7U, 0xF3U,             // div ebx
        0xF6U, 0xFBU,             // idiv bl
        0x66U, 0xF7U, 0xFBU,      // idiv bx
        0xF7U, 0xFBU              // idiv ebx
    });
    CpuState state;
    state.Reset(0x1000U, 0x11F0U);
    X86Interpreter cpu;

    state.Reg(Gpr::Eax) = 0x03E8U;  // AX = 1000
    state.Reg(Gpr::Ebx) = 10U;
    Step(cpu, state, memory, StepStatus::Executed, "DIV BL");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 100U,
            "Unsigned byte DIV stores quotient in AL and remainder in AH");

    state.Reg(Gpr::Eax) = 5U;
    state.Reg(Gpr::Edx) = 1U;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "DIV BX");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0x5557U
                    && (state.Reg(Gpr::Edx) & 0xFFFFU) == 0U,
            "Unsigned word DIV uses DX:AX and returns quotient/remainder");

    state.Reg(Gpr::Eax) = 5U;
    state.Reg(Gpr::Edx) = 1U;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "DIV EBX");
    Check(state.Reg(Gpr::Eax) == 0x55555557U && state.Reg(Gpr::Edx) == 0U,
            "Unsigned dword DIV uses EDX:EAX");

    state.Reg(Gpr::Eax) = 0xFFF6U;  // AX = -10
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "IDIV BL");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0xFFFD,
            "Signed byte IDIV stores quotient -3 in AL and remainder -1 in AH");

    state.Reg(Gpr::Eax) = 0xFFF6U;
    state.Reg(Gpr::Edx) = 0xFFFFU;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "IDIV BX");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0xFFFD
                    && (state.Reg(Gpr::Edx) & 0xFFFFU) == 0xFFFFU,
            "Signed word IDIV uses DX:AX and truncates quotient toward zero");

    state.Reg(Gpr::Eax) = 0xFFFFFFF6U;
    state.Reg(Gpr::Edx) = 0xFFFFFFFFU;
    state.Reg(Gpr::Ebx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "IDIV EBX");
    Check(state.Reg(Gpr::Eax) == 0xFFFFFFFDU && state.Reg(Gpr::Edx) == 0xFFFFFFFFU,
            "Signed dword IDIV returns quotient -3 and remainder -1");
}

void TestExtendedGuestProgramIntegration() {
    GuestMemory memory(0x1000U, 0x400U);
    const uint8_t program[] = {
        0xB8U, 0x07U, 0x00U, 0x00U, 0x00U,  // mov eax,7
        0xBBU, 0x05U, 0x00U, 0x00U, 0x00U,  // mov ebx,5
        0xC1U, 0xE0U, 0x01U,                // shl eax,1
        0xF7U, 0xE3U,                      // mul ebx -> EDX:EAX = 70
        0xBBU, 0x0AU, 0x00U, 0x00U, 0x00U, // mov ebx,10
        0xF7U, 0xF3U,                      // div ebx -> EAX=7, EDX=0
        0xF4U                               // hlt
    };
    Check(memory.WriteBytes(0x1000U, program, sizeof(program)),
            "Extended instruction micro-program is installed");

    CpuState state;
    state.Reset(0x1000U, 0x13F0U);
    X86Interpreter cpu;
    StepStatus last = StepStatus::Executed;
    unsigned steps = 0;
    for (; steps < 16U; ++steps) {
        const StepResult result = cpu.Step(state, memory);
        last = result.status;
        if (last == StepStatus::Halted) break;
        if (last != StepStatus::Executed) break;
    }
    Check(last == StepStatus::Halted && state.halted,
            "Combined SHL/MUL/DIV guest program reaches HLT");
    Check(state.Reg(Gpr::Eax) == 7U && state.Reg(Gpr::Edx) == 0U,
            "Combined guest program produces EAX=7 and EDX=0");
    Check(state.eip == 0x1017U, "Combined guest program advances EIP across all instructions");
}

void TestReservedOpcodeExtensions() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {
        0xC1U, 0xF0U, 0x01U,  // reserved Group-2 /6
        0xF7U, 0xC8U           // reserved Group-3 /1
    });
    CpuState state;
    state.Reset(0x1000U, 0x10F0U);
    state.Reg(Gpr::Eax) = 0x87654321U;
    state.Reg(Gpr::Ebx) = 0x12345678U;
    X86Interpreter cpu;

    const CpuState beforeShiftReserved = state;
    Step(cpu, state, memory, StepStatus::InvalidOpcode, "reserved Group-2 /6");
    Check(state.eip == beforeShiftReserved.eip && state.gpr == beforeShiftReserved.gpr
                    && state.eflags == beforeShiftReserved.eflags,
            "Reserved Group-2 /6 is rejected without mutating guest state");

    state.Reset(0x1003U, 0x10F0U);
    const CpuState beforeGroup3Reserved = state;
    Step(cpu, state, memory, StepStatus::InvalidOpcode, "reserved Group-3 /1");
    Check(state.eip == beforeGroup3Reserved.eip && state.gpr == beforeGroup3Reserved.gpr,
            "Reserved F6/F7 /1 remains an invalid opcode");
}

void TestDivideErrorsAreTransactional() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {
        0xF7U, 0xF3U,       // div ebx
        0xF6U, 0xF3U,       // div bl
        0xF7U, 0xFBU        // idiv ebx
    });
    X86Interpreter cpu;
    CpuState state;
    state.Reset(0x1000U, 0x10F0U);
    state.Reg(Gpr::Eax) = 123U;
    state.Reg(Gpr::Edx) = 1U;
    state.Reg(Gpr::Ebx) = 0U;
    state.eflags |= flag::Carry | flag::Zero | flag::Overflow;
    const CpuState beforeZero = state;
    Step(cpu, state, memory, StepStatus::DivideError, "DIV by zero");
    Check(state.eip == beforeZero.eip && state.gpr == beforeZero.gpr && state.eflags == beforeZero.eflags,
            "Divide-by-zero fault leaves EIP, registers and flags unchanged");

    state.Reset(0x1002U, 0x10F0U);
    state.Reg(Gpr::Eax) = 0x0100U;  // quotient 256 does not fit AL
    state.Reg(Gpr::Ebx) = 1U;
    const CpuState beforeByteOverflow = state;
    Step(cpu, state, memory, StepStatus::DivideError, "DIV byte quotient overflow");
    Check(state.eip == beforeByteOverflow.eip && state.gpr == beforeByteOverflow.gpr,
            "Byte division overflow leaves guest registers and EIP unchanged");

    state.Reset(0x1004U, 0x10F0U);
    state.Reg(Gpr::Edx) = 0x80000000U;
    state.Reg(Gpr::Eax) = 0U;
    state.Reg(Gpr::Ebx) = 0xFFFFFFFFU;  // INT64_MIN / -1
    const CpuState beforeSignedOverflow = state;
    Step(cpu, state, memory, StepStatus::DivideError, "IDIV dword signed quotient overflow");
    Check(state.eip == beforeSignedOverflow.eip && state.gpr == beforeSignedOverflow.gpr,
            "Signed division overflow is detected without invoking C++ signed-overflow behavior");
}

}  // namespace

int main() {
    TestRotateAndShiftRegisterForms();
    TestRotateThroughCarryAndZeroCount();
    TestShiftMemoryOperandAndOversizedArithmeticShift();
    TestUnsignedAndSignedMultiply();
    TestUnsignedAndSignedDivide();
    TestExtendedGuestProgramIntegration();
    TestReservedOpcodeExtensions();
    TestDivideErrorsAreTransactional();

    if (failures != 0) {
        std::cerr << failures << " Stage 3B assertion(s) failed out of " << assertions << ".\n";
        return EXIT_FAILURE;
    }
    std::cout << "All " << assertions << " Stage 3B x86 extended-integer assertions passed.\n";
    return EXIT_SUCCESS;
}
