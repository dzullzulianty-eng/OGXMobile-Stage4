# Stage 3J — ARM64 JIT Foundation for Low-Memory Android

## Goal

Introduce a safe, optional ARM64 dynamic-recompiler path without removing the existing x86 interpreter or changing the Vulkan/OpenGL ES renderers, dashboard, JNI architecture or previous CPU milestones.

This is an incremental CPU execution milestone. It does not implement Xbox boot or game loading.

## Added files and integration

- `emulator/cpu/x86/Arm64Jit.h/.cpp`: x86 basic-block decoder, AArch64 instruction emitter, optional executable mapping, bounded block cache and interpreter fallback engine.
- `CpuExecutionEngine`: asks the JIT to execute a supported straight-line block and calls `X86Interpreter::Step` for unsupported instructions or when JIT is unavailable.
- `GuestMemory::Generation()`: monotonically increments after a successful guest write. The JIT clears its whole cache when this generation changes, preventing stale translated code.
- `native_bridge.cpp`, `NativeBridge.java` and the CPU diagnostics screen: add a Stage 3J micro-program self-test that reports how many guest instructions were executed by JIT versus interpreter.
- CMake: adds a portable Stage 3J host test and links the JIT module into `ogx_native`.

## Current JIT instruction subset

| x86 instruction form | JIT behavior |
|---|---|
| `90` — NOP | Emit AArch64 NOP |
| `B8+r imm32` — MOV r32,imm32 | Materialize immediate and store guest GPR |
| `05 imm32` — ADD EAX,imm32 | AArch64 register arithmetic plus x86 CF/PF/AF/ZF/SF/OF helper |
| `2D imm32` — SUB EAX,imm32 | AArch64 register arithmetic plus x86 CF/PF/AF/ZF/SF/OF helper |
| `31 /r` with `mod=3` and equal source/destination register | AArch64 EOR plus x86 logical-flag helper |

The decoder stops before the first unsupported instruction. That instruction is not consumed and remains at EIP for the interpreter. Branches, calls, memory operands, prefixes, x87, MMX and SSE are not translated in this stage.

## Runtime safety and low-memory policy

- Runtime-generated code is attempted only on AArch64 builds.
- The runtime allocates memory as read/write, copies the emitted instructions, flushes the instruction cache and then changes the mapping to read/execute. It does not request simultaneous write/execute permission.
- If mapping or `mprotect` fails, the runtime disables the JIT instance and uses the interpreter instead.
- Default limits: 24 guest instructions per block, 16 cached blocks and 128 KiB of OGX-owned executable mappings. These are project limits, not estimates of total process RAM.
- The cache is per execution-engine instance and is intended for one emulation thread; the Stage 3J implementation is not thread-safe.
- Any guest write invalidates all translated blocks. This coarse strategy is safe but can reduce cache hit rate when games frequently write data memory. Stage 3K should add executable-page tracking and invalidate only blocks overlapping modified code.

## Correctness model

- `X86Interpreter::Step` remains intact and usable by existing callers.
- Unsupported JIT instructions are not treated as NOP and are not skipped.
- JIT-visible arithmetic flags are updated by native helpers using x86 definitions, including parity and auxiliary carry.
- Guest EIP advances to the exact end of the translated block. Unsupported instructions remain available to the interpreter at their original guest address.
- W^X setup failure is a fallback condition, not a fatal emulator error.

## Important limitations

1. The current translated instruction subset is very small; most game code still falls back to the interpreter.
2. No performance improvement has been measured. Helper calls for flags may reduce the benefit until later optimization.
3. The host test validates decoded operations and emitted AArch64 instruction words only. It does not execute ARM64 machine code on the x86-64 build host.
4. Android NDK compilation, actual executable-memory policy, on-device JIT execution, thermal behavior and sustained performance on Helio G70 have not been verified here.
5. The CPU execution engine is still not connected to imported ISO/XISO files, XBE loading, Xbox kernel services, NV2A graphics or MCPX audio.

## Next milestone recommendation

Stage 3K should first extend the translated subset with common register-register and register/memory integer operations, then add basic-block exits and executable-page invalidation. In parallel, complete the Pentium III MMX/SSE/system instruction requirements and exception/paging behavior before attaching CPU execution to an XBE loader. The Xbox kernel, NV2A-to-Vulkan/GLES path and MCPX audio remain separate mandatory subsystems.
