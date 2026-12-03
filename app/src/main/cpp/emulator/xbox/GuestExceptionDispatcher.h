#pragma once

#include "../cpu/x86/CpuState.h"
#include "../cpu/x86/GuestMemory.h"

#include <cstdint>

namespace ogx::xbox {

enum class ExceptionDeliveryStatus : uint8_t {
    NoPending, Delivered, MissingIdtEntry, InvalidGate, MissingGdtEntry,
    InvalidCodeSegment, UnsupportedPrivilegeTransition, UnsupportedErrorCode, StackFault
};

/** Delivers pending same-privilege 32-bit interrupt/trap gates.
 *  Task gates, privilege stack switching, TSS/IST, error-code exceptions and
 *  hardware interrupt prioritization are intentionally outside this stage.
 */
class GuestExceptionDispatcher final {
public:
    ExceptionDeliveryStatus DeliverPending(ogx::cpu::x86::CpuState& cpu,
            ogx::cpu::x86::GuestMemory& memory) const noexcept;
};

}  // namespace ogx::xbox
