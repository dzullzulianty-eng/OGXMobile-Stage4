# OGX Mobile — Stage 3C Test Report

## Portable host build matrix

| Configuration | Result |
|---|---|
| GCC 14.2, C++20, `-Wall -Wextra -Wpedantic -Werror` | Passed |
| Clang 17, C++20, strict warnings | Passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | Passed |
| CTest: Stage 2D + Stage 3A + Stage 3B + Stage 3C | 4/4 passed |
| Stage 3C CPU suite | 95 assertions passed |

## Stage 3C coverage

- MOVSB, MOVSW and MOVSD with DS/ES segment bases.
- STOSB/STOSW/STOSD and LODSB/LODSW/LODSD.
- REP MOVSB with F3 and F2 prefixes, zero-count behavior, and REP MOVSW with operand-size override.
- REP STOSB and REP LODSD; REP MOVSW with operand-size override.
- DF=1 backwards copying and DF=0 forwards copying.
- Source segment override (FS) while destination remains ES.
- REPE/REPNE CMPSB compare termination and arithmetic flags; REPE CMPSW and CMPSD width checks.
- REPE/REPNE SCASB compare termination and arithmetic flags; REPNE SCASD width check.
- Later-iteration memory fault preserves earlier completed copies while the faulting iteration does not decrement ECX or advance ESI/EDI.
- Cooperative 1024-element REP quantum and resume from the same EIP.
- REP prefix on a non-string opcode is rejected without guest-state mutation.

## Full regression result

- `ogx_stage2d_performance`: passed.
- `ogx_stage3a_x86_cpu`: passed.
- `ogx_stage3b_x86_extended_integer`: passed.
- `ogx_stage3c_x86_strings_rep`: passed.

## Not verified

- Android NDK compilation of `ogx_native` and JNI symbol resolution on Android.
- Gradle APK assembly, installation or runtime self-test on an Android device.
- Vulkan/OpenGL ES device rendering.
- Differential comparison against QEMU or physical x86 hardware.
- Full Pentium III instruction coverage, interrupt/exception delivery, Xbox kernel boot, NV2A rendering, MCPX audio or commercial game compatibility.

This environment has no configured `ANDROID_HOME`, `ANDROID_SDK_ROOT` or `ANDROID_NDK_HOME`. Host validation must not be described as an Android APK build or physical-device test.
