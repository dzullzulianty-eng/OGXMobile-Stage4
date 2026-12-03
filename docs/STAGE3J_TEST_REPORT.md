# Stage 3J Test Report

## Validation performed in this environment

| Validation | Result |
|---|---:|
| GCC 14.2 Release, Stage 2D + Stage 3A–3J | 11/11 suites passed |
| Clang 17 Release, Stage 2D + Stage 3A–3J | 11/11 suites passed |
| GCC AddressSanitizer + UndefinedBehaviorSanitizer, Stage 2D + Stage 3A–3J | 11/11 suites passed |
| Stage 3J focused tests | 30 checks passed |
| AArch64 opcode encoding spot-check against Clang integrated assembler / LLVM objdump | Prologue, register moves, arithmetic, helper call, epilogue and return encodings matched |

## Stage 3J coverage

- `NOP`, `MOV r32,imm32`, `ADD EAX,imm32`, `SUB EAX,imm32` and register-only self-XOR block decoding.
- Exact guest basic-block end address and non-consumption of the first unsupported instruction.
- Truncated trailing immediate does not advance the guest EIP past the last complete decoded instruction.
- AArch64 frame prologue/epilogue, register load/store, arithmetic/logical instruction and absolute helper-call encodings.
- Execution-engine behavior using the existing interpreter fallback on the x86-64 host.
- Register, EIP and x86 logical-flag state for the diagnostic micro-program.
- Guest-memory write generation advances after successful writes, providing the JIT cache's conservative invalidation source.

## Not verified

- The x86-64 host does not execute the emitted AArch64 machine code.
- No Android SDK/NDK was available in the current environment, so the Android shared library and APK were not built here.
- Runtime `mmap`/`mprotect` W^X executable-memory allocation, Android SELinux behavior and instruction-cache execution were not tested on a physical arm64 device.
- No Helio G70 benchmark, sustained FPS, thermal or RAM measurement was performed.
- No XBE loader, Xbox kernel, NV2A/Direct3D, MCPX audio or real Xbox game boot exists in Stage 3J.

A green host suite establishes only the behaviors listed above. It is not evidence that Xbox games are playable.
