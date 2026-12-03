#include "X86Interpreter.h"
#include "X87Fpu.h"
#include "Binary32.h"
#include "FxState.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ogx::cpu::x86 {
namespace {

class Cursor {
public:
    Cursor(const GuestMemory& memory, uint32_t address) : memory_(memory), address_(address) {}

    bool Read8(uint8_t* value) {
        if (!memory_.Fetch8(address_, value)) return false;
        ++address_;  // 32-bit EIP naturally wraps at the address-space boundary.
        return true;
    }
    bool Read16(uint16_t* value) {
        if (!memory_.Fetch16(address_, value)) return false;
        address_ += 2U;  // x86 EIP arithmetic is 32-bit and wraps naturally.
        return true;
    }
    bool Read32(uint32_t* value) {
        if (!memory_.Fetch32(address_, value)) return false;
        address_ += 4U;
        return true;
    }
    uint32_t Position() const noexcept { return address_; }
    void RewindOne() noexcept { --address_; }

private:
    const GuestMemory& memory_;
    uint32_t address_;
};

constexpr uint32_t WidthMask(unsigned width) noexcept {
    return width == 8U ? 0xFFU : width == 16U ? 0xFFFFU : 0xFFFFFFFFU;
}

constexpr uint32_t SignBit(unsigned width) noexcept {
    return width == 8U ? 0x80U : width == 16U ? 0x8000U : 0x80000000U;
}

uint32_t ReadRegister(const CpuState& state, uint8_t index, unsigned width) noexcept {
    if (width == 8U) {
        const uint8_t parent = static_cast<uint8_t>(index & 3U);
        const unsigned shift = index < 4U ? 0U : 8U;
        return (state.gpr[parent] >> shift) & 0xFFU;
    }
    const uint32_t value = state.gpr[index & 7U];
    return value & WidthMask(width);
}

void WriteRegister(CpuState& state, uint8_t index, unsigned width, uint32_t value) noexcept {
    value &= WidthMask(width);
    if (width == 8U) {
        const uint8_t parent = static_cast<uint8_t>(index & 3U);
        const unsigned shift = index < 4U ? 0U : 8U;
        const uint32_t mask = 0xFFU << shift;
        state.gpr[parent] = (state.gpr[parent] & ~mask) | (value << shift);
    } else if (width == 16U) {
        state.gpr[index & 7U] = (state.gpr[index & 7U] & 0xFFFF0000U) | value;
    } else {
        state.gpr[index & 7U] = value;
    }
}

bool EvenParity(uint8_t value) noexcept {
    value ^= static_cast<uint8_t>(value >> 4U);
    value &= 0x0FU;
    return ((0x6996U >> value) & 1U) == 0U;
}

void SetSzp(CpuState& state, uint32_t result, unsigned width) noexcept {
    const uint32_t mask = WidthMask(width);
    const uint32_t sign = SignBit(width);
    state.eflags &= ~(flag::Zero | flag::Sign | flag::Parity);
    result &= mask;
    if (result == 0U) state.eflags |= flag::Zero;
    if ((result & sign) != 0U) state.eflags |= flag::Sign;
    if (EvenParity(static_cast<uint8_t>(result & 0xFFU))) state.eflags |= flag::Parity;
    state.eflags |= flag::Reserved;
}

uint32_t Add(CpuState& state, uint32_t lhs, uint32_t rhs, unsigned width) noexcept {
    const uint32_t mask = WidthMask(width);
    const uint32_t sign = SignBit(width);
    const uint64_t wide = static_cast<uint64_t>(lhs & mask) + static_cast<uint64_t>(rhs & mask);
    const uint32_t result = static_cast<uint32_t>(wide) & mask;
    state.eflags &= ~(flag::Carry | flag::Overflow | flag::AuxiliaryCarry);
    if ((wide >> width) != 0U) state.eflags |= flag::Carry;
    if (((~(lhs ^ rhs) & (lhs ^ result)) & sign) != 0U) state.eflags |= flag::Overflow;
    if (((lhs ^ rhs ^ result) & 0x10U) != 0U) state.eflags |= flag::AuxiliaryCarry;
    SetSzp(state, result, width);
    return result;
}

uint32_t Sub(CpuState& state, uint32_t lhs, uint32_t rhs, unsigned width) noexcept {
    const uint32_t mask = WidthMask(width);
    const uint32_t sign = SignBit(width);
    lhs &= mask;
    rhs &= mask;
    const uint32_t result = (lhs - rhs) & mask;
    state.eflags &= ~(flag::Carry | flag::Overflow | flag::AuxiliaryCarry);
    if (lhs < rhs) state.eflags |= flag::Carry;
    if ((((lhs ^ rhs) & (lhs ^ result)) & sign) != 0U) state.eflags |= flag::Overflow;
    if (((lhs ^ rhs ^ result) & 0x10U) != 0U) state.eflags |= flag::AuxiliaryCarry;
    SetSzp(state, result, width);
    return result;
}

uint32_t Logic(CpuState& state, uint32_t result, unsigned width) noexcept {
    state.eflags &= ~(flag::Carry | flag::Overflow);
    SetSzp(state, result, width);
    return result & WidthMask(width);
}

void SetCarryOverflow(CpuState& state, bool carry, bool overflow) noexcept {
    state.eflags &= ~(flag::Carry | flag::Overflow);
    if (carry) state.eflags |= flag::Carry;
    if (overflow) state.eflags |= flag::Overflow;
    state.eflags |= flag::Reserved;
}

/** Execute the Group-2 rotate/shift operations. Undefined flags are deliberately
 *  preserved rather than filled with guessed values. Counts are masked to 5 bits
 *  before the operand-specific rotate reduction required by x86.
 */
bool ExecuteShiftRotate(CpuState& state, uint32_t input, unsigned width,
                        uint8_t group, uint8_t rawCount, uint32_t* output) noexcept {
    if (output == nullptr || (width != 8U && width != 16U && width != 32U)
            || group > 7U || group == 6U) {
        return false;
    }

    const uint32_t mask = WidthMask(width);
    const uint32_t sign = SignBit(width);
    uint32_t value = input & mask;
    unsigned count = static_cast<unsigned>(rawCount & 0x1FU);

    const bool rotate = group <= 3U;
    if (rotate) {
        count %= (group <= 1U) ? width : (width + 1U);
        if (count == 0U) {
            *output = value;
            return true;
        }

        bool carry = state.TestFlag(flag::Carry);
        for (unsigned i = 0; i < count; ++i) {
            if (group == 0U) {  // ROL
                carry = (value & sign) != 0U;
                value = ((value << 1U) & mask) | (carry ? 1U : 0U);
            } else if (group == 1U) {  // ROR
                carry = (value & 1U) != 0U;
                value = (value >> 1U) | (carry ? sign : 0U);
            } else if (group == 2U) {  // RCL
                const bool oldCarry = carry;
                carry = (value & sign) != 0U;
                value = ((value << 1U) & mask) | (oldCarry ? 1U : 0U);
            } else {  // RCR
                const bool oldCarry = carry;
                carry = (value & 1U) != 0U;
                value = (value >> 1U) | (oldCarry ? sign : 0U);
            }
        }

        bool overflow = state.TestFlag(flag::Overflow);  // Preserve undefined OF for count != 1.
        if (count == 1U) {
            if (group == 0U || group == 2U) {
                overflow = ((value & sign) != 0U) != carry;
            } else {
                const bool msb = (value & sign) != 0U;
                const bool nextMsb = (value & (sign >> 1U)) != 0U;
                overflow = msb != nextMsb;
            }
        }
        SetCarryOverflow(state, carry, overflow);
        *output = value;
        return true;
    }

    if (count == 0U) {
        *output = value;
        return true;
    }

    bool carry = state.TestFlag(flag::Carry);  // Undefined for oversized shifts: preserve it.
    bool carryDefined = false;
    bool overflow = state.TestFlag(flag::Overflow);  // Undefined except for count == 1.

    if (group == 4U || group == 6U) {  // SHL/SAL
        if (count <= width) {
            carry = ((value >> (width - count)) & 1U) != 0U;
            carryDefined = true;
        }
        value = count >= width ? 0U : ((value << count) & mask);
        if (count == 1U) overflow = ((value & sign) != 0U) != carry;
    } else if (group == 5U) {  // SHR
        if (count <= width) {
            carry = ((value >> (count - 1U)) & 1U) != 0U;
            carryDefined = true;
        }
        const bool originalSign = (value & sign) != 0U;
        value = count >= width ? 0U : (value >> count);
        if (count == 1U) overflow = originalSign;
    } else {  // SAR
        const bool negative = (value & sign) != 0U;
        if (count <= width) {
            carry = ((value >> (count - 1U)) & 1U) != 0U;
            carryDefined = true;
        }
        if (count >= width) {
            value = negative ? mask : 0U;
        } else {
            value >>= count;
            if (negative) value |= (mask ^ (mask >> count));
        }
        if (count == 1U) overflow = false;
    }

    // Shift instructions define SF/ZF/PF; AF is architecturally undefined.
    SetSzp(state, value, width);
    if (carryDefined) {
        if (carry) state.eflags |= flag::Carry;
        else state.eflags &= ~flag::Carry;
    }
    if (count == 1U) {
        if (overflow) state.eflags |= flag::Overflow;
        else state.eflags &= ~flag::Overflow;
    }
    state.eflags |= flag::Reserved;
    *output = value & mask;
    return true;
}

bool Condition(const CpuState& state, uint8_t condition) noexcept {
    const bool cf = state.TestFlag(flag::Carry);
    const bool pf = state.TestFlag(flag::Parity);
    const bool zf = state.TestFlag(flag::Zero);
    const bool sf = state.TestFlag(flag::Sign);
    const bool of = state.TestFlag(flag::Overflow);
    switch (condition & 0x0FU) {
        case 0x0: return of;
        case 0x1: return !of;
        case 0x2: return cf;
        case 0x3: return !cf;
        case 0x4: return zf;
        case 0x5: return !zf;
        case 0x6: return cf || zf;
        case 0x7: return !cf && !zf;
        case 0x8: return sf;
        case 0x9: return !sf;
        case 0xA: return pf;
        case 0xB: return !pf;
        case 0xC: return sf != of;
        case 0xD: return sf == of;
        case 0xE: return zf || (sf != of);
        case 0xF: return !zf && (sf == of);
        default: return false;
    }
}


int64_t SignedOperand(uint32_t value, unsigned width) noexcept {
    if (width == 16U) return static_cast<int64_t>(std::bit_cast<int16_t>(static_cast<uint16_t>(value)));
    return static_cast<int64_t>(std::bit_cast<int32_t>(value));
}

void SetSingleFlag(CpuState& state, uint32_t mask, bool value) noexcept {
    if (value) state.eflags |= mask;
    else state.eflags &= ~mask;
    state.eflags |= flag::Reserved;
}


bool ExecuteDoubleShift(CpuState& state, uint32_t destination, uint32_t source,
                        unsigned width, unsigned count, bool shiftLeft,
                        uint32_t* output) noexcept {
    if (output == nullptr || (width != 16U && width != 32U)) return false;
    if (count == 0U) {
        *output = destination & WidthMask(width);
        return true;
    }
    // Intel marks results and some flags undefined when count exceeds the
    // operand size. The interpreter reports the case as unsupported rather
    // than inventing a result that may differ between real x86 processors.
    if (count > width) return false;

    const uint32_t mask = WidthMask(width);
    const uint32_t sign = SignBit(width);
    destination &= mask;
    source &= mask;
    uint32_t result = 0U;
    bool carry = false;
    if (shiftLeft) {
        if (count == width) {
            result = source;
            carry = (destination & 1U) != 0U;
        } else {
            result = ((destination << count) | (source >> (width - count))) & mask;
            carry = ((destination >> (width - count)) & 1U) != 0U;
        }
    } else {
        if (count == width) {
            result = source;
            carry = (destination & sign) != 0U;
        } else {
            result = ((destination >> count) | (source << (width - count))) & mask;
            carry = ((destination >> (count - 1U)) & 1U) != 0U;
        }
    }

    SetSzp(state, result, width);
    SetSingleFlag(state, flag::Carry, carry);
    if (count == 1U) {
        const bool overflow = shiftLeft
                ? (((result & sign) != 0U) != carry)
                : (((destination & sign) != 0U) != ((result & sign) != 0U));
        SetSingleFlag(state, flag::Overflow, overflow);
    }
    *output = result;
    return true;
}

bool MultiplySigned(uint32_t lhs, uint32_t rhs, unsigned width,
                    uint32_t* result, bool* overflow) noexcept {
    if (result == nullptr || overflow == nullptr || (width != 16U && width != 32U)) return false;
    const int64_t product = SignedOperand(lhs, width) * SignedOperand(rhs, width);
    const int64_t minimum = width == 16U
            ? static_cast<int64_t>(std::numeric_limits<int16_t>::min())
            : static_cast<int64_t>(std::numeric_limits<int32_t>::min());
    const int64_t maximum = width == 16U
            ? static_cast<int64_t>(std::numeric_limits<int16_t>::max())
            : static_cast<int64_t>(std::numeric_limits<int32_t>::max());
    *overflow = product < minimum || product > maximum;
    *result = static_cast<uint32_t>(static_cast<uint64_t>(product)) & WidthMask(width);
    return true;
}

enum class RepeatPrefix : uint8_t { None, Repne, Repe };

struct Prefixes {
    bool operand16 = false;
    bool lock = false;
    RepeatPrefix repeat = RepeatPrefix::None;
    int segment = -1;
};

struct Operand {
    bool isRegister = false;
    uint8_t registerIndex = 0;
    uint32_t address = 0;
    uint32_t effectiveOffset = 0;
    unsigned width = 32U;
    int segmentIndex = -1;
};

bool AdjustBitMemoryOperand(const CpuState& state, Operand* operand,
                            int64_t bitIndex, bool signedIndex,
                            unsigned* bitInElement) noexcept {
    if (operand == nullptr || bitInElement == nullptr || operand->isRegister
            || (operand->width != 16U && operand->width != 32U)
            || operand->segmentIndex < 0) return false;

    const int64_t bitsPerElement = static_cast<int64_t>(operand->width);
    int64_t elementIndex = bitIndex / bitsPerElement;
    int64_t bit = bitIndex % bitsPerElement;
    if (signedIndex && bit < 0) {
        --elementIndex;
        bit += bitsPerElement;
    }
    if (!signedIndex && bit < 0) return false;

    const int64_t byteOffset = elementIndex * static_cast<int64_t>(operand->width / 8U);
    // Effective-address arithmetic is 32-bit in this interpreter subset. Convert
    // the signed element displacement to modulo-2^32 form before segment checks.
    const uint32_t offset = operand->effectiveOffset + static_cast<uint32_t>(byteOffset);

    const size_t segment = static_cast<size_t>(operand->segmentIndex);
    const uint32_t bytes = operand->width / 8U;
    const uint32_t limit = state.segmentLimits[segment];
    if (offset > limit || (bytes > 1U && (bytes - 1U) > (limit - offset))) return false;
    const uint64_t linear = static_cast<uint64_t>(state.segmentBases[segment]) + offset;
    if (linear > std::numeric_limits<uint32_t>::max()) return false;

    operand->effectiveOffset = offset;
    operand->address = static_cast<uint32_t>(linear);
    *bitInElement = static_cast<unsigned>(bit);
    return true;
}


constexpr uint32_t kRepIterationQuantum = 1024U;

bool IsStringOpcode(uint8_t opcode) noexcept {
    return (opcode >= 0xA4U && opcode <= 0xA7U)
            || (opcode >= 0xAAU && opcode <= 0xAFU);
}

bool ResolveStringAddress(const CpuState& state, Segment segmentId,
                          uint32_t offset, unsigned width, uint32_t* linearAddress) noexcept {
    if (linearAddress == nullptr || (width != 8U && width != 16U && width != 32U)) return false;
    const size_t segment = static_cast<size_t>(segmentId);
    const uint32_t bytes = width / 8U;
    const uint32_t limit = state.segmentLimits[segment];
    if (offset > limit || (bytes > 1U && (bytes - 1U) > (limit - offset))) return false;
    const uint64_t linear = static_cast<uint64_t>(state.segmentBases[segment]) + offset;
    if (linear > std::numeric_limits<uint32_t>::max()) return false;
    *linearAddress = static_cast<uint32_t>(linear);
    return true;
}

bool ReadMemoryWidth(const GuestMemory& memory, uint32_t address,
                     unsigned width, uint32_t* value) noexcept {
    if (value == nullptr) return false;
    if (width == 8U) {
        uint8_t byte = 0;
        if (!memory.Read8(address, &byte)) return false;
        *value = byte;
        return true;
    }
    if (width == 16U) {
        uint16_t word = 0;
        if (!memory.Read16(address, &word)) return false;
        *value = word;
        return true;
    }
    return width == 32U && memory.Read32(address, value);
}

bool WriteMemoryWidth(GuestMemory& memory, uint32_t address,
                      unsigned width, uint32_t value) noexcept {
    if (width == 8U) return memory.Write8(address, static_cast<uint8_t>(value));
    if (width == 16U) return memory.Write16(address, static_cast<uint16_t>(value));
    return width == 32U && memory.Write32(address, value);
}

void AdvanceStringIndex(CpuState& state, Gpr index, uint32_t byteCount) noexcept {
    if (state.TestFlag(flag::Direction)) state.Reg(index) -= byteCount;
    else state.Reg(index) += byteCount;
}

bool FetchImmediate(Cursor& cursor, unsigned width, uint32_t* value) {
    if (width == 8U) {
        uint8_t byte = 0;
        if (!cursor.Read8(&byte)) return false;
        *value = byte;
        return true;
    }
    if (width == 16U) {
        uint16_t word = 0;
        if (!cursor.Read16(&word)) return false;
        *value = word;
        return true;
    }
    return cursor.Read32(value);
}

bool DecodeRm(Cursor& cursor, const CpuState& state, const Prefixes& prefixes,
              unsigned width, uint8_t* regField, Operand* rm, bool effectiveAddressOnly = false) {
    uint8_t modrm = 0;
    if (!cursor.Read8(&modrm)) return false;
    const uint8_t mod = static_cast<uint8_t>(modrm >> 6U);
    const uint8_t reg = static_cast<uint8_t>((modrm >> 3U) & 7U);
    const uint8_t r_m = static_cast<uint8_t>(modrm & 7U);
    if (regField != nullptr) *regField = reg;
    rm->width = width;
    if (mod == 3U) {
        rm->isRegister = true;
        rm->registerIndex = r_m;
        return true;
    }

    uint32_t offset = 0;
    bool usesStackSegment = false;
    if (r_m == 4U) {
        uint8_t sib = 0;
        if (!cursor.Read8(&sib)) return false;
        const uint8_t scale = static_cast<uint8_t>(sib >> 6U);
        const uint8_t index = static_cast<uint8_t>((sib >> 3U) & 7U);
        const uint8_t base = static_cast<uint8_t>(sib & 7U);
        if (index != 4U) offset += state.gpr[index] << scale;
        if (mod == 0U && base == 5U) {
            uint32_t displacement = 0;
            if (!cursor.Read32(&displacement)) return false;
            offset += displacement;
        } else {
            offset += state.gpr[base];
            usesStackSegment = base == static_cast<uint8_t>(Gpr::Esp)
                    || base == static_cast<uint8_t>(Gpr::Ebp);
        }
    } else if (mod == 0U && r_m == 5U) {
        if (!cursor.Read32(&offset)) return false;
    } else {
        offset = state.gpr[r_m];
        usesStackSegment = r_m == static_cast<uint8_t>(Gpr::Ebp)
                || r_m == static_cast<uint8_t>(Gpr::Esp);
    }

    if (mod == 1U) {
        uint8_t raw = 0;
        if (!cursor.Read8(&raw)) return false;
        offset += static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
    } else if (mod == 2U) {
        uint32_t displacement = 0;
        if (!cursor.Read32(&displacement)) return false;
        offset += displacement;
    }

    if (effectiveAddressOnly) {
        // LEA computes the offset only; it performs no memory access and does
        // not apply segment base/limit checks.
        rm->isRegister = false;
        rm->address = offset;
        rm->effectiveOffset = offset;
        return true;
    }

    int segmentIndex = prefixes.segment;
    if (segmentIndex < 0) segmentIndex = usesStackSegment
            ? static_cast<int>(Segment::Ss) : static_cast<int>(Segment::Ds);
    const size_t segment = static_cast<size_t>(segmentIndex);
    const uint32_t operandBytes = width / 8U;
    if (offset > state.segmentLimits[segment]
            || (operandBytes > 1U && (operandBytes - 1U) > (state.segmentLimits[segment] - offset))) {
        return false;
    }
    const uint64_t linear = static_cast<uint64_t>(offset) + state.segmentBases[segment];
    if (linear > std::numeric_limits<uint32_t>::max()) return false;
    rm->isRegister = false;
    rm->address = static_cast<uint32_t>(linear);
    rm->effectiveOffset = offset;
    rm->segmentIndex = segmentIndex;
    return true;
}

bool ReadOperand(const CpuState& state, const GuestMemory& memory,
                 const Operand& operand, uint32_t* value) {
    if (operand.isRegister) {
        *value = ReadRegister(state, operand.registerIndex, operand.width);
        return true;
    }
    if (operand.width == 8U) {
        uint8_t byte = 0;
        if (!memory.Read8(operand.address, &byte)) return false;
        *value = byte;
        return true;
    }
    if (operand.width == 16U) {
        uint16_t word = 0;
        if (!memory.Read16(operand.address, &word)) return false;
        *value = word;
        return true;
    }
    return memory.Read32(operand.address, value);
}

bool WriteOperand(CpuState& state, GuestMemory& memory,
                  const Operand& operand, uint32_t value) {
    if (operand.isRegister) {
        WriteRegister(state, operand.registerIndex, operand.width, value);
        return true;
    }
    if (operand.width == 8U) return memory.Write8(operand.address, static_cast<uint8_t>(value));
    if (operand.width == 16U) return memory.Write16(operand.address, static_cast<uint16_t>(value));
    return memory.Write32(operand.address, value);
}

bool Push(CpuState& state, GuestMemory& memory, uint32_t value, unsigned width) {
    const uint32_t bytes = width / 8U;
    const uint32_t newSp = state.Reg(Gpr::Esp) - bytes;
    const size_t ss = static_cast<size_t>(Segment::Ss);
    const uint32_t linear = newSp + state.segmentBases[ss];
    if (linear < newSp || newSp > state.segmentLimits[ss]
            || (bytes > 1U && (bytes - 1U) > (state.segmentLimits[ss] - newSp))) return false;
    bool written = false;
    if (width == 16U) written = memory.Write16(linear, static_cast<uint16_t>(value));
    else written = memory.Write32(linear, value);
    if (!written) return false;
    state.Reg(Gpr::Esp) = newSp;
    return true;
}

bool Pop(CpuState& state, const GuestMemory& memory, unsigned width, uint32_t* value) {
    const uint32_t sp = state.Reg(Gpr::Esp);
    const uint32_t linear = sp + state.segmentBases[static_cast<size_t>(Segment::Ss)];
    const size_t ss = static_cast<size_t>(Segment::Ss);
    const uint32_t bytes = width / 8U;
    if (linear < sp || sp > state.segmentLimits[ss]
            || (bytes > 1U && (bytes - 1U) > (state.segmentLimits[ss] - sp))) return false;
    bool read = false;
    if (width == 16U) {
        uint16_t word = 0;
        read = memory.Read16(linear, &word);
        *value = word;
    } else {
        read = memory.Read32(linear, value);
    }
    if (!read) return false;
    state.Reg(Gpr::Esp) += width / 8U;
    return true;
}

using XmmBytes = std::array<uint8_t, 16>;

uint64_t ReadMmxRegister(const CpuState& state, uint8_t index) noexcept {
    const auto& image = state.x87.binary80Registers[index & 7U];
    uint64_t value = 0U;
    for (unsigned byte = 0U; byte < 8U; ++byte)
        value |= static_cast<uint64_t>(image[byte]) << (byte * 8U);
    return value;
}

void SyncX87TagWord(X87State& x87) noexcept {
    uint16_t word = 0U;
    for (size_t index = 0U; index < x87.tags.size(); ++index)
        word |= static_cast<uint16_t>(static_cast<uint16_t>(x87.tags[index]) << (index * 2U));
    x87.tagWord = word;
}

void WriteMmxRegister(CpuState& state, uint8_t index, uint64_t value) noexcept {
    auto& image = state.x87.binary80Registers[index & 7U];
    for (unsigned byte = 0U; byte < 8U; ++byte)
        image[byte] = static_cast<uint8_t>((value >> (byte * 8U)) & 0xFFU);
    // MMX stores an all-ones exponent in the aliased x87 physical register.
    image[8] = 0xFFU;
    image[9] = 0xFFU;
    state.x87.registers[index & 7U] = std::numeric_limits<long double>::quiet_NaN();
    state.x87.tags[index & 7U] = X87Tag::Valid;
    SyncX87TagWord(state.x87);
}

bool ReadMmxOperand(const CpuState& state, const GuestMemory& memory,
                    const Operand& operand, uint64_t* value) noexcept {
    if (value == nullptr) return false;
    if (operand.isRegister) {
        *value = ReadMmxRegister(state, operand.registerIndex);
        return true;
    }
    std::array<uint8_t, 8> bytes{};
    if (!memory.ReadBytes(operand.address, bytes.data(), bytes.size())) return false;
    *value = 0U;
    for (unsigned byte = 0U; byte < 8U; ++byte)
        *value |= static_cast<uint64_t>(bytes[byte]) << (byte * 8U);
    return true;
}

bool WriteMmxOperand(CpuState& state, GuestMemory& memory,
                     const Operand& operand, uint64_t value) noexcept {
    if (operand.isRegister) {
        WriteMmxRegister(state, operand.registerIndex, value);
        return true;
    }
    std::array<uint8_t, 8> bytes{};
    for (unsigned byte = 0U; byte < 8U; ++byte)
        bytes[byte] = static_cast<uint8_t>((value >> (byte * 8U)) & 0xFFU);
    return memory.WriteBytes(operand.address, bytes.data(), bytes.size());
}

bool ReadXmmOperand(const CpuState& state, const GuestMemory& memory,
                    const Operand& operand, XmmBytes* value) noexcept {
    if (value == nullptr) return false;
    if (operand.isRegister) {
        *value = state.xmm[operand.registerIndex & 7U];
        return true;
    }
    return memory.ReadBytes(operand.address, value->data(), value->size());
}

bool WriteXmmOperand(CpuState& state, GuestMemory& memory,
                     const Operand& operand, const XmmBytes& value) noexcept {
    if (operand.isRegister) {
        state.xmm[operand.registerIndex & 7U] = value;
        return true;
    }
    return memory.WriteBytes(operand.address, value.data(), value.size());
}

bool IsMmxOpcode(uint8_t opcode) noexcept {
    switch (opcode) {
        case 0x6FU: case 0x7FU: case 0xEFU: case 0xDBU: case 0xEBU:
        case 0xFCU: case 0xFDU: case 0xFEU: case 0xF8U: case 0xF9U:
        case 0xFAU: case 0x74U: case 0x75U: case 0x76U:
            return true;
        default: return false;
    }
}

uint64_t ExecuteMmxPacked(uint8_t opcode, uint64_t lhs, uint64_t rhs) noexcept {
    if (opcode == 0xEFU) return lhs ^ rhs; // PXOR
    if (opcode == 0xDBU) return lhs & rhs; // PAND
    if (opcode == 0xEBU) return lhs | rhs; // POR

    unsigned laneBits = 8U;
    if (opcode == 0xFDU || opcode == 0xF9U || opcode == 0x75U) laneBits = 16U;
    else if (opcode == 0xFEU || opcode == 0xFAU || opcode == 0x76U) laneBits = 32U;
    const unsigned laneCount = 64U / laneBits;
    const uint64_t laneMask = laneBits == 32U ? 0xFFFFFFFFULL : ((1ULL << laneBits) - 1ULL);
    uint64_t result = 0U;
    for (unsigned lane = 0U; lane < laneCount; ++lane) {
        const unsigned shift = lane * laneBits;
        const uint64_t a = (lhs >> shift) & laneMask;
        const uint64_t b = (rhs >> shift) & laneMask;
        uint64_t value = 0U;
        if (opcode == 0x74U || opcode == 0x75U || opcode == 0x76U)
            value = a == b ? laneMask : 0U;
        else if (opcode == 0xFCU || opcode == 0xFDU || opcode == 0xFEU)
            value = (a + b) & laneMask;
        else
            value = (a - b) & laneMask;
        result |= value << shift;
    }
    return result;
}

constexpr uint32_t kMxcsrSupportedMask = 0x0000FFBFU; // DAZ bit 6 is not exposed by this Pentium III model.
constexpr uint32_t kMxcsrExceptionFlags = 0x0000003FU;
constexpr uint32_t kMxcsrExceptionMasks = 0x00001F80U;
constexpr uint32_t kMxcsrFlushToZero = 0x00008000U;

binary32::Rounding MxcsrRounding(uint32_t mxcsr) noexcept {
    switch ((mxcsr >> 13U) & 3U) {
        case 1U: return binary32::Rounding::Down;
        case 2U: return binary32::Rounding::Up;
        case 3U: return binary32::Rounding::TowardZero;
        default: return binary32::Rounding::NearestEven;
    }
}

uint32_t ReadXmmLow32(const CpuState& state, uint8_t index) noexcept {
    const auto& bytes = state.xmm[index & 7U];
    return static_cast<uint32_t>(bytes[0])
            | (static_cast<uint32_t>(bytes[1]) << 8U)
            | (static_cast<uint32_t>(bytes[2]) << 16U)
            | (static_cast<uint32_t>(bytes[3]) << 24U);
}

bool DecodeSseArithmetic(uint8_t opcode, binary32::Operation* operation) noexcept {
    if (operation == nullptr) return false;
    switch (opcode) {
        case 0x58U: *operation = binary32::Operation::Add; return true;
        case 0x5CU: *operation = binary32::Operation::Subtract; return true;
        case 0x59U: *operation = binary32::Operation::Multiply; return true;
        case 0x5EU: *operation = binary32::Operation::Divide; return true;
        default: return false;
    }
}

StepResult Fail(StepStatus status, uint32_t address, const char* message) {
    return StepResult{status, address, 0U, message};
}

}  // namespace

const char* X86Interpreter::FeatureSummary() noexcept {
    return "Stage 3N x86-32 interpreter: deterministic Binary80 x87; MMX and selected SSE1 Binary32; MXCSR; legacy 32-bit FXSAVE/FXRSTOR state image; CR0.EM/MP/TS and CR4.OSFXSR/OSXMMEXCPT gates; deferred #NM/#XM event latching; bounded ARM64 JIT subset with interpreter fallback; Stage 4B adds an Xbox kernel HLE call gate with a limited deterministic service set; complete Pentium III, paging/IDT delivery, NV2A and MCPX remain incomplete";
}

StepResult X86Interpreter::Step(CpuState& state, GuestMemory& memory,
                                ExternalCallDispatcher* externalCalls) const {
    const uint32_t start = state.eip;
    if (state.halted) return StepResult{StepStatus::Halted, start, 0U, "CPU is halted."};
    if (state.pendingException) {
        const StepStatus pendingStatus = state.pendingExceptionVector == kSimdFloatingPointExceptionVector
                ? StepStatus::SimdExceptionPending
                : state.pendingExceptionVector == kDeviceNotAvailableExceptionVector
                    ? StepStatus::DeviceNotAvailable : StepStatus::InvalidOpcode;
        return Fail(pendingStatus, state.pendingExceptionEip,
                "A deferred guest exception is pending; the exception-delivery stage must dispatch it before more instructions execute.");
    }
    if (externalCalls != nullptr && externalCalls->OwnsAddress(start))
        return externalCalls->Dispatch(state, memory);

    Cursor cursor(memory, start);
    Prefixes prefixes;
    bool opcodeReady = false;
    uint8_t opcode = 0;
    for (unsigned prefixCount = 0; prefixCount < 15U; ++prefixCount) {
        if (!cursor.Read8(&opcode)) return Fail(StepStatus::MemoryFault, start, "Instruction fetch crossed guest memory boundary.");
        switch (opcode) {
            case 0x66: prefixes.operand16 = true; break;
            case 0xF0: prefixes.lock = true; break;
            case 0xF2: prefixes.repeat = RepeatPrefix::Repne; break;
            case 0xF3: prefixes.repeat = RepeatPrefix::Repe; break;
            case 0x26: prefixes.segment = static_cast<int>(Segment::Es); break;
            case 0x2E: prefixes.segment = static_cast<int>(Segment::Cs); break;
            case 0x36: prefixes.segment = static_cast<int>(Segment::Ss); break;
            case 0x3E: prefixes.segment = static_cast<int>(Segment::Ds); break;
            case 0x64: prefixes.segment = static_cast<int>(Segment::Fs); break;
            case 0x65: prefixes.segment = static_cast<int>(Segment::Gs); break;
            case 0x67: return Fail(StepStatus::UnsupportedInstruction, start, "16-bit address-size override is not implemented in Stage 3A.");
            default: opcodeReady = true; break;
        }
        if (opcodeReady) break;
    }
    if (!opcodeReady) return Fail(StepStatus::InvalidOpcode, start, "Instruction prefix sequence exceeds 15 bytes.");
    if (prefixes.lock) {
        // LOCK is architecturally invalid for the state-management group. Keep
        // the legacy generic fallback for other not-yet-implemented LOCK forms.
        if (opcode == 0x0FU) {
            uint8_t secondOpcode = 0U;
            if (memory.Fetch8(cursor.Position(), &secondOpcode) && secondOpcode == 0xAEU)
                return Fail(StepStatus::InvalidOpcode, start, "LOCK prefix on 0F AE state instructions raises #UD.");
        }
        return Fail(StepStatus::UnsupportedInstruction, start, "LOCK-prefixed instruction form is not implemented in this interpreter subset.");
    }

    const unsigned width = prefixes.operand16 ? 16U : 32U;
    const auto commit = [&state, &cursor, start](StepStatus status = StepStatus::Executed,
                                                 const char* message = "Instruction executed.") {
        const uint32_t next = cursor.Position();
        state.eip = next;
        state.eflags |= flag::Reserved;
        const uint32_t length = next - start;
        return StepResult{status, start, static_cast<uint8_t>(length > 255U ? 255U : length), message};
    };
    const auto memoryFault = [start]() {
        return Fail(StepStatus::MemoryFault, start, "Guest data memory access is outside the mapped region.");
    };
    const auto queueDeviceNotAvailable = [&state, start](const char* message) {
        state.pendingException = true;
        state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
        state.pendingExceptionEip = start;
        return Fail(StepStatus::DeviceNotAvailable, start, message);
    };

    // WAIT/FWAIT is a synchronizing instruction: an outstanding unmasked x87
    // exception becomes visible here. Guest #MF vector delivery is a later stage.
    if (opcode == 0x9BU) {
        // Intel's MP/TS rule is special for WAIT/FWAIT: #NM is generated only
        // when MP=1, TS=1 and EM=0. With EM=1 or MP=0, FWAIT itself executes.
        if (!state.cr0Em && state.cr0Mp && state.cr0Ts)
            return queueDeviceNotAvailable("FWAIT raised deferred #NM because CR0.MP=1 and CR0.TS=1 while CR0.EM=0.");
        if (state.x87.pendingUnmaskedException) {
            return Fail(StepStatus::FpuExceptionPending, start,
                    "FWAIT observed a pending unmasked x87 exception (#MF delivery is not connected yet).");
        }
        return commit(StepStatus::Executed, "FWAIT completed; no unmasked x87 exception is pending.");
    }

    // x87 escape opcodes D8-DF. Decode ModRM through the same checked 32-bit
    // effective-address path as integer instructions; the selected x87 form
    // determines the memory operand width (including 80-bit extended values).
    if (opcode >= 0xD8U && opcode <= 0xDFU) {
        if (state.cr0Em || state.cr0Ts)
            return queueDeviceNotAvailable("x87 instruction raised deferred #NM because CR0.EM or CR0.TS is set.");
        uint8_t modrm = 0U;
        if (!cursor.Read8(&modrm)) return Fail(StepStatus::MemoryFault, start, "Truncated x87 ModRM byte.");
        const unsigned group = static_cast<unsigned>((modrm >> 3U) & 7U);
        unsigned operandWidth = 32U;
        switch (opcode) {
            case 0xD8U: operandWidth = 32U; break;
            case 0xDCU: operandWidth = 64U; break;
            case 0xD9U:
                operandWidth = (group == 5U || group == 7U) ? 16U : 32U;
                break;
            case 0xDBU:
                operandWidth = (group == 5U || group == 7U) ? 80U : 32U;
                break;
            case 0xDDU:
                operandWidth = group == 7U ? 16U : 64U;
                break;
            default: operandWidth = 32U; break;
        }
        cursor.RewindOne();
        uint8_t regField = 0U;
        Operand x87Operand;
        if (!DecodeRm(cursor, state, prefixes, operandWidth, &regField, &x87Operand)) {
            return Fail(StepStatus::MemoryFault, start, "Invalid or out-of-range x87 ModRM/SIB operand.");
        }
        if (state.x87.pendingUnmaskedException
                && !X87InstructionIsNoWait(opcode, modrm, x87Operand.isRegister)) {
            return Fail(StepStatus::FpuExceptionPending, start,
                    "Waiting x87 instruction blocked by a pending unmasked exception (#MF delivery is not connected yet).");
        }
        const X87ExecStatus x87Status = ExecuteX87(opcode, modrm, x87Operand.isRegister,
                x87Operand.registerIndex, x87Operand.address, state, memory);
        switch (x87Status) {
            case X87ExecStatus::Executed:
                return commit(StepStatus::Executed, "x87 instruction executed.");
            case X87ExecStatus::MemoryFault:
                return memoryFault();
            case X87ExecStatus::UnmaskedException:
                return commit(StepStatus::Executed,
                        "x87 instruction completed with a deferred unmasked exception; next waiting x87 instruction or FWAIT reports #MF.");
            case X87ExecStatus::InvalidOpcode:
                return Fail(StepStatus::InvalidOpcode, start, "Invalid x87 opcode or reserved ModRM group.");
            case X87ExecStatus::UnsupportedInstruction:
                return Fail(StepStatus::UnsupportedInstruction, start, "Valid x87 instruction form is not implemented in Stage 3F.");
        }
    }

    // String instructions use implicit ESI/EDI operands. Destination references
    // always use ES; source references use DS unless a segment override is present.
    if (IsStringOpcode(opcode)) {
        const unsigned operationWidth = (opcode & 1U) == 0U ? 8U : width;
        const uint32_t byteCount = operationWidth / 8U;
        const bool hasSource = opcode == 0xA4U || opcode == 0xA5U
                || opcode == 0xA6U || opcode == 0xA7U
                || opcode == 0xACU || opcode == 0xADU;
        const bool hasDestination = opcode == 0xA4U || opcode == 0xA5U
                || opcode == 0xA6U || opcode == 0xA7U
                || opcode == 0xAAU || opcode == 0xABU
                || opcode == 0xAEU || opcode == 0xAFU;
        const bool isCompare = opcode == 0xA6U || opcode == 0xA7U
                || opcode == 0xAEU || opcode == 0xAFU;
        const bool writesMemory = opcode == 0xA4U || opcode == 0xA5U
                || opcode == 0xAAU || opcode == 0xABU;
        const bool loadsAccumulator = opcode == 0xACU || opcode == 0xADU;
        const bool scansAccumulator = opcode == 0xAEU || opcode == 0xAFU;
        const bool repeated = prefixes.repeat != RepeatPrefix::None;
        const Segment sourceSegment = prefixes.segment >= 0
                ? static_cast<Segment>(prefixes.segment) : Segment::Ds;

        uint32_t iterations = 0U;
        if (repeated && state.Reg(Gpr::Ecx) == 0U) {
            return commit(StepStatus::Executed, "REP string instruction skipped because ECX is zero.");
        }

        for (;;) {
            uint32_t sourceAddress = 0U;
            uint32_t destinationAddress = 0U;
            uint32_t sourceValue = 0U;
            uint32_t destinationValue = 0U;

            // Resolve and read all operands before committing this iteration's
            // registers or flags. A faulting iteration is therefore transactional.
            if (hasSource) {
                if (!ResolveStringAddress(state, sourceSegment, state.Reg(Gpr::Esi),
                                           operationWidth, &sourceAddress)
                        || !ReadMemoryWidth(memory, sourceAddress, operationWidth, &sourceValue)) {
                    return memoryFault();
                }
            }
            if (hasDestination) {
                if (!ResolveStringAddress(state, Segment::Es, state.Reg(Gpr::Edi),
                                           operationWidth, &destinationAddress)) {
                    return memoryFault();
                }
                if (!writesMemory) {
                    if (!ReadMemoryWidth(memory, destinationAddress, operationWidth, &destinationValue)) {
                        return memoryFault();
                    }
                }
            }

            if (opcode == 0xA4U || opcode == 0xA5U) {  // MOVS
                if (!WriteMemoryWidth(memory, destinationAddress, operationWidth, sourceValue)) {
                    return memoryFault();
                }
            } else if (opcode == 0xAAU || opcode == 0xABU) {  // STOS
                const uint32_t accumulator = ReadRegister(state, 0U, operationWidth);
                if (!WriteMemoryWidth(memory, destinationAddress, operationWidth, accumulator)) {
                    return memoryFault();
                }
            } else if (loadsAccumulator) {  // LODS
                WriteRegister(state, 0U, operationWidth, sourceValue);
            } else if (opcode == 0xA6U || opcode == 0xA7U) {  // CMPS: source - destination
                (void) Sub(state, sourceValue, destinationValue, operationWidth);
            } else if (scansAccumulator) {  // SCAS: accumulator - destination
                (void) Sub(state, ReadRegister(state, 0U, operationWidth),
                           destinationValue, operationWidth);
            }

            if (hasSource) AdvanceStringIndex(state, Gpr::Esi, byteCount);
            if (hasDestination) AdvanceStringIndex(state, Gpr::Edi, byteCount);

            ++iterations;
            if (repeated) state.Reg(Gpr::Ecx) -= 1U;

            bool continueRepeating = repeated && state.Reg(Gpr::Ecx) != 0U;
            if (continueRepeating && isCompare) {
                const bool zero = state.TestFlag(flag::Zero);
                if (prefixes.repeat == RepeatPrefix::Repe) continueRepeating = zero;
                else if (prefixes.repeat == RepeatPrefix::Repne) continueRepeating = !zero;
            }

            if (!continueRepeating) {
                return commit(StepStatus::Executed, "x86 string instruction completed.");
            }

            // Yield after a bounded chunk so the outer emulator can service other
            // work. EIP remains on the REP prefix; ECX/ESI/EDI preserve progress.
            if (iterations >= kRepIterationQuantum) {
                state.eip = start;
                state.eflags |= flag::Reserved;
                const uint32_t length = cursor.Position() - start;
                return StepResult{StepStatus::Executed, start,
                        static_cast<uint8_t>(length > 255U ? 255U : length),
                        "REP string instruction yielded after 1024 iterations; execute the same EIP to continue."};
            }
        }
    }

    if (prefixes.repeat != RepeatPrefix::None && opcode != 0x0FU) {
        return Fail(StepStatus::UnsupportedInstruction, start,
                    "REP/REPE/REPNE prefix is only implemented for string operations or the explicitly supported F3 SSE scalar move in Stage 3L.");
    }

    if (opcode == 0x0FU) {
        uint8_t second = 0;
        if (!cursor.Read8(&second)) return Fail(StepStatus::MemoryFault, start, "Truncated 0F opcode.");

        // MOV r32,CR0/CR3/CR4 and MOV CRx,r32. This profile models the
        // control bits required by protected-mode bootstrap and the 32-bit
        // non-PAE paging preparation. Page walks are exposed by GuestPaging;
        // the legacy flat-memory CPU bus is not yet transparently paged.
        if (second == 0x20U || second == 0x22U) {
            uint8_t modrm = 0U;
            if (!cursor.Read8(&modrm))
                return Fail(StepStatus::MemoryFault, start, "Truncated MOV control-register ModRM byte.");
            const uint8_t mod = static_cast<uint8_t>(modrm >> 6U);
            const uint8_t control = static_cast<uint8_t>((modrm >> 3U) & 7U);
            const uint8_t general = static_cast<uint8_t>(modrm & 7U);
            if (mod != 3U || (control != 0U && control != 3U && control != 4U))
                return Fail(StepStatus::InvalidOpcode, start,
                        "Only register-form MOV to/from modeled CR0, CR3 and CR4 is supported.");
            if (state.currentPrivilegeLevel != 0U)
                return Fail(StepStatus::GeneralProtectionFault, start,
                        "MOV control register requires CPL 0 (#GP).");
            if (prefixes.operand16 || prefixes.repeat != RepeatPrefix::None || prefixes.lock)
                return Fail(StepStatus::InvalidOpcode, start, "MOV control register does not accept operand-size/REP/LOCK prefixes.");
            if (second == 0x20U) {
                uint32_t value = control == 0U ? state.cr0 : control == 3U ? state.cr3 : state.cr4;
                state.Reg(static_cast<Gpr>(general)) = value;
            } else {
                const uint32_t value = state.Reg(static_cast<Gpr>(general));
                if (control == 0U) {
                    if ((value & ~kCr0Stage4ESupportedMask) != 0U)
                        return Fail(StepStatus::GeneralProtectionFault, start,
                                "CR0 value contains unsupported/reserved bits (#GP).");
                    if ((value & kCr0Pg) != 0U && (value & kCr0Pe) == 0U)
                        return Fail(StepStatus::GeneralProtectionFault, start,
                                "CR0.PG cannot be enabled while CR0.PE is clear (#GP).");
                    if ((value & kCr0Pg) != 0U)
                        return Fail(StepStatus::UnsupportedInstruction, start,
                                "CR0.PG activation is not yet routed through the interpreter memory bus; use the Stage 4E explicit GuestPaging model.");
                    state.cr0 = value | kCr0Et;
                    state.cr0Mp = (state.cr0 & kCr0Mp) != 0U;
                    state.cr0Em = (state.cr0 & kCr0Em) != 0U;
                    state.cr0Ts = (state.cr0 & kCr0Ts) != 0U;
                } else if (control == 3U) {
                    if ((value & 0x00000FE7U) != 0U)
                        return Fail(StepStatus::GeneralProtectionFault, start,
                                "CR3 contains unsupported low address/control bits (#GP).");
                    state.cr3 = value;
                } else {
                    if ((value & ~kCr4Stage4ESupportedMask) != 0U)
                        return Fail(StepStatus::GeneralProtectionFault, start,
                                "CR4 value contains unsupported/reserved bits (#GP).");
                    state.cr4 = value;
                }
            }
            return commit(StepStatus::Executed, "MOV control-register instruction updated modeled CR0/CR3/CR4 state.");
        }

        // SGDT/SIDT/LGDT/LIDT legacy 6-byte pseudo-descriptor forms.
        if (second == 0x01U) {
            uint8_t group = 0U;
            Operand operand;
            if (!DecodeRm(cursor, state, prefixes, 48U, &group, &operand))
                return Fail(StepStatus::MemoryFault, start, "Invalid 0F 01 descriptor-table operand.");
            if (operand.isRegister || group > 3U)
                return Fail(StepStatus::InvalidOpcode, start, "0F 01 supports only memory SGDT/SIDT/LGDT/LIDT forms in this stage.");
            if ((group == 2U || group == 3U) && state.currentPrivilegeLevel != 0U)
                return Fail(StepStatus::GeneralProtectionFault, start, "LGDT/LIDT require CPL 0 (#GP).");
            if (prefixes.operand16 || prefixes.repeat != RepeatPrefix::None || prefixes.lock)
                return Fail(StepStatus::InvalidOpcode, start, "Descriptor-table instructions reject operand-size/REP/LOCK prefixes.");
            if (!memory.Contains(operand.address, 6U)) return memoryFault();
            if (group == 0U || group == 1U) {
                const uint16_t limit = group == 0U ? state.gdtrLimit : state.idtrLimit;
                const uint32_t base = group == 0U ? state.gdtrBase : state.idtrBase;
                if (!memory.Write16(operand.address, limit)
                        || !memory.Write32(operand.address + 2U, base)) return memoryFault();
                return commit(StepStatus::Executed, group == 0U ? "SGDT stored GDTR." : "SIDT stored IDTR.");
            }
            uint16_t limit = 0U;
            uint32_t base = 0U;
            if (!memory.Read16(operand.address, &limit)
                    || !memory.Read32(operand.address + 2U, &base)) return memoryFault();
            if (group == 2U) { state.gdtrLimit = limit; state.gdtrBase = base; }
            else { state.idtrLimit = limit; state.idtrBase = base; }
            return commit(StepStatus::Executed, group == 2U ? "LGDT loaded GDTR." : "LIDT loaded IDTR.");
        }

        // EMMS is an MMX-state instruction and follows MMX CR0 availability rules.
        if (second == 0x77U) {
            if (state.cr0Em)
                return Fail(StepStatus::InvalidOpcode, start, "EMMS with CR0.EM=1 raises #UD.");
            if (state.cr0Ts)
                return queueDeviceNotAvailable("EMMS raised deferred #NM because CR0.TS=1.");
            if (prefixes.operand16 || prefixes.repeat != RepeatPrefix::None)
                return Fail(StepStatus::InvalidOpcode, start, "EMMS does not accept mandatory SIMD prefixes.");
            state.x87.tags.fill(X87Tag::Empty);
            SyncX87TagWord(state.x87);
            return commit(StepStatus::Executed, "EMMS cleared the x87/MMX register tags.");
        }

        // Stage 3L MMX packed-integer subset. 66-prefixed forms are SSE2 and
        // deliberately remain unsupported rather than being misdecoded as MMX.
        if (IsMmxOpcode(second)) {
            // MMX cannot be emulated through CR0.EM: it produces #UD. TS with
            // EM clear uses #NM for lazy task-switch state ownership.
            if (state.cr0Em)
                return Fail(StepStatus::InvalidOpcode, start, "MMX instruction with CR0.EM=1 raises #UD.");
            if (state.cr0Ts)
                return queueDeviceNotAvailable("MMX instruction raised deferred #NM because CR0.TS=1.");
            if (prefixes.operand16 || prefixes.repeat != RepeatPrefix::None)
                return Fail(StepStatus::UnsupportedInstruction, start,
                        "66/F2/F3-prefixed SSE2/MMX variants are outside the Stage 3L subset.");
            uint8_t regField = 0U;
            Operand rm;
            if (!DecodeRm(cursor, state, prefixes, 64U, &regField, &rm))
                return Fail(StepStatus::MemoryFault, start, "Invalid MMX ModRM/SIB address.");

            if (second == 0x7FU) { // MOVQ mm/m64, mm
                const uint64_t source = ReadMmxRegister(state, regField);
                if (!WriteMmxOperand(state, memory, rm, source)) return memoryFault();
            } else {
                uint64_t source = 0U;
                if (!ReadMmxOperand(state, memory, rm, &source)) return memoryFault();
                if (second == 0x6FU) { // MOVQ mm, mm/m64
                    WriteMmxRegister(state, regField, source);
                } else {
                    const uint64_t destination = ReadMmxRegister(state, regField);
                    WriteMmxRegister(state, regField,
                            ExecuteMmxPacked(second, destination, source));
                }
            }
            return commit(StepStatus::Executed, "MMX packed-integer instruction executed.");
        }

        // Stage 3N legacy 32-bit FXSAVE/FXRSTOR and Stage 3M MXCSR load/store.
        // FXSAVE/FXRSTOR operate on a 512-byte, 16-byte-aligned memory region.
        if (second == 0xAEU) {
            if (prefixes.operand16 || prefixes.repeat != RepeatPrefix::None)
                return Fail(StepStatus::InvalidOpcode, start, "0F AE state instructions do not accept mandatory SIMD prefixes.");
            uint8_t group = 0U;
            Operand operand;
            if (!DecodeRm(cursor, state, prefixes, 32U, &group, &operand))
                return Fail(StepStatus::MemoryFault, start, "Invalid 0F AE state-memory operand.");
            if (operand.isRegister)
                return Fail(StepStatus::InvalidOpcode, start, "0F AE state save/restore requires a memory operand.");
            if (prefixes.lock)
                return Fail(StepStatus::InvalidOpcode, start, "LOCK prefix is invalid for 0F AE state instructions (#UD).");
            if (group == 0U || group == 1U) {
                // FXSAVE/FXRSTOR are gated by CR0.EM/TS, not CR4.OSFXSR.
                // This emulator profile deterministically saves/restores XMM and
                // MXCSR even when OSFXSR=0 (Intel leaves that behavior
                // implementation-dependent); x87/MMX state is always included.
                if (state.cr0Em || state.cr0Ts) {
                    state.pendingException = true;
                    state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
                    state.pendingExceptionEip = start;
                    return Fail(StepStatus::DeviceNotAvailable, start,
                            "FXSAVE/FXRSTOR raised deferred #NM because CR0.EM or CR0.TS is set.");
                }
                if ((operand.address & 0x0FU) != 0U)
                    return Fail(StepStatus::GeneralProtectionFault, start,
                            "FXSAVE/FXRSTOR area is not 16-byte aligned (#GP)." );
                if (!memory.Contains(operand.address, kFxSaveAreaSize)) return memoryFault();
                if (group == 0U) {
                    FxSaveArea area{};
                    SaveFxState(state, &area);
                    if (!memory.WriteBytes(operand.address, area.data(), kFxSaveWriteSize))
                        return memoryFault();
                    return commit(StepStatus::Executed,
                            "FXSAVE stored x87/MMX/XMM/MXCSR state to the legacy 512-byte image.");
                }
                FxSaveArea area{};
                if (!memory.ReadBytes(operand.address, area.data(), area.size())) return memoryFault();
                if (RestoreFxState(state, area) != FxRestoreStatus::Restored)
                    return Fail(StepStatus::GeneralProtectionFault, start,
                            "FXRSTOR image contains unsupported/reserved MXCSR bits (#GP); architectural state was not changed.");
                return commit(StepStatus::Executed,
                        "FXRSTOR restored x87/MMX/XMM/MXCSR state from the legacy 512-byte image.");
            }

            if (group == 2U || group == 3U) {
                if (state.cr0Em)
                    return Fail(StepStatus::InvalidOpcode, start,
                            "LDMXCSR/STMXCSR with CR0.EM=1 raises #UD.");
                if ((state.cr4 & kCr4Osfxsr) == 0U)
                    return Fail(StepStatus::InvalidOpcode, start,
                            "LDMXCSR/STMXCSR require CR4.OSFXSR=1 (#UD).");
                if (state.cr0Ts) {
                    state.pendingException = true;
                    state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
                    state.pendingExceptionEip = start;
                    return Fail(StepStatus::DeviceNotAvailable, start,
                            "LDMXCSR/STMXCSR raised deferred #NM because CR0.TS=1.");
                }
            }

            if (group == 2U) { // LDMXCSR m32
                uint32_t loaded = 0U;
                if (!memory.Read32(operand.address, &loaded)) return memoryFault();
                if ((loaded & ~kMxcsrSupportedMask) != 0U)
                    return Fail(StepStatus::GeneralProtectionFault, start,
                            "LDMXCSR attempted to set a reserved MXCSR bit (#GP)." );
                state.mxcsr = loaded;
                return commit(StepStatus::Executed, "LDMXCSR loaded validated MXCSR state.");
            }
            if (group == 3U) { // STMXCSR m32
                if (!memory.Write32(operand.address, state.mxcsr)) return memoryFault();
                return commit(StepStatus::Executed, "STMXCSR stored the current MXCSR state.");
            }
            return Fail(StepStatus::InvalidOpcode, start,
                    "Unsupported 0F AE group extension; only /0 FXSAVE, /1 FXRSTOR, /2 LDMXCSR and /3 STMXCSR are modeled.");
        }

        // Stage 3L/3M SSE1 data movement and logic, plus deterministic binary32
        // packed/scalar arithmetic with MXCSR rounding, sticky flags and masks.
        const bool scalarMove = prefixes.repeat == RepeatPrefix::Repe;
        const bool noMandatoryPrefix = prefixes.repeat == RepeatPrefix::None;
        const bool sseMove = second == 0x10U || second == 0x11U
                || second == 0x28U || second == 0x29U;
        const bool sseLogic = second == 0x54U || second == 0x56U || second == 0x57U;
        if ((sseMove && (noMandatoryPrefix || (scalarMove && (second == 0x10U || second == 0x11U))))
                || (sseLogic && noMandatoryPrefix)) {
            if (state.cr0Em)
                return Fail(StepStatus::InvalidOpcode, start, "Legacy SSE with CR0.EM=1 raises #UD.");
            if ((state.cr4 & kCr4Osfxsr) == 0U)
                return Fail(StepStatus::InvalidOpcode, start, "SSE instruction requires CR4.OSFXSR=1 (#UD).");
            if (state.cr0Ts) {
                state.pendingException = true;
                state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
                state.pendingExceptionEip = start;
                return Fail(StepStatus::DeviceNotAvailable, start,
                        "SSE instruction raised deferred #NM because CR0.TS=1.");
            }
            if (prefixes.operand16 || prefixes.repeat == RepeatPrefix::Repne)
                return Fail(StepStatus::UnsupportedInstruction, start,
                        "66/F2-prefixed SSE2 or non-SSE1 variants are not implemented in Stage 3L.");

            const bool isScalar = scalarMove;
            const bool isAligned = second == 0x28U || second == 0x29U;
            const bool isStore = second == 0x11U || second == 0x29U;
            const unsigned operandWidth = isScalar ? 32U : 128U;
            uint8_t xmmReg = 0U;
            Operand rm;
            if (!DecodeRm(cursor, state, prefixes, operandWidth, &xmmReg, &rm))
                return Fail(StepStatus::MemoryFault, start, "Invalid SSE ModRM/SIB address.");
            if (isAligned && !rm.isRegister && (rm.address & 0x0FU) != 0U)
                return Fail(StepStatus::GeneralProtectionFault, start,
                        "MOVAPS memory operand is not 16-byte aligned (#GP).");

            if (isScalar) {
                if (second == 0x10U) { // MOVSS xmm, xmm/m32
                    uint32_t low = 0U;
                    if (rm.isRegister) {
                        const auto& source = state.xmm[rm.registerIndex & 7U];
                        for (unsigned byte = 0U; byte < 4U; ++byte)
                            state.xmm[xmmReg][byte] = source[byte];
                    } else {
                        if (!memory.Read32(rm.address, &low)) return memoryFault();
                        for (unsigned byte = 4U; byte < 16U; ++byte)
                            state.xmm[xmmReg][byte] = 0U;
                        for (unsigned byte = 0U; byte < 4U; ++byte)
                            state.xmm[xmmReg][byte] = static_cast<uint8_t>((low >> (byte * 8U)) & 0xFFU);
                    }
                } else { // MOVSS xmm/m32, xmm
                    const auto& source = state.xmm[xmmReg];
                    if (rm.isRegister) {
                        for (unsigned byte = 0U; byte < 4U; ++byte)
                            state.xmm[rm.registerIndex & 7U][byte] = source[byte];
                    } else {
                        uint32_t low = static_cast<uint32_t>(source[0])
                                | (static_cast<uint32_t>(source[1]) << 8U)
                                | (static_cast<uint32_t>(source[2]) << 16U)
                                | (static_cast<uint32_t>(source[3]) << 24U);
                        if (!memory.Write32(rm.address, low)) return memoryFault();
                    }
                }
            } else if (sseMove) {
                if (!isStore) { // MOVUPS/MOVAPS xmm, xmm/m128
                    XmmBytes source{};
                    if (!ReadXmmOperand(state, memory, rm, &source)) return memoryFault();
                    state.xmm[xmmReg] = source;
                } else { // MOVUPS/MOVAPS xmm/m128, xmm
                    const XmmBytes source = state.xmm[xmmReg];
                    if (!WriteXmmOperand(state, memory, rm, source)) return memoryFault();
                }
            } else {
                XmmBytes source{};
                if (!ReadXmmOperand(state, memory, rm, &source)) return memoryFault();
                XmmBytes& destination = state.xmm[xmmReg];
                for (unsigned byte = 0U; byte < destination.size(); ++byte) {
                    if (second == 0x54U) destination[byte] &= source[byte];
                    else if (second == 0x56U) destination[byte] |= source[byte];
                    else destination[byte] ^= source[byte];
                }
            }
            return commit(StepStatus::Executed, isScalar
                    ? "SSE MOVSS scalar transfer executed."
                    : (sseLogic ? "SSE packed logical operation executed." : "SSE packed move executed."));
        }

        binary32::Operation arithmeticOperation{};
        const bool isSseArithmetic = DecodeSseArithmetic(second, &arithmeticOperation);
        const bool scalarArithmetic = prefixes.repeat == RepeatPrefix::Repe;
        if (isSseArithmetic && !prefixes.operand16
                && (prefixes.repeat == RepeatPrefix::None || scalarArithmetic)) {
            if (state.cr0Em)
                return Fail(StepStatus::InvalidOpcode, start, "SSE arithmetic with CR0.EM=1 raises #UD.");
            if ((state.cr4 & kCr4Osfxsr) == 0U)
                return Fail(StepStatus::InvalidOpcode, start, "SSE arithmetic requires CR4.OSFXSR=1 (#UD).");
            if (state.cr0Ts) {
                state.pendingException = true;
                state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
                state.pendingExceptionEip = start;
                return Fail(StepStatus::DeviceNotAvailable, start,
                        "SSE arithmetic raised deferred #NM because CR0.TS=1.");
            }
            const unsigned operandWidth = scalarArithmetic ? 32U : 128U;
            uint8_t destinationIndex = 0U;
            Operand sourceOperand;
            if (!DecodeRm(cursor, state, prefixes, operandWidth,
                          &destinationIndex, &sourceOperand))
                return Fail(StepStatus::MemoryFault, start, "Invalid SSE arithmetic ModRM/SIB operand.");

            const binary32::Rounding rounding = MxcsrRounding(state.mxcsr);
            const bool flushToZero = (state.mxcsr & kMxcsrFlushToZero) != 0U;
            uint8_t raised = 0U;
            XmmBytes result = state.xmm[destinationIndex & 7U];
            if (scalarArithmetic) {
                uint32_t rhs = 0U;
                if (sourceOperand.isRegister) rhs = ReadXmmLow32(state, sourceOperand.registerIndex);
                else if (!memory.Read32(sourceOperand.address, &rhs)) return memoryFault();
                const binary32::Result lane = binary32::Execute(
                        ReadXmmLow32(state, destinationIndex), rhs,
                        arithmeticOperation, rounding, flushToZero);
                raised |= lane.exceptions;
                for (unsigned byte = 0U; byte < 4U; ++byte)
                    result[byte] = static_cast<uint8_t>(lane.bits >> (byte * 8U));
            } else {
                XmmBytes source{};
                if (!ReadXmmOperand(state, memory, sourceOperand, &source)) return memoryFault();
                for (unsigned laneIndex = 0U; laneIndex < 4U; ++laneIndex) {
                    const unsigned offset = laneIndex * 4U;
                    const auto readLane = [](const XmmBytes& bytes, unsigned base) noexcept {
                        return static_cast<uint32_t>(bytes[base])
                                | (static_cast<uint32_t>(bytes[base + 1U]) << 8U)
                                | (static_cast<uint32_t>(bytes[base + 2U]) << 16U)
                                | (static_cast<uint32_t>(bytes[base + 3U]) << 24U);
                    };
                    const binary32::Result lane = binary32::Execute(
                            readLane(state.xmm[destinationIndex & 7U], offset),
                            readLane(source, offset), arithmeticOperation,
                            rounding, flushToZero);
                    raised |= lane.exceptions;
                    for (unsigned byte = 0U; byte < 4U; ++byte)
                        result[offset + byte] = static_cast<uint8_t>(lane.bits >> (byte * 8U));
                }
            }

            // MXCSR exception flags are sticky even when the corresponding
            // exception is unmasked. On #XM the destination and EIP are not committed.
            const uint32_t sticky = (state.mxcsr & kMxcsrExceptionFlags)
                    | static_cast<uint32_t>(raised);
            state.mxcsr = (state.mxcsr & ~kMxcsrExceptionFlags) | sticky;
            const uint8_t masks = static_cast<uint8_t>((state.mxcsr & kMxcsrExceptionMasks) >> 7U);
            const uint8_t unmasked = static_cast<uint8_t>(raised & static_cast<uint8_t>(~masks));
            if (unmasked != 0U) {
                if ((state.cr4 & kCr4Osxmmexcpt) == 0U)
                    return Fail(StepStatus::InvalidOpcode, start,
                            "Unmasked SIMD floating-point exception while CR4.OSXMMEXCPT=0 causes #UD in this CPU profile.");
                state.pendingException = true;
                state.pendingExceptionVector = kSimdFloatingPointExceptionVector;
                state.pendingExceptionEip = start;
                return Fail(StepStatus::SimdExceptionPending, start,
                        "SSE arithmetic queued precise guest #XM (vector 19); destination and EIP were not committed. IDT delivery is a later stage.");
            }

            state.xmm[destinationIndex & 7U] = result;
            return commit(StepStatus::Executed, scalarArithmetic
                    ? "SSE scalar binary32 arithmetic executed with MXCSR semantics."
                    : "SSE packed binary32 arithmetic executed with MXCSR semantics.");
        }

        if (second >= 0x80U && second <= 0x8FU) {
            int32_t displacement = 0;
            if (width == 16U) {
                uint16_t raw = 0;
                if (!cursor.Read16(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated near conditional branch.");
                displacement = static_cast<int16_t>(raw);
            } else {
                uint32_t raw = 0;
                if (!cursor.Read32(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated near conditional branch.");
                displacement = static_cast<int32_t>(raw);
            }
            if (Condition(state, static_cast<uint8_t>(second & 0x0FU))) {
                const uint32_t target = cursor.Position() + static_cast<uint32_t>(displacement);
                state.eip = width == 16U ? (target & 0xFFFFU) : target;
                state.eflags |= flag::Reserved;
                return StepResult{StepStatus::Executed, start,
                        static_cast<uint8_t>(cursor.Position() - start), "Near conditional branch taken."};
            }
            return commit();
        }

        // SETcc r/m8. The ModRM.reg field is architecturally unused.
        if (second >= 0x90U && second <= 0x9FU) {
            uint8_t ignoredReg = 0U;
            Operand destination;
            if (!DecodeRm(cursor, state, prefixes, 8U, &ignoredReg, &destination)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid SETcc ModRM/SIB address.");
            }
            if (!WriteOperand(state, memory, destination,
                              Condition(state, static_cast<uint8_t>(second & 0x0FU)) ? 1U : 0U)) {
                return memoryFault();
            }
            return commit();
        }

        // CMOVcc r16/32, r/m16/32. The source is read even when the
        // condition is false, matching the architectural memory-fault rule.
        if (second >= 0x40U && second <= 0x4FU) {
            uint8_t destinationReg = 0U;
            Operand source;
            if (!DecodeRm(cursor, state, prefixes, width, &destinationReg, &source)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid CMOVcc ModRM/SIB address.");
            }
            uint32_t sourceValue = 0U;
            if (!ReadOperand(state, memory, source, &sourceValue)) return memoryFault();
            if (Condition(state, static_cast<uint8_t>(second & 0x0FU))) {
                WriteRegister(state, destinationReg, width, sourceValue);
            }
            return commit();
        }

        // Two-operand signed IMUL: IMUL r16/32, r/m16/32.
        if (second == 0xAFU) {
            uint8_t destinationReg = 0U;
            Operand source;
            if (!DecodeRm(cursor, state, prefixes, width, &destinationReg, &source)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid IMUL ModRM/SIB address.");
            }
            uint32_t sourceValue = 0U;
            if (!ReadOperand(state, memory, source, &sourceValue)) return memoryFault();
            uint32_t result = 0U;
            bool overflow = false;
            if (!MultiplySigned(ReadRegister(state, destinationReg, width), sourceValue,
                                width, &result, &overflow)) {
                return Fail(StepStatus::InvalidOpcode, start, "Invalid IMUL operand width.");
            }
            WriteRegister(state, destinationReg, width, result);
            SetCarryOverflow(state, overflow, overflow);
            return commit();
        }

        // BT/BTS/BTR/BTC register-index forms.
        if (second == 0xA3U || second == 0xABU || second == 0xB3U || second == 0xBBU) {
            uint8_t indexReg = 0U;
            Operand destination;
            if (!DecodeRm(cursor, state, prefixes, width, &indexReg, &destination)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid bit-test ModRM/SIB address.");
            }
            const uint32_t rawIndex = ReadRegister(state, indexReg, width);
            unsigned bit = 0U;
            if (destination.isRegister) {
                bit = static_cast<unsigned>(rawIndex % width);
            } else {
                if (!AdjustBitMemoryOperand(state, &destination, SignedOperand(rawIndex, width),
                                            true, &bit)) return memoryFault();
            }
            uint32_t value = 0U;
            if (!ReadOperand(state, memory, destination, &value)) return memoryFault();
            const uint32_t bitMask = 1U << bit;
            const bool oldBit = (value & bitMask) != 0U;
            SetSingleFlag(state, flag::Carry, oldBit);
            if (second != 0xA3U) {
                if (second == 0xABU) value |= bitMask;       // BTS
                else if (second == 0xB3U) value &= ~bitMask; // BTR
                else value ^= bitMask;                       // BTC
                if (!WriteOperand(state, memory, destination, value)) return memoryFault();
            }
            return commit();
        }

        // Immediate-index bit operations: 0F BA /4..7 ib.
        if (second == 0xBAU) {
            uint8_t group = 0U;
            Operand destination;
            if (!DecodeRm(cursor, state, prefixes, width, &group, &destination)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid immediate bit-operation ModRM/SIB address.");
            }
            if (group < 4U) return Fail(StepStatus::InvalidOpcode, start, "Reserved 0F BA group extension.");
            uint8_t immediate = 0U;
            if (!cursor.Read8(&immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated immediate bit index.");
            unsigned bit = 0U;
            if (destination.isRegister) {
                bit = static_cast<unsigned>(immediate % width);
            } else {
                if (!AdjustBitMemoryOperand(state, &destination, immediate, false, &bit)) return memoryFault();
            }
            uint32_t value = 0U;
            if (!ReadOperand(state, memory, destination, &value)) return memoryFault();
            const uint32_t bitMask = 1U << bit;
            const bool oldBit = (value & bitMask) != 0U;
            SetSingleFlag(state, flag::Carry, oldBit);
            if (group == 5U) value |= bitMask;       // BTS
            else if (group == 6U) value &= ~bitMask; // BTR
            else if (group == 7U) value ^= bitMask;  // BTC
            if (group != 4U && !WriteOperand(state, memory, destination, value)) return memoryFault();
            return commit();
        }

        // Bit scans leave the destination untouched for a zero source.
        if (second == 0xBCU || second == 0xBDU) {
            uint8_t destinationReg = 0U;
            Operand source;
            if (!DecodeRm(cursor, state, prefixes, width, &destinationReg, &source)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid bit-scan ModRM/SIB address.");
            }
            uint32_t value = 0U;
            if (!ReadOperand(state, memory, source, &value)) return memoryFault();
            value &= WidthMask(width);
            if (value == 0U) {
                SetSingleFlag(state, flag::Zero, true);
            } else {
                const unsigned bit = second == 0xBCU
                        ? static_cast<unsigned>(std::countr_zero(value))
                        : static_cast<unsigned>(width - 1U - std::countl_zero(value << (32U - width)));
                WriteRegister(state, destinationReg, width, bit);
                SetSingleFlag(state, flag::Zero, false);
            }
            return commit();
        }

        // SHLD/SHRD with immediate or CL count.
        if (second == 0xA4U || second == 0xA5U || second == 0xACU || second == 0xADU) {
            uint8_t sourceReg = 0U;
            Operand destination;
            if (!DecodeRm(cursor, state, prefixes, width, &sourceReg, &destination)) {
                return Fail(StepStatus::MemoryFault, start, "Invalid SHLD/SHRD ModRM/SIB address.");
            }
            unsigned count = 0U;
            if (second == 0xA4U || second == 0xACU) {
                uint8_t immediate = 0U;
                if (!cursor.Read8(&immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated SHLD/SHRD count.");
                count = immediate & 0x1FU;
            } else {
                count = ReadRegister(state, static_cast<uint8_t>(Gpr::Ecx), 8U) & 0x1FU;
            }
            uint32_t destinationValue = 0U;
            if (!ReadOperand(state, memory, destination, &destinationValue)) return memoryFault();
            const uint32_t sourceValue = ReadRegister(state, sourceReg, width);
            if (count == 0U) return commit();
            if (count > width) {
                return Fail(StepStatus::UnsupportedInstruction, start,
                            "SHLD/SHRD count exceeds operand width; x86 result is architecturally undefined.");
            }
            uint32_t result = 0U;
            const bool shiftLeft = second == 0xA4U || second == 0xA5U;
            if (!ExecuteDoubleShift(state, destinationValue, sourceValue, width,
                                    count, shiftLeft, &result)) {
                return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported SHLD/SHRD count or width.");
            }
            if (!WriteOperand(state, memory, destination, result)) return memoryFault();
            return commit();
        }

        // BSWAP r32. There is no 16-bit BSWAP encoding in this 32-bit core.
        if (second >= 0xC8U && second <= 0xCFU) {
            if (prefixes.operand16) return Fail(StepStatus::InvalidOpcode, start, "BSWAP has no 16-bit operand form.");
            const uint8_t reg = static_cast<uint8_t>(second - 0xC8U);
            const uint32_t value = state.Reg(static_cast<Gpr>(reg));
            state.Reg(static_cast<Gpr>(reg)) = ((value & 0x000000FFU) << 24U)
                    | ((value & 0x0000FF00U) << 8U)
                    | ((value & 0x00FF0000U) >> 8U)
                    | ((value & 0xFF000000U) >> 24U);
            return commit();
        }

        return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported two-byte opcode in Stage 3F.");
    }


    // IMUL r16/32, r/m16/32, imm16/32 or sign-extended imm8.
    if (opcode == 0x69U || opcode == 0x6BU) {
        uint8_t destinationReg = 0U;
        Operand source;
        if (!DecodeRm(cursor, state, prefixes, width, &destinationReg, &source)) {
            return Fail(StepStatus::MemoryFault, start, "Invalid immediate IMUL ModRM/SIB address.");
        }
        uint32_t sourceValue = 0U;
        if (!ReadOperand(state, memory, source, &sourceValue)) return memoryFault();
        uint32_t immediate = 0U;
        if (opcode == 0x6BU) {
            uint8_t raw = 0U;
            if (!cursor.Read8(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated IMUL imm8.");
            immediate = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)))
                    & WidthMask(width);
        } else if (!FetchImmediate(cursor, width, &immediate)) {
            return Fail(StepStatus::MemoryFault, start, "Truncated IMUL immediate.");
        }
        uint32_t result = 0U;
        bool overflow = false;
        if (!MultiplySigned(sourceValue, immediate, width, &result, &overflow)) {
            return Fail(StepStatus::InvalidOpcode, start, "Invalid immediate IMUL operand width.");
        }
        WriteRegister(state, destinationReg, width, result);
        SetCarryOverflow(state, overflow, overflow);
        return commit();
    }

    if (opcode == 0x90U) return commit();
    if (opcode == 0xF4U) {
        state.halted = true;
        return commit(StepStatus::Halted, "HLT executed.");
    }

    if (opcode >= 0xB0U && opcode <= 0xB7U) {
        uint8_t immediate = 0;
        if (!cursor.Read8(&immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated MOV r8, imm8.");
        WriteRegister(state, static_cast<uint8_t>(opcode - 0xB0U), 8U, immediate);
        return commit();
    }
    if (opcode >= 0xB8U && opcode <= 0xBFU) {
        uint32_t immediate = 0;
        if (!FetchImmediate(cursor, width, &immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated MOV immediate.");
        WriteRegister(state, static_cast<uint8_t>(opcode - 0xB8U), width, immediate);
        return commit();
    }
    if (opcode >= 0x40U && opcode <= 0x47U) {
        const uint8_t reg = static_cast<uint8_t>(opcode - 0x40U);
        const bool oldCarry = state.TestFlag(flag::Carry);
        const uint32_t result = Add(state, ReadRegister(state, reg, width), 1U, width);
        if (oldCarry) state.eflags |= flag::Carry;
        else state.eflags &= ~flag::Carry;
        WriteRegister(state, reg, width, result);
        return commit();
    }
    if (opcode >= 0x48U && opcode <= 0x4FU) {
        const uint8_t reg = static_cast<uint8_t>(opcode - 0x48U);
        const bool oldCarry = state.TestFlag(flag::Carry);
        const uint32_t result = Sub(state, ReadRegister(state, reg, width), 1U, width);
        if (oldCarry) state.eflags |= flag::Carry;
        else state.eflags &= ~flag::Carry;
        WriteRegister(state, reg, width, result);
        return commit();
    }
    if (opcode >= 0x50U && opcode <= 0x57U) {
        if (!Push(state, memory, ReadRegister(state, static_cast<uint8_t>(opcode - 0x50U), width), width)) return memoryFault();
        return commit();
    }
    if (opcode >= 0x58U && opcode <= 0x5FU) {
        uint32_t value = 0;
        if (!Pop(state, memory, width, &value)) return memoryFault();
        WriteRegister(state, static_cast<uint8_t>(opcode - 0x58U), width, value);
        return commit();
    }
    if (opcode >= 0x70U && opcode <= 0x7FU) {
        uint8_t raw = 0;
        if (!cursor.Read8(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated short conditional branch.");
        if (Condition(state, static_cast<uint8_t>(opcode & 0x0FU))) {
            state.eip = cursor.Position() + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
            state.eflags |= flag::Reserved;
            return StepResult{StepStatus::Executed, start,
                    static_cast<uint8_t>(cursor.Position() - start), "Short conditional branch taken."};
        }
        return commit();
    }

    if (opcode == 0x68U || opcode == 0x6AU) {
        uint32_t immediate = 0;
        if (opcode == 0x6AU) {
            uint8_t raw = 0;
            if (!cursor.Read8(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated PUSH imm8.");
            immediate = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw))) & WidthMask(width);
        } else if (!FetchImmediate(cursor, width, &immediate)) {
            return Fail(StepStatus::MemoryFault, start, "Truncated PUSH immediate.");
        }
        if (!Push(state, memory, immediate, width)) return memoryFault();
        return commit();
    }

    if (opcode == 0xE8U || opcode == 0xE9U) {
        int32_t displacement = 0;
        if (width == 16U) {
            uint16_t raw = 0;
            if (!cursor.Read16(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated relative branch.");
            displacement = static_cast<int16_t>(raw);
        } else {
            uint32_t raw = 0;
            if (!cursor.Read32(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated relative branch.");
            displacement = static_cast<int32_t>(raw);
        }
        const uint32_t returnAddress = cursor.Position();
        if (opcode == 0xE8U && !Push(state, memory, returnAddress, width)) return memoryFault();
        const uint32_t target = returnAddress + static_cast<uint32_t>(displacement);
        state.eip = width == 16U ? (target & 0xFFFFU) : target;
        state.eflags |= flag::Reserved;
        return StepResult{StepStatus::Executed, start,
                static_cast<uint8_t>(cursor.Position() - start), opcode == 0xE8U ? "CALL executed." : "JMP executed."};
    }
    if (opcode == 0xEBU) {
        uint8_t raw = 0;
        if (!cursor.Read8(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated short JMP.");
        state.eip = cursor.Position() + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
        state.eflags |= flag::Reserved;
        return StepResult{StepStatus::Executed, start,
                static_cast<uint8_t>(cursor.Position() - start), "Short JMP executed."};
    }
    if (opcode == 0xC3U || opcode == 0xC2U) {
        uint16_t stackAdjustment = 0;
        if (opcode == 0xC2U && !cursor.Read16(&stackAdjustment)) {
            return Fail(StepStatus::MemoryFault, start, "Truncated RET imm16.");
        }
        uint32_t target = 0;
        if (!Pop(state, memory, width, &target)) return memoryFault();
        state.Reg(Gpr::Esp) += stackAdjustment;
        state.eip = width == 16U ? (target & 0xFFFFU) : target;
        state.eflags |= flag::Reserved;
        return StepResult{StepStatus::Executed, start,
                static_cast<uint8_t>(cursor.Position() - start), "RET executed."};
    }

    if (opcode == 0xA1U || opcode == 0xA3U) {
        uint32_t offset = 0;
        if (!cursor.Read32(&offset)) {
            return Fail(StepStatus::MemoryFault, start, "Truncated 32-bit moffs address.");
        }
        const size_t seg = prefixes.segment >= 0 ? static_cast<size_t>(prefixes.segment)
                                                 : static_cast<size_t>(Segment::Ds);
        const uint64_t linear64 = static_cast<uint64_t>(offset) + state.segmentBases[seg];
        const uint32_t accessBytes = width / 8U;
        if (offset > state.segmentLimits[seg]
                || (accessBytes > 1U && (accessBytes - 1U) > (state.segmentLimits[seg] - offset))
                || linear64 > std::numeric_limits<uint32_t>::max()) return memoryFault();
        const uint32_t address = static_cast<uint32_t>(linear64);
        if (opcode == 0xA1U) {
            Operand operand{false, 0U, address, 0U, width};
            uint32_t value = 0;
            if (!ReadOperand(state, memory, operand, &value)) return memoryFault();
            WriteRegister(state, static_cast<uint8_t>(Gpr::Eax), width, value);
        } else {
            Operand operand{false, 0U, address, 0U, width};
            if (!WriteOperand(state, memory, operand, ReadRegister(state, static_cast<uint8_t>(Gpr::Eax), width))) return memoryFault();
        }
        return commit();
    }

    // MOV r/m, r ; MOV r, r/m ; LEA
    if (opcode == 0x88U || opcode == 0x89U || opcode == 0x8AU || opcode == 0x8BU || opcode == 0x8DU) {
        const unsigned operationWidth = (opcode == 0x88U || opcode == 0x8AU) ? 8U : width;
        uint8_t regField = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &regField, &rm, opcode == 0x8DU)) return Fail(StepStatus::MemoryFault, start, "Invalid or truncated ModRM/SIB address.");
        if (opcode == 0x8DU) {
            if (rm.isRegister) return Fail(StepStatus::InvalidOpcode, start, "LEA requires a memory addressing form.");
            WriteRegister(state, regField, width, rm.effectiveOffset);
        } else if (opcode == 0x88U || opcode == 0x89U) {
            if (!WriteOperand(state, memory, rm, ReadRegister(state, regField, operationWidth))) return memoryFault();
        } else {
            uint32_t value = 0;
            if (!ReadOperand(state, memory, rm, &value)) return memoryFault();
            WriteRegister(state, regField, operationWidth, value);
        }
        return commit();
    }

    // MOV r/m, immediate.
    if (opcode == 0xC6U || opcode == 0xC7U) {
        const unsigned operationWidth = opcode == 0xC6U ? 8U : width;
        uint8_t group = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &group, &rm)) return Fail(StepStatus::MemoryFault, start, "Invalid MOV ModRM/SIB address.");
        if (group != 0U) return Fail(StepStatus::InvalidOpcode, start, "Unsupported C6/C7 group extension.");
        uint32_t immediate = 0;
        if (!FetchImmediate(cursor, operationWidth, &immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated MOV r/m immediate.");
        if (!WriteOperand(state, memory, rm, immediate)) return memoryFault();
        return commit();
    }

    // Register/memory and accumulator forms of ADD, OR, AND, SUB, XOR, CMP, TEST.
    const bool modrmBinary = (opcode <= 0x03U) || (opcode >= 0x08U && opcode <= 0x0BU)
            || (opcode >= 0x20U && opcode <= 0x23U) || (opcode >= 0x28U && opcode <= 0x2BU)
            || (opcode >= 0x30U && opcode <= 0x33U) || (opcode >= 0x38U && opcode <= 0x3BU)
            || opcode == 0x84U || opcode == 0x85U;
    if (modrmBinary) {
        unsigned operationWidth = ((opcode & 1U) == 0U) ? 8U : width;
        if (opcode == 0x84U) operationWidth = 8U;
        if (opcode == 0x85U) operationWidth = width;
        uint8_t regField = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &regField, &rm)) return Fail(StepStatus::MemoryFault, start, "Invalid ALU ModRM/SIB address.");
        uint32_t rmValue = 0;
        if (!ReadOperand(state, memory, rm, &rmValue)) return memoryFault();
        const bool directionToReg = (opcode & 2U) != 0U;
        const uint32_t regValue = ReadRegister(state, regField, operationWidth);
        const uint32_t lhs = directionToReg ? regValue : rmValue;
        const uint32_t rhs = directionToReg ? rmValue : regValue;
        uint32_t result = lhs;
        const uint8_t family = static_cast<uint8_t>(opcode & 0xF8U);
        if (opcode == 0x84U || opcode == 0x85U) {
            (void) Logic(state, lhs & rhs, operationWidth);
        } else {
            switch (family) {
                case 0x00U: result = Add(state, lhs, rhs, operationWidth); break;
                case 0x08U: result = Logic(state, lhs | rhs, operationWidth); break;
                case 0x20U: result = Logic(state, lhs & rhs, operationWidth); break;
                case 0x28U: result = Sub(state, lhs, rhs, operationWidth); break;
                case 0x30U: result = Logic(state, lhs ^ rhs, operationWidth); break;
                case 0x38U: result = Sub(state, lhs, rhs, operationWidth); break;
                default: return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported ALU opcode family.");
            }
            const bool compareOnly = family == 0x38U;
            if (!compareOnly) {
                if (directionToReg) WriteRegister(state, regField, operationWidth, result);
                else if (!WriteOperand(state, memory, rm, result)) return memoryFault();
            }
        }
        return commit();
    }

    // Accumulator immediate arithmetic/logical forms.
    if (opcode == 0x04U || opcode == 0x05U || opcode == 0x0CU || opcode == 0x0DU
            || opcode == 0x24U || opcode == 0x25U || opcode == 0x2CU || opcode == 0x2DU
            || opcode == 0x34U || opcode == 0x35U || opcode == 0x3CU || opcode == 0x3DU
            || opcode == 0xA8U || opcode == 0xA9U) {
        const unsigned operationWidth = ((opcode & 1U) == 0U) ? 8U : width;
        uint32_t immediate = 0;
        if (!FetchImmediate(cursor, operationWidth, &immediate)) return Fail(StepStatus::MemoryFault, start, "Truncated accumulator immediate.");
        const uint32_t lhs = ReadRegister(state, static_cast<uint8_t>(Gpr::Eax), operationWidth);
        const uint8_t family = static_cast<uint8_t>(opcode & 0xF8U);
        uint32_t result = lhs;
        switch (family) {
            case 0x00U: result = Add(state, lhs, immediate, operationWidth); break;
            case 0x08U: result = Logic(state, lhs | immediate, operationWidth); break;
            case 0x20U: result = Logic(state, lhs & immediate, operationWidth); break;
            case 0x28U: result = Sub(state, lhs, immediate, operationWidth); break;
            case 0x30U: result = Logic(state, lhs ^ immediate, operationWidth); break;
            case 0x38U: result = Sub(state, lhs, immediate, operationWidth); break;
            case 0xA8U: (void) Logic(state, lhs & immediate, operationWidth); return commit();
            default: return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported accumulator immediate family.");
        }
        if (family != 0x38U) WriteRegister(state, static_cast<uint8_t>(Gpr::Eax), operationWidth, result);
        return commit();
    }

    // Group 80/81/83: immediate ALU.
    if (opcode == 0x80U || opcode == 0x81U || opcode == 0x83U) {
        const unsigned operationWidth = opcode == 0x80U ? 8U : width;
        uint8_t group = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &group, &rm)) return Fail(StepStatus::MemoryFault, start, "Invalid immediate ALU ModRM/SIB address.");
        uint32_t immediate = 0;
        if (opcode == 0x83U) {
            uint8_t raw = 0;
            if (!cursor.Read8(&raw)) return Fail(StepStatus::MemoryFault, start, "Truncated sign-extended ALU immediate.");
            immediate = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw))) & WidthMask(operationWidth);
        } else if (!FetchImmediate(cursor, operationWidth, &immediate)) {
            return Fail(StepStatus::MemoryFault, start, "Truncated ALU immediate.");
        }
        uint32_t lhs = 0;
        if (!ReadOperand(state, memory, rm, &lhs)) return memoryFault();
        uint32_t result = lhs;
        switch (group) {
            case 0U: result = Add(state, lhs, immediate, operationWidth); break;
            case 1U: result = Logic(state, lhs | immediate, operationWidth); break;
            case 4U: result = Logic(state, lhs & immediate, operationWidth); break;
            case 5U: result = Sub(state, lhs, immediate, operationWidth); break;
            case 6U: result = Logic(state, lhs ^ immediate, operationWidth); break;
            case 7U: (void) Sub(state, lhs, immediate, operationWidth); return commit();
            default: return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported 80/81/83 group extension.");
        }
        if (!WriteOperand(state, memory, rm, result)) return memoryFault();
        return commit();
    }

    // Group C0/C1/D0-D3: rotate and shift by immediate, one, or CL.
    if (opcode == 0xC0U || opcode == 0xC1U
            || opcode == 0xD0U || opcode == 0xD1U
            || opcode == 0xD2U || opcode == 0xD3U) {
        const unsigned operationWidth = (opcode == 0xC0U || opcode == 0xD0U || opcode == 0xD2U)
                ? 8U : width;
        uint8_t group = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &group, &rm)) {
            return Fail(StepStatus::MemoryFault, start, "Invalid Group-2 ModRM/SIB address.");
        }
        uint8_t count = 1U;
        if (opcode == 0xC0U || opcode == 0xC1U) {
            if (!cursor.Read8(&count)) return Fail(StepStatus::MemoryFault, start, "Truncated Group-2 immediate count.");
        } else if (opcode == 0xD2U || opcode == 0xD3U) {
            count = static_cast<uint8_t>(ReadRegister(state, static_cast<uint8_t>(Gpr::Ecx), 8U));
        }
        uint32_t source = 0;
        if (!ReadOperand(state, memory, rm, &source)) return memoryFault();
        uint32_t result = source;
        if (!ExecuteShiftRotate(state, source, operationWidth, group, count, &result)) {
            return Fail(StepStatus::InvalidOpcode, start, "Invalid Group-2 operation.");
        }
        if (!WriteOperand(state, memory, rm, result)) return memoryFault();
        return commit();
    }

    // Groups F6/F7: TEST, NOT, NEG, MUL, IMUL, DIV and IDIV.
    if (opcode == 0xF6U || opcode == 0xF7U) {
        const unsigned operationWidth = opcode == 0xF6U ? 8U : width;
        uint8_t group = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, operationWidth, &group, &rm)) {
            return Fail(StepStatus::MemoryFault, start, "Invalid F6/F7 ModRM/SIB address.");
        }
        if (group == 1U) return Fail(StepStatus::InvalidOpcode, start, "Reserved F6/F7 group extension.");

        uint32_t value = 0;
        if (!ReadOperand(state, memory, rm, &value)) return memoryFault();
        if (group == 0U) {
            uint32_t immediate = 0;
            if (!FetchImmediate(cursor, operationWidth, &immediate)) {
                return Fail(StepStatus::MemoryFault, start, "Truncated TEST immediate.");
            }
            (void) Logic(state, value & immediate, operationWidth);
            return commit();
        }
        if (group == 2U) {
            if (!WriteOperand(state, memory, rm, ~value)) return memoryFault();
            return commit();
        }
        if (group == 3U) {
            const uint32_t result = Sub(state, 0U, value, operationWidth);
            if (!WriteOperand(state, memory, rm, result)) return memoryFault();
            return commit();
        }

        if (group == 4U || group == 5U) {  // MUL / IMUL: implicit accumulator and high half.
            bool overflow = false;
            if (group == 4U) {
                if (operationWidth == 8U) {
                    const uint16_t product = static_cast<uint16_t>(
                            static_cast<uint8_t>(ReadRegister(state, 0U, 8U))
                            * static_cast<uint8_t>(value));
                    WriteRegister(state, 0U, 16U, product);  // AX
                    overflow = (product & 0xFF00U) != 0U;
                } else if (operationWidth == 16U) {
                    const uint32_t product = static_cast<uint32_t>(ReadRegister(state, 0U, 16U))
                            * static_cast<uint32_t>(value & 0xFFFFU);
                    WriteRegister(state, 0U, 16U, product & 0xFFFFU);
                    WriteRegister(state, 2U, 16U, product >> 16U);
                    overflow = (product >> 16U) != 0U;
                } else {
                    const uint64_t product = static_cast<uint64_t>(state.Reg(Gpr::Eax))
                            * static_cast<uint64_t>(value);
                    state.Reg(Gpr::Eax) = static_cast<uint32_t>(product);
                    state.Reg(Gpr::Edx) = static_cast<uint32_t>(product >> 32U);
                    overflow = state.Reg(Gpr::Edx) != 0U;
                }
            } else {
                if (operationWidth == 8U) {
                    const int16_t product = static_cast<int16_t>(
                            std::bit_cast<int8_t>(static_cast<uint8_t>(ReadRegister(state, 0U, 8U)))
                            * std::bit_cast<int8_t>(static_cast<uint8_t>(value)));
                    WriteRegister(state, 0U, 16U, std::bit_cast<uint16_t>(product));
                    overflow = product < std::numeric_limits<int8_t>::min()
                            || product > std::numeric_limits<int8_t>::max();
                } else if (operationWidth == 16U) {
                    const int32_t lhs = std::bit_cast<int16_t>(static_cast<uint16_t>(ReadRegister(state, 0U, 16U)));
                    const int32_t rhs = std::bit_cast<int16_t>(static_cast<uint16_t>(value));
                    const int32_t product = lhs * rhs;
                    const uint32_t bits = std::bit_cast<uint32_t>(product);
                    WriteRegister(state, 0U, 16U, bits & 0xFFFFU);
                    WriteRegister(state, 2U, 16U, bits >> 16U);
                    overflow = product < std::numeric_limits<int16_t>::min()
                            || product > std::numeric_limits<int16_t>::max();
                } else {
                    const int64_t lhs = std::bit_cast<int32_t>(state.Reg(Gpr::Eax));
                    const int64_t rhs = std::bit_cast<int32_t>(value);
                    const int64_t product = lhs * rhs;
                    const uint64_t bits = std::bit_cast<uint64_t>(product);
                    state.Reg(Gpr::Eax) = static_cast<uint32_t>(bits);
                    state.Reg(Gpr::Edx) = static_cast<uint32_t>(bits >> 32U);
                    overflow = product < std::numeric_limits<int32_t>::min()
                            || product > std::numeric_limits<int32_t>::max();
                }
            }
            // MUL/IMUL define CF and OF; the other arithmetic flags are undefined.
            SetCarryOverflow(state, overflow, overflow);
            return commit();
        }

        if (group == 6U) {  // Unsigned DIV. Validate before changing any guest register.
            if (value == 0U) return Fail(StepStatus::DivideError, start, "Unsigned division by zero.");
            if (operationWidth == 8U) {
                const uint32_t dividend = ReadRegister(state, 0U, 16U);  // AX
                const uint32_t divisor = value & 0xFFU;
                const uint32_t quotient = dividend / divisor;
                const uint32_t remainder = dividend % divisor;
                if (quotient > 0xFFU) return Fail(StepStatus::DivideError, start, "Unsigned byte division quotient overflow.");
                WriteRegister(state, 0U, 8U, quotient);  // AL
                WriteRegister(state, 4U, 8U, remainder);  // AH
            } else if (operationWidth == 16U) {
                const uint32_t dividend = (ReadRegister(state, 2U, 16U) << 16U)
                        | ReadRegister(state, 0U, 16U);  // DX:AX
                const uint32_t divisor = value & 0xFFFFU;
                const uint32_t quotient = dividend / divisor;
                const uint32_t remainder = dividend % divisor;
                if (quotient > 0xFFFFU) return Fail(StepStatus::DivideError, start, "Unsigned word division quotient overflow.");
                WriteRegister(state, 0U, 16U, quotient);
                WriteRegister(state, 2U, 16U, remainder);
            } else {
                const uint64_t dividend = (static_cast<uint64_t>(state.Reg(Gpr::Edx)) << 32U)
                        | state.Reg(Gpr::Eax);  // EDX:EAX
                const uint64_t divisor = value;
                const uint64_t quotient = dividend / divisor;
                const uint64_t remainder = dividend % divisor;
                if (quotient > std::numeric_limits<uint32_t>::max()) {
                    return Fail(StepStatus::DivideError, start, "Unsigned dword division quotient overflow.");
                }
                state.Reg(Gpr::Eax) = static_cast<uint32_t>(quotient);
                state.Reg(Gpr::Edx) = static_cast<uint32_t>(remainder);
            }
            return commit();
        }

        if (group == 7U) {  // Signed IDIV. Signed division overflow is checked before the C++ operator.
            if (operationWidth == 8U) {
                const int16_t dividend = std::bit_cast<int16_t>(static_cast<uint16_t>(ReadRegister(state, 0U, 16U)));
                const int8_t divisor = std::bit_cast<int8_t>(static_cast<uint8_t>(value));
                if (divisor == 0) return Fail(StepStatus::DivideError, start, "Signed division by zero.");
                const int32_t quotient = static_cast<int32_t>(dividend) / static_cast<int32_t>(divisor);
                const int32_t remainder = static_cast<int32_t>(dividend) % static_cast<int32_t>(divisor);
                if (quotient < std::numeric_limits<int8_t>::min()
                        || quotient > std::numeric_limits<int8_t>::max()) {
                    return Fail(StepStatus::DivideError, start, "Signed byte division quotient overflow.");
                }
                WriteRegister(state, 0U, 8U, static_cast<uint8_t>(quotient));
                WriteRegister(state, 4U, 8U, static_cast<uint8_t>(remainder));
            } else if (operationWidth == 16U) {
                const uint32_t bits = (ReadRegister(state, 2U, 16U) << 16U)
                        | ReadRegister(state, 0U, 16U);
                const int32_t dividend = std::bit_cast<int32_t>(bits);
                const int16_t divisor = std::bit_cast<int16_t>(static_cast<uint16_t>(value));
                if (divisor == 0) return Fail(StepStatus::DivideError, start, "Signed division by zero.");
                const int64_t quotient = static_cast<int64_t>(dividend) / static_cast<int64_t>(divisor);
                const int64_t remainder = static_cast<int64_t>(dividend) % static_cast<int64_t>(divisor);
                if (quotient < std::numeric_limits<int16_t>::min()
                        || quotient > std::numeric_limits<int16_t>::max()) {
                    return Fail(StepStatus::DivideError, start, "Signed word division quotient overflow.");
                }
                WriteRegister(state, 0U, 16U, static_cast<uint16_t>(quotient));
                WriteRegister(state, 2U, 16U, static_cast<uint16_t>(remainder));
            } else {
                const uint64_t bits = (static_cast<uint64_t>(state.Reg(Gpr::Edx)) << 32U)
                        | state.Reg(Gpr::Eax);
                const int64_t dividend = std::bit_cast<int64_t>(bits);
                const int32_t divisor = std::bit_cast<int32_t>(value);
                if (divisor == 0) return Fail(StepStatus::DivideError, start, "Signed division by zero.");
                if (dividend == std::numeric_limits<int64_t>::min() && divisor == -1) {
                    return Fail(StepStatus::DivideError, start, "Signed dword division quotient overflow.");
                }
                const int64_t quotient = dividend / static_cast<int64_t>(divisor);
                const int64_t remainder = dividend % static_cast<int64_t>(divisor);
                if (quotient < std::numeric_limits<int32_t>::min()
                        || quotient > std::numeric_limits<int32_t>::max()) {
                    return Fail(StepStatus::DivideError, start, "Signed dword division quotient overflow.");
                }
                state.Reg(Gpr::Eax) = static_cast<uint32_t>(quotient);
                state.Reg(Gpr::Edx) = static_cast<uint32_t>(remainder);
            }
            return commit();
        }

        return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported F6/F7 group extension.");
    }

    // Group FF: INC, DEC, near indirect CALL/JMP, PUSH.
    if (opcode == 0xFFU) {
        uint8_t group = 0;
        Operand rm;
        if (!DecodeRm(cursor, state, prefixes, width, &group, &rm)) return Fail(StepStatus::MemoryFault, start, "Invalid FF ModRM/SIB address.");
        uint32_t value = 0;
        if (!ReadOperand(state, memory, rm, &value)) return memoryFault();
        if (group == 0U || group == 1U) {
            const bool oldCarry = state.TestFlag(flag::Carry);
            const uint32_t result = group == 0U ? Add(state, value, 1U, width) : Sub(state, value, 1U, width);
            if (oldCarry) state.eflags |= flag::Carry;
            else state.eflags &= ~flag::Carry;
            if (!WriteOperand(state, memory, rm, result)) return memoryFault();
            return commit();
        }
        if (group == 2U || group == 4U) {
            const uint32_t returnAddress = cursor.Position();
            if (group == 2U && !Push(state, memory, returnAddress, width)) return memoryFault();
            state.eip = width == 16U ? (value & 0xFFFFU) : value;
            state.eflags |= flag::Reserved;
            return StepResult{StepStatus::Executed, start,
                    static_cast<uint8_t>(cursor.Position() - start), group == 2U ? "Indirect CALL executed." : "Indirect JMP executed."};
        }
        if (group == 6U) {
            if (!Push(state, memory, value, width)) return memoryFault();
            return commit();
        }
        return Fail(StepStatus::UnsupportedInstruction, start, "Unsupported FF group extension.");
    }

    return Fail(StepStatus::UnsupportedInstruction, start, "Opcode is not implemented in Stage 3F.");
}

}  // namespace ogx::cpu::x86
