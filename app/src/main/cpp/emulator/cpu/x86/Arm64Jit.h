#pragma once

#include "CpuState.h"
#include "GuestMemory.h"
#include "X86Interpreter.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace ogx::cpu::x86 {

enum class JitOpCode : uint8_t {
    Nop,
    MovRegImm32,
    MovRegReg32,
    MovRegAbsMem32,
    MovAbsMemReg32,
    AluRegReg32,
    AluRegImm32,
    JccRel8,
    JccRel32,
    JmpRel8,
    JmpRel32,
    // Compatibility aliases retained for Stage 3J regression callers.
    AddEaxImm32 = AluRegImm32,
    SubEaxImm32 = AluRegImm32,
    XorRegReg = AluRegReg32
};

enum class JitAluOperation : uint8_t {
    Add = 1U,
    Sub = 2U,
    And = 3U,
    Or = 4U,
    Xor = 5U,
    Compare = 6U,
    Test = 7U
};

struct JitOp {
    JitOpCode code = JitOpCode::Nop;
    JitAluOperation alu = JitAluOperation::Add;
    uint8_t reg = 0U;
    uint8_t sourceReg = 0U;
    uint8_t condition = 0U;
    uint32_t immediate = 0U;
    uint32_t guestAddress = 0U;
    uint8_t length = 0U;
};

struct DecodedBlock {
    uint32_t guestStart = 0U;
    uint32_t guestEnd = 0U;
    std::vector<JitOp> operations;
};

enum class JitStatus : uint8_t {
    Executed,
    Unavailable,
    NoBlock,
    CompileFailed
};

struct JitResult {
    JitStatus status = JitStatus::Unavailable;
    uint32_t instructionsExecuted = 0U;
};

struct JitConfig {
    // Small defaults are intentional for 4 GB devices. Cache size is an
    // application-owned cap, not a claim about total process memory.
    uint32_t maximumBlockInstructions = 24U;
    size_t maximumCachedBlocks = 16U;
    size_t maximumCacheBytes = 128U * 1024U;
    bool enabled = true;
};

/**
 * Stage 3K ARM64 dynamic-recompiler subset.
 *
 * Supported: NOP, MOV r32,imm32, register/register MOV, absolute GuestMemory
 * MOV loads/stores, register/register and register/immediate ADD/SUB/AND/OR/XOR,
 * CMP/TEST, short/near conditional branches and short/near direct jumps.
 * Unsupported or non-flat memory addressing remains on X86Interpreter.
 * Stores end a translated block so guest-memory generation changes are seen
 * before another translated block is entered.
 *
 * Runtime execution is available only on AArch64 and only when a W^X
 * (RW-then-RX) executable mapping can be created. Otherwise the interpreter
 * remains the correctness fallback.
 */
class Arm64Jit {
public:
    explicit Arm64Jit(JitConfig config = {});
    ~Arm64Jit();
    Arm64Jit(Arm64Jit&&) noexcept;
    Arm64Jit& operator=(Arm64Jit&&) noexcept;
    Arm64Jit(const Arm64Jit&) = delete;
    Arm64Jit& operator=(const Arm64Jit&) = delete;

    JitResult TryExecute(CpuState& state, GuestMemory& memory,
                         uint32_t instructionBudget);
    void Clear();

    static bool DecodeBlock(const GuestMemory& memory, uint32_t guestStart,
                            uint32_t maximumInstructions, DecodedBlock* output);
    static bool EmitAArch64(const DecodedBlock& block,
                            std::vector<uint32_t>* outputWords);
    static bool RuntimeArchitectureSupported() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct RunResult {
    StepStatus status = StepStatus::Executed;
    uint32_t instructionsExecuted = 0U;
    uint32_t jitInstructionsExecuted = 0U;
    uint32_t interpreterInstructionsExecuted = 0U;
    uint32_t finalEip = 0U;
    bool budgetExhausted = false;
};

/** Uses translated ARM64 basic blocks when available and otherwise executes
 * one instruction at a time through the established x86 interpreter. */
class CpuExecutionEngine {
public:
    explicit CpuExecutionEngine(JitConfig config = {});
    RunResult Run(CpuState& state, GuestMemory& memory, uint32_t instructionBudget);
    void ClearJitCache();

private:
    X86Interpreter interpreter_;
    Arm64Jit jit_;
};

}  // namespace ogx::cpu::x86
