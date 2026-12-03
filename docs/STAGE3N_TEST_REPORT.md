# Stage 3N — Test and Validation Report

## Summary

Stage 3N adds the legacy 32-bit FXSAVE/FXRSTOR state image, x87/MMX/SSE execution-availability rules for the modeled CR0 bits, independent CR4.OSFXSR/OSXMMEXCPT controls, and deferred #NM/#XM event latching.

**Host regression result after the final Stage 3N changes: 15/15 tests passed under each of GCC Release, Clang Release, and GCC AddressSanitizer + UndefinedBehaviorSanitizer.**

## Test matrix

| Configuration | Result |
|---|---:|
| GCC 14.2 Release | 15/15 passed |
| Clang 17 Release | 15/15 passed |
| GCC Debug + ASan + UBSan | 15/15 passed |

The 15 CTest entries cover:

1. Stage 2D performance policy
2. Stage 3A x86 CPU core
3. Stage 3B extended integer instructions
4. Stage 3C strings/REP
5. Stage 3D bit operations and conditional instructions
6. Stage 3E x87 FPU foundation
7. Stage 3F x87 precision and exceptions
8. Stage 3G Binary80 register state
9. Stage 3H Binary80 arithmetic
10. Stage 3I Binary80 multiplication/division
11. Stage 3J ARM64 JIT foundation
12. Stage 3K ARM64 JIT expansion
13. Stage 3L MMX/SSE1 foundation
14. Stage 3M SSE binary32/MXCSR arithmetic
15. Stage 3N FXSAVE/FXRSTOR and exception gates

The Stage 3N test source contains 68 fail-fast validation checks. It covers:

- 512-byte legacy image behavior and 16-byte alignment;
- FXSAVE writing bytes 0–463 and preserving bytes 464–511;
- MXCSR and deterministic MXCSR_MASK fields;
- abridged FTW physical ordering and TOP-relative ST0–ST7 data slots;
- x87 control/status/TOP, FOP/FIP/FDP, tag reconstruction and pending exception summary;
- all eight XMM registers and MXCSR restore;
- transactional rejection of invalid MXCSR images;
- preservation of an external pending CPU event across FXRSTOR;
- CR4 privilege checks, supported-bit validation and independent OSFXSR/OSXMMEXCPT writes;
- FXSAVE/FXRSTOR, x87, MMX, SSE, LDMXCSR/STMXCSR and FWAIT CR0/CR4 availability behavior;
- #NM vector 7 and #XM vector 19 queueing with faulting EIP preservation.

## Build commands

From the project root:

```sh
cmake -S app/src/main/cpp -B build-host-gcc \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host-gcc -j4
ctest --test-dir build-host-gcc --output-on-failure
```

Clang validation uses the same command with `-DCMAKE_CXX_COMPILER=clang++` and a separate build directory.

Sanitizer validation used:

```sh
cmake -S app/src/main/cpp -B build-host-asan \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-host-asan -j8
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-host-asan --output-on-failure
```

## Not tested in this environment

- The Android Gradle/NDK build and APK packaging: no Android SDK/NDK environment variables or installed Gradle executable were available, and the repository contains wrapper properties but not the Gradle wrapper JAR.
- Native JNI execution on Android, including the dashboard Stage 3N self-test.
- ARM64 native JIT execution on an ARM device. Host tests validate the existing emitted-instruction diagnostics, not execution on Helio G70.
- Vulkan/OpenGL ES runtime behavior on a phone.
- Real Xbox XBE boot or game compatibility. The CPU remains a diagnostic/interpreter subsystem not connected to an XBE loader or Xbox kernel.
- FPS, RAM usage, thermal behavior or stability on Helio G70 / 4 GB RAM.

A passing host test suite establishes the tested behavior only. It does not mean OGX Mobile can already boot or play an Original Xbox game.
