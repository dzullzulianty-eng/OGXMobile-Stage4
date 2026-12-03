# Stage 3M — Deterministic SSE1 Binary32 Arithmetic and MXCSR

## Objective

Extend the existing Stage 3L Pentium III MMX/SSE1 interpreter with a bounded, deterministic binary32 arithmetic subset and the MXCSR controls required by those instructions. Preserve all prior interpreter, x87 Binary80, ARM64 JIT, JNI, dashboard and renderer work. This stage does not claim full Pentium III/SSE1 compatibility and does not add SIMD JIT translation.

## Implemented instruction forms

| Instruction | Form | Operation |
|---|---|---|
| `ADDPS` / `ADDSS` | `0F 58` / `F3 0F 58` | Packed/scalar binary32 addition |
| `SUBPS` / `SUBSS` | `0F 5C` / `F3 0F 5C` | Packed/scalar binary32 subtraction |
| `MULPS` / `MULSS` | `0F 59` / `F3 0F 59` | Packed/scalar binary32 multiplication |
| `DIVPS` / `DIVSS` | `0F 5E` / `F3 0F 5E` | Packed/scalar binary32 division |
| `LDMXCSR` | `0F AE /2` | Load validated MXCSR from m32 memory |
| `STMXCSR` | `0F AE /3` | Store MXCSR to m32 memory |

Packed operations process four 32-bit lanes independently. Scalar `SS` operations use only lane zero and preserve the upper 96 bits of the destination XMM register. Source operands may be XMM registers or checked guest memory operands. SSE2 mandatory-prefix forms and `F2`-prefixed double-precision forms remain unsupported.

## Deterministic arithmetic model

`Binary32.cpp` decodes the IEEE binary32 bit pattern into the existing canonical Binary80 representation. It reuses the integer-only `Binary80::Add`, `Subtract`, `Multiply` and `Divide` operations at 64-bit intermediate precision, then converts the extended result back to binary32 using integer shifts, guard/sticky analysis and the selected MXCSR rounding mode. No host `float` arithmetic, host FP control register or host rounding-mode mutation is used by the emulator arithmetic path.

Supported rounding-control encodings are: `00` nearest-even, `01` toward negative infinity, `10` toward positive infinity and `11` toward zero. Signed zero, infinity, quiet/signaling NaNs, invalid operations, denormal operands, divide-by-zero, overflow, underflow and inexact results are handled by the software conversion/operation path.

## MXCSR model

- Reset value: `0x00001F80`.
- Sticky exception flags: bits 0–5 (`IE`, `DE`, `ZE`, `OE`, `UE`, `PE`).
- Exception masks: bits 7–12.
- Rounding control: bits 13–14.
- Flush-to-zero: bit 15.
- Writable mask in this CPU profile: `0x0000FFBF`. Bit 6 (DAZ) and bits 16–31 are treated as reserved and cause `LDMXCSR` to return `GeneralProtectionFault` without committing the register state.

The supported memory forms use the existing segment translation and `GuestMemory` bounds checks. `STMXCSR` writes exactly four bytes. `LDMXCSR` validates the full loaded word before changing `CpuState::mxcsr`.

## Exception behavior and current boundary

Exception flags are sticky. When all raised exceptions are masked, the operation writes its destination. When any raised exception is unmasked, the interpreter sets sticky MXCSR flags and returns `StepStatus::SimdExceptionPending`; it does not update the XMM destination or commit EIP. The CPU execution engine propagates this status. The actual guest #XM exception vector, CR4.OSXMMEXCPT gating, kernel handler transition and restart/retirement protocol are not implemented yet.

FTZ is modeled for nonzero subnormal binary32 results: the result is flushed to signed zero and UE/PE are recorded. DAZ is not modeled. Exception priority and exact behavior across every NaN payload/signaling corner case still require wider conformance testing before treating the SIMD core as complete.

## JIT and low-memory behavior

The ARM64 JIT is intentionally unchanged. It declines SSE arithmetic and lets `CpuExecutionEngine` execute those instructions via `X86Interpreter`. The Binary32 implementation uses fixed-size scalar state and introduces no per-lane heap allocation. It reuses Binary80 arithmetic code, so performance on the Helio G70 has not been measured and is not claimed.

## Explicitly not implemented

- Guest #XM vector delivery and OS-state checks.
- DAZ (MXCSR bit 6), SSE2, SSE3 and later extensions.
- `SQRTPS/SQRTSS`, MIN/MAX, comparisons, reciprocal estimates, conversions, shuffles and packed integer XMM operations.
- SIMD lowering into ARM64 JIT.
- Full x86 system state, paging, interrupt delivery, Xbox XBE/kernel, NV2A/Direct3D and MCPX audio.

The Stage 3M self-test is a CPU diagnostic only; it does not boot or play an Xbox game.
