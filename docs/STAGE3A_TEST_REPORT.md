# Stage 3A — Test Report

## Results

- GCC 14.2 host build with `-Wall -Wextra -Wpedantic -Werror`: passed.
- Clang 17 host build with `-Wall -Wextra -Wpedantic -Werror`: passed.
- AddressSanitizer + UndefinedBehaviorSanitizer build: passed.
- CTest: 2/2 test targets passed in all three configurations (Stage 2D performance policy and Stage 3A x86 CPU core).
- Stage 3A CPU test executable: 48 assertions passed.

## CPU cases covered

- 32-bit immediate MOV and ADD overflow/sign/carry behavior.
- 8-bit high-register mapping (`AH`), 16-bit partial register writes and operand-size prefix.
- ModRM/SIB scaled-index addressing, load/store and LEA.
- PUSH/POP, relative CALL/RET and stack-pointer restoration.
- CMP, ZF and conditional branch control flow.
- Moffs memory access, 32-bit address immediate, DS base and 16-bit data operand.
- Explicit out-of-range memory fault, unsupported opcode and HLT state.

## Not tested here

- Android NDK compilation or JNI shared-library linking.
- Vulkan/OpenGL ES Android device rendering.
- XBE loading, Xbox kernel boot, full x86 ISA, x87/MMX/SSE, interrupt/paging behavior or game compatibility.
