# Stage 3K — Expanded ARM64 JIT Subset

## Goal

Stage 3K expands the optional ARM64 dynamic-recompiler path without replacing the Stage 3J JIT foundation or the existing x86 interpreter. The intent is to translate more small integer/basic-control-flow sequences that appear in guest code while retaining exact fallback behavior for unsupported instructions.

This is still a CPU-core milestone. It does not add Xbox XBE loading, Xbox kernel services, the NV2A GPU, Direct3D translation, MCPX audio, or game boot.

## New translated subset

### Data movement

- `MOV r32, imm32` (`B8+r`)
- `MOV r32, r/m32` and `MOV r/m32, r32` when both operands are registers (`8B`, `89`, ModRM `mod=3`)
- `MOV EAX, moffs32` and `MOV moffs32, EAX` (`A1`, `A3`)
- `MOV r32, [disp32]` and `MOV [disp32], r32` for the direct absolute ModRM form (`8B`, `89`, `mod=0`, `r/m=5`)

Absolute data accesses are routed through bounded `GuestMemory::Read32` / `Write32` helpers. The decoder requires the complete 4-byte access to be within the current `GuestMemory` range. This subset does not implement segment bases, SIB, base/index addressing, page translation, or memory permissions.

A translated store ends its block. `GuestMemory::Write32` advances the global memory generation, and the next JIT entry clears cached translated code before decoding again. This conservative rule prevents the next block from running stale guest code after a write.

### Integer operations

Register/register forms, restricted to ModRM register mode:

- `ADD` (`01`, `03`)
- `SUB` (`29`, `2B`)
- `AND` (`21`, `23`)
- `OR` (`09`, `0B`)
- `XOR` (`31`, `33`)
- `CMP` (`39`, `3B`)
- `TEST` (`85`)

Immediate forms:

- Accumulator `ADD EAX, imm32` (`05`)
- Accumulator `SUB EAX, imm32` (`2D`)
- Group `81` and sign-extended `83` for `/0 ADD`, `/1 OR`, `/4 AND`, `/5 SUB`, `/6 XOR`, and `/7 CMP`, restricted to register operands.

Carry, overflow, auxiliary-carry, zero, sign and parity are updated through shared native helpers. Logic operations clear CF and OF and update ZF/SF/PF; AF remains unchanged because it is undefined for these operations. CMP updates flags without writing the destination. TEST updates logic flags without writing either operand.

ADC/SBB, IMUL, shifts, byte/word forms, memory-destination ALU operations and unsupported addressing forms remain on the interpreter.

### Control flow

- Short conditional branches `70–7F` (`Jcc rel8`)
- Near conditional branches `0F 80–8F` (`Jcc rel32`)
- Short direct jump `EB rel8`
- Near direct jump `E9 rel32`

A branch or jump terminates the translated basic block. Conditional outcomes are resolved by a small helper using the guest EFLAGS state. The next engine iteration looks up or compiles a block at the resulting guest EIP. This stage does not implement direct block linking or branch-target chaining.

## ARM64 execution and safety

- The translated function receives `CpuState*` and `GuestMemory*` using the AArch64 calling convention.
- X19 and X20 retain these pointers across helper calls and are saved/restored by the generated prologue/epilogue.
- Arithmetic results are committed to guest state before flag helpers are called; helper-call caller-saved registers are not used to retain live arithmetic results.
- Executable pages use a W^X transition: map RW, copy code, clear the instruction cache, then change to RX. No RWX mapping is requested.
- If the ABI is not AArch64, executable mappings are denied, or decoding/emission declines an instruction, `CpuExecutionEngine` uses the existing `X86Interpreter` path.
- The default low-memory cache remains capped at 16 blocks, 128 KiB of mapped code and 24 guest instructions per block.
- Cache invalidation remains whole-memory-generation based. It is safe but can recompile too often; page-granular invalidation is deferred.

## Regression coverage

`stage3k_arm64_jit_expansion_test.cpp` checks:

1. register/register MOV and ALU decoding;
2. accumulator, `81`, and sign-extended `83` immediate decoding;
3. CMP/TEST metadata and conditional branch boundary/target;
4. absolute memory MOV through `A1/A3` and ModRM `8B/89` forms;
5. short/near Jcc and short/near JMP targets;
6. safe rejection of unsupported SIB and unmapped absolute addresses;
7. ARM64 code emission prologue, helper calls and block epilogues;
8. end-to-end CPU-engine register, EFLAGS-dependent branch, guest-memory and HLT behavior through the host interpreter fallback.

Host tests inspect generated AArch64 words; they do not execute generated ARM64 instructions on the x86-64 host. The Android Stage 3K self-test uses the same micro-program to report the number of instructions handled by native JIT versus interpreter fallback on the actual device.

## Current limitations

Stage 3K is not a full Pentium III JIT. Important missing work includes full ModRM/SIB and segment-aware memory operations, 16-bit operand/address-size variants, stack/call/return paths in the JIT, indirect branches, ADC/SBB, multiply/divide, MMX/SSE, system instructions, paging, privilege checks, interrupts/exceptions, FPU instruction expansion, block linking and more precise code-page invalidation.

The CPU execution engine is not connected to the imported ISO/XISO library or an XBE loader. Xbox kernel compatibility, NV2A/Direct3D, MCPX audio and guest runtime services are absent. Therefore this stage does not make any Xbox game bootable or playable.

## Device validation required

On Android ARM64, run **Settings → Experimental x86-32 CPU Core → RUN STAGE 3K JIT EXPANSION TEST**. Confirm that the micro-program returns EAX=5, EBX=3, `[0x5000]=5`, and reaches HLT. The report distinguishes native-JIT instruction count from interpreter fallback. Repeat with a low-memory profile and observe thermal behavior on the target Helio G70 device before measuring performance.
