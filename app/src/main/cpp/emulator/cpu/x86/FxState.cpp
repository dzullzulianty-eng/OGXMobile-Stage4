#include "FxState.h"

#include "Binary80.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace ogx::cpu::x86 {
namespace {

void Store16(FxSaveArea* area, size_t offset, uint16_t value) noexcept {
    (*area)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*area)[offset + 1U] = static_cast<uint8_t>(value >> 8U);
}

void Store32(FxSaveArea* area, size_t offset, uint32_t value) noexcept {
    for (unsigned index = 0U; index < 4U; ++index)
        (*area)[offset + index] = static_cast<uint8_t>(value >> (index * 8U));
}

uint16_t Load16(const FxSaveArea& area, size_t offset) noexcept {
    return static_cast<uint16_t>(area[offset])
            | static_cast<uint16_t>(static_cast<uint16_t>(area[offset + 1U]) << 8U);
}

uint32_t Load32(const FxSaveArea& area, size_t offset) noexcept {
    uint32_t value = 0U;
    for (unsigned index = 0U; index < 4U; ++index)
        value |= static_cast<uint32_t>(area[offset + index]) << (index * 8U);
    return value;
}

void SyncTagWord(X87State* x87) noexcept {
    uint16_t word = 0U;
    for (size_t index = 0U; index < x87->tags.size(); ++index)
        word |= static_cast<uint16_t>(static_cast<uint16_t>(x87->tags[index]) << (index * 2U));
    x87->tagWord = word;
}

long double ToHostMirror(const binary80::Value& value) noexcept {
    const binary80::Class kind = binary80::Classify(value);
    const bool negative = value.Negative();
    if (kind == binary80::Class::Zero) return negative ? -0.0L : 0.0L;
    if (kind == binary80::Class::Infinity)
        return negative ? -std::numeric_limits<long double>::infinity()
                        : std::numeric_limits<long double>::infinity();
    if (kind == binary80::Class::QuietNaN || kind == binary80::Class::SignalingNaN
            || kind == binary80::Class::Unnormal || kind == binary80::Class::Unsupported)
        return std::numeric_limits<long double>::quiet_NaN();

    const int exponent = static_cast<int>(value.Exponent() == 0U ? 1U : value.Exponent()) - 16383;
    const long double significand = static_cast<long double>(value.significand)
            / 9223372036854775808.0L;
    const long double magnitude = std::ldexp(significand, exponent);
    return negative ? -magnitude : magnitude;
}

X87Tag ReconstructTag(const std::array<uint8_t, 10>& image) noexcept {
    const binary80::Value value = binary80::Value::FromBytes(image.data());
    switch (binary80::Classify(value)) {
        case binary80::Class::Zero: return X87Tag::Zero;
        case binary80::Class::Normal: return X87Tag::Valid;
        case binary80::Class::Subnormal:
        case binary80::Class::PseudoDenormal:
        case binary80::Class::Infinity:
        case binary80::Class::QuietNaN:
        case binary80::Class::SignalingNaN:
        case binary80::Class::Unnormal:
        case binary80::Class::Unsupported:
            return X87Tag::Special;
    }
    return X87Tag::Special;
}

}  // namespace

void SaveFxState(const CpuState& state, FxSaveArea* area) noexcept {
    if (area == nullptr) return;
    area->fill(0U);

    const X87State& x87 = state.x87;
    const uint16_t status = static_cast<uint16_t>((x87.statusWord & ~0x3800U)
            | (static_cast<uint16_t>(x87.top & 7U) << 11U));
    Store16(area, 0U, x87.controlWord);
    Store16(area, 2U, status);

    uint8_t abridgedTag = 0U;
    for (unsigned physical = 0U; physical < 8U; ++physical) {
        if (x87.tags[physical] != X87Tag::Empty)
            abridgedTag = static_cast<uint8_t>(abridgedTag | (1U << physical));
    }
    (*area)[4U] = abridgedTag;
    Store16(area, 6U, static_cast<uint16_t>(x87.lastOpcode & 0x07FFU));
    Store32(area, 8U, x87.lastInstructionPointer);
    Store16(area, 12U, x87.lastInstructionSelector);
    Store32(area, 16U, x87.lastDataPointer);
    Store16(area, 20U, x87.lastDataSelector);
    Store32(area, 24U, state.mxcsr);
    Store32(area, 28U, kMxcsrStage3NSupportedMask);

    // The data slots are in logical ST0..ST7 order, while FTW above is in
    // physical R0..R7 order. This distinction matters whenever TOP != 0.
    for (unsigned logical = 0U; logical < 8U; ++logical) {
        const unsigned physical = (static_cast<unsigned>(x87.top) + logical) & 7U;
        const size_t base = 32U + logical * 16U;
        std::memcpy(area->data() + base, x87.binary80Registers[physical].data(), 10U);
    }
    for (unsigned index = 0U; index < 8U; ++index)
        std::memcpy(area->data() + 160U + index * 16U, state.xmm[index].data(), 16U);
    // Reserved bytes 288..463 are deterministically zero. Bytes 464..511 are
    // preserved by the caller because the instruction writes only 464 bytes.
}

FxRestoreStatus RestoreFxState(CpuState& state, const FxSaveArea& area) noexcept {
    const uint32_t restoredMxcsr = Load32(area, 24U);
    if ((restoredMxcsr & ~kMxcsrStage3NSupportedMask) != 0U)
        return FxRestoreStatus::InvalidMxcsr;

    // Read all values into temporaries before committing, so malformed MXCSR
    // cannot partially replace either the x87 or SSE architectural register file.
    X87State restoredX87 = state.x87;
    restoredX87.controlWord = Load16(area, 0U);
    restoredX87.statusWord = Load16(area, 2U);
    restoredX87.top = static_cast<uint8_t>((restoredX87.statusWord >> 11U) & 7U);
    const uint8_t abridgedTag = area[4U];
    restoredX87.lastOpcode = static_cast<uint16_t>(Load16(area, 6U) & 0x07FFU);
    restoredX87.lastInstructionPointer = Load32(area, 8U);
    restoredX87.lastInstructionSelector = Load16(area, 12U);
    restoredX87.lastDataPointer = Load32(area, 16U);
    restoredX87.lastDataSelector = Load16(area, 20U);
    restoredX87.pendingUnmaskedException =
            (restoredX87.statusWord & 0x0080U) != 0U
            || (((restoredX87.statusWord & 0x003FU)
                    & static_cast<uint16_t>(~restoredX87.controlWord)) != 0U);

    for (unsigned logical = 0U; logical < 8U; ++logical) {
        const unsigned physical = (static_cast<unsigned>(restoredX87.top) + logical) & 7U;
        const size_t base = 32U + logical * 16U;
        std::memcpy(restoredX87.binary80Registers[physical].data(), area.data() + base, 10U);
        restoredX87.registers[physical] = ToHostMirror(
                binary80::Value::FromBytes(restoredX87.binary80Registers[physical].data()));
    }
    for (unsigned physical = 0U; physical < 8U; ++physical) {
        if ((abridgedTag & (1U << physical)) == 0U) {
            restoredX87.tags[physical] = X87Tag::Empty;
        } else {
            restoredX87.tags[physical] = ReconstructTag(restoredX87.binary80Registers[physical]);
        }
    }
    SyncTagWord(&restoredX87);

    std::array<std::array<uint8_t, 16>, 8> restoredXmm{};
    for (unsigned index = 0U; index < 8U; ++index)
        std::memcpy(restoredXmm[index].data(), area.data() + 160U + index * 16U, 16U);

    state.x87 = restoredX87;
    state.xmm = restoredXmm;
    state.mxcsr = restoredMxcsr;
    // The pending CPU event queue is core/interrupt metadata, not part of the
    // FXSAVE image. FXRSTOR must not discard an already latched guest event.
    return FxRestoreStatus::Restored;
}

}  // namespace ogx::cpu::x86
