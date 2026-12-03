#include "GuestExceptionDispatcher.h"

#include <limits>

namespace ogx::xbox {
using ogx::cpu::x86::CpuState;
using ogx::cpu::x86::GuestMemory;
using ogx::cpu::x86::Gpr;

namespace {
uint32_t DecodeDescriptorBase(const uint8_t bytes[8]) noexcept {
    return static_cast<uint32_t>(bytes[2])
            | (static_cast<uint32_t>(bytes[3]) << 8U)
            | (static_cast<uint32_t>(bytes[4]) << 16U)
            | (static_cast<uint32_t>(bytes[7]) << 24U);
}
uint32_t DecodeDescriptorLimit(const uint8_t bytes[8]) noexcept {
    uint32_t limit = static_cast<uint32_t>(bytes[0])
            | (static_cast<uint32_t>(bytes[1]) << 8U)
            | (static_cast<uint32_t>(bytes[6] & 0x0FU) << 16U);
    if ((bytes[6] & 0x80U) != 0U) limit = (limit << 12U) | 0xFFFU;
    return limit;
}
}

ExceptionDeliveryStatus GuestExceptionDispatcher::DeliverPending(CpuState& cpu,
        GuestMemory& memory) const noexcept {
    if (!cpu.pendingException) return ExceptionDeliveryStatus::NoPending;
    const uint32_t vector = cpu.pendingExceptionVector;
    // This staged frame pushes return EIP, CS and EFLAGS only. Exceptions that
    // architecturally push an error code must not be delivered with a malformed
    // stack frame until the CPU state carries and serializes that error code.
    switch (vector) {
        case 8U:  // #DF
        case 10U: // #TS
        case 11U: // #NP
        case 12U: // #SS
        case 13U: // #GP
        case 14U: // #PF
        case 17U: // #AC
            return ExceptionDeliveryStatus::UnsupportedErrorCode;
        default: break;
    }
    const uint64_t gateOffset = static_cast<uint64_t>(vector) * 8ULL;
    if (gateOffset + 7ULL > cpu.idtrLimit
            || static_cast<uint64_t>(cpu.idtrBase) + gateOffset + 8ULL
                    > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL)
        return ExceptionDeliveryStatus::MissingIdtEntry;
    const uint32_t gateAddress = cpu.idtrBase + static_cast<uint32_t>(gateOffset);
    uint8_t gate[8]{};
    if (!memory.ReadBytes(gateAddress, gate, sizeof(gate)))
        return ExceptionDeliveryStatus::MissingIdtEntry;
    const uint8_t attributes = gate[5];
    const uint8_t gateType = static_cast<uint8_t>(attributes & 0x1FU);
    if ((attributes & 0x80U) == 0U || (gateType != 0x0EU && gateType != 0x0FU)
            || gate[4] != 0U) return ExceptionDeliveryStatus::InvalidGate;
    const uint16_t selector = static_cast<uint16_t>(gate[2]
            | (static_cast<uint16_t>(gate[3]) << 8U));
    if (selector == 0U || (selector & 0x4U) != 0U)
        return ExceptionDeliveryStatus::InvalidCodeSegment;
    const uint32_t descriptorOffset = selector & 0xFFF8U;
    if (static_cast<uint64_t>(descriptorOffset) + 7ULL > cpu.gdtrLimit
            || static_cast<uint64_t>(cpu.gdtrBase) + descriptorOffset + 8ULL
                    > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL)
        return ExceptionDeliveryStatus::MissingGdtEntry;
    uint8_t code[8]{};
    if (!memory.ReadBytes(cpu.gdtrBase + descriptorOffset, code, sizeof(code)))
        return ExceptionDeliveryStatus::MissingGdtEntry;
    const uint8_t access = code[5];
    const uint8_t descriptorType = static_cast<uint8_t>(access & 0x1FU);
    const bool present = (access & 0x80U) != 0U;
    const bool system = (access & 0x10U) == 0U;
    const bool executable = (descriptorType & 0x08U) != 0U;
    const uint8_t dpl = static_cast<uint8_t>((access >> 5U) & 3U);
    if (!present || system || !executable)
        return ExceptionDeliveryStatus::InvalidCodeSegment;
    // This implementation supports only same-CPL exception delivery. It does
    // not switch stacks through TSS when a gate targets a more privileged ring.
    if (dpl != cpu.currentPrivilegeLevel)
        return ExceptionDeliveryStatus::UnsupportedPrivilegeTransition;
    const uint32_t codeLimit = DecodeDescriptorLimit(code);
    const uint32_t targetOffset = static_cast<uint32_t>(gate[0])
            | (static_cast<uint32_t>(gate[1]) << 8U)
            | (static_cast<uint32_t>(gate[6]) << 16U)
            | (static_cast<uint32_t>(gate[7]) << 24U);
    if (targetOffset > codeLimit) return ExceptionDeliveryStatus::InvalidCodeSegment;
    const uint32_t codeBase = DecodeDescriptorBase(code);
    // The interpreter currently models Xbox flat CS addressing (EIP is used as
    // the guest linear fetch address). Reject non-flat CS bases rather than
    // silently delivering to an address the current fetch path would misread.
    if (codeBase != 0U) return ExceptionDeliveryStatus::InvalidCodeSegment;
    const uint64_t targetLinear = static_cast<uint64_t>(targetOffset);
    if (targetLinear > std::numeric_limits<uint32_t>::max()
            || !memory.Contains(static_cast<uint32_t>(targetLinear), 1U)
            || !memory.CheckAccess(static_cast<uint32_t>(targetLinear), 1U,
                    ogx::cpu::x86::GuestAccessExecute))
        return ExceptionDeliveryStatus::InvalidCodeSegment;

    const uint32_t oldEsp = cpu.Reg(Gpr::Esp);
    if (oldEsp < 12U) return ExceptionDeliveryStatus::StackFault;
    const uint32_t newEsp = oldEsp - 12U;
    // Validate the complete frame before the first store so a boundary or
    // protection fault cannot leave a partially written exception frame.
    if (!memory.Contains(newEsp, 12U)
            || !memory.CheckAccess(newEsp, 12U, ogx::cpu::x86::GuestAccessReadWrite))
        return ExceptionDeliveryStatus::StackFault;
    if (!memory.Write32(newEsp, cpu.pendingExceptionEip)
            || !memory.Write32(newEsp + 4U, cpu.segmentSelectors[static_cast<size_t>(ogx::cpu::x86::Segment::Cs)])
            || !memory.Write32(newEsp + 8U, cpu.eflags))
        return ExceptionDeliveryStatus::StackFault;

    cpu.Reg(Gpr::Esp) = newEsp;
    cpu.segmentSelectors[static_cast<size_t>(ogx::cpu::x86::Segment::Cs)] = selector;
    cpu.segmentBases[static_cast<size_t>(ogx::cpu::x86::Segment::Cs)] = codeBase;
    cpu.segmentLimits[static_cast<size_t>(ogx::cpu::x86::Segment::Cs)] = codeLimit;
    cpu.eip = targetOffset;
    cpu.eflags &= ~(ogx::cpu::x86::flag::Trap);
    if (gateType == 0x0EU) cpu.eflags &= ~ogx::cpu::x86::flag::InterruptEnable;
    cpu.eflags |= ogx::cpu::x86::flag::Reserved;
    cpu.pendingException = false;
    cpu.pendingExceptionVector = 0U;
    cpu.pendingExceptionEip = 0U;
    cpu.lastDeliveredExceptionVector = static_cast<uint8_t>(vector);
    return ExceptionDeliveryStatus::Delivered;
}

}  // namespace ogx::xbox
