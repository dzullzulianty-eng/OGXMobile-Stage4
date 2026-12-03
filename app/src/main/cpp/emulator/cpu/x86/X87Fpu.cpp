#include "X87Fpu.h"
#include "Binary80.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

namespace ogx::cpu::x86 {
namespace {

constexpr uint16_t kIe = 1U << 0U;
constexpr uint16_t kDe = 1U << 1U;
constexpr uint16_t kZe = 1U << 2U;
constexpr uint16_t kOe = 1U << 3U;
constexpr uint16_t kUe = 1U << 4U;
constexpr uint16_t kPe = 1U << 5U;
constexpr uint16_t kSf = 1U << 6U;
constexpr uint16_t kEs = 1U << 7U;
constexpr uint16_t kC0 = 1U << 8U;
constexpr uint16_t kC1 = 1U << 9U;
constexpr uint16_t kC2 = 1U << 10U;
constexpr uint16_t kTopMask = 7U << 11U;
constexpr uint16_t kC3 = 1U << 14U;
constexpr uint16_t kBusy = 1U << 15U;
constexpr uint16_t kExceptionMask = kIe | kDe | kZe | kOe | kUe | kPe;
constexpr uint16_t kConditionMask = kC0 | kC1 | kC2 | kC3;
constexpr uint16_t kPrecisionControlMask = 3U << 8U;
constexpr uint16_t kRoundingControlMask = 3U << 10U;
constexpr uint16_t kTopBias = 16383U;
constexpr uint64_t kIntegerBit = 0x8000000000000000ULL;

void EncodeExtended80(long double value, uint8_t* bytes) noexcept;
long double DecodeExtended80(const uint8_t* bytes, X87State& fpu) noexcept;

long double Indefinite() noexcept {
    return std::numeric_limits<long double>::quiet_NaN();
}

size_t PhysicalIndex(const X87State& fpu, unsigned logical) noexcept {
    return static_cast<size_t>((static_cast<unsigned>(fpu.top) + logical) & 7U);
}

void SyncTop(X87State& fpu) noexcept {
    fpu.statusWord = static_cast<uint16_t>((fpu.statusWord & ~kTopMask)
            | (static_cast<uint16_t>(fpu.top & 7U) << 11U));
}

void SyncTagWord(X87State& fpu) noexcept {
    uint16_t word = 0U;
    for (size_t i = 0; i < fpu.tags.size(); ++i) {
        word |= static_cast<uint16_t>(static_cast<uint16_t>(fpu.tags[i]) << (i * 2U));
    }
    fpu.tagWord = word;
}

long double QuantizeExtended80(long double value) noexcept {
    std::array<uint8_t, 10> bytes{};
    EncodeExtended80(value, bytes.data());
    X87State scratch;
    return DecodeExtended80(bytes.data(), scratch);
}

X87Tag Classify(long double value) noexcept {
    if (value == 0.0L) return X87Tag::Zero;
    if (!std::isfinite(value)) return X87Tag::Special;
    return X87Tag::Valid;
}

void RecomputePendingException(X87State& fpu) noexcept {
    const uint16_t activeUnmasked = static_cast<uint16_t>(
            (fpu.statusWord & kExceptionMask) & ~(fpu.controlWord & kExceptionMask));
    fpu.pendingUnmaskedException = activeUnmasked != 0U;
    if (fpu.pendingUnmaskedException) fpu.statusWord |= kEs;
    else fpu.statusWord &= static_cast<uint16_t>(~kEs);
}

void RaiseException(X87State& fpu, uint16_t exceptionFlag) noexcept {
    fpu.statusWord |= exceptionFlag;
    RecomputePendingException(fpu);
}

unsigned RequestedPrecisionBits(const X87State& fpu) noexcept {
    switch ((fpu.controlWord & kPrecisionControlMask) >> 8U) {
        case 0U: return 24U; // single precision
        case 2U: return 53U; // double precision
        case 3U: return 64U; // extended precision
        default: return 64U; // reserved PC encoding: keep extended request
    }
}

unsigned EffectivePrecisionBits(const X87State& fpu) noexcept {
    const unsigned hostBits = static_cast<unsigned>(std::numeric_limits<long double>::digits);
    const unsigned requested = RequestedPrecisionBits(fpu);
    return requested < hostBits ? requested : hostBits;
}

struct RoundedValue {
    long double value = 0.0L;
    bool inexact = false;
    bool incrementedMagnitude = false;
};

RoundedValue RoundToPrecision(const X87State& fpu, long double value) noexcept {
    RoundedValue rounded{value, false, false};
    if (!std::isfinite(value) || value == 0.0L) return rounded;

    const unsigned precision = EffectivePrecisionBits(fpu);
    if (precision == 0U) return rounded;

    const bool negative = std::signbit(value);
    int exponent = 0;
    const long double mantissa = std::frexp(std::fabs(value), &exponent);
    const long double scaled = std::ldexp(mantissa, static_cast<int>(precision));
    const long double integral = std::floor(scaled);
    const long double fraction = scaled - integral;
    rounded.inexact = fraction != 0.0L;

    bool increment = false;
    const unsigned rc = static_cast<unsigned>((fpu.controlWord & kRoundingControlMask) >> 10U);
    switch (rc) {
        case 0U: // nearest, ties to even
            increment = fraction > 0.5L
                    || (fraction == 0.5L && std::fmod(integral, 2.0L) != 0.0L);
            break;
        case 1U: // toward -infinity
            increment = negative && rounded.inexact;
            break;
        case 2U: // toward +infinity
            increment = !negative && rounded.inexact;
            break;
        case 3U: // toward zero
        default:
            increment = false;
            break;
    }
    rounded.incrementedMagnitude = increment;
    const long double significand = integral + (increment ? 1.0L : 0.0L);
    const long double magnitude = std::ldexp(significand, exponent - static_cast<int>(precision));
    rounded.value = negative ? -magnitude : magnitude;
    return rounded;
}

void RecordPrecisionResult(X87State& fpu, const RoundedValue& rounded) noexcept {
    if (!rounded.inexact) return;
    RaiseException(fpu, kPe);
    if (rounded.incrementedMagnitude) fpu.statusWord |= kC1;
    else fpu.statusWord &= static_cast<uint16_t>(~kC1);
}

void RaiseStackFault(X87State& fpu, bool overflow) noexcept {
    RaiseException(fpu, kIe);
    fpu.statusWord |= kSf;
    if (overflow) fpu.statusWord |= kC1;
    else fpu.statusWord &= static_cast<uint16_t>(~kC1);
}

long double ReadSt(X87State& fpu, unsigned logical) noexcept {
    const size_t physical = PhysicalIndex(fpu, logical);
    if (fpu.tags[physical] == X87Tag::Empty) {
        RaiseStackFault(fpu, false);
        return Indefinite();
    }
    return fpu.registers[physical];
}

void WriteSt(X87State& fpu, unsigned logical, long double value) noexcept {
    const size_t physical = PhysicalIndex(fpu, logical);
    value = QuantizeExtended80(value);
    fpu.registers[physical] = value;
    EncodeExtended80(value, fpu.binary80Registers[physical].data());
    fpu.tags[physical] = Classify(value);
    SyncTagWord(fpu);
}

bool Push(X87State& fpu, long double value) noexcept {
    const uint8_t newTop = static_cast<uint8_t>((fpu.top + 7U) & 7U);
    if (fpu.tags[newTop] != X87Tag::Empty) {
        RaiseStackFault(fpu, true);
        if (fpu.pendingUnmaskedException) return false;
        fpu.top = newTop;
        fpu.registers[newTop] = Indefinite();
        EncodeExtended80(fpu.registers[newTop], fpu.binary80Registers[newTop].data());
        fpu.tags[newTop] = X87Tag::Special;
    } else {
        fpu.top = newTop;
        value = QuantizeExtended80(value);
        fpu.registers[newTop] = value;
        EncodeExtended80(value, fpu.binary80Registers[newTop].data());
        fpu.tags[newTop] = Classify(value);
    }
    SyncTop(fpu);
    SyncTagWord(fpu);
    return true;
}

bool Pop(X87State& fpu) noexcept {
    const size_t current = PhysicalIndex(fpu, 0U);
    if (fpu.tags[current] == X87Tag::Empty) {
        RaiseStackFault(fpu, false);
        if (fpu.pendingUnmaskedException) return false;
    }
    fpu.tags[current] = X87Tag::Empty;
    fpu.registers[current] = 0.0L;
    fpu.binary80Registers[current].fill(0U);
    fpu.top = static_cast<uint8_t>((fpu.top + 1U) & 7U);
    SyncTop(fpu);
    SyncTagWord(fpu);
    return true;
}

void SetCompare(X87State& fpu, long double lhs, long double rhs) noexcept {
    fpu.statusWord &= static_cast<uint16_t>(~kConditionMask);
    if (std::isnan(lhs) || std::isnan(rhs)) {
        RaiseException(fpu, kIe);
        fpu.statusWord |= kC0 | kC2 | kC3;
    } else if (lhs < rhs) {
        fpu.statusWord |= kC0;
    } else if (lhs == rhs) {
        fpu.statusWord |= kC3;
    }
}

long double Divide(X87State& fpu, long double numerator, long double denominator) noexcept {
    if (std::isinf(numerator) && std::isinf(denominator)) {
        RaiseException(fpu, kIe);
        return Indefinite();
    }
    if (denominator == 0.0L) {
        if (numerator == 0.0L || std::isnan(numerator)) {
            RaiseException(fpu, kIe);
            return Indefinite();
        }
        RaiseException(fpu, kZe);
        const bool negative = std::signbit(numerator) != std::signbit(denominator);
        return std::copysign(std::numeric_limits<long double>::infinity(), negative ? -1.0L : 1.0L);
    }
    const long double result = numerator / denominator;
    if (std::isinf(result) && std::isfinite(numerator) && std::isfinite(denominator)) {
        RaiseException(fpu, kOe);
    } else if (result == 0.0L && numerator != 0.0L && denominator != 0.0L
            && std::isfinite(numerator) && std::isfinite(denominator)) {
        RaiseException(fpu, kUe);
    }
    return result;
}

long double BinaryOperation(X87State& fpu, unsigned group,
                            long double lhs, long double rhs) noexcept {
    if (std::fpclassify(lhs) == FP_SUBNORMAL || std::fpclassify(rhs) == FP_SUBNORMAL) {
        RaiseException(fpu, kDe);
    }
    if (group == 6U) return Divide(fpu, lhs, rhs);  // FDIV
    if (group == 7U) return Divide(fpu, rhs, lhs);  // FDIVR

    long double result = Indefinite();
    switch (group) {
        case 0U: result = lhs + rhs; break;  // FADD
        case 1U: result = lhs * rhs; break;  // FMUL
        case 4U: result = lhs - rhs; break;  // FSUB
        case 5U: result = rhs - lhs; break;  // FSUBR
        default: return Indefinite();
    }
    if (std::isnan(result) && !std::isnan(lhs) && !std::isnan(rhs)) {
        RaiseException(fpu, kIe);
    } else if (std::isinf(result) && std::isfinite(lhs) && std::isfinite(rhs)) {
        RaiseException(fpu, kOe);
    }
    return result;
}

X87ExecStatus ApplyArithmetic(X87State& fpu, unsigned destination,
                              unsigned group, long double lhs,
                              long double rhs) noexcept {
    // A stack read may itself have raised an unmasked stack fault before this
    // helper is entered. Never commit an arithmetic destination in that case.
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    long double result = BinaryOperation(fpu, group, lhs, rhs);
    const RoundedValue rounded = RoundToPrecision(fpu, result);
    if (std::isfinite(result) && std::isinf(rounded.value)) RaiseException(fpu, kOe);
    if (rounded.inexact && (rounded.value == 0.0L
            || std::fpclassify(rounded.value) == FP_SUBNORMAL)) {
        RaiseException(fpu, kUe);
    }
    RecordPrecisionResult(fpu, rounded);
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    WriteSt(fpu, destination, rounded.value);
    return X87ExecStatus::Executed;
}

void CommitBinary80(X87State& fpu, unsigned logical,
                    binary80::Value value) noexcept {
    const size_t physical = PhysicalIndex(fpu, logical);
    const auto bytes = value.ToBytes();
    fpu.binary80Registers[physical] = bytes;
    X87State scratch;
    fpu.registers[physical] = DecodeExtended80(bytes.data(), scratch);
    switch (binary80::Classify(value)) {
        case binary80::Class::Zero: fpu.tags[physical] = X87Tag::Zero; break;
        case binary80::Class::Normal: fpu.tags[physical] = X87Tag::Valid; break;
        default: fpu.tags[physical] = X87Tag::Special; break;
    }
    SyncTagWord(fpu);
}

std::array<uint8_t, 10> RawStackRegister(const X87State& fpu,
                                                unsigned logical) noexcept {
    const size_t physical = PhysicalIndex(fpu, logical);
    if (fpu.tags[physical] != X87Tag::Empty) return fpu.binary80Registers[physical];
    return binary80::Value{UINT64_C(0xC000000000000000), 0x7FFFU}.ToBytes();
}

bool PushBinary80(X87State& fpu, binary80::Value value) noexcept {
    const uint8_t newTop = static_cast<uint8_t>((fpu.top + 7U) & 7U);
    if (fpu.tags[newTop] != X87Tag::Empty) {
        RaiseStackFault(fpu, true);
        if (fpu.pendingUnmaskedException) return false;
        fpu.top = newTop;
        SyncTop(fpu);
        CommitBinary80(fpu, 0U, binary80::Value{
            UINT64_C(0xC000000000000000), 0x7FFFU
        });
        return true;
    }
    fpu.top = newTop;
    SyncTop(fpu);
    CommitBinary80(fpu, 0U, value);
    return true;
}

binary80::Rounding Binary80Rounding(const X87State& fpu) noexcept {
    switch ((fpu.controlWord & kRoundingControlMask) >> 10U) {
        case 1U: return binary80::Rounding::Down;
        case 2U: return binary80::Rounding::Up;
        case 3U: return binary80::Rounding::TowardZero;
        default: return binary80::Rounding::NearestEven;
    }
}

unsigned Binary80Precision(const X87State& fpu) noexcept {
    return RequestedPrecisionBits(fpu);
}

X87ExecStatus ApplyBinary80Arithmetic(X87State& fpu, unsigned destination,
                                      const std::array<uint8_t, 10>& lhsBytes,
                                      const std::array<uint8_t, 10>& rhsBytes,
                                      bool subtract, bool reverseSubtract) noexcept {
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    const binary80::Value lhs = binary80::Value::FromBytes(lhsBytes.data());
    const binary80::Value rhs = binary80::Value::FromBytes(rhsBytes.data());
    const binary80::Result result = subtract
            ? (reverseSubtract
                    ? binary80::Subtract(rhs, lhs, Binary80Rounding(fpu), Binary80Precision(fpu))
                    : binary80::Subtract(lhs, rhs, Binary80Rounding(fpu), Binary80Precision(fpu)))
            : binary80::Add(lhs, rhs, Binary80Rounding(fpu), Binary80Precision(fpu));

    if ((result.exceptions & binary80::Invalid) != 0U) RaiseException(fpu, kIe);
    if ((result.exceptions & binary80::DenormalOperand) != 0U) RaiseException(fpu, kDe);
    if ((result.exceptions & binary80::Overflow) != 0U) RaiseException(fpu, kOe);
    if ((result.exceptions & binary80::Underflow) != 0U) RaiseException(fpu, kUe);
    if ((result.exceptions & binary80::Inexact) != 0U) {
        RaiseException(fpu, kPe);
        if (result.roundedUp) fpu.statusWord |= kC1;
        else fpu.statusWord &= static_cast<uint16_t>(~kC1);
    }
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    CommitBinary80(fpu, destination, result.value);
    return X87ExecStatus::Executed;
}

X87ExecStatus ApplyBinary80MulDiv(X87State& fpu, unsigned destination,
                                  const std::array<uint8_t, 10>& lhsBytes,
                                  const std::array<uint8_t, 10>& rhsBytes,
                                  bool divide, bool reverseDivide = false) noexcept {
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    const binary80::Value lhs = binary80::Value::FromBytes(lhsBytes.data());
    const binary80::Value rhs = binary80::Value::FromBytes(rhsBytes.data());
    const binary80::Result result = divide
            ? (reverseDivide
                    ? binary80::Divide(rhs, lhs, Binary80Rounding(fpu), Binary80Precision(fpu))
                    : binary80::Divide(lhs, rhs, Binary80Rounding(fpu), Binary80Precision(fpu)))
            : binary80::Multiply(lhs, rhs, Binary80Rounding(fpu), Binary80Precision(fpu));

    if ((result.exceptions & binary80::Invalid) != 0U) RaiseException(fpu, kIe);
    if ((result.exceptions & binary80::DenormalOperand) != 0U) RaiseException(fpu, kDe);
    if ((result.exceptions & binary80::DivideByZero) != 0U) RaiseException(fpu, kZe);
    if ((result.exceptions & binary80::Overflow) != 0U) RaiseException(fpu, kOe);
    if ((result.exceptions & binary80::Underflow) != 0U) RaiseException(fpu, kUe);
    if ((result.exceptions & binary80::Inexact) != 0U) {
        RaiseException(fpu, kPe);
        if (result.roundedUp) fpu.statusWord |= kC1;
        else fpu.statusWord &= static_cast<uint16_t>(~kC1);
    }
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    CommitBinary80(fpu, destination, result.value);
    return X87ExecStatus::Executed;
}

std::array<uint8_t, 10> EncodeLongDouble80(long double value) noexcept {
    std::array<uint8_t, 10> bytes{};
    EncodeExtended80(value, bytes.data());
    return bytes;
}

X87ExecStatus ApplyCompare(X87State& fpu, long double lhs, long double rhs) noexcept {
    const uint16_t oldConditions = static_cast<uint16_t>(fpu.statusWord & kConditionMask);
    if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
    SetCompare(fpu, lhs, rhs);
    if (fpu.pendingUnmaskedException) {
        fpu.statusWord = static_cast<uint16_t>((fpu.statusWord & ~kConditionMask) | oldConditions);
        return X87ExecStatus::UnmaskedException;
    }
    return X87ExecStatus::Executed;
}

uint64_t ReadLe64(const uint8_t* bytes) noexcept {
    uint64_t value = 0U;
    for (unsigned i = 0; i < 8U; ++i) value |= static_cast<uint64_t>(bytes[i]) << (i * 8U);
    return value;
}

void WriteLe64(uint8_t* bytes, uint64_t value) noexcept {
    for (unsigned i = 0; i < 8U; ++i) bytes[i] = static_cast<uint8_t>(value >> (i * 8U));
}

long double DecodeExtended80(const uint8_t* bytes, X87State& fpu) noexcept {
    const uint64_t significand = ReadLe64(bytes);
    const uint16_t signExponent = static_cast<uint16_t>(bytes[8])
            | static_cast<uint16_t>(static_cast<uint16_t>(bytes[9]) << 8U);
    const bool negative = (signExponent & 0x8000U) != 0U;
    const unsigned exponent = signExponent & 0x7FFFU;
    long double value = 0.0L;

    if (exponent == 0x7FFFU) {
        if (significand == kIntegerBit) {
            value = std::numeric_limits<long double>::infinity();
        } else {
            value = Indefinite();
        }
    } else if (exponent == 0U) {
        if (significand != 0U) {
            RaiseException(fpu, kDe);
            value = std::ldexp(static_cast<long double>(significand), 1 - static_cast<int>(kTopBias) - 63);
        }
    } else if ((significand & kIntegerBit) == 0U) {
        // Unsupported unnormal encodings are converted to the x87 indefinite value.
        RaiseException(fpu, kIe);
        value = Indefinite();
    } else {
        value = std::ldexp(static_cast<long double>(significand),
                           static_cast<int>(exponent) - static_cast<int>(kTopBias) - 63);
    }
    return negative ? -value : value;
}

uint64_t RoundToU64(long double value) noexcept {
    if (!(value > 0.0L)) return 0U;
    const long double two64 = std::ldexp(1.0L, 64);
    if (value >= two64) return std::numeric_limits<uint64_t>::max();
    long double integral = 0.0L;
    const long double fraction = std::modf(value, &integral);
    uint64_t rounded = static_cast<uint64_t>(integral);
    if (fraction > 0.5L || (fraction == 0.5L && (rounded & 1U) != 0U)) ++rounded;
    return rounded;
}

void EncodeExtended80(long double value, uint8_t* bytes) noexcept {
    const bool negative = std::signbit(value);
    const uint16_t sign = negative ? 0x8000U : 0U;
    uint16_t exponentField = 0U;
    uint64_t significand = 0U;
    const long double absolute = std::fabs(value);

    if (std::isnan(absolute)) {
        exponentField = 0x7FFFU;
        significand = 0xC000000000000000ULL;
    } else if (std::isinf(absolute)) {
        exponentField = 0x7FFFU;
        significand = kIntegerBit;
    } else if (absolute != 0.0L) {
        int exponent = 0;
        const long double mantissa = std::frexp(absolute, &exponent);
        const int biased = exponent - 1 + static_cast<int>(kTopBias);
        if (biased >= 0x7FFF) {
            exponentField = 0x7FFFU;
            significand = kIntegerBit;
        } else if (biased <= 0) {
            const long double scaled = std::ldexp(absolute, 16445);
            significand = RoundToU64(scaled);
            if ((significand & kIntegerBit) != 0U) {
                exponentField = 1U;
                significand = kIntegerBit;
            }
        } else {
            const long double scaled = std::ldexp(mantissa, 64);
            const long double two64 = std::ldexp(1.0L, 64);
            if (scaled >= two64) {
                exponentField = static_cast<uint16_t>(biased + 1);
                significand = kIntegerBit;
                if (exponentField >= 0x7FFFU) {
                    exponentField = 0x7FFFU;
                    significand = kIntegerBit;
                }
            } else {
                exponentField = static_cast<uint16_t>(biased);
                significand = RoundToU64(scaled);
                if (significand < kIntegerBit) significand = kIntegerBit;
            }
        }
    }

    WriteLe64(bytes, significand);
    const uint16_t signExponent = static_cast<uint16_t>(sign | exponentField);
    bytes[8] = static_cast<uint8_t>(signExponent & 0xFFU);
    bytes[9] = static_cast<uint8_t>(signExponent >> 8U);
}

bool ReadReal32(const GuestMemory& memory, uint32_t address,
                X87State& fpu, long double* value) noexcept {
    uint32_t raw = 0U;
    if (value == nullptr || !memory.Read32(address, &raw)) return false;
    const uint32_t exponent = (raw >> 23U) & 0xFFU;
    const uint32_t fraction = raw & 0x7FFFFFU;
    if (exponent == 0U && fraction != 0U) RaiseException(fpu, kDe);
    *value = static_cast<long double>(std::bit_cast<float>(raw));
    return true;
}

bool ReadReal64(const GuestMemory& memory, uint32_t address,
                X87State& fpu, long double* value) noexcept {
    std::array<uint8_t, 8> bytes{};
    if (value == nullptr || !memory.ReadBytes(address, bytes.data(), bytes.size())) return false;
    const uint64_t raw = ReadLe64(bytes.data());
    const uint64_t exponent = (raw >> 52U) & 0x7FFU;
    const uint64_t fraction = raw & 0x000FFFFFFFFFFFFFULL;
    if (exponent == 0U && fraction != 0U) RaiseException(fpu, kDe);
    *value = static_cast<long double>(std::bit_cast<double>(raw));
    return true;
}

bool ReadReal80(const GuestMemory& memory, uint32_t address,
                X87State& fpu, long double* value) noexcept {
    std::array<uint8_t, 10> bytes{};
    if (value == nullptr || !memory.ReadBytes(address, bytes.data(), bytes.size())) return false;
    *value = DecodeExtended80(bytes.data(), fpu);
    return true;
}

template <typename T>
T ConvertToIeee(X87State& fpu, long double value, bool* suppressed) noexcept {
    T narrowed = static_cast<T>(value);
    bool inexact = false;
    const bool finiteInput = std::isfinite(value);
    const bool overflow = finiteInput
            && std::fabs(value) > static_cast<long double>(std::numeric_limits<T>::max());

    if (finiteInput) {
        long double represented = static_cast<long double>(narrowed);
        if (represented != value) {
            inexact = true;
            const unsigned rc = static_cast<unsigned>((fpu.controlWord & kRoundingControlMask) >> 10U);
            T direction = narrowed;
            bool adjust = false;
            switch (rc) {
                case 1U: // toward -infinity
                    adjust = represented > value;
                    direction = -std::numeric_limits<T>::infinity();
                    break;
                case 2U: // toward +infinity
                    adjust = represented < value;
                    direction = std::numeric_limits<T>::infinity();
                    break;
                case 3U: // toward zero
                    adjust = (value > 0.0L && represented > value)
                            || (value < 0.0L && represented < value);
                    direction = static_cast<T>(0);
                    break;
                default:
                    break; // host conversion supplies nearest-even
            }
            if (adjust) narrowed = std::nextafter(narrowed, direction);
        }
    }

    if (overflow) {
        RaiseException(fpu, kOe);
        inexact = true;
    }
    const bool tiny = finiteInput && value != 0.0L
            && (narrowed == static_cast<T>(0)
                || std::fpclassify(narrowed) == FP_SUBNORMAL);
    if (tiny && inexact) RaiseException(fpu, kUe);
    if (inexact) RaiseException(fpu, kPe);
    if (suppressed != nullptr) *suppressed = fpu.pendingUnmaskedException;
    return narrowed;
}

bool WriteReal32(GuestMemory& memory, uint32_t address, X87State& fpu,
                 long double value, bool* suppressed) noexcept {
    bool blocked = false;
    const float narrowed = ConvertToIeee<float>(fpu, value, &blocked);
    if (suppressed != nullptr) *suppressed = blocked;
    if (blocked) return true;
    return memory.Write32(address, std::bit_cast<uint32_t>(narrowed));
}

bool WriteReal64(GuestMemory& memory, uint32_t address, X87State& fpu,
                 long double value, bool* suppressed) noexcept {
    bool blocked = false;
    const double narrowed = ConvertToIeee<double>(fpu, value, &blocked);
    if (suppressed != nullptr) *suppressed = blocked;
    if (blocked) return true;
    std::array<uint8_t, 8> bytes{};
    WriteLe64(bytes.data(), std::bit_cast<uint64_t>(narrowed));
    return memory.WriteBytes(address, bytes.data(), bytes.size());
}

bool WriteReal80(GuestMemory& memory, uint32_t address, long double value) noexcept {
    std::array<uint8_t, 10> bytes{};
    EncodeExtended80(value, bytes.data());
    return memory.WriteBytes(address, bytes.data(), bytes.size());
}

binary80::Value Binary80FromIeee32(uint32_t raw) noexcept {
    const bool negative = (raw & 0x80000000U) != 0U;
    const uint32_t exponent = (raw >> 23U) & 0xFFU;
    const uint32_t fraction = raw & 0x7FFFFFU;
    uint64_t significand = 0U;
    uint16_t exponentField = 0U;
    if (exponent == 0xFFU) {
        exponentField = 0x7FFFU;
        significand = fraction == 0U
                ? kIntegerBit
                : (kIntegerBit | (static_cast<uint64_t>(fraction) << 40U));
    } else if (exponent == 0U) {
        if (fraction != 0U) {
            const unsigned shift = static_cast<unsigned>(std::countl_zero(fraction)) - 8U;
            significand = static_cast<uint64_t>(fraction) << (40U + shift);
            exponentField = static_cast<uint16_t>(16257U - shift);
        }
    } else {
        significand = kIntegerBit | (static_cast<uint64_t>(fraction) << 40U);
        exponentField = static_cast<uint16_t>(exponent + 16256U);
    }
    return binary80::Value{significand, static_cast<uint16_t>(
            (negative ? 0x8000U : 0U) | exponentField)};
}

binary80::Value Binary80FromIeee64(uint64_t raw) noexcept {
    const bool negative = (raw & UINT64_C(0x8000000000000000)) != 0U;
    const uint64_t exponent = (raw >> 52U) & 0x7FFU;
    const uint64_t fraction = raw & UINT64_C(0x000FFFFFFFFFFFFF);
    uint64_t significand = 0U;
    uint16_t exponentField = 0U;
    if (exponent == 0x7FFU) {
        exponentField = 0x7FFFU;
        significand = fraction == 0U
                ? kIntegerBit
                : (kIntegerBit | (fraction << 11U));
    } else if (exponent == 0U) {
        if (fraction != 0U) {
            const unsigned shift = static_cast<unsigned>(std::countl_zero(fraction));
            significand = fraction << shift;
            exponentField = static_cast<uint16_t>(15372U - shift);
        }
    } else {
        significand = kIntegerBit | (fraction << 11U);
        exponentField = static_cast<uint16_t>(exponent + 15360U);
    }
    return binary80::Value{significand, static_cast<uint16_t>(
            (negative ? 0x8000U : 0U) | exponentField)};
}

bool ReadMemoryBinary80(uint8_t opcode, uint32_t address, X87State& fpu,
                        GuestMemory& memory,
                        std::array<uint8_t, 10>* bytes) noexcept {
    if (bytes == nullptr) return false;
    binary80::Value value{};
    if (opcode == 0xD8U) {
        uint32_t raw = 0U;
        if (!memory.Read32(address, &raw)) return false;
        if (((raw >> 23U) & 0xFFU) == 0U && (raw & 0x7FFFFFU) != 0U) {
            RaiseException(fpu, kDe);
        }
        value = Binary80FromIeee32(raw);
    } else if (opcode == 0xDCU) {
        std::array<uint8_t, 8> rawBytes{};
        if (!memory.ReadBytes(address, rawBytes.data(), rawBytes.size())) return false;
        const uint64_t raw = ReadLe64(rawBytes.data());
        if (((raw >> 52U) & 0x7FFU) == 0U
                && (raw & UINT64_C(0x000FFFFFFFFFFFFF)) != 0U) {
            RaiseException(fpu, kDe);
        }
        value = Binary80FromIeee64(raw);
    } else {
        return false;
    }
    *bytes = value.ToBytes();
    return true;
}

bool LoadMemoryValue(uint8_t opcode, unsigned group, uint32_t address,
                     CpuState& state, GuestMemory& memory, long double* value) noexcept {
    if (opcode == 0xD8U) return ReadReal32(memory, address, state.x87, value);
    if (opcode == 0xDCU) return ReadReal64(memory, address, state.x87, value);
    if (opcode == 0xD9U && group == 0U) return ReadReal32(memory, address, state.x87, value);
    if (opcode == 0xDDU && group == 0U) return ReadReal64(memory, address, state.x87, value);
    if (opcode == 0xDBU && group == 5U) return ReadReal80(memory, address, state.x87, value);
    return false;
}

X87ExecStatus StoreMemoryValue(uint8_t opcode, unsigned group, uint32_t address,
                                CpuState& state, GuestMemory& memory,
                                long double value) noexcept {
    bool suppressed = false;
    if (opcode == 0xD8U || (opcode == 0xD9U && (group == 2U || group == 3U))) {
        return WriteReal32(memory, address, state.x87, value, &suppressed)
                ? (suppressed ? X87ExecStatus::UnmaskedException : X87ExecStatus::Executed)
                : X87ExecStatus::MemoryFault;
    }
    if (opcode == 0xDCU || (opcode == 0xDDU && (group == 2U || group == 3U))) {
        return WriteReal64(memory, address, state.x87, value, &suppressed)
                ? (suppressed ? X87ExecStatus::UnmaskedException : X87ExecStatus::Executed)
                : X87ExecStatus::MemoryFault;
    }
    if (opcode == 0xDBU && group == 7U) {
        return WriteReal80(memory, address, value)
                ? X87ExecStatus::Executed : X87ExecStatus::MemoryFault;
    }
    return X87ExecStatus::InvalidOpcode;
}

X87ExecStatus ExecuteMemoryInstruction(uint8_t opcode, unsigned group,
                                       uint32_t address, CpuState& state,
                                       GuestMemory& memory) noexcept {
    X87State& fpu = state.x87;
    if (opcode == 0xD9U) {
        if (group == 0U) {
            const bool pendingBefore = fpu.pendingUnmaskedException;
            long double value = 0.0L;
            if (!LoadMemoryValue(opcode, group, address, state, memory, &value)) return X87ExecStatus::MemoryFault;
            if (!pendingBefore && fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            return Push(fpu, value) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (group == 2U || group == 3U) {
            const long double value = ReadSt(fpu, 0U);
            const X87ExecStatus storeStatus = StoreMemoryValue(opcode, group, address, state, memory, value);
            if (storeStatus != X87ExecStatus::Executed) return storeStatus;
            if (group == 3U && !Pop(fpu)) return X87ExecStatus::UnmaskedException;
            return X87ExecStatus::Executed;
        }
        if (group == 5U) {
            uint16_t control = 0U;
            if (!memory.Read16(address, &control)) return X87ExecStatus::MemoryFault;
            fpu.controlWord = control;
            RecomputePendingException(fpu);
            return X87ExecStatus::Executed;
        }
        if (group == 7U) return memory.Write16(address, fpu.controlWord)
                ? X87ExecStatus::Executed : X87ExecStatus::MemoryFault;
        return X87ExecStatus::InvalidOpcode;
    }
    if (opcode == 0xDDU) {
        if (group == 0U) {
            const bool pendingBefore = fpu.pendingUnmaskedException;
            long double value = 0.0L;
            if (!LoadMemoryValue(opcode, group, address, state, memory, &value)) return X87ExecStatus::MemoryFault;
            if (!pendingBefore && fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            return Push(fpu, value) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (group == 2U || group == 3U) {
            const long double value = ReadSt(fpu, 0U);
            const X87ExecStatus storeStatus = StoreMemoryValue(opcode, group, address, state, memory, value);
            if (storeStatus != X87ExecStatus::Executed) return storeStatus;
            if (group == 3U && !Pop(fpu)) return X87ExecStatus::UnmaskedException;
            return X87ExecStatus::Executed;
        }
        if (group == 7U) return memory.Write16(address, fpu.statusWord)
                ? X87ExecStatus::Executed : X87ExecStatus::MemoryFault;
        return X87ExecStatus::InvalidOpcode;
    }
    if (opcode == 0xDBU) {
        if (group == 5U) {
            std::array<uint8_t, 10> bytes{};
            if (!memory.ReadBytes(address, bytes.data(), bytes.size())) return X87ExecStatus::MemoryFault;
            binary80::Value value = binary80::Value::FromBytes(bytes.data());
            const binary80::Class classification = binary80::Classify(value);
            if (classification == binary80::Class::Subnormal
                    || classification == binary80::Class::PseudoDenormal) {
                RaiseException(fpu, kDe);
                if (classification == binary80::Class::PseudoDenormal) {
                    value.signExponent = static_cast<uint16_t>((value.signExponent & 0x8000U) | 1U);
                }
            } else if (classification == binary80::Class::Unnormal
                    || classification == binary80::Class::Unsupported) {
                RaiseException(fpu, kIe);
                value = binary80::Value{UINT64_C(0xC000000000000000), 0x7FFFU};
            }
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            return PushBinary80(fpu, value) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (group == 7U) {
            const size_t physical = PhysicalIndex(fpu, 0U);
            const bool wasEmpty = fpu.tags[physical] == X87Tag::Empty;
            const long double value = ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto bytes = wasEmpty ? EncodeLongDouble80(value) : fpu.binary80Registers[physical];
            if (!memory.WriteBytes(address, bytes.data(), bytes.size())) return X87ExecStatus::MemoryFault;
            if (!Pop(fpu)) return X87ExecStatus::UnmaskedException;
            return X87ExecStatus::Executed;
        }
        return X87ExecStatus::InvalidOpcode;
    }

    if (opcode == 0xD8U || opcode == 0xDCU) {
        if (group == 1U || group == 6U || group == 7U) {
            (void)ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            std::array<uint8_t, 10> rhsBytes{};
            if (!ReadMemoryBinary80(opcode, address, fpu, memory, &rhsBytes)) {
                return X87ExecStatus::MemoryFault;
            }
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto lhsBytes = RawStackRegister(fpu, 0U);
            return ApplyBinary80MulDiv(fpu, 0U, lhsBytes, rhsBytes,
                                       group != 1U, group == 7U);
        }
        const bool pendingBeforeLoad = fpu.pendingUnmaskedException;
        long double rhs = 0.0L;
        if (!LoadMemoryValue(opcode, group, address, state, memory, &rhs)) return X87ExecStatus::MemoryFault;
        if (!pendingBeforeLoad && fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
        if (group == 2U || group == 3U) {
            const X87ExecStatus compareStatus = ApplyCompare(fpu, ReadSt(fpu, 0U), rhs);
            if (compareStatus != X87ExecStatus::Executed) return compareStatus;
            if (group == 3U && !Pop(fpu)) return X87ExecStatus::UnmaskedException;
            return X87ExecStatus::Executed;
        }
        if (group == 0U || group == 4U || group == 5U) {
            (void)ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto lhsBytes = RawStackRegister(fpu, 0U);
            const auto rhsBytes = EncodeLongDouble80(rhs);
            return ApplyBinary80Arithmetic(fpu, 0U, lhsBytes, rhsBytes,
                                           group != 0U, group == 5U);
        }
    }
    return X87ExecStatus::InvalidOpcode;
}

X87ExecStatus ExecuteRegisterInstruction(uint8_t opcode, uint8_t modrm,
                                          uint8_t registerIndex, CpuState& state) noexcept {
    X87State& fpu = state.x87;
    const unsigned group = static_cast<unsigned>((modrm >> 3U) & 7U);
    const unsigned index = registerIndex & 7U;

    if (opcode == 0xD8U) {
        const long double st0 = ReadSt(fpu, 0U);
        const long double sti = ReadSt(fpu, index);
        if (group == 2U || group == 3U) {
            const X87ExecStatus compareStatus = ApplyCompare(fpu, st0, sti);
            if (compareStatus != X87ExecStatus::Executed) return compareStatus;
            if (group == 3U && !Pop(fpu)) return X87ExecStatus::UnmaskedException;
            return X87ExecStatus::Executed;
        }
        if (group == 0U || group == 4U || group == 5U) {
            const auto lhsBytes = RawStackRegister(fpu, 0U);
            const auto rhsBytes = RawStackRegister(fpu, index);
            return ApplyBinary80Arithmetic(fpu, 0U, lhsBytes, rhsBytes,
                                           group != 0U, group == 5U);
        }
        if (group == 1U || group == 6U || group == 7U) {
            const auto lhsBytes = RawStackRegister(fpu, 0U);
            const auto rhsBytes = RawStackRegister(fpu, index);
            return ApplyBinary80MulDiv(fpu, 0U, lhsBytes, rhsBytes,
                                       group != 1U, group == 7U);
        }
        return ApplyArithmetic(fpu, 0U, group, st0, sti);
    }

    // DC register forms write ST(i), with ST(0) as the second operand.
    // The multiply/divide subset is routed through the same integer-only core.
    if (opcode == 0xDCU && (group == 1U || group == 6U || group == 7U)) {
        (void)ReadSt(fpu, 0U);
        (void)ReadSt(fpu, index);
        if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
        const auto st0Bytes = RawStackRegister(fpu, 0U);
        const auto stiBytes = RawStackRegister(fpu, index);
        const bool divide = group != 1U;
        const bool reverse = group == 6U; // FDIVR ST(i),ST(0): ST(i) = ST(0) / ST(i)
        return ApplyBinary80MulDiv(fpu, index, stiBytes, st0Bytes, divide, reverse);
    }

    if (opcode == 0xD9U) {
        if (modrm >= 0xC0U && modrm <= 0xC7U) {
            (void)ReadSt(fpu, index);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto bytes = RawStackRegister(fpu, index);
            return PushBinary80(fpu, binary80::Value::FromBytes(bytes.data()))
                    ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (modrm >= 0xD8U && modrm <= 0xDFU) {
            const long double value = ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            WriteSt(fpu, index, value);
            return Pop(fpu) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (modrm == 0xD0U) return X87ExecStatus::Executed;  // FNOP
        if (modrm == 0xE0U || modrm == 0xE1U) {
            (void)ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            auto bytes = RawStackRegister(fpu, 0U);
            if (modrm == 0xE0U) bytes[9] ^= 0x80U;
            else bytes[9] &= 0x7FU;
            CommitBinary80(fpu, 0U, binary80::Value::FromBytes(bytes.data()));
            return X87ExecStatus::Executed;
        }
        if (modrm == 0xE4U) {
            SetCompare(fpu, ReadSt(fpu, 0U), 0.0L);  // FTST
            return X87ExecStatus::Executed;
        }
        if (modrm == 0xE8U) {
            return Push(fpu, 1.0L) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException; // FLD1
        }
        if (modrm == 0xEEU) {
            return Push(fpu, 0.0L) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException; // FLDZ
        }
        return X87ExecStatus::UnsupportedInstruction;
    }

    if (opcode == 0xDDU) {
        if (modrm >= 0xD0U && modrm <= 0xD7U) {
            (void)ReadSt(fpu, 0U);  // FST ST(i)
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto bytes = RawStackRegister(fpu, 0U);
            CommitBinary80(fpu, index, binary80::Value::FromBytes(bytes.data()));
            return X87ExecStatus::Executed;
        }
        if (modrm >= 0xD8U && modrm <= 0xDFU) {
            (void)ReadSt(fpu, 0U);
            if (fpu.pendingUnmaskedException) return X87ExecStatus::UnmaskedException;
            const auto bytes = RawStackRegister(fpu, 0U);
            CommitBinary80(fpu, index, binary80::Value::FromBytes(bytes.data()));  // FSTP ST(i)
            return Pop(fpu) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        return X87ExecStatus::UnsupportedInstruction;
    }

    if (opcode == 0xDEU) {
        const long double st0 = ReadSt(fpu, 0U);
        const long double sti = ReadSt(fpu, index);
        if (group == 3U) {
            const X87ExecStatus compareStatus = ApplyCompare(fpu, st0, sti); // FCOMP ST(i)
            if (compareStatus != X87ExecStatus::Executed) return compareStatus;
            return Pop(fpu) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        if (group == 0U || group == 1U || (group >= 4U && group <= 7U)) {
            unsigned operation = group;
            long double lhs = sti;
            long double rhs = st0;
            switch (group) {
                case 0U: lhs = sti; rhs = st0; break; // FADDP ST(i), ST(0)
                case 1U: lhs = sti; rhs = st0; break; // FMULP
                case 4U: operation = 4U; lhs = st0; rhs = sti; break; // FSUBRP
                case 5U: operation = 4U; lhs = sti; rhs = st0; break; // FSUBP
                case 6U: operation = 6U; lhs = st0; rhs = sti; break; // FDIVRP
                case 7U: operation = 6U; lhs = sti; rhs = st0; break; // FDIVP
                default: break;
            }
            X87ExecStatus arithmeticStatus = X87ExecStatus::InvalidOpcode;
            if (operation == 0U || operation == 4U) {
                const auto lhsBytes = group == 0U
                        ? RawStackRegister(fpu, index)
                        : (group == 4U
                                ? RawStackRegister(fpu, 0U)
                                : RawStackRegister(fpu, index));
                const auto rhsBytes = group == 0U
                        ? RawStackRegister(fpu, 0U)
                        : (group == 4U
                                ? RawStackRegister(fpu, index)
                                : RawStackRegister(fpu, 0U));
                arithmeticStatus = ApplyBinary80Arithmetic(fpu, index, lhsBytes, rhsBytes,
                                                           operation == 4U, false);
            } else if (operation == 1U || operation == 6U) {
                const auto lhsBytes = (group == 6U)
                        ? RawStackRegister(fpu, 0U) : RawStackRegister(fpu, index);
                const auto rhsBytes = (group == 6U)
                        ? RawStackRegister(fpu, index) : RawStackRegister(fpu, 0U);
                arithmeticStatus = ApplyBinary80MulDiv(fpu, index, lhsBytes, rhsBytes,
                                                        operation == 6U, false);
            } else {
                arithmeticStatus = ApplyArithmetic(fpu, index, operation, lhs, rhs);
            }
            if (arithmeticStatus != X87ExecStatus::Executed) return arithmeticStatus;
            return Pop(fpu) ? X87ExecStatus::Executed : X87ExecStatus::UnmaskedException;
        }
        return X87ExecStatus::InvalidOpcode;
    }

    return X87ExecStatus::UnsupportedInstruction;
}

}  // namespace

X87ExecStatus ExecuteX87(uint8_t opcode, uint8_t modrm,
                         bool isRegister, uint8_t registerIndex,
                         uint32_t memoryAddress, CpuState& state,
                         GuestMemory& memory) noexcept {
    X87State& fpu = state.x87;
    if (opcode == 0xDFU && isRegister && modrm == 0xE0U) {
        const uint16_t status = fpu.statusWord;
        state.gpr[static_cast<size_t>(Gpr::Eax)] = (state.gpr[static_cast<size_t>(Gpr::Eax)] & 0xFFFF0000U) | status;
        return X87ExecStatus::Executed;  // FNSTSW AX
    }
    if (opcode == 0xDBU && isRegister && modrm == 0xE2U) {
        fpu.statusWord &= static_cast<uint16_t>(~(kExceptionMask | kSf | kEs | kBusy));
        fpu.pendingUnmaskedException = false;
        return X87ExecStatus::Executed;  // FNCLEX
    }
    if (opcode == 0xDBU && isRegister && modrm == 0xE3U) {
        fpu.Reset();  // FNINIT
        return X87ExecStatus::Executed;
    }

    if (isRegister) return ExecuteRegisterInstruction(opcode, modrm, registerIndex, state);
    return ExecuteMemoryInstruction(opcode, static_cast<unsigned>((modrm >> 3U) & 7U),
                                     memoryAddress, state, memory);
}

const char* X87FeatureSummary() noexcept {
    return "Stage 3I x87: deterministic integer binary80 FADD/FSUB/FSUBR/FMUL/FDIV paths and pop forms, explicit 24/53/64-bit precision, guard/round/sticky rounding, four rounding modes, arithmetic exception flags, canonical m80 load/store and register copies; Stage 3G ten-byte register images and Stage 3F control-word/deferred-exception state retained; host long double remains for the register mirror, comparisons and IEEE32/64 narrowing conversions; other unimplemented x87 families remain outside the deterministic core";
}

const char* X87PrecisionModelSummary() noexcept {
    static const std::string summary = [] {
        return std::string("x87 software binary80 add/sub/mul/div: PC 24/53/64 with deterministic integer rounding; host long-double significand remains for register mirroring, comparisons and narrowing stores: ")
                + std::to_string(std::numeric_limits<long double>::digits)
                + " bits. Other x87 instruction families and complete exception delivery remain incomplete.";
    }();
    return summary.c_str();
}

bool X87InstructionIsNoWait(uint8_t opcode, uint8_t modrm, bool isRegister) noexcept {
    if (opcode == 0xD9U && !isRegister && ((modrm >> 3U) & 7U) == 7U) return true; // FNSTCW m16
    if (opcode == 0xDDU && !isRegister && ((modrm >> 3U) & 7U) == 7U) return true; // FNSTSW m16
    if (opcode == 0xDFU && isRegister && modrm == 0xE0U) return true; // FNSTSW AX
    if (opcode == 0xDBU && isRegister && (modrm == 0xE2U || modrm == 0xE3U)) return true; // FNCLEX/FNINIT
    return false;
}

}  // namespace ogx::cpu::x86
