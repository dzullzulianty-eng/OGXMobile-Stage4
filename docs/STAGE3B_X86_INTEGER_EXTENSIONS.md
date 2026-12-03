# OGX Mobile — Stage 3B: x86 Integer Instruction Extensions

Stage 3B is a continuation of the exact Stage 3A source tree. It keeps the Java dashboard, Android storage/library code, JNI bridge, Stage 2A–2D graphics stack, the Stage 3A interpreter state/memory model and the Stage 3A unit tests. Only the x86 interpreter, native diagnostics, Java diagnostics, version metadata, CMake test registration and documentation are extended.

## Implemented in this milestone

### Group 2 — rotate and shift

The interpreter supports the following encodings:

- `C0 /r ib`, `C1 /r ib`: rotate/shift by an immediate count.
- `D0 /r`, `D1 /r`: rotate/shift by one.
- `D2 /r`, `D3 /r`: rotate/shift by `CL`.
- `/0 ROL`, `/1 ROR`, `/2 RCL`, `/3 RCR`.
- `/4 SHL/SAL`, `/5 SHR`, `/7 SAR`; `/6` is reserved and rejected as an invalid opcode.
- 8-, 16- and 32-bit operand widths where the encoding provides them.

Count handling follows the 32-bit x86 rules: the count is first masked to five bits; rotate counts are then reduced by the operand width or operand width plus the carry bit for RCL/RCR. A zero effective count preserves the destination and all flags. For shifts, CF is updated only when its outgoing bit is defined; undefined CF/OF/AF values are not filled with guessed values. Shift operations update SF/ZF/PF. Rotate operations update CF and update OF only for a one-bit count.

### Groups F6/F7 — multiply and divide

The interpreter supports the one-operand forms:

- `/4 MUL r/m`: unsigned multiply.
- `/5 IMUL r/m`: signed multiply.
- `/6 DIV r/m`: unsigned divide.
- `/7 IDIV r/m`: signed divide.

The forms are implemented for byte, word and doubleword operand sizes:

- Byte multiply returns `AX`; byte divide uses `AX` and returns quotient in `AL`, remainder in `AH`.
- Word multiply returns `DX:AX`; word divide uses `DX:AX` and returns quotient in `AX`, remainder in `DX`.
- Doubleword multiply returns `EDX:EAX`; doubleword divide uses `EDX:EAX` and returns quotient in `EAX`, remainder in `EDX`.

`MUL`/`IMUL` update CF and OF according to whether the product fits the low half (signed or unsigned as appropriate). Other arithmetic flags are architecturally undefined and are preserved by this implementation. `DIV`/`IDIV` leave arithmetic flags unchanged because their resulting flag values are undefined.

Divide-by-zero and quotient-overflow are returned as `StepStatus::DivideError`. The implementation validates the divisor and quotient range before committing destination registers, so these faults leave EIP, general registers and EFLAGS unchanged. Signed `INT64_MIN / -1` is detected before using the C++ division operator to avoid host-language signed-overflow behavior.

Existing F6/F7 `/0 TEST`, `/2 NOT`, and `/3 NEG` behavior is retained. Reserved `/1` is reported as `InvalidOpcode`.

## Android diagnostics

- `NativeBridge.getCpuCoreInfo()` returns the updated feature summary.
- Settings includes `RUN EXTENDED INTEGER SELF-TEST`.
- The JNI micro-program runs `MOV EAX,7; MOV EBX,5; SHL EAX,1; MUL EBX; MOV EBX,10; DIV EBX; HLT` and expects `EAX=7`, `EDX=0`, and final `EIP=0x1017`.

These diagnostics are only reachable after the Android native shared library is successfully built and loaded.

## Not implemented in Stage 3B

- REP/string instructions (`MOVS`, `STOS`, `LODS`, `CMPS`, `SCAS`).
- x87 FPU, MMX, SSE/SSE2 and SIMD state.
- Two-operand and three-operand IMUL forms.
- SHLD/SHRD double shifts, bit-test/scan instructions, BSWAP, CMOV and SETcc.
- LOCK atomic operations, 16-bit address-size override, paging/TLB, protected-mode descriptor checks, exact exception delivery and interrupt dispatch.
- Pentium III cycle/timestamp model, Xbox-specific chipset behavior or CPU JIT/dynamic recompilation.
- Xbox kernel, XBE loader integration, NV2A command processing, MCPX audio or game execution.

Unsupported instructions still return an explicit status; they are never silently treated as NOP. This milestone is an interpreter expansion, not a complete Pentium III implementation and not an Xbox bootable emulator.

## Build portable tests

From the project root:

```sh
cmake -S app/src/main/cpp -B build-stage3b \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3b --parallel
ctest --test-dir build-stage3b --output-on-failure
```

The host-test configuration builds the Stage 2D policy tests, the unchanged Stage 3A CPU regression suite and the new Stage 3B extended-integer suite. It does not compile Android JNI, Vulkan or EGL code.

## Correctness policy

The implementation is intentionally conservative around architecturally undefined flags and divide faults. Passing portable tests validates only the listed cases. Before connecting the interpreter to an XBE loader, extend coverage and compare instruction results against a trusted x86 reference (for example, QEMU or hardware execution) across boundary values and memory operands. Before attempting JIT, keep interpreter and reference results in differential tests.

## Architecture references

Opcode group allocation and instruction behavior should be checked against the vendor manuals, not inferred from assembler mnemonics alone:

- [Intel 64 and IA-32 Architectures Software Developer's Manual — latest manuals index](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
- [Intel SDM Volume 1 — Basic Architecture (February 2026 PDF)](https://cdrdv2-public.intel.com/874241/253665-090-sdm-vol-1.pdf)
- [Intel SDM Volume 2D — Instruction Set Reference, W–Z (February 2026 PDF)](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf)

The Stage 3B subset specifically follows the Group-2 C0/C1/D0–D3 encodings and the F6/F7 group assignment for TEST/NOT/NEG/MUL/IMUL/DIV/IDIV. A complete implementation must also implement the related exception model and all architecture-specific corner cases.
