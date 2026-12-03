# OGX Mobile — Stage 3D: x86 Bit, Conditional, Double-Shift and IMUL Extensions

## Scope

Stage 3D extends the exact Stage 3C archive. It retains the Stage 1 Android shell, Stage 2A–2D graphics foundation, Stage 3A integer interpreter, Stage 3B rotate/shift and one-operand multiply/divide operations, and Stage 3C string/REP behavior. The CPU implementation stays in the existing `X86Interpreter.cpp`; it does not replace the renderer, dashboard, game library or project layout.

## Implemented instruction families

| Encoding | Instructions | Supported operand sizes |
|---|---|---|
| `0F A3` | BT r/m, r | 16/32 bit |
| `0F AB` | BTS r/m, r | 16/32 bit |
| `0F B3` | BTR r/m, r | 16/32 bit |
| `0F BB` | BTC r/m, r | 16/32 bit |
| `0F BA /4..7 ib` | BT/BTS/BTR/BTC immediate-index forms | 16/32 bit |
| `0F BC` / `0F BD` | BSF / BSR | 16/32 bit |
| `0F C8..CF` | BSWAP r32 | 32 bit |
| `0F 90..9F` | SETcc r/m8 | 8-bit destination |
| `0F 40..4F` | CMOVcc r16/32, r/m16/32 | 16/32 bit |
| `0F A4` / `0F A5` | SHLD immediate / CL | 16/32 bit |
| `0F AC` / `0F AD` | SHRD immediate / CL | 16/32 bit |
| `0F AF` | IMUL r16/32, r/m16/32 | 16/32 bit |
| `69` | IMUL r16/32, r/m16/32, imm16/32 | 16/32 bit |
| `6B` | IMUL r16/32, r/m16/32, sign-extended imm8 | 16/32 bit |

The existing condition decoder is shared by short/near conditional branches, SETcc and CMOVcc. Tests exercise all 16 condition codes over all 32 combinations of CF/PF/ZF/SF/OF.

## Bit operation semantics

- Register-index forms use the low index bits for register destinations.
- Register-index memory forms treat the index as a signed operand-sized bit offset. Negative indexes address the preceding operand-sized memory element; positive indexes may address following elements.
- Immediate-index memory forms use the unsigned 8-bit index and advance to later operand-sized elements as required.
- BT only reads the selected bit. BTS sets it, BTR clears it and BTC toggles it.
- CF receives the previous selected bit. Other arithmetic flags are undefined by the instruction and are preserved by this deterministic subset rather than guessed.
- Memory bit addressing re-checks segment limit, segment base overflow and guest-memory bounds after applying the bit-string element offset.
- BSF/BSR set ZF for a zero source and leave the destination unchanged. For a nonzero source, ZF is cleared and the destination receives the bit index. Other flags are undefined and preserved.
- BSWAP is implemented for 32-bit GPRs. A 16-bit operand-size override is rejected because there is no 16-bit BSWAP form.

## Conditional operations

- SETcc writes 0 or 1 to an 8-bit register or memory destination without changing other GPR bytes.
- CMOVcc copies an operand-sized source to a register destination only when the condition is true.
- For a memory-source CMOVcc, the source read is performed regardless of the condition. This preserves the architecturally visible memory-fault behavior.

## SHLD / SHRD

- Both immediate-count and CL-count encodings are supported for 16- and 32-bit operands.
- The count is masked to five bits.
- Count zero preserves destination and flags.
- Counts greater than operand width are reported as unsupported with no architectural state change. Intel documents the resulting value/flags as undefined for these cases; OGX does not invent a cross-CPU result.
- CF and result are calculated for counts from 1 through operand width. SF/ZF/PF follow the result. OF is updated only for count one; undefined AF/OF values at other counts are preserved.

## Multi-operand IMUL

- Implements `0F AF`, `69` and `6B` for 16/32-bit signed multiplication.
- `6B` sign-extends its immediate byte to the operand width.
- The low operand-width result is written to the destination register.
- CF and OF are both set when the signed mathematical product does not fit in the destination width; otherwise both are cleared. Other arithmetic flags are undefined and preserved.
- Existing Stage 3B one-operand F6/F7 MUL/IMUL/DIV/IDIV remains unchanged.

## Deliberate limitations

- LOCK prefixes and atomic inter-processor semantics are not implemented.
- 16-bit address-size override (`67`) is not implemented.
- SHLD/SHRD counts above operand size are rejected as unsupported because the architectural result is undefined.
- x87 FPU, MMX, SSE, privileged/system instructions, page tables/TLB, precise exception and interrupt delivery, Pentium III timing, and ARM64 JIT are not implemented.
- This remains an instruction subset, not a complete Pentium III CPU or Xbox emulator. The interpreter is not wired to the imported game list or XBE loader.

## Android diagnostic

Settings includes `RUN BIT / CONDITIONAL SELF-TEST`. Its native guest micro-program executes `BTS`, `BSF`, and `BSWAP`, then checks the final register and CF state through JNI. The existence of this control is not evidence that the Android native library was compiled or run on a device.

## Portable host validation

```sh
cmake -S app/src/main/cpp -B build-stage3d \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3d --parallel
ctest --test-dir build-stage3d --output-on-failure
```

The Stage 3D test binary covers register and memory bit operations, signed negative memory bit offsets, immediate bit operations, reserved opcode groups, BSF/BSR, BSWAP, SETcc condition truth tables, CMOVcc source access, SHLD/SHRD immediate and CL forms, zero and oversized counts, 16-bit double shifts, and 2-/3-operand IMUL.

## Architecture reference

Instruction families and architectural behavior are checked against Intel's IA-32/Intel 64 Software Developer's Manual, particularly Volume 2 instruction entries for bit operations, conditional instructions, double shifts and IMUL. The implementation deliberately reports unsupported cases where architectural results are undefined rather than fabricating a portable result.

- [Intel Software Developer's Manual, combined volumes](https://cdrdv2-public.intel.com/835781/325462-sdm-vol-1-2abcd-3abcd-4.pdf)
