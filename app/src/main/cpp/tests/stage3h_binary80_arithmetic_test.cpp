#include "emulator/cpu/x86/Binary80.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>

using namespace ogx::cpu::x86;
using namespace ogx::cpu::x86::binary80;

namespace {

Value Make(uint64_t significand, uint16_t exponent, bool negative = false) {
    return Value{significand, static_cast<uint16_t>(exponent | (negative ? 0x8000U : 0U))};
}

bool Equal(Value lhs, Value rhs) {
    return lhs.significand == rhs.significand && lhs.signExponent == rhs.signExponent;
}

int Fail(int code, const char* message) {
    std::cerr << "Stage 3H failure " << code << ": " << message << '\n';
    return code;
}

}  // namespace

int main() {
    constexpr uint64_t integerBit = UINT64_C(0x8000000000000000);
    const Value zero = Make(0U, 0U);
    const Value one = Make(integerBit, 0x3FFFU);
    const Value half = Make(integerBit, 0x3FFEU);
    const Value infinity = Make(integerBit, 0x7FFFU);
    const Value maxFinite = Make(UINT64_MAX, 0x7FFEU);

    const auto raw = one.ToBytes();
    if (!Equal(Value::FromBytes(raw.data()), one)) return Fail(1, "10-byte little-endian round trip");
    if (Classify(zero) != Class::Zero) return Fail(2, "zero classification");
    if (Classify(Make(1U, 0U)) != Class::Subnormal) return Fail(3, "subnormal classification");
    if (Classify(Make(integerBit, 0U)) != Class::PseudoDenormal) return Fail(4, "pseudo-denormal classification");
    if (Classify(one) != Class::Normal) return Fail(5, "normal classification");
    if (Classify(infinity) != Class::Infinity) return Fail(6, "infinity classification");
    if (Classify(Make(UINT64_C(0xC000000000000001), 0x7FFFU)) != Class::QuietNaN)
        return Fail(7, "quiet NaN classification");
    if (Classify(Make(UINT64_C(0x8000000000000001), 0x7FFFU)) != Class::SignalingNaN)
        return Fail(8, "signaling NaN classification");
    if (Classify(Make(UINT64_C(0x4000000000000000), 1U)) != Class::Unnormal)
        return Fail(9, "unnormal classification");

    auto result = Add(one, one);
    if (!Equal(result.value, Make(integerBit, 0x4000U)) || result.exceptions != ExceptionNone)
        return Fail(10, "1 + 1 exact binary80 result");
    result = Add(one, half);
    if (!Equal(result.value, Make(UINT64_C(0xC000000000000000), 0x3FFFU)))
        return Fail(11, "1 + 0.5 exact binary80 result");
    result = Subtract(one, one);
    if (!Equal(result.value, zero)) return Fail(12, "exact cancellation to positive zero");
    result = Subtract(one, one, Rounding::Down);
    if (!Equal(result.value, Make(0U, 0U, true)))
        return Fail(32, "directed-rounding cancellation produces negative zero");
    result = Add(Make(0U, 0U, true), Make(0U, 0U, true));
    if (!Equal(result.value, Make(0U, 0U, true)))
        return Fail(13, "same-sign negative zero preservation");

    // 2^-64 is exactly half an ulp at 1.0 in binary80.
    const Value halfUlp = Make(integerBit, static_cast<uint16_t>(0x3FFFU - 64U));
    result = Add(one, halfUlp, Rounding::NearestEven);
    if (!Equal(result.value, one) || (result.exceptions & Inexact) == 0U)
        return Fail(14, "nearest-even halfway tie");
    result = Add(one, halfUlp, Rounding::Up);
    if (!Equal(result.value, Make(integerBit + 1U, 0x3FFFU))
            || (result.exceptions & Inexact) == 0U)
        return Fail(15, "round toward positive infinity");
    result = Add(one, halfUlp, Rounding::Down);
    if (!Equal(result.value, one)) return Fail(16, "round toward negative infinity for positive result");

    result = Add(one, Make(integerBit, static_cast<uint16_t>(0x3FFFU - 53U)),
                 Rounding::Up, 53U);
    if (!Equal(result.value, Make(integerBit + 0x800U, 0x3FFFU)))
        return Fail(33, "53-bit precision-control rounding");
    result = Add(one, Make(integerBit, static_cast<uint16_t>(0x3FFFU - 24U)),
                 Rounding::Up, 24U);
    if (!Equal(result.value, Make(UINT64_C(0x8000010000000000), 0x3FFFU))
            || (result.exceptions & Inexact) == 0U)
        return Fail(17, "24-bit precision-control rounding");

    result = Add(Make(1U, 0U), Make(1U, 0U));
    if (!Equal(result.value, Make(2U, 0U)) || result.exceptions != DenormalOperand)
        return Fail(18, "smallest subnormal addition and DE status");
    result = Add(zero, Make(1U, 0U));
    if (!Equal(result.value, Make(1U, 0U)) || result.exceptions != DenormalOperand)
        return Fail(28, "adding zero preserves the smallest subnormal");
    result = Add(one, infinity);
    if (!Equal(result.value, infinity)) return Fail(19, "finite plus infinity");
    result = Subtract(infinity, infinity);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(20, "infinity minus infinity invalid operation");
    result = Add(maxFinite, maxFinite);
    if (!Equal(result.value, infinity) || (result.exceptions & (Overflow | Inexact)) != (Overflow | Inexact))
        return Fail(21, "finite overflow to infinity");
    result = Add(maxFinite, maxFinite, Rounding::Down);
    if (!Equal(result.value, maxFinite) || (result.exceptions & Overflow) == 0U)
        return Fail(22, "directed overflow saturation");
    result = Add(Make(UINT64_C(0x8000000000000001), 0x7FFFU), one);
    if (Classify(result.value) != Class::QuietNaN || (result.exceptions & Invalid) == 0U)
        return Fail(23, "signaling NaN quieting and invalid flag");

    // Regression through the actual x86 decoder: FLD1; FLD1; FADD ST(0),ST(1); HLT.
    GuestMemory memory(0x1000U, 0x1000U);
    const std::array<uint8_t, 7> program{
        0xD9U, 0xE8U, 0xD9U, 0xE8U, 0xD8U, 0xC1U, 0xF4U
    };
    if (!memory.WriteBytes(0x1000U, program.data(), program.size()))
        return Fail(24, "write interpreter micro-program");
    CpuState state;
    state.Reset(0x1000U, 0x1FF0U);
    X86Interpreter interpreter;
    for (unsigned i = 0; i < 3U; ++i) {
        const auto step = interpreter.Step(state, memory);
        if (step.status != StepStatus::Executed) return Fail(25, "x87 add micro-program execution");
    }
    const auto& registerImage = state.x87.binary80Registers[state.x87.top];
    if (!Equal(Value::FromBytes(registerImage.data()), Make(integerBit, 0x4000U)))
        return Fail(26, "x87 interpreter commits deterministic binary80 sum");
    if (interpreter.Step(state, memory).status != StepStatus::Halted)
        return Fail(27, "micro-program halt");

    // FLD m80; FSTP m80 must preserve all 64 significand bits byte-for-byte.
    GuestMemory memory80(0x1000U, 0x1000U);
    const std::array<uint8_t, 5> copyProgram{0xDBU, 0x28U, 0xDBU, 0x38U, 0xF4U};
    const auto preciseInput = Make(integerBit + 1U, 0x3FFFU).ToBytes();
    if (!memory80.WriteBytes(0x1000U, copyProgram.data(), copyProgram.size())
            || !memory80.WriteBytes(0x1200U, preciseInput.data(), preciseInput.size()))
        return Fail(29, "prepare extended-real load/store micro-program");
    CpuState copyState;
    copyState.Reset(0x1000U, 0x1FF0U);
    copyState.Reg(Gpr::Eax) = 0x1200U;
    X86Interpreter copyInterpreter;
    if (copyInterpreter.Step(copyState, memory80).status != StepStatus::Executed
            || copyInterpreter.Step(copyState, memory80).status != StepStatus::Executed)
        return Fail(30, "FLD m80 and FSTP m80 execution");
    std::array<uint8_t, 10> copiedBytes{};
    if (!memory80.ReadBytes(0x1200U, copiedBytes.data(), copiedBytes.size())
            || copiedBytes != preciseInput)
        return Fail(31, "m80 load/store preserves low significand bit");

    std::cout << "Stage 3H deterministic binary80 arithmetic tests passed (33 checks)\n";
    return EXIT_SUCCESS;
}
