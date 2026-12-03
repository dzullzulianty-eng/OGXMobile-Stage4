# OGX Mobile — Stage 3A: x86-32 CPU Interpreter Foundation

Stage 3A adds a real, correctness-first x86-32 interpreter subset to the existing Stage 2D project. The graphics dashboard and diagnostic renderer remain intact.

## Added native modules

- `emulator/cpu/x86/CpuState.h`: 8 general-purpose registers, EIP, EFLAGS, segment selectors/bases/limits and halted state.
- `emulator/cpu/x86/GuestMemory.h/.cpp`: bounded 32-bit little-endian guest memory window with checked reads/writes.
- `emulator/cpu/x86/X86Interpreter.h/.cpp`: instruction fetch/decode/execute for the documented Stage 3A subset.
- `tests/stage3a_cpu_test.cpp`: portable tests for instruction execution, register width handling, flags, ModRM/SIB addressing, LEA, stack, CALL/RET, branches, HLT and memory faults.

## Implemented instruction subset

- Prefixes: operand-size override `66`, segment overrides `26/2E/36/3E/64/65`.
- NOP, HLT.
- MOV register-immediate, register/memory forms, immediate-to-r/m, accumulator/moffs forms.
- LEA with 32-bit ModRM/SIB addressing.
- ADD, OR, AND, SUB, XOR, CMP, TEST in common register/memory and accumulator/immediate forms.
- Immediate ALU group `80/81/83` (ADD, OR, AND, SUB, XOR, CMP).
- INC/DEC register forms and group forms.
- NOT/NEG/TEST group F7.
- PUSH/POP registers and immediate, group FF PUSH.
- Relative and indirect CALL/JMP, RET/RET imm16.
- Short and near conditional branches (`70–7F`, `0F 80–8F`).
- 8-bit low/high registers, 16-bit operand-size override and 32-bit registers.
- ModRM/SIB base, index, scale and displacement for 32-bit addressing.

Arithmetic flags updated by implemented arithmetic instructions: CF, PF, AF, ZF, SF and OF. INC/DEC preserve CF. EFLAGS bit 1 is kept set.

## Deliberate limitations

This is not a complete x86 emulator and is not yet capable of booting an Xbox executable. Stage 3A does not implement:

- x87 FPU, MMX, SSE, SSE2, SIMD state or floating-point exceptions.
- REP string instructions, LOCK atomic semantics or 16-bit address-size override.
- Most system, privileged, control-register, descriptor-table and I/O instructions.
- Full instruction exception semantics, paging, TLB, segmentation protection and interrupt delivery.
- Xbox-specific memory map, thread scheduler, XBE loader or kernel APIs.
- Dynamic recompilation/JIT.

Unsupported instructions return an explicit `UnsupportedInstruction` result and leave EIP unchanged. Out-of-range accesses return `MemoryFault`; the interpreter must not silently treat unsupported instructions as NOPs.

## Build and run portable tests

From the project root:

```sh
cmake -S app/src/main/cpp -B build-stage3a \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3a --parallel
ctest --test-dir build-stage3a --output-on-failure
```

The host test option builds only portable policy/CPU tests and does not compile the Android graphics/JNI library.

## Android integration

`GuestMemory.cpp` and `X86Interpreter.cpp` are included in `ogx_native` through CMake. `NativeBridge.getCpuCoreInfo()` exposes the interpreter feature summary for diagnostic UI. `NativeBridge.runCpuCoreSelfTest()` runs a tiny native guest program (`MOV EAX,7; ADD EAX,5; HLT`) and checks that EAX becomes 12. The Settings page exposes this self-test when the Android native library is built and loaded.

The current C++ CPU core is compiled into the app library but is not yet connected to XBE loading or an Xbox guest memory map. That integration is a later milestone.

## Correctness and release policy

Passing these unit tests proves only the listed instruction cases on the host compiler. It does not prove full x86 compatibility, Xbox game compatibility, Android ABI correctness, Vulkan/OpenGL device behavior or APK build success. Before adding JIT, expand instruction tests and implement a differential test harness against a trusted x86 reference for each newly supported instruction family.
