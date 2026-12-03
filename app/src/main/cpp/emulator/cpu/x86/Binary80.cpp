#include "Binary80.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ogx::cpu::x86::binary80 {
namespace {

constexpr uint64_t kIntegerBit = UINT64_C(0x8000000000000000);
constexpr uint64_t kQuietBit = UINT64_C(0x4000000000000000);
constexpr uint16_t kMaxExponent = 0x7FFFU;
constexpr int kBias = 16383;
constexpr int kMinNormalExponent = 1 - kBias;
constexpr int kMaxNormalExponent = 0x7FFE - kBias;
constexpr uint64_t kCanonicalNaNSignificand = UINT64_C(0xC000000000000000);

#if defined(__SIZEOF_INT128__)
__extension__ typedef unsigned __int128 Wide;
#else
#error "The deterministic binary80 core requires a compiler with 128-bit integer support"
#endif

uint16_t MakeSignExponent(bool negative, uint16_t exponent) noexcept {
    return static_cast<uint16_t>((negative ? 0x8000U : 0U) | exponent);
}

Value MakeZero(bool negative) noexcept {
    return Value{0U, MakeSignExponent(negative, 0U)};
}

Value MakeInfinity(bool negative) noexcept {
    return Value{kIntegerBit, MakeSignExponent(negative, kMaxExponent)};
}

Value MakeQuietNaN(bool negative = false, uint64_t payload = kCanonicalNaNSignificand) noexcept {
    payload |= kIntegerBit | kQuietBit;
    return Value{payload, MakeSignExponent(negative, kMaxExponent)};
}

Wide ShiftRightJam(Wide value, unsigned distance) noexcept {
    if (distance == 0U) return value;
    if (distance >= 128U) return value != 0U ? static_cast<Wide>(1U) : static_cast<Wide>(0U);
    const Wide shifted = value >> distance;
    const bool lost = (shifted << distance) != value;
    return shifted | (lost ? static_cast<Wide>(1U) : static_cast<Wide>(0U));
}

unsigned LeadingZeros64(uint64_t value) noexcept {
    return value == 0U ? 64U : static_cast<unsigned>(std::countl_zero(value));
}

struct Finite {
    uint64_t significand = 0U;
    int exponent = kMinNormalExponent;
    bool negative = false;
};

bool UnpackFinite(Value value, Finite* output, uint8_t* exceptions) noexcept {
    const Class classification = Classify(value);
    if (classification == Class::Zero) {
        *output = Finite{0U, kMinNormalExponent, value.Negative()};
        return true;
    }
    if (classification == Class::Subnormal || classification == Class::PseudoDenormal) {
        *exceptions |= DenormalOperand;
    } else if (classification == Class::Unnormal || classification == Class::Unsupported) {
        *exceptions |= Invalid;
        return false;
    } else if (classification != Class::Normal) {
        return false;
    }

    int exponent = value.Exponent() == 0U
            ? kMinNormalExponent : static_cast<int>(value.Exponent()) - kBias;
    uint64_t significand = value.significand;
    if (significand == 0U) {
        *output = Finite{0U, kMinNormalExponent, value.Negative()};
        return true;
    }
    if ((significand & kIntegerBit) == 0U) {
        const unsigned shift = LeadingZeros64(significand);
        significand <<= shift;
        exponent -= static_cast<int>(shift);
    }
    *output = Finite{significand, exponent, value.Negative()};
    return true;
}

Value OverflowValue(bool negative, Rounding rounding) noexcept {
    const bool toInfinity = rounding == Rounding::NearestEven
            || (rounding == Rounding::Up && !negative)
            || (rounding == Rounding::Down && negative);
    if (toInfinity) return MakeInfinity(negative);
    return Value{UINT64_MAX, MakeSignExponent(negative, 0x7FFEU)};
}

Result AddFinite(Finite lhs, Finite rhs, Rounding rounding,
                 unsigned precisionBits, uint8_t exceptions) noexcept {
    Result result{};
    if (lhs.significand == 0U && rhs.significand == 0U) {
        const bool negative = lhs.negative == rhs.negative
                ? lhs.negative : rounding == Rounding::Down;
        result.value = MakeZero(negative);
        result.exceptions = exceptions;
        return result;
    }
    // A zero has no meaningful exponent. Match its working exponent to the
    // nonzero operand so adding zero cannot discard a subnormal operand while
    // aligning exponents.
    if (lhs.significand == 0U) {
        lhs = Finite{rhs.significand, rhs.exponent, rhs.negative};
        rhs.significand = 0U;
        rhs.exponent = lhs.exponent;
    } else if (rhs.significand == 0U) {
        rhs.exponent = lhs.exponent;
    }
    if (lhs.exponent < rhs.exponent) {
        const Finite temporary = lhs;
        lhs = rhs;
        rhs = temporary;
    }
    const unsigned distance = static_cast<unsigned>(lhs.exponent - rhs.exponent);
    const Wide lhsExtended = static_cast<Wide>(lhs.significand) << 3U;
    const Wide rhsExtended = ShiftRightJam(static_cast<Wide>(rhs.significand) << 3U, distance);

    Wide magnitude = 0U;
    bool negative = lhs.negative;
    if (lhs.negative == rhs.negative) {
        magnitude = lhsExtended + rhsExtended;
    } else {
        if (lhsExtended == rhsExtended) {
            result.value = MakeZero(rounding == Rounding::Down);
            result.exceptions = exceptions;
            return result;
        }
        if (lhsExtended > rhsExtended) {
            magnitude = lhsExtended - rhsExtended;
        } else {
            magnitude = rhsExtended - lhsExtended;
            negative = rhs.negative;
        }
    }

    int exponent = lhs.exponent;
    const Wide integerBitExtended = static_cast<Wide>(kIntegerBit) << 3U;
    if (magnitude >= (integerBitExtended << 1U)) {
        magnitude = ShiftRightJam(magnitude, 1U);
        ++exponent;
    } else {
        while (magnitude != 0U && magnitude < integerBitExtended) {
            magnitude <<= 1U;
            --exponent;
        }
    }

    if (exponent < kMinNormalExponent) {
        const unsigned shift = static_cast<unsigned>(kMinNormalExponent - exponent);
        magnitude = ShiftRightJam(magnitude, shift);
        exponent = kMinNormalExponent;
    }

    const unsigned precision = precisionBits == 24U || precisionBits == 53U
            ? precisionBits : 64U;
    const unsigned drop = 3U + (64U - precision);
    const Wide retained = magnitude >> drop;
    const Wide discardedMask = (static_cast<Wide>(1U) << drop) - 1U;
    const Wide discarded = magnitude & discardedMask;
    const bool inexact = discarded != 0U;
    const bool guard = ((magnitude >> (drop - 1U)) & 1U) != 0U;
    const Wide belowGuardMask = (static_cast<Wide>(1U) << (drop - 1U)) - 1U;
    const bool belowGuard = (magnitude & belowGuardMask) != 0U;

    bool increment = false;
    switch (rounding) {
        case Rounding::NearestEven:
            increment = guard && (belowGuard || ((retained & 1U) != 0U));
            break;
        case Rounding::Down: increment = negative && inexact; break;
        case Rounding::Up: increment = !negative && inexact; break;
        case Rounding::TowardZero: default: break;
    }

    Wide rounded = retained + (increment ? 1U : 0U);
    const Wide precisionLimit = static_cast<Wide>(1U) << precision;
    if (rounded >= precisionLimit) {
        rounded >>= 1U;
        ++exponent;
    }
    uint64_t significand = static_cast<uint64_t>(rounded << (64U - precision));

    if (inexact) exceptions |= Inexact;
    if (exponent > kMaxNormalExponent) {
        exceptions |= static_cast<uint8_t>(Overflow | Inexact);
        result.value = OverflowValue(negative, rounding);
        result.exceptions = exceptions;
        result.roundedUp = increment;
        return result;
    }

    uint16_t exponentField = static_cast<uint16_t>(exponent + kBias);
    if (exponent == kMinNormalExponent && (significand & kIntegerBit) == 0U) {
        exponentField = 0U;
        if (inexact) exceptions |= Underflow;
    }
    result.value = Value{significand, MakeSignExponent(negative, exponentField)};
    result.exceptions = exceptions;
    result.roundedUp = increment;
    return result;
}

Result AddImpl(Value lhs, Value rhs, Rounding rounding,
               unsigned precisionBits, bool subtract) noexcept {
    uint8_t exceptions = ExceptionNone;
    if (subtract) rhs.signExponent ^= 0x8000U;
    const Class lhsClass = Classify(lhs);
    const Class rhsClass = Classify(rhs);

    const bool lhsNaN = lhsClass == Class::QuietNaN || lhsClass == Class::SignalingNaN
            || lhsClass == Class::Unsupported;
    const bool rhsNaN = rhsClass == Class::QuietNaN || rhsClass == Class::SignalingNaN
            || rhsClass == Class::Unsupported;
    if (lhsNaN || rhsNaN) {
        if (lhsClass == Class::SignalingNaN || rhsClass == Class::SignalingNaN
                || lhsClass == Class::Unsupported || rhsClass == Class::Unsupported) {
            exceptions |= Invalid;
        }
        Value selected = lhsNaN ? lhs : rhs;
        selected.significand |= kIntegerBit | kQuietBit;
        selected.signExponent = MakeSignExponent(selected.Negative(), kMaxExponent);
        return Result{selected, exceptions};
    }

    if (lhsClass == Class::Infinity || rhsClass == Class::Infinity) {
        if (lhsClass == Class::Infinity && rhsClass == Class::Infinity
                && lhs.Negative() != rhs.Negative()) {
            return Result{MakeQuietNaN(), static_cast<uint8_t>(exceptions | Invalid)};
        }
        return Result{lhsClass == Class::Infinity ? lhs : rhs, exceptions};
    }

    Finite finiteLhs{};
    Finite finiteRhs{};
    if (!UnpackFinite(lhs, &finiteLhs, &exceptions)
            || !UnpackFinite(rhs, &finiteRhs, &exceptions)) {
        return Result{MakeQuietNaN(), static_cast<uint8_t>(exceptions | Invalid)};
    }
    return AddFinite(finiteLhs, finiteRhs, rounding, precisionBits, exceptions);
}

bool IsNaNLike(Class classification) noexcept {
    return classification == Class::QuietNaN
            || classification == Class::SignalingNaN
            || classification == Class::Unsupported;
}

Value QuietSelectedNaN(Value lhs, Value rhs, Class lhsClass, Class rhsClass,
                       uint8_t* exceptions) noexcept {
    if (lhsClass == Class::SignalingNaN || rhsClass == Class::SignalingNaN
            || lhsClass == Class::Unsupported || rhsClass == Class::Unsupported) {
        *exceptions |= Invalid;
    }
    Value selected = IsNaNLike(lhsClass) ? lhs : rhs;
    selected.significand |= kIntegerBit | kQuietBit;
    selected.signExponent = MakeSignExponent(selected.Negative(), kMaxExponent);
    return selected;
}

Value OverflowValue(bool negative, Rounding rounding,
                    unsigned precisionBits) noexcept {
    const bool toInfinity = rounding == Rounding::NearestEven
            || (rounding == Rounding::Up && !negative)
            || (rounding == Rounding::Down && negative);
    if (toInfinity) return MakeInfinity(negative);
    const unsigned precision = precisionBits == 24U || precisionBits == 53U
            ? precisionBits : 64U;
    const uint64_t maximumSignificand = precision == 64U
            ? UINT64_MAX
            : ((UINT64_C(1) << precision) - 1U) << (64U - precision);
    return Value{maximumSignificand, MakeSignExponent(negative, 0x7FFEU)};
}

Result RoundExtended(Wide magnitude, int exponent, bool negative,
                     Rounding rounding, unsigned precisionBits,
                     uint8_t exceptions) noexcept {
    Result result{};
    if (magnitude == 0U) {
        result.value = MakeZero(negative);
        result.exceptions = exceptions;
        return result;
    }

    const unsigned precision = precisionBits == 24U || precisionBits == 53U
            ? precisionBits : 64U;
    if (exponent < kMinNormalExponent) {
        const unsigned shift = static_cast<unsigned>(kMinNormalExponent - exponent);
        magnitude = ShiftRightJam(magnitude, shift);
        exponent = kMinNormalExponent;
    }

    const unsigned drop = 3U + (64U - precision);
    const Wide retained = magnitude >> drop;
    const Wide discardedMask = (static_cast<Wide>(1U) << drop) - 1U;
    const Wide discarded = magnitude & discardedMask;
    const bool inexact = discarded != 0U;
    const bool guard = ((magnitude >> (drop - 1U)) & 1U) != 0U;
    const Wide belowGuardMask = (static_cast<Wide>(1U) << (drop - 1U)) - 1U;
    const bool belowGuard = (magnitude & belowGuardMask) != 0U;

    bool increment = false;
    switch (rounding) {
        case Rounding::NearestEven:
            increment = guard && (belowGuard || ((retained & 1U) != 0U));
            break;
        case Rounding::Down: increment = negative && inexact; break;
        case Rounding::Up: increment = !negative && inexact; break;
        case Rounding::TowardZero: default: break;
    }

    Wide rounded = retained + (increment ? 1U : 0U);
    const Wide precisionLimit = static_cast<Wide>(1U) << precision;
    if (rounded >= precisionLimit) {
        rounded >>= 1U;
        ++exponent;
    }
    const uint64_t significand = static_cast<uint64_t>(rounded << (64U - precision));
    if (inexact) exceptions |= Inexact;
    if (exponent > kMaxNormalExponent) {
        exceptions |= static_cast<uint8_t>(Overflow | Inexact);
        result.value = OverflowValue(negative, rounding, precision);
        result.exceptions = exceptions;
        result.roundedUp = increment;
        return result;
    }

    uint16_t exponentField = static_cast<uint16_t>(exponent + kBias);
    if (exponent == kMinNormalExponent && (significand & kIntegerBit) == 0U) {
        exponentField = 0U;
        if (inexact) exceptions |= Underflow;
    }
    result.value = Value{significand, MakeSignExponent(negative, exponentField)};
    result.exceptions = exceptions;
    result.roundedUp = increment;
    return result;
}

Result MulDivImpl(Value lhs, Value rhs, Rounding rounding,
                  unsigned precisionBits, bool divide) noexcept {
    const Class lhsClass = Classify(lhs);
    const Class rhsClass = Classify(rhs);
    uint8_t exceptions = ExceptionNone;
    // The denormal-operand status is independent of the arithmetic result
    // class: an operation involving a denormal input still records DE even
    // when the other operand makes the result an infinity or NaN.
    if (lhsClass == Class::Subnormal || lhsClass == Class::PseudoDenormal
            || rhsClass == Class::Subnormal || rhsClass == Class::PseudoDenormal) {
        exceptions |= DenormalOperand;
    }

    if (IsNaNLike(lhsClass) || IsNaNLike(rhsClass)) {
        const Value selected = QuietSelectedNaN(lhs, rhs, lhsClass, rhsClass, &exceptions);
        return Result{selected, exceptions};
    }
    if (lhsClass == Class::Unnormal || rhsClass == Class::Unnormal) {
        return Result{MakeQuietNaN(), static_cast<uint8_t>(exceptions | Invalid)};
    }

    const bool negative = lhs.Negative() != rhs.Negative();
    if (!divide) {
        if (lhsClass == Class::Infinity || rhsClass == Class::Infinity) {
            if (lhsClass == Class::Zero || rhsClass == Class::Zero) {
                return Result{MakeQuietNaN(), Invalid};
            }
            return Result{MakeInfinity(negative), exceptions};
        }
    } else {
        if (lhsClass == Class::Infinity && rhsClass == Class::Infinity) {
            return Result{MakeQuietNaN(), Invalid};
        }
        if (lhsClass == Class::Infinity) {
            return Result{MakeInfinity(negative), exceptions};
        }
        if (rhsClass == Class::Infinity) {
            return Result{MakeZero(negative), exceptions};
        }
    }

    Finite finiteLhs{};
    Finite finiteRhs{};
    if (!UnpackFinite(lhs, &finiteLhs, &exceptions)
            || !UnpackFinite(rhs, &finiteRhs, &exceptions)) {
        return Result{MakeQuietNaN(), static_cast<uint8_t>(exceptions | Invalid)};
    }

    const bool lhsZero = finiteLhs.significand == 0U;
    const bool rhsZero = finiteRhs.significand == 0U;
    if (!divide) {
        if (lhsZero || rhsZero) {
            return Result{MakeZero(negative), exceptions};
        }
    } else {
        if (lhsZero && rhsZero) {
            return Result{MakeQuietNaN(), static_cast<uint8_t>(exceptions | Invalid)};
        }
        if (rhsZero) {
            return Result{MakeInfinity(negative),
                          static_cast<uint8_t>(exceptions | DivideByZero)};
        }
        if (lhsZero) return Result{MakeZero(negative), exceptions};
    }

    if (!divide) {
        const Wide product = static_cast<Wide>(finiteLhs.significand)
                * static_cast<Wide>(finiteRhs.significand);
        const bool highBit = (product & (static_cast<Wide>(1U) << 127U)) != 0U;
        const unsigned shift = highBit ? 61U : 60U;
        const Wide extended = ShiftRightJam(product, shift);
        const int exponent = finiteLhs.exponent + finiteRhs.exponent + (highBit ? 1 : 0);
        return RoundExtended(extended, exponent, negative, rounding,
                             precisionBits, exceptions);
    }

    // Generate a normalized 67-bit quotient (64 significand + G/R/S). This
    // binary long-division loop keeps the remainder in 128-bit integer state
    // and never invokes host floating-point division.
    Wide numerator = finiteLhs.significand;
    const Wide denominator = finiteRhs.significand;
    int exponent = finiteLhs.exponent - finiteRhs.exponent;
    if (numerator < denominator) {
        numerator <<= 1U;
        --exponent;
    }
    Wide remainder = numerator;
    Wide quotient = 0U;
    for (unsigned bit = 0U; bit < 67U; ++bit) {
        quotient <<= 1U;
        if (remainder >= denominator) {
            remainder -= denominator;
            quotient |= 1U;
        }
        remainder <<= 1U;
    }
    if (remainder != 0U) quotient |= 1U; // sticky bit for all remaining quotient bits
    return RoundExtended(quotient, exponent, negative, rounding,
                         precisionBits, exceptions);
}

}  // namespace

Value Value::FromBytes(const uint8_t* bytes) noexcept {
    if (bytes == nullptr) return {};
    uint64_t significand = 0U;
    for (unsigned i = 0; i < 8U; ++i) {
        significand |= static_cast<uint64_t>(bytes[i]) << (i * 8U);
    }
    const uint16_t signExponent = static_cast<uint16_t>(bytes[8])
            | static_cast<uint16_t>(static_cast<uint16_t>(bytes[9]) << 8U);
    return Value{significand, signExponent};
}

std::array<uint8_t, 10> Value::ToBytes() const noexcept {
    std::array<uint8_t, 10> bytes{};
    for (unsigned i = 0; i < 8U; ++i) {
        bytes[i] = static_cast<uint8_t>(significand >> (i * 8U));
    }
    bytes[8] = static_cast<uint8_t>(signExponent & 0xFFU);
    bytes[9] = static_cast<uint8_t>(signExponent >> 8U);
    return bytes;
}

Class Classify(Value value) noexcept {
    const uint16_t exponent = value.Exponent();
    const bool integerBit = (value.significand & kIntegerBit) != 0U;
    const uint64_t fraction = value.significand & ~kIntegerBit;
    if (exponent == 0U) {
        if (value.significand == 0U) return Class::Zero;
        return integerBit ? Class::PseudoDenormal : Class::Subnormal;
    }
    if (exponent == kMaxExponent) {
        if (value.significand == kIntegerBit) return Class::Infinity;
        if (!integerBit) return Class::Unsupported;
        return (fraction & kQuietBit) != 0U ? Class::QuietNaN : Class::SignalingNaN;
    }
    return integerBit ? Class::Normal : Class::Unnormal;
}

Result Add(Value lhs, Value rhs, Rounding rounding, unsigned precisionBits) noexcept {
    return AddImpl(lhs, rhs, rounding, precisionBits, false);
}

Result Subtract(Value lhs, Value rhs, Rounding rounding, unsigned precisionBits) noexcept {
    return AddImpl(lhs, rhs, rounding, precisionBits, true);
}

Result Multiply(Value lhs, Value rhs, Rounding rounding, unsigned precisionBits) noexcept {
    return MulDivImpl(lhs, rhs, rounding, precisionBits, false);
}

Result Divide(Value numerator, Value denominator, Rounding rounding,
              unsigned precisionBits) noexcept {
    return MulDivImpl(numerator, denominator, rounding, precisionBits, true);
}

}  // namespace ogx::cpu::x86::binary80
