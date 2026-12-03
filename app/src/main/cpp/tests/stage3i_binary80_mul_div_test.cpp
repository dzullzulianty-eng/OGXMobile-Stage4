#include "emulator/cpu/x86/Binary80.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace ogx::cpu::x86;
using namespace ogx::cpu::x86::binary80;

namespace {

constexpr uint64_t kIntegerBit = UINT64_C(0x8000000000000000);

Value Make(uint64_t significand, uint16_t exponent, bool negative = false) {
    return Value{significand,
                 static_cast<uint16_t>(exponent | (negative ? 0x8000U : 0U))};
}

bool Equal(Value lhs, Value rhs) {
    return lhs.significand == rhs.significand
            && lhs.signExponent == rhs.signExponent;
}

int Fail(int code, const char* message) {
    std::cerr << "Stage 3I failure " << code << ": " << message << '\n';
    return code;
}

bool RunProgram(const std::array<uint8_t, 64>& program, size_t size,
                CpuState* state, GuestMemory* memory) {
    if (!memory->WriteBytes(0x1000U, program.data(), size)) return false;
    state->Reset(0x1000U, 0x1FF0U);
    X86Interpreter interpreter;
    for (unsigned step = 0U; step < 32U; ++step) {
        const StepResult result = interpreter.Step(*state, *memory);
        if (result.status == StepStatus::Halted) return true;
        if (result.status != StepStatus::Executed) return false;
    }
    return false;
}

Value St0(const CpuState& state) {
    const auto& bytes = state.x87.binary80Registers[state.x87.top];
    return Value::FromBytes(bytes.data());
}

}  // namespace

int main() {
    const Value zero = Make(0U, 0U);
    const Value negativeZero = Make(0U, 0U, true);
    const Value one = Make(kIntegerBit, 0x3FFFU);
    const Value two = Make(kIntegerBit, 0x4000U);
    const Value three = Make(UINT64_C(0xC000000000000000), 0x4000U);
    const Value oneAndHalf = Make(UINT64_C(0xC000000000000000), 0x3FFFU);
    const Value half = Make(kIntegerBit, 0x3FFEU);
    const Value infinity = Make(kIntegerBit, 0x7FFFU);
    const Value maxFinite = Make(UINT64_MAX, 0x7FFEU);
    const Value minSubnormal = Make(1U, 0U);
    const Value qnan = Make(UINT64_C(0xC123000000000001), 0x7FFFU);
    const Value snan = Make(UINT64_C(0x8123000000000001), 0x7FFFU);

    // Exact finite multiplication and normalization.
    auto result = Multiply(one, one);
    if (!Equal(result.value, one) || result.exceptions != ExceptionNone)
        return Fail(1, "1 * 1 exact binary80 result");
    result = Multiply(oneAndHalf, oneAndHalf);
    if (!Equal(result.value, Make(UINT64_C(0x9000000000000000), 0x4000U)))
        return Fail(2, "1.5 * 1.5 normalization and exact result");
    result = Multiply(one, Make(kIntegerBit, 0x3FFFU, true));
    if (!Equal(result.value, Make(kIntegerBit, 0x3FFFU, true)))
        return Fail(3, "multiplication sign XOR");
    result = Multiply(negativeZero, one);
    if (!Equal(result.value, negativeZero)) return Fail(4, "signed zero multiplication");

    // Exact quotient, non-terminating quotient, and division by zero.
    result = Divide(one, two);
    if (!Equal(result.value, half) || result.exceptions != ExceptionNone)
        return Fail(5, "1 / 2 exact binary80 result");
    result = Divide(one, three);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAAAAAAAAAAAB), 0x3FFD))
            || (result.exceptions & Inexact) == 0U)
        return Fail(6, "1 / 3 correctly rounded 64-bit quotient");
    result = Divide(one, zero);
    if (!Equal(result.value, infinity) || result.exceptions != DivideByZero)
        return Fail(7, "finite nonzero divided by zero raises ZE");
    result = Divide(negativeZero, one);
    if (!Equal(result.value, negativeZero)) return Fail(8, "signed zero quotient");

    // All four rounding controls and x87 precision control widths.
    const Value halfway24 = Make(kIntegerBit | (UINT64_C(1) << 39U), 0x3FFFU);
    result = Multiply(one, halfway24, Rounding::NearestEven, 24U);
    if (!Equal(result.value, one) || (result.exceptions & Inexact) == 0U)
        return Fail(9, "24-bit nearest-even tie rounds to even");
    result = Multiply(one, halfway24, Rounding::Up, 24U);
    if (!Equal(result.value, Make(kIntegerBit | (UINT64_C(1) << 40U), 0x3FFFU))
            || !result.roundedUp)
        return Fail(10, "24-bit round toward positive infinity");
    result = Multiply(one, halfway24, Rounding::TowardZero, 24U);
    if (!Equal(result.value, one)) return Fail(11, "24-bit truncation mode");
    result = Multiply(one, halfway24, Rounding::Down, 24U);
    if (!Equal(result.value, one)) return Fail(12, "positive value rounds down");
    result = Multiply(Make(kIntegerBit, 0x3FFFU, true), halfway24,
                      Rounding::Down, 24U);
    if (!Equal(result.value, Make(kIntegerBit | (UINT64_C(1) << 40U), 0x3FFFU, true)))
        return Fail(39, "negative value rounds toward negative infinity");
    result = Multiply(Make(kIntegerBit, 0x3FFFU, true), halfway24,
                      Rounding::TowardZero, 24U);
    if (!Equal(result.value, Make(kIntegerBit, 0x3FFFU, true)))
        return Fail(40, "negative value rounds toward zero without increment");

    const Value halfway53 = Make(kIntegerBit | (UINT64_C(1) << 10U), 0x3FFFU);
    result = Multiply(one, halfway53, Rounding::NearestEven, 53U);
    if (!Equal(result.value, one) || (result.exceptions & Inexact) == 0U)
        return Fail(13, "53-bit nearest-even tie rounds to even");
    result = Multiply(one, halfway53, Rounding::Up, 53U);
    if (!Equal(result.value, Make(kIntegerBit | (UINT64_C(1) << 11U), 0x3FFFU)))
        return Fail(14, "53-bit precision-control rounding");

    const Value adjacent = Make(kIntegerBit + 1U, 0x3FFFU);
    result = Multiply(adjacent, adjacent, Rounding::NearestEven, 64U);
    if (!Equal(result.value, Make(kIntegerBit + 2U, 0x3FFFU))
            || (result.exceptions & Inexact) == 0U)
        return Fail(15, "64-bit precision retains exact product bits and rounds remainder");

    result = Divide(one, three, Rounding::Down, 24U);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAA0000000000), 0x3FFD))
            || (result.exceptions & Inexact) == 0U)
        return Fail(16, "division obeys 24-bit round-down control");
    result = Divide(one, three, Rounding::Up, 24U);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAB0000000000), 0x3FFD)))
        return Fail(17, "division obeys 24-bit round-up control");
    result = Divide(one, three, Rounding::NearestEven, 53U);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAAAAAAAAA800), 0x3FFD)))
        return Fail(59, "division obeys 53-bit precision control");
    result = Divide(Make(kIntegerBit, 0x3FFFU, true), three, Rounding::Down, 24U);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAB0000000000), 0xBFFD)))
        return Fail(60, "negative division rounds toward negative infinity");
    result = Divide(Make(kIntegerBit, 0x3FFFU, true), three, Rounding::TowardZero, 24U);
    if (!Equal(result.value, Make(UINT64_C(0xAAAAAA0000000000), 0xBFFD)))
        return Fail(61, "negative division rounds toward zero");

    // NaNs, infinities, invalid combinations, and unsupported encodings.
    result = Multiply(qnan, one);
    if (Classify(result.value) != Class::QuietNaN || result.exceptions != ExceptionNone)
        return Fail(18, "quiet NaN propagates without invalid");
    result = Multiply(snan, one);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(19, "signaling NaN is quieted and raises invalid");
    result = Multiply(zero, infinity);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(20, "zero multiplied by infinity is invalid");
    result = Divide(infinity, infinity);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(21, "infinity divided by infinity is invalid");
    result = Divide(zero, zero);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(22, "zero divided by zero is invalid");
    result = Divide(one, infinity);
    if (!Equal(result.value, zero)) return Fail(23, "finite divided by infinity is signed zero");
    result = Multiply(infinity, minSubnormal);
    if (Classify(result.value) != Class::Infinity
            || (result.exceptions & DenormalOperand) == 0U)
        return Fail(64, "denormal input records DE on infinity multiplication path");
    result = Divide(infinity, minSubnormal);
    if (Classify(result.value) != Class::Infinity
            || (result.exceptions & DenormalOperand) == 0U)
        return Fail(65, "denormal input records DE on infinity division path");
    result = Multiply(Make(UINT64_C(0x4000000000000000), 1U), one);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(24, "unnormal operand is rejected deterministically");

    // Denormals, pseudo-denormals, overflow and underflow.
    result = Multiply(minSubnormal, one);
    if (!Equal(result.value, minSubnormal)
            || (result.exceptions & DenormalOperand) == 0U)
        return Fail(25, "smallest subnormal is preserved and raises DE");
    result = Multiply(Make(kIntegerBit, 0U), one);
    if (!Equal(result.value, Make(kIntegerBit, 1U))
            || (result.exceptions & DenormalOperand) == 0U)
        return Fail(26, "pseudo-denormal is treated as denormal input");
    result = Multiply(maxFinite, two);
    if (Classify(result.value) != Class::Infinity
            || (result.exceptions & (Overflow | Inexact)) != (Overflow | Inexact))
        return Fail(27, "multiplication overflow to infinity");
    result = Multiply(maxFinite, two, Rounding::TowardZero);
    if (!Equal(result.value, maxFinite) || (result.exceptions & Overflow) == 0U)
        return Fail(28, "directed overflow saturates to maximum finite");
    result = Multiply(minSubnormal, minSubnormal);
    if (!Equal(result.value, zero)
            || (result.exceptions & (Underflow | Inexact | DenormalOperand))
                    != (Underflow | Inexact | DenormalOperand))
        return Fail(29, "tiny product underflows to zero with sticky exceptions");
    result = Multiply(minSubnormal, minSubnormal, Rounding::Up);
    if (!Equal(result.value, minSubnormal) || (result.exceptions & Underflow) == 0U)
        return Fail(30, "directed underflow rounds away from zero");
    result = Divide(maxFinite, minSubnormal);
    if (Classify(result.value) != Class::Infinity
            || (result.exceptions & (Overflow | Inexact | DenormalOperand))
                    != (Overflow | Inexact | DenormalOperand))
        return Fail(62, "division overflow from a denormal divisor");
    result = Divide(minSubnormal, maxFinite);
    if (!Equal(result.value, zero)
            || (result.exceptions & (Underflow | Inexact | DenormalOperand))
                    != (Underflow | Inexact | DenormalOperand))
        return Fail(63, "division underflow from a denormal numerator");

    // x87 interpreter integration: FMUL ST(0),ST(1).
    GuestMemory memory(0x1000U, 0x1000U);
    std::array<uint8_t, 64> program{};
    const std::array<uint8_t, 11> fmulProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xD8U, 0xC9U, 0xF4U
    };
    std::copy(fmulProgram.begin(), fmulProgram.end(), program.begin());
    CpuState state;
    if (!RunProgram(program, fmulProgram.size(), &state, &memory)
            || !Equal(St0(state), two))
        return Fail(31, "interpreter executes register FMUL through Binary80");

    // FMULP ST(1),ST(0) commits the destination before popping TOP.
    const std::array<uint8_t, 11> fmulpProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xDEU, 0xC9U, 0xF4U
    };
    program.fill(0U);
    std::copy(fmulpProgram.begin(), fmulpProgram.end(), program.begin());
    if (!RunProgram(program, fmulpProgram.size(), &state, &memory)
            || !Equal(St0(state), two) || state.x87.top != 6U)
        return Fail(32, "interpreter executes FMULP and updates TOP");

    // FDIV and FDIVR register forms use their documented operand order.
    const std::array<uint8_t, 11> fdivProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xD8U, 0xF1U, 0xF4U
    };
    program.fill(0U);
    std::copy(fdivProgram.begin(), fdivProgram.end(), program.begin());
    if (!RunProgram(program, fdivProgram.size(), &state, &memory)
            || !Equal(St0(state), half))
        return Fail(33, "interpreter executes FDIV ST(0),ST(1)");

    const std::array<uint8_t, 11> fdivrProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xD8U, 0xF9U, 0xF4U
    };
    program.fill(0U);
    std::copy(fdivrProgram.begin(), fdivrProgram.end(), program.begin());
    if (!RunProgram(program, fdivrProgram.size(), &state, &memory)
            || !Equal(St0(state), two))
        return Fail(34, "interpreter executes FDIVR ST(0),ST(1)");

    // FDIVP = ST(1)/ST(0), FDIVRP = ST(0)/ST(1), then pop.
    const std::array<uint8_t, 11> fdivpProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xDEU, 0xF9U, 0xF4U
    };
    program.fill(0U);
    std::copy(fdivpProgram.begin(), fdivpProgram.end(), program.begin());
    if (!RunProgram(program, fdivpProgram.size(), &state, &memory)
            || !Equal(St0(state), two))
        return Fail(35, "interpreter executes FDIVP operand order and pop");

    const std::array<uint8_t, 11> fdivrpProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xDEU, 0xF1U, 0xF4U
    };
    program.fill(0U);
    std::copy(fdivrpProgram.begin(), fdivrpProgram.end(), program.begin());
    if (!RunProgram(program, fdivrpProgram.size(), &state, &memory)
            || !Equal(St0(state), half))
        return Fail(36, "interpreter executes FDIVRP operand order and pop");

    // DC register FMUL/FDIV forms write ST(i), while retaining the x87 stack.
    const std::array<uint8_t, 11> dcFmulProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xDCU, 0xC9U, 0xF4U
    };
    program.fill(0U);
    std::copy(dcFmulProgram.begin(), dcFmulProgram.end(), program.begin());
    if (!RunProgram(program, dcFmulProgram.size(), &state, &memory)
            || !Equal(St0(state), one) || !Equal(Value::FromBytes(
                    state.x87.binary80Registers[(state.x87.top + 1U) & 7U].data()), two))
        return Fail(37, "DC FMUL ST(i),ST(0) writes ST(i)");

    const std::array<uint8_t, 11> dcFdivrProgram{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U,
        0xD9U, 0xE8U, 0xDCU, 0xF1U, 0xF4U
    };
    program.fill(0U);
    std::copy(dcFdivrProgram.begin(), dcFdivrProgram.end(), program.begin());
    if (!RunProgram(program, dcFdivrProgram.size(), &state, &memory)
            || !Equal(St0(state), one)
            || !Equal(Value::FromBytes(
                    state.x87.binary80Registers[(state.x87.top + 1U) & 7U].data()), half))
        return Fail(38, "DC FDIVR ST(i),ST(0) uses reverse operand order");

    // Memory-source FMUL/FDIV forms are part of the same software Binary80 path.
    const uint32_t floatTwoBits = UINT32_C(0x40000000);
    if (!memory.Write32(0x1200U, floatTwoBits))
        return Fail(41, "prepare m32 multiplication operand");
    const std::array<uint8_t, 10> fmulM32Program{
        0xB8U, 0x00U, 0x12U, 0x00U, 0x00U, // MOV EAX,1200h
        0xD9U, 0xE8U,                         // FLD1
        0xD8U, 0x08U,                         // FMUL m32 [EAX]
        0xF4U
    };
    program.fill(0U);
    std::copy(fmulM32Program.begin(), fmulM32Program.end(), program.begin());
    if (!RunProgram(program, fmulM32Program.size(), &state, &memory)
            || !Equal(St0(state), two))
        return Fail(42, "interpreter executes FMUL m32 memory form");

    const std::array<uint8_t, 8> doubleTwoBytes{
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x40U
    };
    if (!memory.WriteBytes(0x1200U, doubleTwoBytes.data(), doubleTwoBytes.size()))
        return Fail(43, "prepare m64 division operand");
    const std::array<uint8_t, 10> fdivM64Program{
        0xB8U, 0x00U, 0x12U, 0x00U, 0x00U, // MOV EAX,1200h
        0xD9U, 0xE8U,                         // FLD1
        0xDCU, 0x30U,                         // FDIV m64 [EAX]
        0xF4U
    };
    program.fill(0U);
    std::copy(fdivM64Program.begin(), fdivM64Program.end(), program.begin());
    if (!RunProgram(program, fdivM64Program.size(), &state, &memory)
            || !Equal(St0(state), half))
        return Fail(44, "interpreter executes FDIV m64 memory form");

    const std::array<uint8_t, 10> fdivrM32Program{
        0xB8U, 0x00U, 0x12U, 0x00U, 0x00U, // MOV EAX,1200h
        0xD9U, 0xE8U,                         // FLD1
        0xD8U, 0x38U,                         // FDIVR m32 [EAX] => [EAX] / ST0
        0xF4U
    };
    if (!memory.Write32(0x1200U, floatTwoBits))
        return Fail(45, "prepare m32 reverse-division operand");
    program.fill(0U);
    std::copy(fdivrM32Program.begin(), fdivrM32Program.end(), program.begin());
    if (!RunProgram(program, fdivrM32Program.size(), &state, &memory)
            || !Equal(St0(state), two))
        return Fail(46, "interpreter executes FDIVR m32 memory form");

    // IEEE memory operands are decoded into Binary80 from their raw bits so
    // subnormals and signaling NaNs do not pass through host floating-point.
    const std::array<uint8_t, 4> floatMinSubnormalBytes{0x01U, 0x00U, 0x00U, 0x00U};
    if (!memory.WriteBytes(0x1200U, floatMinSubnormalBytes.data(), floatMinSubnormalBytes.size()))
        return Fail(53, "prepare m32 denormal operand");
    program.fill(0U);
    std::copy(fmulM32Program.begin(), fmulM32Program.end(), program.begin());
    if (!RunProgram(program, fmulM32Program.size(), &state, &memory)
            || !Equal(St0(state), Make(kIntegerBit, 16234U))
            || (state.x87.statusWord & (1U << 1U)) == 0U)
        return Fail(54, "m32 denormal converts exactly and raises DE");

    const std::array<uint8_t, 8> doubleMinSubnormalBytes{
        0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
    };
    if (!memory.WriteBytes(0x1200U, doubleMinSubnormalBytes.data(), doubleMinSubnormalBytes.size()))
        return Fail(55, "prepare m64 denormal operand");
    const std::array<uint8_t, 10> fmulM64Program{
        0xB8U, 0x00U, 0x12U, 0x00U, 0x00U, // MOV EAX,1200h
        0xD9U, 0xE8U,                         // FLD1
        0xDCU, 0x08U,                         // FMUL m64 [EAX]
        0xF4U
    };
    program.fill(0U);
    std::copy(fmulM64Program.begin(), fmulM64Program.end(), program.begin());
    if (!RunProgram(program, fmulM64Program.size(), &state, &memory)
            || !Equal(St0(state), Make(kIntegerBit, 15309U))
            || (state.x87.statusWord & (1U << 1U)) == 0U)
        return Fail(56, "m64 denormal converts exactly and raises DE");

    const std::array<uint8_t, 4> floatSignalingNaNBytes{0x01U, 0x00U, 0x80U, 0x7FU};
    if (!memory.WriteBytes(0x1200U, floatSignalingNaNBytes.data(), floatSignalingNaNBytes.size()))
        return Fail(57, "prepare m32 signaling NaN");
    program.fill(0U);
    std::copy(fmulM32Program.begin(), fmulM32Program.end(), program.begin());
    if (!RunProgram(program, fmulM32Program.size(), &state, &memory)
            || Classify(St0(state)) != Class::QuietNaN
            || (state.x87.statusWord & 1U) == 0U)
        return Fail(58, "m32 signaling NaN is quieted and raises IE");

    // Masked divide-by-zero commits signed infinity and sets the x87 ZE sticky bit.
    const std::array<uint8_t, 7> fdivZeroProgram{
        0xD9U, 0xEEU, // FLDZ
        0xD9U, 0xE8U, // FLD1
        0xD8U, 0xF1U, // FDIV ST0,ST1
        0xF4U
    };
    program.fill(0U);
    std::copy(fdivZeroProgram.begin(), fdivZeroProgram.end(), program.begin());
    if (!RunProgram(program, fdivZeroProgram.size(), &state, &memory)
            || Classify(St0(state)) != Class::Infinity
            || (state.x87.statusWord & (1U << 2U)) == 0U)
        return Fail(47, "interpreter raises masked ZE and commits infinity");

    // With ZE unmasked, the result is suppressed and FWAIT observes the pending exception.
    program.fill(0U);
    std::copy(fdivZeroProgram.begin(), fdivZeroProgram.end(), program.begin());
    state.Reset(0x1000U, 0x1FF0U);
    state.x87.controlWord &= static_cast<uint16_t>(~(1U << 2U));
    if (!memory.WriteBytes(0x1000U, program.data(), fdivZeroProgram.size()))
        return Fail(48, "write unmasked ZE micro-program");
    X86Interpreter unmaskedInterpreter;
    for (unsigned i = 0U; i < 3U; ++i) {
        if (unmaskedInterpreter.Step(state, memory).status != StepStatus::Executed)
            return Fail(49, "unmasked ZE arithmetic reports deferred completion");
    }
    if (!state.x87.pendingUnmaskedException || !Equal(St0(state), one))
        return Fail(50, "unmasked ZE suppresses destination commit");
    const std::array<uint8_t, 1> waitByte{0x9BU};
    if (!memory.WriteBytes(state.eip, waitByte.data(), waitByte.size()))
        return Fail(51, "write FWAIT after unmasked ZE");
    if (unmaskedInterpreter.Step(state, memory).status != StepStatus::FpuExceptionPending)
        return Fail(52, "FWAIT observes unmasked divide-by-zero");

    std::cout << "Stage 3I deterministic binary80 multiply/divide tests passed (65 checks)\n";
    return EXIT_SUCCESS;
}
