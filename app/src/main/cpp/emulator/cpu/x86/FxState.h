#pragma once

#include "CpuState.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ogx::cpu::x86 {

constexpr size_t kFxSaveAreaSize = 512U;
constexpr size_t kFxSaveWriteSize = 464U; // Bytes 464..511 are software-reserved and untouched.
constexpr uint32_t kMxcsrStage3NSupportedMask = 0x0000FFBFU;

using FxSaveArea = std::array<uint8_t, kFxSaveAreaSize>;

enum class FxRestoreStatus : uint8_t {
    Restored,
    InvalidMxcsr
};

/** Serialize legacy 32-bit FXSAVE state into the architectural 512-byte image.
 *  The caller writes only the first 464 bytes; bytes 464..511 are not modified.
 */
void SaveFxState(const CpuState& state, FxSaveArea* area) noexcept;

/** Restore legacy 32-bit FXRSTOR state. Validation is completed before any
 *  architectural state is changed, so InvalidMxcsr is transactional.
 */
FxRestoreStatus RestoreFxState(CpuState& state, const FxSaveArea& area) noexcept;

}  // namespace ogx::cpu::x86
