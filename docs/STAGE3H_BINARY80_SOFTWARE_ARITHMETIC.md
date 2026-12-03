# Stage 3H — Deterministic Binary80 Add/Subtract Core

## Purpose

Stage 3H advances Stage 3G from canonical x87 register images to deterministic software arithmetic for the x87 addition/subtraction family. The new engine operates directly on the guest's 10-byte binary80 representation and does not use host floating-point arithmetic for these operations.

## Added implementation

- `emulator/cpu/x86/Binary80.h/.cpp` define the little-endian 80-bit extended-real value, class decoder, exact 10-byte codec, and integer-only `Add` / `Subtract` operations.
- Finite arithmetic uses a 128-bit integer intermediate and retained guard, round and sticky information. Rounding modes are nearest-even, toward negative infinity, toward positive infinity and toward zero.
- Precision control supports 24-, 53- and 64-bit significands. Addition/subtraction reports invalid, denormal operand, overflow, underflow and inexact conditions, and reports whether the significand was rounded up for x87 C1 handling.
- Classification distinguishes zero, subnormal, pseudo-denormal, normal, infinity, quiet NaN, signaling NaN, unnormal and unsupported encodings. Signaling NaNs are quieted and report invalid; unnormal/unsupported encodings produce the x87 indefinite quiet NaN.
- x87 `FADD`, `FSUB` and `FSUBR` register and m32/m64 memory forms use the software engine. The `FADDP` / `FSUBP` / `FSUBRP` register forms route through the same deterministic path.
- `FLD m80`, `FSTP m80`, `FLD ST(i)`, `FST ST(i)`, `FSTP ST(i)`, `FCHS` and `FABS` preserve canonical register bits instead of unnecessarily converting them through the host `long double` mirror.
- Stage 3F control-word sticky flags, exception masks and pending-unmasked-exception behavior remain in force. A result is committed only when its raised exceptions are masked.
- No renderer, dashboard, Java application layer, JNI interface or earlier integer CPU stage was removed. The native CMake target now compiles `Binary80.cpp`, and all prior host test targets continue to link it with the interpreter.

## Deliberate boundaries

- `FMUL`, `FDIV`, `FMULP`, `FDIVP` and remaining x87 arithmetic paths still use the transitional host `long double` implementation. They are not bit-exact across host ABIs.
- Conversion/narrowing stores to binary32 and binary64 still use the Stage 3F host conversion path. Full precision-preserving integer conversion and complete x87 exception priority are future work.
- Transcendentals, BCD, environment save/restore, full guest #MF vector delivery, full restart semantics, MMX/SSE and full Pentium III behavior are not implemented.
- The 128-bit integer intermediate is supported by the intended ARM64 Android Clang toolchain and the GCC/Clang host compilers used for this milestone. The Android NDK build has not been run in this environment.

## Validation

- Dedicated Stage 3H host test: 33 focused checks including byte round-trip, classification, exact add/sub cases, signed zero, subnormal operations, 24/53/64 precision behavior, directed rounding, NaN/Infinity, overflow, x86 interpreter integration, and byte-exact `FLD m80` / `FSTP m80` preservation.
- GCC 14.2 Release: all 9 CTest suites pass (Stage 2D and Stage 3A through Stage 3H).
- Clang 17 Release: all 9 CTest suites pass.
- AddressSanitizer + UndefinedBehaviorSanitizer: all 9 CTest suites pass.
- Additional development-only differential test: 200,000 randomized finite add/sub pairs matched the host x87 binary80 `long double` oracle on the x86-64 validation host (64-bit significand). This is a cross-check, not a substitute for an independent hardware reference across all edge cases.
- Android NDK compilation, APK installation and physical-device behavior have not been verified.
