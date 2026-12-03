#pragma once

#include <array>
#include <cstdint>

namespace ogx::cpu::x86::binary80 {

/** Canonical Intel-compatible 80-bit extended-real payload.
 *  Bytes are stored as a 64-bit little-endian explicit significand followed
 *  by a 16-bit little-endian sign/exponent word.
 */
struct Value {
    uint64_t significand = 0U;
    uint16_t signExponent = 0U;

    static Value FromBytes(const uint8_t* bytes) noexcept;
    std::array<uint8_t, 10> ToBytes() const noexcept;
    bool Negative() const noexcept { return (signExponent & 0x8000U) != 0U; }
    uint16_t Exponent() const noexcept { return static_cast<uint16_t>(signExponent & 0x7FFFU); }
};

enum class Class : uint8_t {
    Zero, Subnormal, PseudoDenormal, Normal, Infinity, QuietNaN,
    SignalingNaN, Unnormal, Unsupported
};

enum class Rounding : uint8_t { NearestEven, Down, Up, TowardZero };

enum Exception : uint8_t {
    ExceptionNone = 0U,
    Invalid = 1U << 0U,
    DenormalOperand = 1U << 1U,
    Overflow = 1U << 2U,
    Underflow = 1U << 3U,
    Inexact = 1U << 4U,
    DivideByZero = 1U << 5U
};

struct Result {
    Value value{};
    uint8_t exceptions = ExceptionNone;
    bool roundedUp = false;
};

Class Classify(Value value) noexcept;
Result Add(Value lhs, Value rhs, Rounding rounding = Rounding::NearestEven,
           unsigned precisionBits = 64U) noexcept;
Result Subtract(Value lhs, Value rhs, Rounding rounding = Rounding::NearestEven,
                unsigned precisionBits = 64U) noexcept;
Result Multiply(Value lhs, Value rhs, Rounding rounding = Rounding::NearestEven,
                unsigned precisionBits = 64U) noexcept;
Result Divide(Value numerator, Value denominator, Rounding rounding = Rounding::NearestEven,
              unsigned precisionBits = 64U) noexcept;

}  // namespace ogx::cpu::x86::binary80
