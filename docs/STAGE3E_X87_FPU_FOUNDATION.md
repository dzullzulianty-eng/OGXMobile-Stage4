# OGX Mobile — Stage 3E: x87 FPU Foundation

## Scope and parent project

Stage 3E continues the exact Stage 3D archive. It preserves the Android Java dashboard, game-library shell, JNI bridge, Vulkan/OpenGL ES diagnostic renderers, Stage 2D adaptive-rendering modules, bounded guest memory and all Stage 3A–3D x86 instruction paths. The new FPU code is isolated in `emulator/cpu/x86/X87Fpu.h/.cpp`; the interpreter dispatches the x87 escape opcodes D8–DF after using its existing checked ModRM/SIB address decoder.

This is an initial floating-point foundation, not a full Pentium III FPU and not an Xbox game-running milestone.

## x87 architectural state

`CpuState` now contains an `X87State` with:

- Eight physical register values exposed through logical ST(0)–ST(7) using TOP-relative indexing.
- Eight two-bit tag classifications: valid, zero, special and empty.
- TOP, x87 control word, status word and physical tag word.
- Reset state matching the initial x87 control word `037Fh`, TOP zero and all tags empty.
- Stack push/pop behavior, including invalid-operation and stack-fault sticky bits on overflow/underflow.

The status word updates TOP and compare condition bits C0/C1/C2/C3. The control-word exception masks are observed for invalid-operation and zero-divide summary-state reporting. Full pending exception synchronization and guest `#MF` delivery are not implemented.

## Implemented instruction forms

### Load/store and environment control

- `FLD m32real`, `FLD m64real`, `FLD m80real`.
- `FST m32real`, `FST m64real`.
- `FSTP m32real`, `FSTP m64real`, `FSTP m80real`.
- `FLD ST(i)`, `FST ST(i)`, `FSTP ST(i)` for the implemented register encodings.
- `FLDCW m16`, `FNSTCW m16`, `FNSTSW m16`, `FNSTSW AX`.
- `FNCLEX`, `FNINIT`, `FNOP`.

### Arithmetic and comparison

- Memory m32real/m64real and register forms for `FADD`, `FMUL`, `FSUB`, `FSUBR`, `FDIV`, `FDIVR` where listed by the supported D8/DC encoding paths.
- Pop forms `FADDP`, `FMULP`, `FSUBP`, `FSUBRP`, `FDIVP`, `FDIVRP` for their implemented DE register groups.
- `FCOM`, `FCOMP`, and `FTST`.
- Constants `FLD1` and `FLDZ`, plus `FCHS` and `FABS`.

Reserved encodings are reported as invalid or unsupported rather than silently consumed as NOP.

## Floating-point representation and accuracy boundary

The x87 memory operand for m80 is explicitly encoded/decoded as the 80-bit extended format: a 64-bit significand and a 16-bit sign/exponent word. x87 stack writes are quantized to that binary80 representation.

The arithmetic intermediate is C++ `long double`. Its precision and implementation differ between host x86-64 and Android ARM64 toolchains. Consequently, the current implementation is suitable for bring-up and basic tests but is **not yet a deterministic, bit-exact x87 implementation**. Exact rounding-control behavior, precision-control modes, denormal handling, full exception priority, sticky precision/underflow/overflow behavior, and guest exception delivery require a dedicated software floating-point implementation and differential validation.

The Stage 3E test suite does not prove compatibility with real Xbox binaries or complete x87 instruction coverage. Transcendental instructions, BCD operations, FPU environment save/restore, MMX, SSE and system-level FPU state management remain outside scope.

## Memory and fault behavior

All x87 memory operands reuse the interpreter's segment base/limit checks and `GuestMemory` bounds validation. Operand widths are selected by the escape opcode and ModRM group (16, 32, 64 or 80 bits). A memory operand that cannot be decoded or accessed returns a memory-fault result and does not commit EIP. `FSTP` performs the store before popping the register stack.

## Android diagnostic

Settings gains `RUN X87 FPU SELF-TEST`. Through JNI it installs a small guest program:

```asm
FLD  dword [2000h]  ; 2.5
FADD dword [2004h]  ; 1.25
FSTP dword [2008h]
HLT
```

The native check verifies the stored result `3.75`, the halt state and that the x87 stack returned to its initial empty state. This diagnostic is source-integrated; it still requires an Android NDK build and physical-device execution to confirm APK/JNI operation.

## Build and host tests

From the project root:

```sh
cmake -S app/src/main/cpp -B build-stage3e \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3e --parallel
ctest --test-dir build-stage3e --output-on-failure
```

The host test configuration builds six suites: Stage 2D performance policies and CPU suites for Stages 3A, 3B, 3C, 3D and 3E. Stage 3E has 186 assertions for m32/m64/m80 access, arithmetic operand order, pop arithmetic, stack copies, compare classes, control/status operations, stack overflow/underflow, divide-by-zero status, and memory faults.

## Explicitly not implemented

- Full x87 instruction set and exact Intel 80-bit soft-float arithmetic.
- Exact x87 precision-control and rounding-control implementation.
- Complete denormal, underflow, overflow and precision exception semantics.
- Pending x87 exception synchronization and guest `#MF` delivery.
- FPU environment save/restore and full context switching.
- MMX, SSE, SSE2, ARM64 JIT, Xbox kernel, XBE execution, NV2A and MCPX.
- Android APK compilation, installation or device performance validation in this host-only environment.
