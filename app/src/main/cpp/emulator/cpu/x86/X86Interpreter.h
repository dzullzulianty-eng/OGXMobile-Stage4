#pragma once

#include "CpuState.h"
#include "GuestMemory.h"

#include <cstdint>
#include <string>

namespace ogx::cpu::x86 {

enum class StepStatus : uint8_t {
    Executed,
    Halted,
    UnsupportedInstruction,
    InvalidOpcode,
    MemoryFault,
    GeneralProtectionFault,
    DivideError,
    FpuExceptionPending,
    SimdExceptionPending,
    DeviceNotAvailable,
    KernelCallExecuted,
    UnsupportedKernelCall,
    KernelCallFault
};

struct StepResult {
    StepStatus status = StepStatus::Executed;
    uint32_t instructionAddress = 0;
    uint8_t instructionLength = 0;
    std::string message;

    bool Ok() const noexcept {
        return status == StepStatus::Executed || status == StepStatus::Halted
                || status == StepStatus::KernelCallExecuted;
    }
};

/** External guest call gate used for HLE-mapped function addresses.
 *  The dispatcher owns only a reserved synthetic VA range and must leave CPU
 *  state untouched when it reports an unsupported call or a fault.
 */
class ExternalCallDispatcher {
public:
    virtual ~ExternalCallDispatcher() = default;
    virtual bool OwnsAddress(uint32_t address) const noexcept = 0;
    virtual StepResult Dispatch(CpuState& state, GuestMemory& memory) = 0;
};

/** Correctness-first 32-bit x86 interpreter subset through Stage 4B.
 * SIMD support is an intentionally bounded MMX/SSE1 subset with deterministic
 * binary32 arithmetic and MXCSR state. Unsupported SIMD encodings continue
 * to report UnsupportedInstruction.
 */
class X86Interpreter {
public:
    StepResult Step(CpuState& state, GuestMemory& memory,
                    ExternalCallDispatcher* externalCalls = nullptr) const;
    static const char* FeatureSummary() noexcept;
};

}  // namespace ogx::cpu::x86
