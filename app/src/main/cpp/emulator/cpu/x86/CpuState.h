#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ogx::cpu::x86 {

enum class Gpr : uint8_t { Eax, Ecx, Edx, Ebx, Esp, Ebp, Esi, Edi };
enum class Segment : uint8_t { Es, Cs, Ss, Ds, Fs, Gs };

enum class X87Tag : uint8_t { Valid = 0U, Zero = 1U, Special = 2U, Empty = 3U };

constexpr uint32_t kCr4Pse = 1U << 4U;
constexpr uint32_t kCr4Osfxsr = 1U << 9U;
constexpr uint32_t kCr4Osxmmexcpt = 1U << 10U;
constexpr uint32_t kCr4Stage4ESupportedMask = kCr4Pse | kCr4Osfxsr | kCr4Osxmmexcpt;
constexpr uint32_t kCr0Pe = 1U << 0U;
constexpr uint32_t kCr0Mp = 1U << 1U;
constexpr uint32_t kCr0Em = 1U << 2U;
constexpr uint32_t kCr0Ts = 1U << 3U;
constexpr uint32_t kCr0Et = 1U << 4U;
constexpr uint32_t kCr0Wp = 1U << 16U;
constexpr uint32_t kCr0Pg = 1U << 31U;
constexpr uint32_t kCr0Stage4ESupportedMask = kCr0Pe | kCr0Mp | kCr0Em | kCr0Ts | kCr0Et | kCr0Wp | kCr0Pg;
constexpr uint8_t kDeviceNotAvailableExceptionVector = 7U; // #NM
constexpr uint8_t kSimdFloatingPointExceptionVector = 19U; // #XM

/** Architectural x87 register-stack state.
 *  The stack is quantized to the x87 80-bit extended format after each
 *  architectural write. Stage 3I uses deterministic software binary80 for
 *  addition/subtraction/multiplication/division; the host `long double` array
 *  remains a compatibility mirror for comparisons and legacy conversions.
 */
struct X87State {
    std::array<long double, 8> registers{};
    // Canonical guest-visible 80-bit register images (little-endian significand + sign/exponent).
    // The host long-double array remains a compatibility mirror; binary80 images
    // are authoritative for deterministic x87 arithmetic.
    std::array<std::array<uint8_t, 10>, 8> binary80Registers{};
    std::array<X87Tag, 8> tags{
        X87Tag::Empty, X87Tag::Empty, X87Tag::Empty, X87Tag::Empty,
        X87Tag::Empty, X87Tag::Empty, X87Tag::Empty, X87Tag::Empty
    };
    uint8_t top = 0U;
    uint16_t controlWord = 0x037FU;
    uint16_t statusWord = 0U;
    uint16_t tagWord = 0xFFFFU;
    // Sticky x87 exception flags remain in statusWord. This flag records that
    // at least one currently-unmasked exception is pending for WAIT/#MF.
    bool pendingUnmaskedException = false;
    // Last x87 instruction/data pointers retained by the state image. The
    // interpreter only updates these when an instruction form has reliable
    // pointer information; otherwise they remain the last known values.
    uint32_t lastInstructionPointer = 0U;
    uint16_t lastInstructionSelector = 0U;
    uint16_t lastOpcode = 0U;
    uint32_t lastDataPointer = 0U;
    uint16_t lastDataSelector = 0U;

    void Reset() noexcept {
        registers.fill(0.0L);
        for (auto& image : binary80Registers) image.fill(0U);
        tags.fill(X87Tag::Empty);
        top = 0U;
        controlWord = 0x037FU;
        statusWord = 0U;
        tagWord = 0xFFFFU;
        pendingUnmaskedException = false;
        lastInstructionPointer = 0U;
        lastInstructionSelector = 0U;
        lastOpcode = 0U;
        lastDataPointer = 0U;
        lastDataSelector = 0U;
    }
};

namespace flag {
constexpr uint32_t Carry = 1U << 0U;
constexpr uint32_t Reserved = 1U << 1U;
constexpr uint32_t Parity = 1U << 2U;
constexpr uint32_t AuxiliaryCarry = 1U << 4U;
constexpr uint32_t Zero = 1U << 6U;
constexpr uint32_t Sign = 1U << 7U;
constexpr uint32_t Trap = 1U << 8U;
constexpr uint32_t InterruptEnable = 1U << 9U;
constexpr uint32_t Direction = 1U << 10U;
constexpr uint32_t Overflow = 1U << 11U;
constexpr uint32_t Arithmetic = Carry | Parity | AuxiliaryCarry | Zero | Sign | Overflow;
}  // namespace flag

/** Architectural state for the 32-bit x86 guest CPU.
 *  Xbox uses a largely flat 32-bit address model; segment bases are retained
 *  so the interpreter does not hard-code that assumption into memory access.
 */
struct CpuState {
    std::array<uint32_t, 8> gpr{};
    std::array<uint16_t, 6> segmentSelectors{};
    std::array<uint32_t, 6> segmentBases{};
    std::array<uint32_t, 6> segmentLimits{};
    uint32_t eip = 0;
    uint32_t eflags = flag::Reserved;
    bool halted = false;
    X87State x87{};
    // Pentium III SIMD register file. MMX aliases the physical x87 register
    // images; XMM0-XMM7 are independent 128-bit SSE registers in 32-bit mode.
    std::array<std::array<uint8_t, 16>, 8> xmm{};
    uint32_t mxcsr = 0x00001F80U;
    // The model exposes only CR4.OSFXSR and CR4.OSXMMEXCPT in Stage 3N.
    // Reset follows the architectural reset value (zero); guest firmware/OS
    // must explicitly enable SIMD state before using SSE or FXSAVE/FXRSTOR.
    uint32_t cr0 = kCr0Et;
    uint32_t cr3 = 0U;
    uint32_t gdtrBase = 0U;
    uint16_t gdtrLimit = 0U;
    uint32_t idtrBase = 0U;
    uint16_t idtrLimit = 0U;
    uint8_t lastDeliveredExceptionVector = 0xFFU;
    uint32_t cr4 = 0U;
    // Stage 3N tracks CR0.EM, CR0.MP and CR0.TS for x87/MMX/SSE/FWAIT
    // availability rules. Full CR0 MOV/control semantics are deferred to Stage 3P.
    bool cr0Em = false;
    bool cr0Mp = false;
    bool cr0Ts = false;
    uint8_t currentPrivilegeLevel = 0U;
    // Single-CPU Xbox HLE execution state. Full scheduler/context switching
    // will move this value with each emulated thread context.
    uint8_t currentIrql = 0U;
    // Deferred guest exception event. Stage 3N queues #XM precisely; IDT/GDT
    // delivery is implemented by the later memory/interrupt stage.
    bool pendingException = false;
    uint8_t pendingExceptionVector = 0U;
    uint32_t pendingExceptionEip = 0U;

    void Reset(uint32_t entryPoint = 0, uint32_t stackPointer = 0) noexcept {
        gpr.fill(0);
        segmentSelectors.fill(0);
        segmentBases.fill(0);
        segmentLimits.fill(0xFFFFFFFFU);
        gpr[static_cast<size_t>(Gpr::Esp)] = stackPointer;
        eip = entryPoint;
        eflags = flag::Reserved;
        halted = false;
        x87.Reset();
        for (auto& reg : xmm) reg.fill(0U);
        mxcsr = 0x00001F80U;
        cr0 = kCr0Et;
        cr3 = 0U;
        gdtrBase = 0U;
        gdtrLimit = 0U;
        idtrBase = 0U;
        idtrLimit = 0U;
        lastDeliveredExceptionVector = 0xFFU;
        cr4 = 0U;
        cr0Em = false;
        cr0Mp = false;
        cr0Ts = false;
        currentPrivilegeLevel = 0U;
        currentIrql = 0U;
        pendingException = false;
        pendingExceptionVector = 0U;
        pendingExceptionEip = 0U;
    }

    uint32_t& Reg(Gpr index) noexcept { return gpr[static_cast<size_t>(index)]; }
    const uint32_t& Reg(Gpr index) const noexcept { return gpr[static_cast<size_t>(index)]; }
    bool TestFlag(uint32_t mask) const noexcept { return (eflags & mask) != 0U; }
};

}  // namespace ogx::cpu::x86
