# Stage 3K Test Report

## Scope

The Stage 3K host regression suite adds decoder, metadata, ARM64 emitter and CPU-engine fallback checks for the expanded JIT subset. All Stage 2D and Stage 3A–3J suites remain enabled in the same CMake host-test configuration.

## Host results

| Toolchain / configuration | Result |
|---|---:|
| GCC Release | 12/12 CTest suites passed |
| Clang Release | 12/12 CTest suites passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | 12/12 CTest suites passed |
| Stage 3K focused checks | 33 checks passed |

The Stage 3K focused checks cover arithmetic opcode decoding, register moves, immediate sign extension, memory bounds, short/near branch targets, JIT code emission, unsupported-addressing fallback, and a CPU micro-program executed through the host interpreter fallback. Representative generated words were also assembled/disassembled with LLVM 17 to inspect AArch64 instruction encodings.

## What this does not prove

- The host is x86-64, so it does not execute the generated AArch64 function.
- Android NDK/JNI compilation and APK packaging were not completed in this environment.
- No physical Helio G70 / Mali-G52 device test or thermal/performance benchmark was run.
- This is not a benchmark and does not establish an FPS gain.
- No Xbox XBE or ISO/XISO game is booted by this milestone.

The Android dashboard now has a Stage 3K self-test entry point. On an ARM64 device, that test reports the split between translated instructions and interpreter fallback, but a device run is still required before the generated native path can be considered validated on that phone.
