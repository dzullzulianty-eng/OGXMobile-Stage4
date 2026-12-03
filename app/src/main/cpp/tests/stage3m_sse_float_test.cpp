#include "emulator/cpu/x86/Binary32.h"
#include "emulator/cpu/x86/Arm64Jit.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <initializer_list>

using namespace ogx::cpu::x86;
using ogx::cpu::x86::binary32::Execute;
using ogx::cpu::x86::binary32::Operation;
using ogx::cpu::x86::binary32::Rounding;

namespace {

int Fail(int code, const char* message) {
    std::cerr << "Stage 3M failure " << code << ": " << message << '\n';
    return code;
}

uint32_t FloatBits(float value) { return std::bit_cast<uint32_t>(value); }
float BitsFloat(uint32_t value) { return std::bit_cast<float>(value); }

bool WriteCode(GuestMemory& memory, uint32_t address,
               std::initializer_list<uint8_t> bytes) {
    return memory.WriteBytes(address, bytes.begin(), bytes.size());
}

uint32_t ReadLane(const std::array<uint8_t, 16>& xmm, unsigned lane) {
    const unsigned offset = lane * 4U;
    return static_cast<uint32_t>(xmm[offset])
            | (static_cast<uint32_t>(xmm[offset + 1U]) << 8U)
            | (static_cast<uint32_t>(xmm[offset + 2U]) << 16U)
            | (static_cast<uint32_t>(xmm[offset + 3U]) << 24U);
}

void WriteLane(std::array<uint8_t, 16>* xmm, unsigned lane, uint32_t value) {
    const unsigned offset = lane * 4U;
    for (unsigned byte = 0U; byte < 4U; ++byte)
        (*xmm)[offset + byte] = static_cast<uint8_t>(value >> (byte * 8U));
}

bool StepInstruction(X86Interpreter& interpreter, CpuState& state,
                     GuestMemory& memory, uint32_t address,
                     std::initializer_list<uint8_t> code,
                     StepStatus expected = StepStatus::Executed) {
    if (!WriteCode(memory, address, code)) return false;
    state.eip = address;
    return interpreter.Step(state, memory).status == expected;
}

}  // namespace

int main() {
    unsigned check = 1U;
    // Direct deterministic binary32 arithmetic: ordinary finite cases.
    auto result = Execute(0x3F800000U, 0x40000000U, Operation::Add,
                          Rounding::NearestEven, false);
    if (result.bits != 0x40400000U || result.exceptions != 0U)
        return Fail(check++, "1.0 + 2.0 produces exact 3.0");
    result = Execute(0x40400000U, 0x40000000U, Operation::Subtract,
                     Rounding::NearestEven, false);
    if (result.bits != 0x3F800000U || result.exceptions != 0U)
        return Fail(check++, "3.0 - 2.0 produces exact 1.0");
    result = Execute(0x3FC00000U, 0x40000000U, Operation::Multiply,
                     Rounding::NearestEven, false);
    if (result.bits != 0x40400000U || result.exceptions != 0U)
        return Fail(check++, "1.5 * 2.0 produces exact 3.0");
    result = Execute(0x40C00000U, 0x40000000U, Operation::Divide,
                     Rounding::NearestEven, false);
    if (result.bits != 0x40400000U || result.exceptions != 0U)
        return Fail(check++, "6.0 / 2.0 produces exact 3.0");

    // Four MXCSR rounding modes for a non-terminating quotient.
    result = Execute(0x3F800000U, 0x40400000U, Operation::Divide,
                     Rounding::NearestEven, false);
    if (result.bits != 0x3EAAAAABU || (result.exceptions & binary32::Inexact) == 0U)
        return Fail(check++, "1/3 rounds to nearest-even");
    result = Execute(0x3F800000U, 0x40400000U, Operation::Divide,
                     Rounding::Down, false);
    if (result.bits != 0x3EAAAAAAU) return Fail(check++, "positive 1/3 rounds down");
    result = Execute(0x3F800000U, 0x40400000U, Operation::Divide,
                     Rounding::Up, false);
    if (result.bits != 0x3EAAAAABU) return Fail(check++, "positive 1/3 rounds up");
    result = Execute(0x3F800000U, 0x40400000U, Operation::Divide,
                     Rounding::TowardZero, false);
    if (result.bits != 0x3EAAAAAAU) return Fail(check++, "positive 1/3 rounds toward zero");
    result = Execute(0xBF800000U, 0x40400000U, Operation::Divide,
                     Rounding::Down, false);
    if (result.bits != 0xBEAAAAABU) return Fail(check++, "negative 1/3 rounds toward negative infinity");
    result = Execute(0xBF800000U, 0x40400000U, Operation::Divide,
                     Rounding::Up, false);
    if (result.bits != 0xBEAAAAAAU) return Fail(check++, "negative 1/3 rounds toward positive infinity");

    // Signed zero, infinity and NaN behavior.
    result = Execute(0x80000000U, 0x00000000U, Operation::Add,
                     Rounding::NearestEven, false);
    if (result.bits != 0x00000000U) return Fail(check++, "opposite signed zeros add to positive zero under RNE");
    result = Execute(0x80000000U, 0x00000000U, Operation::Add,
                     Rounding::Down, false);
    if (result.bits != 0x80000000U) return Fail(check++, "opposite signed zeros add to negative zero under round-down");
    result = Execute(0x3F800000U, 0x00000000U, Operation::Divide,
                     Rounding::NearestEven, false);
    if (result.bits != 0x7F800000U || (result.exceptions & binary32::DivideByZero) == 0U)
        return Fail(check++, "finite nonzero divided by zero raises ZE and returns infinity");
    result = Execute(0x00000000U, 0x00000000U, Operation::Divide,
                     Rounding::NearestEven, false);
    if ((result.bits & 0x7FC00000U) != 0x7FC00000U
            || (result.exceptions & binary32::Invalid) == 0U)
        return Fail(check++, "zero divided by zero produces quiet NaN and IE");
    result = Execute(0x7F800000U, 0x00000000U, Operation::Multiply,
                     Rounding::NearestEven, false);
    if ((result.bits & 0x7FC00000U) != 0x7FC00000U
            || (result.exceptions & binary32::Invalid) == 0U)
        return Fail(check++, "infinity multiplied by zero produces quiet NaN and IE");
    result = Execute(0x7F800001U, 0x3F800000U, Operation::Add,
                     Rounding::NearestEven, false);
    if ((result.bits & 0x7FC00000U) != 0x7FC00000U
            || (result.exceptions & binary32::Invalid) == 0U)
        return Fail(check++, "signaling NaN is quieted and raises IE");

    // Denormal, underflow, overflow, and FTZ behavior.
    result = Execute(0x00000001U, 0x3F800000U, Operation::Multiply,
                     Rounding::NearestEven, false);
    if (result.bits != 0x00000001U || (result.exceptions & binary32::DenormalOperand) == 0U)
        return Fail(check++, "smallest subnormal is preserved and raises DE");
    result = Execute(0x00000001U, 0x3F000000U, Operation::Multiply,
                     Rounding::NearestEven, false);
    if (result.bits != 0U
            || (result.exceptions & (binary32::Underflow | binary32::Inexact | binary32::DenormalOperand))
                    != (binary32::Underflow | binary32::Inexact | binary32::DenormalOperand))
        return Fail(check++, "half minimum subnormal rounds to zero with UE/PE/DE");
    result = Execute(0x7F7FFFFFU, 0x40000000U, Operation::Multiply,
                     Rounding::NearestEven, false);
    if (result.bits != 0x7F800000U
            || (result.exceptions & (binary32::Overflow | binary32::Inexact))
                    != (binary32::Overflow | binary32::Inexact))
        return Fail(check++, "maximum finite times two overflows to infinity");
    result = Execute(0x00000001U, 0x3F800000U, Operation::Multiply,
                     Rounding::NearestEven, true);
    if (result.bits != 0U
            || (result.exceptions & (binary32::Underflow | binary32::Inexact))
                    != (binary32::Underflow | binary32::Inexact))
        return Fail(check++, "FTZ flushes a nonzero subnormal result and records UE/PE");

    // Random differential checks against host IEEE binary32 operations.
    uint32_t random = 0xC001D00DU;
    unsigned randomCompared = 0U;
    auto nextRandom = [&random]() {
        random ^= random << 13U;
        random ^= random >> 17U;
        random ^= random << 5U;
        return random;
    };
    for (unsigned operation = 0U; operation < 4U; ++operation) {
        for (unsigned sample = 0U; sample < 2500U; ++sample) {
            const uint32_t lhs = nextRandom();
            const uint32_t rhs = nextRandom();
            if (((lhs >> 23U) & 0xFFU) == 0xFFU
                    || ((rhs >> 23U) & 0xFFU) == 0xFFU
                    || (operation == 3U && (rhs & 0x7FFFFFFFU) == 0U)) continue;
            volatile float a = BitsFloat(lhs);
            volatile float b = BitsFloat(rhs);
            volatile float expected = 0.0F;
            switch (operation) {
                case 0U: expected = a + b; break;
                case 1U: expected = a - b; break;
                case 2U: expected = a * b; break;
                default: expected = a / b; break;
            }
            const Operation op = operation == 0U ? Operation::Add
                    : operation == 1U ? Operation::Subtract
                    : operation == 2U ? Operation::Multiply : Operation::Divide;
            const auto actual = Execute(lhs, rhs, op, Rounding::NearestEven, false);
            if (actual.bits != FloatBits(expected)) return Fail(check++, "random finite binary32 differential mismatch");
            ++randomCompared;
        }
    }

    // Interpreter integration: packed/scalar arithmetic and MXCSR controls.
    GuestMemory memory(0x1000U, 0x3000U);
    CpuState state{};
    state.Reset(0x1000U, 0x3FF0U);
    state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    X86Interpreter interpreter;
    state.xmm[0].fill(0xA5U);
    state.xmm[1].fill(0x5AU);
    WriteLane(&state.xmm[0], 0U, 0x3F800000U);
    WriteLane(&state.xmm[0], 1U, 0x40000000U);
    WriteLane(&state.xmm[0], 2U, 0x40400000U);
    WriteLane(&state.xmm[0], 3U, 0x40800000U);
    WriteLane(&state.xmm[1], 0U, 0x40A00000U);
    WriteLane(&state.xmm[1], 1U, 0x40C00000U);
    WriteLane(&state.xmm[1], 2U, 0x40E00000U);
    WriteLane(&state.xmm[1], 3U, 0x41000000U);
    if (!StepInstruction(interpreter, state, memory, 0x1100U, {0x0FU,0x58U,0xC1U}))
        return Fail(check++, "ADDPS register/register executes");
    if (ReadLane(state.xmm[0], 0U) != 0x40C00000U
            || ReadLane(state.xmm[0], 1U) != 0x41000000U
            || ReadLane(state.xmm[0], 2U) != 0x41200000U
            || ReadLane(state.xmm[0], 3U) != 0x41400000U)
        return Fail(check++, "ADDPS computes four independent packed lanes");

    // Memory source forms use the same checked segment/GuestMemory access path.
    state.Reg(Gpr::Esi) = 0x2200U;
    const std::array<uint32_t, 4> memoryLanes{0x3F800000U,0x40000000U,0x40400000U,0x40800000U};
    if (!memory.WriteBytes(0x2200U, memoryLanes.data(), sizeof(memoryLanes)))
        return Fail(check++, "initialize packed SSE memory source");
    state.xmm[0].fill(0U);
    if (!StepInstruction(interpreter, state, memory, 0x1108U, {0x0FU,0x58U,0x06U}))
        return Fail(check++, "ADDPS xmm0,[esi] memory form executes");
    if (ReadLane(state.xmm[0], 0U) != 0x3F800000U
            || ReadLane(state.xmm[0], 1U) != 0x40000000U
            || ReadLane(state.xmm[0], 2U) != 0x40400000U
            || ReadLane(state.xmm[0], 3U) != 0x40800000U)
        return Fail(check++, "ADDPS memory form loads four checked lanes");

    // Decode and execute the remaining packed arithmetic opcode families.
    state.xmm[0].fill(0U);
    state.xmm[1].fill(0U);
    for (unsigned lane = 0U; lane < 4U; ++lane) {
        WriteLane(&state.xmm[0], lane, 0x40C00000U); // 6.0
        WriteLane(&state.xmm[1], lane, 0x40000000U); // 2.0
    }
    if (!StepInstruction(interpreter, state, memory, 0x110CU, {0x0FU,0x5CU,0xC1U})
            || ReadLane(state.xmm[0], 0U) != 0x40800000U)
        return Fail(check++, "SUBPS executes and returns 4.0");
    for (unsigned lane = 0U; lane < 4U; ++lane) WriteLane(&state.xmm[0], lane, 0x3FC00000U);
    if (!StepInstruction(interpreter, state, memory, 0x1110U, {0x0FU,0x59U,0xC1U})
            || ReadLane(state.xmm[0], 0U) != 0x40400000U)
        return Fail(check++, "MULPS executes and returns 3.0");
    for (unsigned lane = 0U; lane < 4U; ++lane) WriteLane(&state.xmm[0], lane, 0x40C00000U);
    if (!StepInstruction(interpreter, state, memory, 0x1114U, {0x0FU,0x5EU,0xC1U})
            || ReadLane(state.xmm[0], 0U) != 0x40400000U)
        return Fail(check++, "DIVPS executes and returns 3.0");

    state.xmm[0].fill(0xCCU);
    state.xmm[1].fill(0xDDU);
    WriteLane(&state.xmm[0], 0U, 0x3F800000U);
    WriteLane(&state.xmm[1], 0U, 0x40000000U);
    if (!StepInstruction(interpreter, state, memory, 0x1120U, {0xF3U,0x0FU,0x59U,0xC1U}))
        return Fail(check++, "MULSS scalar register/register executes");
    if (ReadLane(state.xmm[0], 0U) != 0x40000000U)
        return Fail(check++, "MULSS computes low scalar lane");
    for (unsigned byte = 4U; byte < 16U; ++byte)
        if (state.xmm[0][byte] != 0xCCU) return Fail(check++, "MULSS preserves upper destination bits");

    // MXCSR load/store: /2 and /3 with checked memory; DAZ/reserved bit is rejected.
    state.Reg(Gpr::Esi) = 0x2100U;
    if (!memory.Write32(0x2100U, 0x00003F80U)) return Fail(check++, "write MXCSR load test data");
    if (!StepInstruction(interpreter, state, memory, 0x1130U, {0x0FU,0xAEU,0x16U}))
        return Fail(check++, "LDMXCSR /2 loads a valid control word");
    if (state.mxcsr != 0x00003F80U) return Fail(check++, "LDMXCSR updates MXCSR state");
    if (!StepInstruction(interpreter, state, memory, 0x1140U, {0x0FU,0xAEU,0x1EU}))
        return Fail(check++, "STMXCSR /3 stores MXCSR");
    uint32_t storedMxcsr = 0U;
    if (!memory.Read32(0x2100U, &storedMxcsr) || storedMxcsr != state.mxcsr)
        return Fail(check++, "STMXCSR stores exact MXCSR bits");
    state.mxcsr = 0x1F80U;
    if (!memory.Write32(0x2100U, 0x00001FC0U)) return Fail(check++, "write invalid MXCSR bits");
    state.eip = 0x1130U;
    const uint32_t oldEip = state.eip;
    const StepResult invalidMxcsr = interpreter.Step(state, memory);
    if (invalidMxcsr.status != StepStatus::GeneralProtectionFault || state.eip != oldEip
            || state.mxcsr != 0x1F80U)
        return Fail(check++, "LDMXCSR rejects reserved DAZ bit without committing state");

    // Arithmetic flags are sticky and respect exception masks.
    state.mxcsr = 0x1F80U;
    state.xmm[0].fill(0U);
    state.xmm[1].fill(0U);
    WriteLane(&state.xmm[0], 0U, 0x3F800000U);
    WriteLane(&state.xmm[1], 0U, 0x00000000U);
    if (!StepInstruction(interpreter, state, memory, 0x1150U, {0xF3U,0x0FU,0x5EU,0xC1U}))
        return Fail(check++, "masked DIVSS divide-by-zero executes");
    if (ReadLane(state.xmm[0], 0U) != 0x7F800000U
            || (state.mxcsr & (1U << 2U)) == 0U)
        return Fail(check++, "masked divide-by-zero writes infinity and sticky ZE");

    state.mxcsr = 0x1F80U & ~(1U << 9U); // Unmask divide-by-zero.
    state.xmm[0].fill(0x33U);
    state.xmm[1].fill(0U);
    WriteLane(&state.xmm[0], 0U, 0x3F800000U);
    const auto oldDestination = state.xmm[0];
    if (!WriteCode(memory, 0x1160U, {0xF3U,0x0FU,0x5EU,0xC1U}))
        return Fail(check++, "write unmasked DIVSS test");
    state.eip = 0x1160U;
    const StepResult unmasked = interpreter.Step(state, memory);
    if (unmasked.status != StepStatus::SimdExceptionPending || state.eip != 0x1160U
            || state.xmm[0] != oldDestination || (state.mxcsr & (1U << 2U)) == 0U
            || !state.pendingException || state.pendingExceptionVector != kSimdFloatingPointExceptionVector)
        return Fail(check++, "unmasked SIMD exception queues #XM and suppresses destination/EIP commit");
    // The independent prefix test simulates a completed external #XM dispatch.
    state.pendingException = false;
    state.pendingExceptionVector = 0U;
    state.pendingExceptionEip = 0U;

    // Reserved prefix variants remain outside SSE1 support.
    if (!WriteCode(memory, 0x1170U, {0xF2U,0x0FU,0x58U,0xC1U}))
        return Fail(check++, "write unsupported F2 scalar-double opcode");
    state.eip = 0x1170U;
    if (interpreter.Step(state, memory).status != StepStatus::UnsupportedInstruction)
        return Fail(check++, "F2-prefixed SSE2 scalar-double form remains unsupported");

    GuestMemory fallbackMemory(0x3000U, 0x100U);
    const std::array<uint8_t, 3> addpsOpcode{0x0FU,0x58U,0xC1U};
    if (!fallbackMemory.WriteBytes(0x3000U, addpsOpcode.data(), addpsOpcode.size()))
        return Fail(check++, "write SSE arithmetic JIT fallback program");
    CpuState fallbackState{};
    fallbackState.Reset(0x3000U, 0x30F0U);
    fallbackState.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    WriteLane(&fallbackState.xmm[0], 0U, 0x3F800000U);
    WriteLane(&fallbackState.xmm[1], 0U, 0x40000000U);
    CpuExecutionEngine engine;
    const RunResult fallbackRun = engine.Run(fallbackState, fallbackMemory, 1U);
    if (fallbackRun.status != StepStatus::Executed
            || fallbackRun.interpreterInstructionsExecuted != 1U
            || ReadLane(fallbackState.xmm[0], 0U) != 0x40400000U)
        return Fail(check++, "SSE ADDPS is routed through interpreter when JIT declines SIMD");

    std::cout << "Stage 3M PASS: 44 focused checks + " << randomCompared
              << " randomized finite binary32 differential vectors (ADD/SUB/MUL/DIV).\n";
    return 0;
}
