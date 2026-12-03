# Stage 3L — Pentium III MMX and SSE1 Foundation

## Goal

Extend the existing x86-32 interpreter with a carefully bounded Pentium III SIMD foundation while preserving the Stage 3A–3K CPU, x87, renderer, dashboard and JNI work. This stage does not claim complete Pentium III compatibility and does not add SIMD lowering to the ARM64 JIT.

## CPU state

- Adds eight 128-bit XMM registers (`XMM0`–`XMM7`) for 32-bit guest mode.
- Adds an MXCSR state field initialized to the architectural reset value `0x1F80`.
- MMX register values are represented in the low 64 bits of the aliased physical x87 Binary80 register images. MMX writes set the corresponding physical tag to `Valid` and write exponent bytes `FF FF`.
- `EMMS` marks all eight physical x87/MMX tags empty and synchronizes the x87 tag word. It does not clear the stored register payloads.

## Implemented MMX subset

- `MOVQ mm,mm/m64` and `MOVQ mm/m64,mm`.
- `PAND`, `POR`, `PXOR`.
- `PADDB`, `PADDW`, `PADDD` and `PSUBB`, `PSUBW`, `PSUBD` (modular lane arithmetic).
- `PCMPEQB`, `PCMPEQW`, `PCMPEQD` (all-ones or zero lane masks).
- `EMMS`.

## Implemented SSE1 subset

- `MOVUPS` unaligned 128-bit load/store.
- `MOVAPS` aligned 128-bit load/store. A misaligned memory operand reports `GeneralProtectionFault` and leaves EIP uncommitted.
- `MOVSS` scalar memory/register transfers. Memory loads clear the upper 96 bits; register-to-register transfers preserve the destination upper 96 bits.
- Packed `ANDPS`, `ORPS`, `XORPS` bitwise operations.
- 16-byte memory operands use the existing checked `DecodeRm` segment/address checks and `GuestMemory::ReadBytes` / `WriteBytes` bounds validation.

## Explicitly not implemented

- SSE packed/scalar floating arithmetic (`ADDPS`, `MULPS`, `DIVPS`, etc.).
- MXCSR guest load/store, rounding control, exception flags/masks and SIMD exception delivery.
- SSE2 and later extensions, 66-prefixed XMM forms, 16-byte integer-vector arithmetic and MMX/SSE state save/restore (`FXSAVE`/`FXRSTOR`).
- ARM64 JIT lowering for MMX/SSE. These instructions execute through the interpreter; unsupported encodings remain `UnsupportedInstruction`.
- Full x87/MMX transition and alias edge-case validation, paging, precise faults/interrupt delivery, Xbox kernel/XBE execution, NV2A/Direct3D and MCPX audio.

## Android integration

The CPU dashboard includes `RUN STAGE 3L MMX / SSE1 TEST`, which exercises a native micro-program using MMX `MOVQ/PXOR/EMMS` and SSE1 `MOVUPS/MOVAPS/XORPS`. It is a diagnostic CPU test only. A successful self-test does not imply that imported Xbox game files can boot.

## Low-memory considerations

XMM state adds 8 × 16 bytes = 128 bytes to each CPU state, plus 4 bytes for MXCSR. There is no per-instruction heap allocation in the SIMD interpreter path: each vector operation uses stack-local fixed-size arrays. SIMD JIT code caching is not introduced in this stage.
