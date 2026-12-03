#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/cpu/x86/X87Fpu.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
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
    Check(memory.WriteBytes(address, bytes.begin(), bytes.size()), "guest instruction bytes installed");
}

void WriteFloat(GuestMemory& memory, uint32_t address, float value) {
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    Check(memory.Write32(address, bits), "float memory operand written");
}

float ReadFloat(const GuestMemory& memory, uint32_t address) {
    uint32_t bits = 0U;
    Check(memory.Read32(address, &bits), "float memory result read");
    return std::bit_cast<float>(bits);
}

void WriteDouble(GuestMemory& memory, uint32_t address, double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    std::array<uint8_t, 8> bytes{};
    for (unsigned i = 0; i < 8U; ++i) bytes[i] = static_cast<uint8_t>(bits >> (i * 8U));
    Check(memory.WriteBytes(address, bytes.data(), bytes.size()), "double memory operand written");
}

double ReadDouble(const GuestMemory& memory, uint32_t address) {
    std::array<uint8_t, 8> bytes{};
    Check(memory.ReadBytes(address, bytes.data(), bytes.size()), "double memory result read");
    uint64_t bits = 0U;
    for (unsigned i = 0; i < 8U; ++i) bits |= static_cast<uint64_t>(bytes[i]) << (i * 8U);
    return std::bit_cast<double>(bits);
}

StepResult Step(GuestMemory& memory, CpuState& state, StepStatus expected,
                const std::string& label) {
    X86Interpreter interpreter;
    const StepResult result = interpreter.Step(state, memory);
    Check(result.status == expected, label + " returns expected status (" + result.message + ")");
    return result;
}

CpuState NewState(uint32_t entry = 0x1000U) {
    CpuState state;
    state.Reset(entry, 0x5FF0U);
    return state;
}

void TestM32ArithmeticAndStorePop() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD dword [2000]
        0xD8U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FADD dword [2004]
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP dword [2008]
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 2.5F);
    WriteFloat(memory, 0x2004U, 1.25F);
    CpuState state = NewState();

    Step(memory, state, StepStatus::Executed, "FLD m32");
    Check(state.x87.top == 7U && state.x87.tags[7] == X87Tag::Valid,
          "FLD m32 pushes onto x87 register stack");
    Check(std::fabs(state.x87.registers[7] - 2.5L) < 0.000001L,
          "FLD m32 converts IEEE single to x87 working value");
    Step(memory, state, StepStatus::Executed, "FADD m32");
    Check(std::fabs(state.x87.registers[state.x87.top] - 3.75L) < 0.000001L,
          "FADD m32 updates ST0");
    Step(memory, state, StepStatus::Executed, "FSTP m32");
    Check(std::fabs(ReadFloat(memory, 0x2008U) - 3.75F) < 0.00001F,
          "FSTP m32 writes rounded IEEE single result");
    Check(state.x87.top == 0U && state.x87.tags[0] == X87Tag::Empty,
          "FSTP pops ST0 and restores initial TOP");
    Step(memory, state, StepStatus::Halted, "HLT after x87 arithmetic");
}

void TestM64AndExtended80RoundTrip() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xDDU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD qword [2000]
        0xDBU, 0x3DU, 0x10U, 0x20U, 0x00U, 0x00U, // FSTP tbyte [2010]
        0xDBU, 0x2DU, 0x10U, 0x20U, 0x00U, 0x00U, // FLD tbyte [2010]
        0xDDU, 0x1DU, 0x20U, 0x20U, 0x00U, 0x00U, // FSTP qword [2020]
        0xF4U
    });
    WriteDouble(memory, 0x2000U, 6.25);
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD m64");
    Step(memory, state, StepStatus::Executed, "FSTP m80");
    std::array<uint8_t, 10> ext80{};
    Check(memory.ReadBytes(0x2010U, ext80.data(), ext80.size()), "80-bit extended output is present");
    Check(ext80[7] == 0xC8U && ext80[8] == 0x01U && ext80[9] == 0x40U,
          "80-bit encoding carries normalized significand and exponent for 6.25");
    Step(memory, state, StepStatus::Executed, "FLD m80");
    Step(memory, state, StepStatus::Executed, "FSTP m64");
    Check(std::fabs(ReadDouble(memory, 0x2020U) - 6.25) < 0.0000001,
          "80-bit extended load/store round-trips exactly representable value");
    Check(state.x87.top == 0U, "m64/m80 load-store sequence balances FPU stack");
}

void TestM64ArithmeticForm() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xDDU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD qword [2000]
        0xDCU, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U, // FADD qword [2008]
        0xDDU, 0x1DU, 0x10U, 0x20U, 0x00U, 0x00U, // FSTP qword [2010]
        0xF4U
    });
    WriteDouble(memory, 0x2000U, 1.5);
    WriteDouble(memory, 0x2008U, 2.25);
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD m64 before DC arithmetic");
    Step(memory, state, StepStatus::Executed, "FADD m64");
    Step(memory, state, StepStatus::Executed, "FSTP m64");
    Check(std::fabs(ReadDouble(memory, 0x2010U) - 3.75) < 0.0000001,
          "DC m64 arithmetic and DD m64 store produce expected result");
    Check(state.x87.top == 0U && state.x87.tagWord == 0xFFFFU,
          "m64 arithmetic sequence restores empty x87 stack");
}

void TestRegisterStackAndArithmetic() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {
        0xD9U, 0xE8U,                   // FLD1
        0xD9U, 0xE8U,                   // FLD1
        0xD8U, 0xC1U,                   // FADD ST0, ST1
        0xD9U, 0x1DU, 0x00U, 0x20U, 0x00U, 0x00U, // FSTP m32
        0xF4U
    });
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD1 first");
    Step(memory, state, StepStatus::Executed, "FLD1 second");
    Step(memory, state, StepStatus::Executed, "FADD ST0,ST1");
    Check(state.x87.top == 6U && state.x87.registers[6] == 2.0L,
          "register form FADD operates on logical ST registers");
    Step(memory, state, StepStatus::Executed, "FSTP result");
    Check(ReadFloat(memory, 0x2000U) == 2.0F, "register arithmetic result stored to guest memory");
    Check(state.x87.top == 7U, "one FSTP advances stack TOP once");
}

void TestCompareAndPop() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD 2.0
        0xD9U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FLD 1.0
        0xD8U, 0xD1U,                   // FCOM ST1: 1 < 2
        0xD8U, 0xD9U,                   // FCOMP ST1, pop
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 2.0F);
    WriteFloat(memory, 0x2004U, 1.0F);
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD compare rhs");
    Step(memory, state, StepStatus::Executed, "FLD compare lhs");
    Step(memory, state, StepStatus::Executed, "FCOM ST1");
    Check((state.x87.statusWord & (1U << 8U)) != 0U
            && (state.x87.statusWord & (1U << 14U)) == 0U,
          "FCOM less-than sets C0 and clears C3");
    const uint8_t topBefore = state.x87.top;
    Step(memory, state, StepStatus::Executed, "FCOMP ST1");
    Check(state.x87.top == static_cast<uint8_t>((topBefore + 1U) & 7U),
          "FCOMP compares then pops exactly one stack entry");
}

void TestControlStatusAndInit() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x3DU, 0x00U, 0x20U, 0x00U, 0x00U, // FNSTCW [2000]
        0xD9U, 0x2DU, 0x02U, 0x20U, 0x00U, 0x00U, // FLDCW [2002]
        0xD9U, 0xE8U,                   // FLD1
        0xDFU, 0xE0U,                   // FNSTSW AX
        0xDBU, 0xE2U,                   // FNCLEX
        0xDBU, 0xE3U,                   // FNINIT
        0xF4U
    });
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FNSTCW");
    uint16_t initialControl = 0U;
    Check(memory.Read16(0x2000U, &initialControl) && initialControl == 0x037FU,
          "FNSTCW stores reset control word 037Fh");
    Check(memory.Write16(0x2002U, 0x027FU), "custom x87 control word installed");
    Step(memory, state, StepStatus::Executed, "FLDCW");
    Check(state.x87.controlWord == 0x027FU, "FLDCW loads memory control word");
    Step(memory, state, StepStatus::Executed, "FLD1 before FNSTSW");
    Step(memory, state, StepStatus::Executed, "FNSTSW AX");
    Check((state.Reg(Gpr::Eax) & 0x3800U) == 0x3800U,
          "FNSTSW AX reports TOP field");
    state.x87.statusWord |= (1U << 0U) | (1U << 6U) | (1U << 7U);
    Step(memory, state, StepStatus::Executed, "FNCLEX");
    Check((state.x87.statusWord & 0x00FFU) == 0U,
          "FNCLEX clears exception flags, stack fault and summary status");
    Step(memory, state, StepStatus::Executed, "FNINIT");
    Check(state.x87.controlWord == 0x037FU && state.x87.statusWord == 0U
            && state.x87.top == 0U && state.x87.tagWord == 0xFFFFU,
          "FNINIT restores control/status/TOP/tag state");
}

void TestStackFaultAndDivideByZero() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {
        0xD9U, 0xE8U,                   // FLD1
        0xD8U, 0x35U, 0x00U, 0x20U, 0x00U, 0x00U, // FDIV dword [2000] = 1/0
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 0.0F);
    CpuState state = NewState();
    state.x87.controlWord &= static_cast<uint16_t>(~(1U << 2U)); // unmask ZE
    Step(memory, state, StepStatus::Executed, "FLD1 before divide by zero");
    Step(memory, state, StepStatus::Executed, "FDIV by zero");
    Check(state.x87.registers[state.x87.top] == 1.0L,
          "unmasked zero-divide suppresses the destination update until deferred #MF");
    Check(state.x87.pendingUnmaskedException,
          "unmasked zero-divide records a pending x87 exception");
    Check((state.x87.statusWord & (1U << 2U)) != 0U,
          "divide by zero sets x87 ZE sticky status");
    Check((state.x87.statusWord & (1U << 7U)) != 0U,
          "unmasked x87 ZE sets error summary status");

    GuestMemory underflowMemory(0x3000U, 0x1000U);
    Load(underflowMemory, 0x3000U, {0xD9U, 0x1DU, 0x00U, 0x38U, 0x00U, 0x00U}); // FSTP m32 with empty stack
    CpuState underflow = NewState(0x3000U);
    Step(underflowMemory, underflow, StepStatus::Executed, "FSTP from empty stack");
    Check((underflow.x87.statusWord & (1U << 0U)) != 0U
            && (underflow.x87.statusWord & (1U << 6U)) != 0U,
          "empty ST0 triggers invalid-operation and stack-fault status");
    Check(std::isnan(ReadFloat(underflowMemory, 0x3800U)),
          "masked stack underflow stores indefinite NaN value");
}

void TestInvalidArithmeticExceptionStatus() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD +0
        0xD8U, 0x0DU, 0x04U, 0x20U, 0x00U, 0x00U, // FMUL +infinity
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 0.0F);
    WriteFloat(memory, 0x2004U, std::numeric_limits<float>::infinity());
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD zero before invalid multiply");
    Step(memory, state, StepStatus::Executed, "FMUL zero by infinity");
    Check(std::isnan(state.x87.registers[state.x87.top]),
          "zero multiplied by infinity produces x87 indefinite NaN");
    Check((state.x87.statusWord & 1U) != 0U,
          "invalid arithmetic operation sets x87 IE sticky status");
}

void TestStackOverflowAndMemoryFault() {
    GuestMemory memory(0x1000U, 0x2000U);
    std::initializer_list<uint8_t> onePush = {0xD9U, 0xE8U};
    for (unsigned i = 0; i < 9U; ++i) Load(memory, 0x1000U + i * 2U, onePush);
    CpuState state = NewState();
    for (unsigned i = 0; i < 9U; ++i) Step(memory, state, StepStatus::Executed, "FLD1 stack fill/overflow");
    Check((state.x87.statusWord & (1U << 0U)) != 0U
            && (state.x87.statusWord & (1U << 6U)) != 0U
            && (state.x87.statusWord & (1U << 9U)) != 0U,
          "ninth FLD1 reports x87 stack overflow and sets C1");

    GuestMemory edgeMemory(0x1000U, 0x20U);
    Load(edgeMemory, 0x1000U, {0xD9U, 0x05U, 0xFFU, 0xFFU, 0x00U, 0x00U});
    CpuState edge = NewState();
    const auto fault = Step(edgeMemory, edge, StepStatus::MemoryFault, "FLD m32 outside mapped memory");
    Check(edge.x87.top == 0U && edge.x87.tagWord == 0xFFFFU,
          "faulting FLD leaves x87 stack unchanged");
    Check(fault.instructionLength == 0U && edge.eip == 0x1000U,
          "faulting x87 instruction does not commit EIP");
}

void TestFstNonPopAndRegisterStackCopies() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD m32
        0xD9U, 0x15U, 0x04U, 0x20U, 0x00U, 0x00U, // FST m32 (no pop)
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP m32
        0xD9U, 0xE8U,                   // FLD1
        0xD9U, 0xC0U,                   // FLD ST0
        0xD9U, 0xD9U,                   // FSTP ST1
        0xD9U, 0x1DU, 0x0CU, 0x20U, 0x00U, 0x00U, // FSTP m32
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 9.5F);
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLD before FST");
    Step(memory, state, StepStatus::Executed, "FST m32 non-pop");
    Check(state.x87.top == 7U && state.x87.tags[7] == X87Tag::Valid,
          "FST m32 stores without popping or changing TOP");
    Check(ReadFloat(memory, 0x2004U) == 9.5F, "FST m32 writes the current ST0 value");
    Step(memory, state, StepStatus::Executed, "FSTP m32 pop");
    Check(state.x87.top == 0U && state.x87.tags[7] == X87Tag::Empty,
          "FSTP m32 pops after successful memory write");
    Step(memory, state, StepStatus::Executed, "FLD1 for FLD ST0 test");
    Step(memory, state, StepStatus::Executed, "FLD ST0 copy");
    Check(state.x87.top == 6U && state.x87.registers[6] == 1.0L
            && state.x87.registers[7] == 1.0L,
          "FLD ST0 duplicates the stack top");
    Step(memory, state, StepStatus::Executed, "FSTP ST1 copy-pop");
    Check(state.x87.top == 7U && state.x87.registers[7] == 1.0L,
          "FSTP ST1 copies ST0 into ST1 then pops");
    Step(memory, state, StepStatus::Executed, "FSTP copied register to memory");
    Check(ReadFloat(memory, 0x200CU) == 1.0F && state.x87.top == 0U,
          "copied register remains accessible as new ST0 after pop");
    Step(memory, state, StepStatus::Halted, "HLT after copy/store tests");
}

void TestCompareEqualGreaterAndUnordered() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD 2
        0xD9U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FLD 2
        0xD8U, 0xD1U,                   // FCOM ST1 equal
        0xD8U, 0xD9U,                   // FCOMP ST1 pop
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD 2
        0xD9U, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U, // FLD 3
        0xD8U, 0xD1U,                   // FCOM ST1 greater
        0xD9U, 0x05U, 0x0CU, 0x20U, 0x00U, 0x00U, // FLD quiet NaN
        0xD8U, 0xD1U,                   // FCOM ST1 unordered
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 2.0F);
    WriteFloat(memory, 0x2004U, 2.0F);
    WriteFloat(memory, 0x2008U, 3.0F);
    WriteFloat(memory, 0x200CU, std::numeric_limits<float>::quiet_NaN());
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "equal compare FLD lhs");
    Step(memory, state, StepStatus::Executed, "equal compare FLD rhs");
    Step(memory, state, StepStatus::Executed, "FCOM equal");
    Check((state.x87.statusWord & (1U << 14U)) != 0U
            && (state.x87.statusWord & ((1U << 8U) | (1U << 10U))) == 0U,
          "equal comparison sets C3 only");
    Step(memory, state, StepStatus::Executed, "FCOMP equal and pop");
    Step(memory, state, StepStatus::Executed, "greater compare FLD lower");
    Step(memory, state, StepStatus::Executed, "greater compare FLD greater");
    Step(memory, state, StepStatus::Executed, "FCOM greater");
    Check((state.x87.statusWord & (1U << 14U)) == 0U
            && (state.x87.statusWord & (1U << 8U)) == 0U
            && (state.x87.statusWord & (1U << 10U)) == 0U,
          "greater comparison clears C0, C2 and C3");
    Step(memory, state, StepStatus::Executed, "unordered compare FLD NaN");
    Step(memory, state, StepStatus::Executed, "FCOM unordered");
    const uint16_t unordered = static_cast<uint16_t>((1U << 8U) | (1U << 10U) | (1U << 14U));
    Check((state.x87.statusWord & unordered) == unordered,
          "unordered comparison sets C0, C2 and C3");
    Check((state.x87.statusWord & 1U) != 0U,
          "unordered FCOM sets invalid-operation sticky status");
}

void TestArithmeticOpcodeMatrix() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD 10
        0xD8U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FADD 2
        0xD8U, 0x0DU, 0x08U, 0x20U, 0x00U, 0x00U, // FMUL 3
        0xD8U, 0x25U, 0x0CU, 0x20U, 0x00U, 0x00U, // FSUB 6
        0xD8U, 0x2DU, 0x10U, 0x20U, 0x00U, 0x00U, // FSUBR 4 - ST0
        0xD8U, 0x35U, 0x14U, 0x20U, 0x00U, 0x00U, // FDIV /2
        0xD8U, 0x3DU, 0x18U, 0x20U, 0x00U, 0x00U, // FDIVR /13
        0xD9U, 0x1DU, 0x1CU, 0x20U, 0x00U, 0x00U, // FSTP result
        0xF4U
    });
    WriteFloat(memory, 0x2000U, 10.0F);
    WriteFloat(memory, 0x2004U, 2.0F);
    WriteFloat(memory, 0x2008U, 3.0F);
    WriteFloat(memory, 0x200CU, 6.0F);
    WriteFloat(memory, 0x2010U, 4.0F);
    WriteFloat(memory, 0x2014U, 2.0F);
    WriteFloat(memory, 0x2018U, 13.0F);
    CpuState state = NewState();
    for (unsigned i = 0U; i < 8U; ++i) Step(memory, state, StepStatus::Executed, "x87 memory arithmetic family");
    Check(std::fabs(ReadFloat(memory, 0x201CU) - (-1.0F)) < 0.00001F,
          "FADD/FMUL/FSUB/FSUBR/FDIV/FDIVR memory groups use correct operand order");
    Check(state.x87.top == 0U, "arithmetic family FSTP restores the x87 stack");
    Step(memory, state, StepStatus::Halted, "HLT after arithmetic matrix");
}

void TestPopArithmeticRegisterForms() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xD9U, 0xE8U,                   // FLD1
        0xD9U, 0xE8U,                   // FLD1
        0xDEU, 0xC1U,                   // FADDP ST1,ST0
        0xD9U, 0x1DU, 0x00U, 0x20U, 0x00U, 0x00U, // FSTP result 2
        0xD9U, 0xE8U,                   // FLD1
        0xD9U, 0xE8U,                   // FLD1
        0xDEU, 0xE1U,                   // FSUBRP ST1,ST0 -> ST1 = ST0 - ST1
        0xD9U, 0x1DU, 0x04U, 0x20U, 0x00U, 0x00U, // FSTP result 0
        0xD9U, 0xE8U,                   // FLD1
        0xD9U, 0xE8U,                   // FLD1
        0xDEU, 0xC9U,                   // FMULP ST1,ST0
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP result 1
        0xF4U
    });
    CpuState state = NewState();
    for (unsigned i = 0U; i < 12U; ++i) Step(memory, state, StepStatus::Executed, "x87 pop arithmetic operation");
    Check(ReadFloat(memory, 0x2000U) == 2.0F, "FADDP stores sum in destination stack register before pop");
    Check(ReadFloat(memory, 0x2004U) == 0.0F, "FSUBRP uses reversed subtraction destination/source order");
    Check(ReadFloat(memory, 0x2008U) == 1.0F, "FMULP stores product and pops ST0");
    Check(state.x87.top == 0U && state.x87.tagWord == 0xFFFFU,
          "pop arithmetic and FSTP leave all x87 stack entries empty");
    Step(memory, state, StepStatus::Halted, "HLT after pop arithmetic");
}

void TestFeatureSummary() {
    const std::string summary = X86Interpreter::FeatureSummary();
    Check(summary.find("Stage 3N") != std::string::npos, "CPU feature summary identifies current Stage 3N");
    Check(summary.find("x87") != std::string::npos, "CPU feature summary mentions x87 support");
    Check(std::string(X87FeatureSummary()).find("long double") != std::string::npos,
          "x87 summary is explicit about current precision model");
}

}  // namespace

int main() {
    TestM32ArithmeticAndStorePop();
    TestM64AndExtended80RoundTrip();
    TestM64ArithmeticForm();
    TestRegisterStackAndArithmetic();
    TestCompareAndPop();
    TestControlStatusAndInit();
    TestStackFaultAndDivideByZero();
    TestInvalidArithmeticExceptionStatus();
    TestStackOverflowAndMemoryFault();
    TestFstNonPopAndRegisterStackCopies();
    TestCompareEqualGreaterAndUnordered();
    TestArithmeticOpcodeMatrix();
    TestPopArithmeticRegisterForms();
    TestFeatureSummary();
    std::cout << assertions << " Stage 3E x87 assertions, " << failures << " failures.\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
