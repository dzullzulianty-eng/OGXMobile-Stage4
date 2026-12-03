#include "Binary32.h"

#include "Binary80.h"

#include <bit>
#include <cstdint>

namespace ogx::cpu::x86::binary32 {
namespace {

constexpr uint64_t kIntegerBit = UINT64_C(0x8000000000000000);
constexpr uint16_t kExtendedMaxExponent = 0x7FFFU;
constexpr int kExtendedBias = 16383;

struct Decoded {
    binary80::Value value{};
    bool denormal = false;
};

Decoded ToBinary80(uint32_t bits) noexcept {
    const bool negative = (bits & 0x80000000U) != 0U;
    const uint32_t exponent = (bits >> 23U) & 0xFFU;
    const uint32_t fraction = bits & 0x007FFFFFU;
    const uint16_t sign = negative ? 0x8000U : 0U;

    if (exponent == 0xFFU) {
        if (fraction == 0U) {
            return Decoded{binary80::Value{kIntegerBit,
                    static_cast<uint16_t>(sign | kExtendedMaxExponent)}, false};
        }
        const uint64_t payload = static_cast<uint64_t>(fraction) << 40U;
        return Decoded{binary80::Value{kIntegerBit | payload,
                static_cast<uint16_t>(sign | kExtendedMaxExponent)}, false};
    }
    if (exponent == 0U) {
        if (fraction == 0U) return Decoded{binary80::Value{0U, sign}, false};
        const unsigned highest = 31U - static_cast<unsigned>(std::countl_zero(fraction));
        const unsigned shift = 63U - highest;
        const uint64_t significand = static_cast<uint64_t>(fraction) << shift;
        const int unbiased = static_cast<int>(highest) - 149;
        return Decoded{binary80::Value{significand,
                static_cast<uint16_t>(sign | static_cast<uint16_t>(unbiased + kExtendedBias))}, true};
    }

    const uint64_t significand = (static_cast<uint64_t>(0x00800000U | fraction) << 40U);
    const int unbiased = static_cast<int>(exponent) - 127;
    return Decoded{binary80::Value{significand,
            static_cast<uint16_t>(sign | static_cast<uint16_t>(unbiased + kExtendedBias))}, false};
}

bool ShouldIncrement(uint64_t retained, bool guard, bool sticky,
                     bool inexact, bool negative, Rounding rounding) noexcept {
    switch (rounding) {
        case Rounding::NearestEven: return guard && (sticky || ((retained & 1U) != 0U));
        case Rounding::Down: return negative && inexact;
        case Rounding::Up: return !negative && inexact;
        case Rounding::TowardZero: default: return false;
    }
}

struct RoundedInteger {
    uint64_t value = 0U;
    bool inexact = false;
};

RoundedInteger RoundShiftRight(uint64_t significand, unsigned shift,
                               bool negative, Rounding rounding) noexcept {
    if (shift == 0U) return RoundedInteger{significand, false};

    uint64_t retained = 0U;
    bool guard = false;
    bool sticky = false;
    if (shift < 64U) {
        retained = significand >> shift;
        guard = ((significand >> (shift - 1U)) & 1U) != 0U;
        if (shift > 1U) {
            const uint64_t mask = (UINT64_C(1) << (shift - 1U)) - 1U;
            sticky = (significand & mask) != 0U;
        }
    } else if (shift == 64U) {
        guard = (significand >> 63U) != 0U;
        sticky = (significand & UINT64_C(0x7FFFFFFFFFFFFFFF)) != 0U;
    } else {
        sticky = significand != 0U;
    }

    const bool inexact = guard || sticky;
    if (ShouldIncrement(retained, guard, sticky, inexact, negative, rounding)) ++retained;
    return RoundedInteger{retained, inexact};
}

uint32_t OverflowResult(bool negative, Rounding rounding) noexcept {
    const bool toInfinity = rounding == Rounding::NearestEven
            || (rounding == Rounding::Up && !negative)
            || (rounding == Rounding::Down && negative);
    const uint32_t sign = negative ? 0x80000000U : 0U;
    return sign | (toInfinity ? 0x7F800000U : 0x7F7FFFFFU);
}

uint32_t FromBinary80(binary80::Value value, Rounding rounding,
                      bool flushToZero, uint8_t* exceptions) noexcept {
    const bool negative = value.Negative();
    const uint32_t sign = negative ? 0x80000000U : 0U;
    const binary80::Class classification = binary80::Classify(value);

    if (classification == binary80::Class::Infinity) return sign | 0x7F800000U;
    if (classification == binary80::Class::QuietNaN
            || classification == binary80::Class::SignalingNaN
            || classification == binary80::Class::Unsupported) {
        if (classification == binary80::Class::SignalingNaN
                || classification == binary80::Class::Unsupported) *exceptions |= Invalid;
        uint32_t payload = static_cast<uint32_t>(value.significand >> 40U) & 0x007FFFFFU;
        payload |= 0x00400000U;
        if ((payload & 0x007FFFFFU) == 0U) payload = 0x00400000U;
        return sign | 0x7F800000U | payload;
    }
    if (classification == binary80::Class::Zero) return sign;

    // Inputs originate from binary32, whose full exponent range is comfortably
    // inside binary80. Results therefore remain normal binary80 values here.
    if (classification != binary80::Class::Normal
            && classification != binary80::Class::Subnormal
            && classification != binary80::Class::PseudoDenormal) {
        *exceptions |= Invalid;
        return 0x7FC00000U;
    }

    uint64_t significand = value.significand;
    int unbiased = static_cast<int>(value.Exponent()) - kExtendedBias;
    if (value.Exponent() == 0U) {
        // Defensive normalization for binary80 subnormal results.
        if (significand == 0U) return sign;
        const unsigned leading = static_cast<unsigned>(std::countl_zero(significand));
        significand <<= leading;
        unbiased = -16382 - static_cast<int>(leading);
    }

    if (unbiased > 127) {
        *exceptions |= static_cast<uint8_t>(Overflow | Inexact);
        return OverflowResult(negative, rounding);
    }

    if (unbiased >= -126) {
        RoundedInteger rounded = RoundShiftRight(significand, 40U, negative, rounding);
        if (rounded.inexact) *exceptions |= Inexact;
        if (rounded.value >= (UINT64_C(1) << 24U)) {
            rounded.value >>= 1U;
            ++unbiased;
        }
        if (unbiased > 127) {
            *exceptions |= static_cast<uint8_t>(Overflow | Inexact);
            return OverflowResult(negative, rounding);
        }
        const uint32_t exponent = static_cast<uint32_t>(unbiased + 127);
        const uint32_t fraction = static_cast<uint32_t>(rounded.value) & 0x007FFFFFU;
        return sign | (exponent << 23U) | fraction;
    }

    // Subnormal binary32 values are integer multiples of 2^-149.
    const int shiftSigned = -(unbiased + 86);
    const unsigned shift = shiftSigned <= 0 ? 0U : static_cast<unsigned>(shiftSigned);
    RoundedInteger rounded = RoundShiftRight(significand, shift, negative, rounding);
    if (rounded.inexact) *exceptions |= Inexact;

    // Rounding may carry the largest subnormal to the minimum normal value.
    if (rounded.value >= 0x00800000ULL) {
        return sign | 0x00800000U;
    }

    if (rounded.inexact) *exceptions |= Underflow;
    if (flushToZero && rounded.value != 0U) {
        *exceptions |= static_cast<uint8_t>(Underflow | Inexact);
        return sign;
    }
    return sign | static_cast<uint32_t>(rounded.value);
}

uint8_t MapBinary80Exceptions(uint8_t exceptions) noexcept {
    uint8_t mapped = None;
    if ((exceptions & binary80::Invalid) != 0U) mapped |= Invalid;
    if ((exceptions & binary80::DenormalOperand) != 0U) mapped |= DenormalOperand;
    if ((exceptions & binary80::DivideByZero) != 0U) mapped |= DivideByZero;
    if ((exceptions & binary80::Overflow) != 0U) mapped |= Overflow;
    if ((exceptions & binary80::Underflow) != 0U) mapped |= Underflow;
    if ((exceptions & binary80::Inexact) != 0U) mapped |= Inexact;
    return mapped;
}

}  // namespace

Result Execute(uint32_t lhsBits, uint32_t rhsBits, Operation operation,
               Rounding rounding, bool flushToZero) noexcept {
    const Decoded lhs = ToBinary80(lhsBits);
    const Decoded rhs = ToBinary80(rhsBits);
    binary80::Rounding extendedRounding = binary80::Rounding::NearestEven;
    switch (rounding) {
        case Rounding::Down: extendedRounding = binary80::Rounding::Down; break;
        case Rounding::Up: extendedRounding = binary80::Rounding::Up; break;
        case Rounding::TowardZero: extendedRounding = binary80::Rounding::TowardZero; break;
        case Rounding::NearestEven: default: break;
    }
    binary80::Result extended{};
    switch (operation) {
        case Operation::Add: extended = binary80::Add(lhs.value, rhs.value, extendedRounding, 64U); break;
        case Operation::Subtract: extended = binary80::Subtract(lhs.value, rhs.value, extendedRounding, 64U); break;
        case Operation::Multiply: extended = binary80::Multiply(lhs.value, rhs.value, extendedRounding, 64U); break;
        case Operation::Divide: extended = binary80::Divide(lhs.value, rhs.value, extendedRounding, 64U); break;
    }

    uint8_t exceptions = MapBinary80Exceptions(extended.exceptions);
    if (lhs.denormal || rhs.denormal) exceptions |= DenormalOperand;
    const uint32_t result = FromBinary80(extended.value, rounding, flushToZero, &exceptions);
    return Result{result, exceptions};
}

}  // namespace ogx::cpu::x86::binary32
