# Stage 3I — Deterministic Binary80 Multiply/Divide

## Purpose

Stage 3I extends the Stage 3H integer-only Binary80 arithmetic core with deterministic multiplication and division. The implementation operates on the canonical guest 10-byte x87 representation and keeps the pre-existing Stage 3H add/subtract implementation intact.

## Added implementation

- `binary80::Multiply` forms the exact 128-bit product of two 64-bit explicit significands, normalizes it, retains guard/round/sticky information, and rounds through an integer-only result packer.
- `binary80::Divide` generates a normalized 67-bit quotient using a 128-bit integer remainder loop. It does not call host floating-point division.
- Both operations honor the four x87 rounding modes (nearest-even, down, up, toward-zero) and precision-control settings of 24, 53 and 64 significand bits.
- Result packing handles signed zero, subnormal output, overflow and underflow; overflow-to-infinity versus saturation follows the selected rounding mode. Inexact and rounded-up state are returned for x87 PE/C1 handling.
- Classification and exceptional cases cover quiet/signaling NaNs, unsupported and unnormal encodings, infinities, zero, subnormal and pseudo-denormal operands, invalid operations, and divide-by-zero. The result exception set now includes `DivideByZero`, which maps to the x87 ZE status bit.
- x87 `FMUL`, `FDIV` and `FDIVR` register and m32/m64 memory forms route through the deterministic engine. Binary32/binary64 memory operands for these operations are expanded from their raw IEEE bits using integer conversion, preserving signed zero and signaling-NaN classification and explicitly reporting source denormals. `FMULP`, `FDIVP` and `FDIVRP` use the same engine before the architectural pop. DC register forms write `ST(i)` as required by those encodings.
- x87 exception masks, sticky status bits, deferred-unmasked-exception behavior and destination-suppression rules remain connected to the Stage 3F state model.
- Stage 3H `FADD`, `FSUB` and `FSUBR`, canonical m80 load/store, Stage 3G register images, integer CPU stages and the graphics/dashboard/JNI application layers are retained. No renderer or prior milestone module was replaced.

## Boundaries retained

- IEEE binary32/binary64 narrowing stores still use the existing host conversion path; this stage only makes the targeted Binary80 multiply/divide arithmetic deterministic.
- The host `long double` register mirror remains for selected comparisons and compatibility conversion paths, but is not used to compute Binary80 multiply/divide results.
- Transcendental instructions, BCD, environment save/restore, complete x87 exception priority/restart behavior, guest #MF vector delivery, MMX/SSE, full x86/Pentium III behavior and Xbox boot/play support are not implemented by this stage.
- The Android NDK/APK build and physical Android device behavior require separate validation.

## Validation targets

- Stage 2D and Stage 3A–3H regression suites continue to run unchanged.
- Stage 3I focused tests cover multiply/divide arithmetic, rounding and precision control, special values, underflow/overflow, exception flags, register and memory integration, pop behavior, DC destination behavior, and deferred divide-by-zero exceptions.
- A development-only randomized differential check compares finite results against the x86-64 host extended-precision `long double` oracle. It supplements, but does not replace, independent hardware/reference validation.
