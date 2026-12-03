# OGX Mobile — Stage 3F: x87 Precision and Deferred Exceptions

## Scope

Stage 3F continues the exact Stage 3E project archive. The dashboard, library shell, Java/JNI bridge, Vulkan and OpenGL ES diagnostic renderers, Stage 2D performance modules, x86 integer/string/bit instruction families, and Stage 3E x87 register-stack foundation are retained.

This milestone adds a control-word precision/rounding model and deferred unmasked-exception tracking. It does **not** make the x87 implementation bit-exact or complete.

## Control word

The implementation decodes the x87 Precision Control (PC) field (`FCW[9:8]`) as:

| PC | Requested significand precision |
|---|---:|
| `00b` | 24 bits |
| `10b` | 53 bits |
| `11b` | 64 bits |
| `01b` | Reserved; currently treated as an extended-precision request |

The Rounding Control (RC) field (`FCW[11:10]`) is decoded as:

| RC | Rounding direction |
|---|---|
| `00b` | Nearest, ties to even |
| `01b` | Toward negative infinity |
| `10b` | Toward positive infinity |
| `11b` | Toward zero |

The effective arithmetic precision is capped at `std::numeric_limits<long double>::digits`. `X87PrecisionModelSummary()` reports that host width at runtime. This is important: the current register representation and arithmetic still use host `long double`; a host ABI with fewer than 64 significand bits cannot faithfully preserve x87 extended precision. The requested PC modes are modeled, but this is not a replacement for a deterministic integer-based binary80 software floating-point engine.

## Arithmetic and conversion behavior

- x87 arithmetic applies the selected PC/RC model before updating the destination register.
- Inexact arithmetic raises the sticky Precision flag (PE). C1 is set when the rounding helper increments the significand magnitude.
- Binary32 and binary64 input subnormals set the Denormal Operand flag (DE). Extended80 exponent-zero nonzero inputs also set DE in the current decoder.
- Binary32/binary64 stores apply RC-aware correction around the host conversion result, including directed rounding. Inexact stores set PE; tiny inexact results set UE; finite values outside the destination format set OE.
- If a store raises an unmasked exception, the destination memory is not written and `FSTP` does not pop the x87 stack.
- Arithmetic destinations and x87 stack pushes/pops are suppressed when a newly raised exception is unmasked.
- The existing `Divide` helper still identifies zero-divide and host-detected overflow/underflow cases. Extremely small/large arithmetic values remain bounded by the host `long double` exponent range.

## Exception state and WAIT behavior

- Exception flags IE, DE, ZE, OE, UE and PE are sticky in the x87 Status Word.
- The ES summary bit and `pendingUnmaskedException` are recomputed from sticky exception flags and the corresponding mask bits in the Control Word.
- `FLDCW` recomputes pending state, so unmasking an exception that was already sticky creates pending state.
- `FNCLEX` clears exception flags, stack fault, ES and pending state. `FNINIT` restores the reset state.
- `FNSTCW`, `FNSTSW`, `FNCLEX` and `FNINIT` are classified as no-wait forms by the current subset.
- `FWAIT` returns `StepStatus::FpuExceptionPending` while an unmasked exception is pending. Waiting x87 instructions are also blocked in that state. The interpreter retains EIP at the waiting instruction to make the pending condition observable to a future exception dispatcher.
- Actual guest #MF vector delivery, exception priority arbitration, full instruction/data pointer state, and precise restart semantics are not implemented. `FpuExceptionPending` is an emulator diagnostic/dispatch boundary, not proof that the guest operating system has received a real x86 exception.

## Android diagnostics

The Settings CPU panel adds **RUN X87 PRECISION / EXCEPTION TEST**. Through JNI it runs this small guest sequence:

```asm
FLDCW [control_word]   ; PC=24, round-to-nearest-even
FLD1
FADD dword [half_ulp]  ; 1.0 + 2^-24
FSTP dword [result]
HLT
```

The test expects the halfway value to round to 1.0 under 24-bit nearest-even precision, sets PE, stores 1.0, and leaves the x87 stack empty. The diagnostic also prints the host `long double` significand width.

## Host test coverage

`tests/stage3f_x87_precision_test.cpp` covers:

- PC=24 nearest-even tie handling.
- PC=24 upward, downward and toward-zero rounding.
- PC=53 tie handling where the host representation can expose the intermediate.
- DE flag behavior for masked and unmasked binary32 subnormal inputs.
- Pending exception after FLDCW unmasks a sticky flag.
- FWAIT with and without a pending exception.
- No-wait FNSTSW AX and FNCLEX while an exception is pending.
- Waiting x87 instruction blocking while a pending exception is active.
- Binary32 store overflow/underflow flags and results, including directed rounding.
- Suppression of an unmasked arithmetic destination update and an unmasked FSTP memory write/pop.
- Directed binary32 store rounding and toward-zero behavior for positive and negative values.

The Stage 3E regression test was updated to expect the improved unmasked divide-by-zero behavior: the destination is not overwritten, and the pending exception is recorded.

## Explicit omissions

- No integer-based deterministic binary80 arithmetic core yet.
- No guaranteed 64-bit PC on a host where `long double` has fewer than 64 significand bits.
- No complete x87 exception priority or #MF guest vector delivery.
- No x87 environment save/restore instructions (FSTENV/FLDENV/FSAVE/FRSTOR), BCD instructions, transcendental operations, or full x87 opcode coverage.
- No MMX/SSE, Xbox kernel compatibility, XBE execution, NV2A emulation, Xbox Direct3D translation, MCPX audio, or Xbox game boot.
- Android APK build and physical-device execution have not been verified in this environment.
