# Stage 3I Test Report

## Validation performed

| Validation | Result |
|---|---:|
| GCC 14.2 Release, Stage 2D + Stage 3A–3I | 10/10 suites passed |
| Clang 17 Release, Stage 2D + Stage 3A–3I | 10/10 suites passed |
| AddressSanitizer + UndefinedBehaviorSanitizer, Stage 2D + Stage 3A–3I | 10/10 suites passed |
| Stage 3I focused tests | 65 checks passed |
| Development-only randomized finite multiply/divide differential check | No mismatches: 200,000 finite pairs in nearest-even plus 50,000 pairs in each RC mode on x86-64 host |

## Focus areas

- Exact significand multiplication and deterministic integer quotient generation.
- PC=24/53/64 and RC=nearest-even/down/up/toward-zero rounding, including positive and negative directed-rounding cases.
- Signed zero, quiet/signaling NaNs, infinities, invalid combinations, unnormal encodings, subnormal/pseudo-denormal operands.
- Divide-by-zero ZE status, overflow, underflow, inexact and rounded-up/C1 reporting.
- `FMUL`, `FDIV`, `FDIVR`, `FMULP`, `FDIVP` and `FDIVRP` register paths, including DC `ST(i)` destination forms.
- D8/DC m32/m64 memory-source multiply/divide forms, including raw IEEE input expansion, signed subnormals and signaling NaNs.
- Masked divide-by-zero result commit and unmasked divide-by-zero destination suppression plus FWAIT detection.
- Stage 2D and Stage 3A–3H regressions remain green.

## Not verified

- Android NDK/Gradle APK build, installation, Vulkan/OpenGL ES runtime, JNI integration on device and physical-device behavior have not been verified.
- Randomized host differential testing is not a substitute for architectural hardware validation across all exception-priority corner cases.
