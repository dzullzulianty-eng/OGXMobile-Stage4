# OGX Mobile — Stage 3D Test Report

## Portable host build matrix

| Configuration | Result |
|---|---|
| GCC 14.2, C++20, `-Wall -Wextra -Wpedantic -Werror` | Passed |
| Clang 17, C++20, strict warnings | Passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | Passed |
| CTest: Stage 2D + Stage 3A + Stage 3B + Stage 3C + Stage 3D | 5/5 passed |
| Stage 3D CPU suite | 1,650 assertions passed |

## Stage 3D coverage

- BT/BTS/BTR/BTC register-index operations and immediate-index group forms.
- Memory bit-string indexes with positive element offsets and signed negative register indexes.
- CF update and preservation of undefined arithmetic flags for bit operations.
- BSF and BSR nonzero behavior plus BSF zero-source behavior.
- BSWAP register byte order.
- SETcc for all 16 conditions against 32 combinations of CF/PF/ZF/SF/OF (1,536 checks across 512 condition/flag combinations, plus 16 instruction-install checks).
- CMOVcc true path and required source memory access on false condition, including memory-fault state preservation.
- SHLD and SHRD 32-bit immediate-count forms, CL-count form, 16-bit forms, zero-count behavior and rejection of an undefined oversized 16-bit count.
- Two-operand IMUL, immediate 16/32-bit and sign-extended imm8 forms, 16-bit destination preservation and overflow flag behavior.
- Stage 2D, 3A, 3B and 3C regression suites remain green.

## Full regression result

- `ogx_stage2d_performance`: passed.
- `ogx_stage3a_x86_cpu`: passed.
- `ogx_stage3b_x86_extended_integer`: passed.
- `ogx_stage3c_x86_strings_rep`: passed.
- `ogx_stage3d_x86_bit_conditional`: passed.

## Not verified

- Android NDK compilation of `ogx_native` and JNI symbol resolution on Android.
- Gradle APK assembly, installation or runtime self-test on an Android device.
- Vulkan/OpenGL ES device rendering.
- Differential comparison against QEMU or physical x86 hardware.
- Full Pentium III instruction coverage, x87/MMX/SSE, exception/interrupt delivery, Xbox kernel boot, NV2A rendering, MCPX audio or commercial game compatibility.

This environment has no configured `ANDROID_HOME`, `ANDROID_SDK_ROOT` or `ANDROID_NDK_HOME`. Host validation must not be described as an Android APK build or physical-device test.
