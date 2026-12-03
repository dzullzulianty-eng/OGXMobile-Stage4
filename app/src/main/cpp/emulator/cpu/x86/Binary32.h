#pragma once

#include <cstdint>

namespace ogx::cpu::x86::binary32 {

enum class Rounding : uint8_t { NearestEven, Down, Up, TowardZero };
enum class Operation : uint8_t { Add, Subtract, Multiply, Divide };

enum Exception : uint8_t {
    None = 0U,
    Invalid = 1U << 0U,
    DenormalOperand = 1U << 1U,
    DivideByZero = 1U << 2U,
    Overflow = 1U << 3U,
    Underflow = 1U << 4U,
    Inexact = 1U << 5U
};

struct Result {
    uint32_t bits = 0U;
    uint8_t exceptions = None;
};

/** Deterministic IEEE-754 binary32 operation implemented through the integer-only
 *  Binary80 arithmetic core. No host float arithmetic or host rounding mode is used.
 *  The returned exception bits use the architectural MXCSR bit positions 0..5.
 */
Result Execute(uint32_t lhs, uint32_t rhs, Operation operation,
               Rounding rounding, bool flushToZero) noexcept;

}  // namespace ogx::cpu::x86::binary32
