# Stage 3M — Test Report

## Scope

This report covers deterministic binary32 arithmetic, the selected SSE1 scalar/packed instruction forms, MXCSR load/store and status behavior, and regressions of the prior Stage 2D through Stage 3L host suites. It does not cover Android APK execution, native ARM64 JIT execution, the Xbox kernel, or commercial game compatibility.

## Results

| Validation | Toolchain / mode | Result |
|---|---|---:|
| Full host regression | GCC 14.2 Release | 14/14 CTest tests passed |
| Full host regression | Clang Release | 14/14 CTest tests passed |
| Full host regression | GCC Debug + ASan + UBSan | 14/14 CTest tests passed |
| Focused Stage 3M suite | Binary32/MXCSR/SSE interpreter | 44 focused checks/groups passed |
| Differential arithmetic | Deterministic finite vectors | 9,898/9,898 matched for ADD/SUB/MUL/DIV nearest-even |

The focused suite covers exact arithmetic, all four MXCSR rounding modes, signed zero, infinity, quiet/signaling NaN, divide-by-zero, denormal operands, overflow, underflow, FTZ, `LDMXCSR`/`STMXCSR`, reserved-bit rejection, packed/scalar arithmetic, checked memory operands, upper-lane preservation, masked/unmasked exception behavior, EIP/destination suppression on an unmasked exception, SSE2 fallback and JIT-to-interpreter fallback. The random differential loop excludes NaN/infinity inputs and zero divisors; special cases are tested separately.

## Reproduction

GCC Release:

```sh
cmake -S app/src/main/cpp -B build-host-gcc \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host-gcc -j4
ctest --test-dir build-host-gcc --output-on-failure
./build-host-gcc/ogx_stage3m_sse_float_tests
```

Clang Release:

```sh
cmake -S app/src/main/cpp -B build-host-clang \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++
cmake --build build-host-clang -j4
ctest --test-dir build-host-clang --output-on-failure
```

AddressSanitizer + UndefinedBehaviorSanitizer:

```sh
cmake -S app/src/main/cpp -B build-host-asan \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-host-asan -j8
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-host-asan --output-on-failure
```

## Not validated in this environment

- Android Gradle build, Android NDK/CMake shared-library build, JNI linkage, APK install/launch. The environment has no configured `ANDROID_HOME`/`ANDROID_SDK_ROOT`, no installed `gradle` executable, and the archive's Gradle wrapper directory has no wrapper JAR.
- Native execution on an ARM64 Android device or a physical Helio G70/Mali-G52 phone.
- Exact #XM interrupt delivery, guest OS SSE enablement state, and all Intel Pentium III conformance corner cases.
- Vulkan/OpenGL ES presentation under a live emulator workload, XBE loading, Xbox kernel services, NV2A/Direct3D, MCPX audio and game boot.

Passing host tests demonstrates only the tested source subsets. Stage 3M is not a playable-game milestone.
