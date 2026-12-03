# Stage 3B — Test Report

## Host build matrix

| Configuration | Result |
|---|---|
| GCC 14.2, C++20, `-Wall -Wextra -Wpedantic -Werror` | Passed |
| Clang 17, C++20, `-Wall -Wextra -Wpedantic -Werror` | Passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | Passed |
| CTest: Stage 2D + Stage 3A + Stage 3B | 3/3 passed |

## Stage 3B extended-integer coverage

The final Stage 3B executable passed **89 assertions**, including the reserved Group-2 `/6` and Group-3 `/1` opcode checks.

Covered cases include:

- ROL, ROR, RCL and RCR; immediate and one-count forms.
- SHL/SAL, SHR and SAR; immediate, one and CL-count forms.
- Zero effective count and preservation of destination/flags.
- Oversized 8-bit SAR behavior and preserving undefined CF.
- Register and memory operands.
- Unsigned byte/word/dword MUL.
- Signed byte/word/dword IMUL, fitting and overflowing products.
- Unsigned byte/word/dword DIV.
- Signed byte/word/dword IDIV, including negative quotient/remainder behavior.
- Divide by zero, quotient overflow and transactional guest-state preservation.
- Reserved group-extension rejection without guest-state mutation.
- Combined guest program: SHL + MUL + DIV + HLT.

## Not verified

- Android NDK compilation of `ogx_native`.
- JNI symbol resolution at Android runtime.
- Gradle APK packaging or device installation.
- Vulkan/OpenGL ES device rendering.
- Differential instruction comparison with physical x86 hardware or QEMU.
- Full ISA compatibility, Pentium III timing, Xbox boot or commercial game compatibility.

The environment used for this milestone has no configured `ANDROID_HOME`, `ANDROID_SDK_ROOT` or `ANDROID_NDK_HOME`. Therefore Android APK build and device tests are explicitly marked **not run**. Host tests must not be described as an Android build result.
