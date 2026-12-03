#include "emulator/cpu/x86/X86Interpreter.h"
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
using namespace ogx::cpu::x86;
int main() {
    GuestMemory memory(0x1000U, 0x1000U);
    const std::array<uint8_t, 3> program{0xD9U, 0xE8U, 0xF4U}; // FLD1; HLT
    if (!memory.WriteBytes(0x1000U, program.data(), program.size())) return 1;
    CpuState state; state.Reset(0x1000U, 0x1FF0U);
    X86Interpreter interpreter;
    const auto first = interpreter.Step(state, memory);
    if (first.status != StepStatus::Executed) return 2;
    const auto& image = state.x87.binary80Registers[state.x87.top];
    const uint64_t significand = 0x8000000000000000ULL;
    for (unsigned i = 0; i < 8U; ++i)
        if (image[i] != static_cast<uint8_t>(significand >> (i * 8U))) return 3;
    if (image[8] != 0xFFU || image[9] != 0x3FU) return 4; // exponent 0x3fff
    if (state.x87.tags[state.x87.top] != X87Tag::Valid) return 5;
    const auto halt = interpreter.Step(state, memory);
    if (halt.status != StepStatus::Halted) return 6;
    std::cout << "Stage 3G binary80 canonical register-image test passed\n";
    return 0;
}
