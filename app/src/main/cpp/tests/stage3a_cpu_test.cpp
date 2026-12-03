#include "emulator/cpu/x86/CpuState.h"
#include "emulator/cpu/x86/GuestMemory.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <string>

using ogx::cpu::x86::CpuState;
using ogx::cpu::x86::GuestMemory;
using ogx::cpu::x86::Gpr;
using ogx::cpu::x86::StepStatus;
using ogx::cpu::x86::X86Interpreter;

namespace {
int failures = 0;

void Check(bool condition, const std::string& name) {
    if (condition) {
        std::cout << "[PASS] " << name << '\n';
    } else {
        std::cerr << "[FAIL] " << name << '\n';
        ++failures;
    }
}

void Load(GuestMemory& memory, uint32_t address, std::initializer_list<uint8_t> bytes) {
    for (uint8_t byte : bytes) {
        if (!memory.Write8(address++, byte)) {
            std::cerr << "Test setup failed while writing guest code.\n";
            std::exit(2);
        }
    }
}

bool StepOk(const X86Interpreter& cpu, CpuState& state, GuestMemory& memory) {
    return cpu.Step(state, memory).status == StepStatus::Executed;
}

void TestMovImmediateAndArithmetic() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {0xB8U, 0xFFU, 0xFFU, 0xFFU, 0x7FU,  // mov eax,7fffffff
                           0x05U, 0x01U, 0x00U, 0x00U, 0x00U}); // add eax,1
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "MOV r32, imm32 executes");
    Check(state.Reg(Gpr::Eax) == 0x7FFFFFFFU, "MOV immediate writes EAX");
    Check(StepOk(cpu, state, memory), "ADD accumulator immediate executes");
    Check(state.Reg(Gpr::Eax) == 0x80000000U, "ADD result is 32-bit wrapped value");
    Check(state.TestFlag(ogx::cpu::x86::flag::Overflow), "ADD sets signed overflow");
    Check(state.TestFlag(ogx::cpu::x86::flag::Sign), "ADD sets sign flag");
    Check(!state.TestFlag(ogx::cpu::x86::flag::Carry), "ADD leaves carry clear for 7fffffff + 1");
}

void TestHighByteAndOperandOverride() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {0xB8U, 0x00U, 0x00U, 0xCDU, 0xABU, // mov eax,abcd0000
                           0xB4U, 0x7FU,                       // mov ah,7f
                           0x66U, 0xB8U, 0x34U, 0x12U,         // mov ax,1234
                           0x66U, 0x05U, 0x01U, 0x00U});       // add ax,1
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "MOV EAX immediate executes");
    Check(StepOk(cpu, state, memory), "MOV AH immediate executes");
    Check(state.Reg(Gpr::Eax) == 0xABCD7F00U, "8-bit high register mapping is correct");
    Check(StepOk(cpu, state, memory), "Operand-size override MOV AX executes");
    Check(state.Reg(Gpr::Eax) == 0xABCD1234U, "16-bit write preserves upper register half");
    Check(StepOk(cpu, state, memory), "Operand-size override ADD executes");
    Check(state.Reg(Gpr::Eax) == 0xABCD1235U, "16-bit ADD updates low half only");
}

void TestModRmSibLoadStoreAndLea() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {
        0xC7U, 0x44U, 0x8BU, 0x08U, 0x78U, 0x56U, 0x34U, 0x12U, // mov [ebx+ecx*4+8],12345678
        0x8BU, 0x44U, 0x8BU, 0x08U,                               // mov eax,[ebx+ecx*4+8]
        0x8DU, 0x54U, 0x8BU, 0x10U                                // lea edx,[ebx+ecx*4+16]
    });
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    state.Reg(Gpr::Ebx) = 0x2000U;
    state.Reg(Gpr::Ecx) = 2U;
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "C7 writes an immediate through SIB addressing");
    uint32_t stored = 0;
    Check(memory.Read32(0x2010U, &stored) && stored == 0x12345678U, "SIB base + scaled index + displacement computes address");
    Check(StepOk(cpu, state, memory), "8B reads through SIB addressing");
    Check(state.Reg(Gpr::Eax) == 0x12345678U, "SIB load returns stored data");
    state.segmentLimits[static_cast<size_t>(ogx::cpu::x86::Segment::Ds)] = 0x10U;
    Check(StepOk(cpu, state, memory), "LEA computes SIB effective offset without segment access checks");
    Check(state.Reg(Gpr::Edx) == 0x2018U, "LEA returns offset without reading memory");
}

void TestStackCallAndReturn() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {0x68U, 0x34U, 0x12U, 0x00U, 0x00U, // push 1234
                           0x5BU,                               // pop ebx
                           0xE8U, 0x01U, 0x00U, 0x00U, 0x00U, // call 100c
                           0x90U,                               // return address 100b
                           0xC3U});                             // ret at 100c
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "PUSH imm32 executes");
    Check(StepOk(cpu, state, memory), "POP EBX executes");
    Check(state.Reg(Gpr::Ebx) == 0x1234U, "PUSH/POP preserve stack value");
    Check(StepOk(cpu, state, memory), "Relative CALL executes");
    Check(state.eip == 0x100CU, "CALL branches to target");
    Check(StepOk(cpu, state, memory), "RET executes");
    Check(state.eip == 0x100BU, "RET restores return address");
    Check(state.Reg(Gpr::Esp) == 0x8FF0U, "CALL/RET restore stack pointer");
    Check(StepOk(cpu, state, memory), "Instruction resumes after return");
}

void TestConditionalBranchAndFlags() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {0xB8U, 0U, 0U, 0U, 0U,             // mov eax,0
                           0x3DU, 0U, 0U, 0U, 0U,             // cmp eax,0
                           0x74U, 0x05U,                       // jz +5
                           0xBBU, 0x11U, 0U, 0U, 0U,           // mov ebx,11 (skipped)
                           0xBBU, 0x22U, 0U, 0U, 0U});         // mov ebx,22
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "Branch test MOV executes");
    Check(StepOk(cpu, state, memory), "CMP accumulator immediate executes");
    Check(state.TestFlag(ogx::cpu::x86::flag::Zero), "CMP sets zero flag when operands match");
    Check(StepOk(cpu, state, memory), "Short JZ executes");
    Check(state.eip == 0x1011U, "Short JZ target is computed from next instruction");
    Check(StepOk(cpu, state, memory), "Instruction at taken branch target executes");
    Check(state.Reg(Gpr::Ebx) == 0x22U, "Conditional branch skips fall-through code");
}


void TestMoffsAndSegmentBase() {
    GuestMemory memory(0x1000U, 0x8000U);
    Load(memory, 0x1000U, {
        0x66U, 0xA1U, 0x00U, 0x20U, 0x00U, 0x00U, // mov ax,[ds:00002000] (addr-size remains 32)
        0xA3U, 0x04U, 0x20U, 0x00U, 0x00U          // mov [ds:00002004],eax
    });
    Check(memory.Write16(0x2100U, 0xBEEFU), "Segment-base test data is initialized");
    CpuState state;
    state.Reset(0x1000U, 0x8FF0U);
    state.Reg(Gpr::Eax) = 0xDEAD1234U;
    state.segmentBases[static_cast<size_t>(ogx::cpu::x86::Segment::Ds)] = 0x100U;
    X86Interpreter cpu;
    Check(StepOk(cpu, state, memory), "Operand-size override moffs MOV uses 32-bit address");
    Check(state.Reg(Gpr::Eax) == 0xDEADBEEFU, "Moffs load applies DS base and preserves upper EAX half");
    Check(StepOk(cpu, state, memory), "Moffs store executes");
    uint32_t stored = 0;
    Check(memory.Read32(0x2104U, &stored) && stored == 0xDEADBEEFU,
            "Moffs store applies segment base and writes little-endian dword");
}

void TestMemoryFaultAndUnsupportedOpcode() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {0x8BU, 0x05U, 0xFFU, 0x10U, 0U, 0U}); // mov eax,[10ff]
    CpuState state;
    state.Reset(0x1000U, 0x1080U);
    X86Interpreter cpu;
    const auto fault = cpu.Step(state, memory);
    Check(fault.status == StepStatus::MemoryFault, "Out-of-range guest data read returns memory fault");
    Check(state.eip == 0x1000U, "Faulting instruction does not advance EIP");

    Load(memory, 0x1020U, {0x0FU, 0x31U}); // RDTSC is intentionally not implemented yet.
    state.Reset(0x1020U, 0x1080U);
    const auto unsupported = cpu.Step(state, memory);
    Check(unsupported.status == StepStatus::UnsupportedInstruction, "Unimplemented opcode is reported explicitly");
    Check(state.eip == 0x1020U, "Unsupported instruction leaves EIP unchanged");
}

void TestHaltAndGuestMemoryBounds() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {0xF4U});
    CpuState state;
    state.Reset(0x1000U, 0x1080U);
    X86Interpreter cpu;
    const auto result = cpu.Step(state, memory);
    Check(result.status == StepStatus::Halted && state.halted, "HLT marks CPU halted");
    Check(cpu.Step(state, memory).status == StepStatus::Halted, "A halted CPU remains halted until reset/interrupt handling");
    Check(!memory.Contains(0x10FFU, 2U), "Guest memory range check rejects cross-boundary access");
}

}  // namespace

int main() {
    TestMovImmediateAndArithmetic();
    TestHighByteAndOperandOverride();
    TestModRmSibLoadStoreAndLea();
    TestStackCallAndReturn();
    TestConditionalBranchAndFlags();
    TestMoffsAndSegmentBase();
    TestMemoryFaultAndUnsupportedOpcode();
    TestHaltAndGuestMemoryBounds();
    if (failures != 0) {
        std::cerr << failures << " Stage 3A CPU test(s) failed.\n";
        return 1;
    }
    std::cout << "All Stage 3A CPU interpreter tests passed.\n";
    return 0;
}
