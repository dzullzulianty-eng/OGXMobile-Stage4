#include "emulator/cpu/x86/X86Interpreter.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <initializer_list>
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

StepResult Step(X86Interpreter& cpu, CpuState& state, GuestMemory& memory,
                StepStatus expected, const std::string& label) {
    const StepResult result = cpu.Step(state, memory);
    Check(result.status == expected, label + " returns expected status");
    return result;
}

void TestMovsWidthsAndSegmentBases() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xA4U,                   // movsb
        0x66U, 0xA5U,            // movsw
        0xA5U                    // movsd
    });
    memory.Write8(0x1300U, 0xA1U);
    memory.Write16(0x1301U, 0xB2C3U);
    memory.Write32(0x1303U, 0xD4E5F607U);

    CpuState state;
    state.Reset(0x1000U, 0x5FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x2000U;
    state.Reg(Gpr::Esi) = 0x300U;
    state.Reg(Gpr::Edi) = 0x400U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "MOVSB");
    uint8_t byte = 0;
    Check(memory.Read8(0x2400U, &byte) && byte == 0xA1U, "MOVSB copies DS:ESI to ES:EDI");
    Check(state.Reg(Gpr::Esi) == 0x301U && state.Reg(Gpr::Edi) == 0x401U,
            "MOVSB advances ESI and EDI by one");

    Step(cpu, state, memory, StepStatus::Executed, "MOVSW");
    uint16_t word = 0;
    Check(memory.Read16(0x2401U, &word) && word == 0xB2C3U, "operand-size 16 MOVS copies a word");
    Check(state.Reg(Gpr::Esi) == 0x303U && state.Reg(Gpr::Edi) == 0x403U,
            "MOVSW advances ESI and EDI by two");

    Step(cpu, state, memory, StepStatus::Executed, "MOVSD");
    uint32_t dword = 0;
    Check(memory.Read32(0x2403U, &dword) && dword == 0xD4E5F607U, "default-size MOVS copies a dword");
    Check(state.Reg(Gpr::Esi) == 0x307U && state.Reg(Gpr::Edi) == 0x407U,
            "MOVSD advances ESI and EDI by four");
    Check(state.Reg(Gpr::Ecx) == 0U, "non-REP MOVS does not change ECX");
}

void TestStosAndLodsWidths() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {
        0xAAU,                   // stosb
        0x66U, 0xABU,            // stosw
        0xABU,                   // stosd
        0xACU,                   // lodsb
        0x66U, 0xADU,            // lodsw
        0xADU                    // lodsd
    });
    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x2000U;
    state.Reg(Gpr::Edi) = 0x300U;
    state.Reg(Gpr::Eax) = 0x12345678U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "STOSB");
    uint8_t byte = 0;
    Check(memory.Read8(0x2300U, &byte) && byte == 0x78U, "STOSB stores AL to ES:EDI");
    Check(state.Reg(Gpr::Edi) == 0x301U, "STOSB advances EDI by one");

    Step(cpu, state, memory, StepStatus::Executed, "STOSW");
    uint16_t word = 0;
    Check(memory.Read16(0x2301U, &word) && word == 0x5678U, "STOSW stores AX to ES:EDI");
    Check(state.Reg(Gpr::Edi) == 0x303U, "STOSW advances EDI by two");

    Step(cpu, state, memory, StepStatus::Executed, "STOSD");
    uint32_t dword = 0;
    Check(memory.Read32(0x2303U, &dword) && dword == 0x12345678U, "STOSD stores EAX to ES:EDI");
    Check(state.Reg(Gpr::Edi) == 0x307U, "STOSD advances EDI by four");

    state.Reg(Gpr::Esi) = 0x400U;
    memory.Write8(0x1400U, 0xA5U);
    memory.Write16(0x1401U, 0xB6C7U);
    memory.Write32(0x1403U, 0xD8E9FA0BU);
    Step(cpu, state, memory, StepStatus::Executed, "LODSB");
    Check((state.Reg(Gpr::Eax) & 0xFFU) == 0xA5U, "LODSB loads source byte into AL");
    Check(state.Reg(Gpr::Esi) == 0x401U, "LODSB advances ESI by one");
    Step(cpu, state, memory, StepStatus::Executed, "LODSW");
    Check((state.Reg(Gpr::Eax) & 0xFFFFU) == 0xB6C7U, "LODSW loads source word into AX");
    Check(state.Reg(Gpr::Esi) == 0x403U, "LODSW advances ESI by two");
    Step(cpu, state, memory, StepStatus::Executed, "LODSD");
    Check(state.Reg(Gpr::Eax) == 0xD8E9FA0BU, "LODSD loads source dword into EAX");
    Check(state.Reg(Gpr::Esi) == 0x407U, "LODSD advances ESI by four");
}

void TestRepMovsAndZeroCount() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {0xF3U, 0xA4U, 0xF2U, 0xA4U, 0xF3U, 0x66U, 0xA5U});
    const uint8_t initialSource[] = {1U, 2U, 3U, 4U};
    memory.WriteBytes(0x1200U, initialSource, sizeof(initialSource));
    const uint8_t wordSource[] = {0x10U, 0x11U, 0x20U, 0x21U};
    memory.WriteBytes(0x1600U, wordSource, sizeof(wordSource));
    CpuState state;
    state.Reset(0x1000U, 0x5FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x3000U;
    state.Reg(Gpr::Esi) = 0x200U;
    state.Reg(Gpr::Edi) = 0x400U;
    state.Reg(Gpr::Ecx) = 3U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REP MOVSB");
    uint8_t copied[3]{};
    Check(memory.ReadBytes(0x3400U, copied, sizeof(copied)), "REP MOVSB destination bytes are readable");
    Check(copied[0] == 1U && copied[1] == 2U && copied[2] == 3U,
            "REP MOVSB copies exactly ECX bytes");
    Check(state.Reg(Gpr::Ecx) == 0U && state.Reg(Gpr::Esi) == 0x203U
                    && state.Reg(Gpr::Edi) == 0x403U,
            "REP MOVSB decrements ECX and advances both indices");

    state.Reg(Gpr::Ecx) = 0U;
    state.Reg(Gpr::Esi) = 0x250U;
    state.Reg(Gpr::Edi) = 0x450U;
    state.eflags = flag::Reserved | flag::Carry | flag::Zero;
    const uint32_t flagsBefore = state.eflags;
    Step(cpu, state, memory, StepStatus::Executed, "REP MOVSB with ECX=0");
    Check(state.Reg(Gpr::Esi) == 0x250U && state.Reg(Gpr::Edi) == 0x450U,
            "zero-count REP leaves ESI and EDI unchanged");
    Check(state.eflags == flagsBefore, "zero-count REP preserves flags");
    Check(state.eip == 0x1004U, "zero-count REP advances past the instruction");

    state.Reg(Gpr::Esi) = 0x600U;
    state.Reg(Gpr::Edi) = 0x600U;
    state.Reg(Gpr::Ecx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "REP MOVSW");
    uint8_t copiedWords[4]{};
    Check(memory.ReadBytes(0x3600U, copiedWords, sizeof(copiedWords)), "REP MOVSW destination is readable");
    Check(copiedWords[0] == 0x10U && copiedWords[1] == 0x11U
                    && copiedWords[2] == 0x20U && copiedWords[3] == 0x21U,
            "REP MOVSW copies two word elements using operand-size override");
    Check(state.Reg(Gpr::Ecx) == 0U && state.Reg(Gpr::Esi) == 0x604U
                    && state.Reg(Gpr::Edi) == 0x604U,
            "REP MOVSW decrements count and advances indices by four bytes");
}

void TestRepStosAndLods() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {0xF2U, 0xAAU, 0xF3U, 0xADU});
    const uint32_t lodsValues[] = {0x11223344U, 0xAABBCCDDU};
    memory.WriteBytes(0x1300U, lodsValues, sizeof(lodsValues));
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1000U;
    state.Reg(Gpr::Eax) = 0xCAFEBABEU;
    state.Reg(Gpr::Edi) = 0x200U;
    state.Reg(Gpr::Ecx) = 3U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REPNE STOSB");
    uint8_t stores[3]{};
    Check(memory.ReadBytes(0x1200U, stores, sizeof(stores)), "REP STOSB output is readable");
    Check(stores[0] == 0xBEU && stores[1] == 0xBEU && stores[2] == 0xBEU,
            "F2-prefixed STOS repeats the accumulator store until ECX reaches zero");
    Check(state.Reg(Gpr::Edi) == 0x203U && state.Reg(Gpr::Ecx) == 0U,
            "REP STOSB advances EDI and decrements ECX");

    state.Reg(Gpr::Esi) = 0x300U;
    state.Reg(Gpr::Ecx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "REP LODSD");
    Check(state.Reg(Gpr::Eax) == lodsValues[1], "REP LODSD leaves the final loaded element in EAX");
    Check(state.Reg(Gpr::Esi) == 0x308U && state.Reg(Gpr::Ecx) == 0U,
            "REP LODSD advances ESI by eight bytes and consumes ECX");
}

void TestDirectionFlagAndSegmentOverride() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xF3U, 0xA4U,            // rep movsb, DF=1
        0x64U, 0xF3U, 0xA4U     // fs rep movsb, source override, ES destination
    });
    memory.Write8(0x1202U, 0x11U);
    memory.Write8(0x1201U, 0x22U);
    memory.Write8(0x1200U, 0x33U);
    memory.Write8(0x3100U, 0xA1U);
    memory.Write8(0x3101U, 0xA2U);
    CpuState state;
    state.Reset(0x1000U, 0x5FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x2000U;
    state.segmentBases[static_cast<size_t>(Segment::Fs)] = 0x3000U;
    state.Reg(Gpr::Esi) = 0x202U;
    state.Reg(Gpr::Edi) = 0x402U;
    state.Reg(Gpr::Ecx) = 3U;
    state.eflags |= flag::Direction;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REP MOVSB with DF=1");
    uint8_t result[3]{};
    Check(memory.ReadBytes(0x2400U, result, sizeof(result)), "DF destination is readable");
    Check(result[0] == 0x33U && result[1] == 0x22U && result[2] == 0x11U,
            "DF=1 copies bytes while decrementing from high to low addresses");
    Check(state.Reg(Gpr::Esi) == 0x1FFU && state.Reg(Gpr::Edi) == 0x3FFU,
            "DF=1 decrements ESI and EDI by ECX bytes");

    state.eflags &= ~flag::Direction;
    state.Reg(Gpr::Esi) = 0x100U;
    state.Reg(Gpr::Edi) = 0x500U;
    state.Reg(Gpr::Ecx) = 2U;
    Step(cpu, state, memory, StepStatus::Executed, "FS override REP MOVSB");
    Check(memory.ReadBytes(0x2500U, result, 2U), "FS override destination is readable");
    Check(result[0] == 0xA1U && result[1] == 0xA2U,
            "source segment override selects FS while destination remains ES");
}

void TestRepeCmpsAndRepneCmps() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {0xF3U, 0xA6U, 0xF2U, 0xA6U});
    const uint8_t left1[] = {1U, 2U, 3U};
    const uint8_t right1[] = {1U, 9U, 3U};
    const uint8_t left2[] = {5U, 6U, 7U};
    const uint8_t right2[] = {8U, 6U, 9U};
    memory.WriteBytes(0x1200U, left1, sizeof(left1));
    memory.WriteBytes(0x1300U, right1, sizeof(right1));
    memory.WriteBytes(0x1400U, left2, sizeof(left2));
    memory.WriteBytes(0x1500U, right2, sizeof(right2));

    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1000U;
    state.Reg(Gpr::Esi) = 0x200U;
    state.Reg(Gpr::Edi) = 0x300U;
    state.Reg(Gpr::Ecx) = 3U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REPE CMPSB");
    Check(state.Reg(Gpr::Ecx) == 1U && state.Reg(Gpr::Esi) == 0x202U
                    && state.Reg(Gpr::Edi) == 0x302U,
            "REPE CMPSB stops after the first mismatch");
    Check(!state.TestFlag(flag::Zero) && state.TestFlag(flag::Carry),
            "CMPS sets flags from source minus destination");

    state.Reg(Gpr::Esi) = 0x400U;
    state.Reg(Gpr::Edi) = 0x500U;
    state.Reg(Gpr::Ecx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "REPNE CMPSB");
    Check(state.Reg(Gpr::Ecx) == 1U && state.Reg(Gpr::Esi) == 0x402U
                    && state.Reg(Gpr::Edi) == 0x502U,
            "REPNE CMPSB continues on mismatch and stops on equality");
    Check(state.TestFlag(flag::Zero), "REPNE CMPSB ends with equality flags");
}

void TestRepeAndRepneScas() {
    GuestMemory memory(0x1000U, 0x3000U);
    Load(memory, 0x1000U, {0xF3U, 0xAEU, 0xF2U, 0xAEU});
    const uint8_t repeated[] = {0x55U, 0x55U, 0x66U, 0x55U};
    memory.WriteBytes(0x2200U, repeated, sizeof(repeated));
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1000U;
    state.Reg(Gpr::Eax) = 0x55U;
    state.Reg(Gpr::Edi) = 0x1200U;
    state.Reg(Gpr::Ecx) = 4U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REPE SCASB");
    Check(state.Reg(Gpr::Ecx) == 1U && state.Reg(Gpr::Edi) == 0x1203U,
            "REPE SCASB stops at the first mismatch");
    Check(!state.TestFlag(flag::Zero) && state.TestFlag(flag::Carry),
            "SCAS flags are accumulator minus ES:EDI");

    const uint8_t repneValues[] = {0x22U, 0x33U, 0x44U, 0x55U};
    memory.WriteBytes(0x2200U, repneValues, sizeof(repneValues));
    state.Reg(Gpr::Eax) = 0x44U;
    state.Reg(Gpr::Edi) = 0x1200U;
    state.Reg(Gpr::Ecx) = 4U;
    Step(cpu, state, memory, StepStatus::Executed, "REPNE SCASB");
    Check(state.Reg(Gpr::Ecx) == 1U && state.Reg(Gpr::Edi) == 0x1203U,
            "REPNE SCASB stops when accumulator equals memory");
    Check(state.TestFlag(flag::Zero), "REPNE SCASB leaves ZF set at match");
}

void TestCompareWordAndDwordForms() {
    GuestMemory memory(0x1000U, 0x4000U);
    Load(memory, 0x1000U, {0xF3U, 0x66U, 0xA7U, 0xF3U, 0xA7U, 0xF2U, 0xAFU});
    memory.Write16(0x1200U, 0x1234U);
    memory.Write16(0x1202U, 0x5678U);
    memory.Write16(0x1300U, 0x1234U);
    memory.Write16(0x1302U, 0x5678U);
    memory.Write32(0x1204U, 0xAABBCCDDU);
    memory.Write32(0x1304U, 0xAABBCCDDU);
    memory.Write32(0x1400U, 0x11111111U);
    memory.Write32(0x1404U, 0xAABBCCDDU);
    memory.Write32(0x1408U, 0x33333333U);

    CpuState state;
    state.Reset(0x1000U, 0x4FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1000U;
    state.Reg(Gpr::Esi) = 0x200U;
    state.Reg(Gpr::Edi) = 0x300U;
    state.Reg(Gpr::Ecx) = 2U;
    X86Interpreter cpu;

    Step(cpu, state, memory, StepStatus::Executed, "REPE CMPSW");
    Check(state.Reg(Gpr::Ecx) == 0U && state.Reg(Gpr::Esi) == 0x204U
                    && state.Reg(Gpr::Edi) == 0x304U && state.TestFlag(flag::Zero),
            "REPE CMPSW compares two word elements and stops at count zero");

    state.Reg(Gpr::Esi) = 0x204U;
    state.Reg(Gpr::Edi) = 0x304U;
    state.Reg(Gpr::Ecx) = 1U;
    Step(cpu, state, memory, StepStatus::Executed, "REPE CMPSD");
    Check(state.Reg(Gpr::Esi) == 0x208U && state.Reg(Gpr::Edi) == 0x308U
                    && state.Reg(Gpr::Ecx) == 0U && state.TestFlag(flag::Zero),
            "REPE CMPSD performs a 32-bit source-minus-destination comparison");

    state.Reg(Gpr::Eax) = 0xAABBCCDDU;
    state.Reg(Gpr::Edi) = 0x400U;
    state.Reg(Gpr::Ecx) = 3U;
    Step(cpu, state, memory, StepStatus::Executed, "REPNE SCASD");
    Check(state.Reg(Gpr::Edi) == 0x408U && state.Reg(Gpr::Ecx) == 1U
                    && state.TestFlag(flag::Zero),
            "REPNE SCASD scans dwords and stops when EAX equals ES:EDI");
}

void TestRepMemoryFaultCommitsOnlyCompletedIterations() {
    GuestMemory memory(0x1000U, 0x200U);
    Load(memory, 0x1000U, {0xF3U, 0xA4U});
    memory.Write8(0x1080U, 0xC1U);
    memory.Write8(0x1081U, 0xC2U);
    CpuState state;
    state.Reset(0x1000U, 0x11F0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1100U;
    state.Reg(Gpr::Esi) = 0x80U;
    state.Reg(Gpr::Edi) = 0xFFU;  // ES:EDI is the last valid byte on iteration one.
    state.Reg(Gpr::Ecx) = 2U;
    X86Interpreter cpu;

    const StepResult result = Step(cpu, state, memory, StepStatus::MemoryFault,
                                   "REP MOVSB faults on second destination");
    uint8_t copied = 0;
    Check(memory.Read8(0x11FFU, &copied) && copied == 0xC1U,
            "first completed REP iteration remains committed after later fault");
    Check(state.Reg(Gpr::Esi) == 0x81U && state.Reg(Gpr::Edi) == 0x100U
                    && state.Reg(Gpr::Ecx) == 1U,
            "faulting REP iteration does not advance indices or decrement ECX");
    Check(state.eip == 0x1000U, "REP memory fault keeps EIP at the instruction prefix");
    Check(result.instructionAddress == 0x1000U, "fault report identifies the REP instruction start");
}

void TestRepQuantumAndUnsupportedPrefix() {
    GuestMemory memory(0x1000U, 0x7000U);
    Load(memory, 0x1000U, {0xF3U, 0xA4U, 0xF3U, 0x90U});
    std::vector<uint8_t> source(1025U, 0x5AU);
    Check(memory.WriteBytes(0x1200U, source.data(), source.size()), "large REP source installed");
    CpuState state;
    state.Reset(0x1000U, 0x7FF0U);
    state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
    state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x3000U;
    state.Reg(Gpr::Esi) = 0x200U;
    state.Reg(Gpr::Edi) = 0x200U;
    state.Reg(Gpr::Ecx) = 1025U;
    X86Interpreter cpu;

    const auto yielded = Step(cpu, state, memory, StepStatus::Executed, "REP MOVSB bounded quantum");
    Check(state.eip == 0x1000U && state.Reg(Gpr::Ecx) == 1U,
            "long REP yields with EIP at the same instruction and ECX progress preserved");
    Check(yielded.message.find("yielded") != std::string::npos,
            "REP quantum yield is visible in StepResult message");
    Step(cpu, state, memory, StepStatus::Executed, "REP MOVSB resumed");
    Check(state.eip == 0x1002U && state.Reg(Gpr::Ecx) == 0U
                    && state.Reg(Gpr::Esi) == 0x601U && state.Reg(Gpr::Edi) == 0x601U,
            "re-entering the same EIP completes the remaining REP iteration");

    state.eip = 0x1002U;
    const CpuState before = state;
    Step(cpu, state, memory, StepStatus::UnsupportedInstruction,
         "REP prefix on non-string NOP");
    Check(state.eip == before.eip && state.gpr == before.gpr && state.eflags == before.eflags,
            "unsupported REP prefix does not mutate guest state");
}

}  // namespace

int main() {
    TestMovsWidthsAndSegmentBases();
    TestStosAndLodsWidths();
    TestRepMovsAndZeroCount();
    TestRepStosAndLods();
    TestDirectionFlagAndSegmentOverride();
    TestRepeCmpsAndRepneCmps();
    TestRepeAndRepneScas();
    TestCompareWordAndDwordForms();
    TestRepMemoryFaultCommitsOnlyCompletedIterations();
    TestRepQuantumAndUnsupportedPrefix();

    if (failures != 0) {
        std::cerr << failures << " Stage 3C CPU test(s) failed across " << assertions << " assertions.\n";
        return 1;
    }
    std::cout << "All Stage 3C CPU string/REP tests passed (" << assertions << " assertions).\n";
    return 0;
}
