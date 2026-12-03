# Stage 3L — Test Report

## Scope

This report covers the bounded Pentium III MMX/SSE1 interpreter additions and regression of the existing Stage 2D through Stage 3K host suites. It does not claim complete x86/Pentium III compatibility, Xbox boot support, Android packaging, or device performance.

## Results

| Validation | Toolchain / mode | Result |
|---|---|---:|
| Full host regression | GCC 14.2, Release | 13/13 CTest tests passed |
| Full host regression | Clang 17, Release | 13/13 CTest tests passed |
| Full host regression | GCC 14.2, Debug + ASan + UBSan | 13/13 CTest tests passed |
| Focused Stage 3L suite | MMX/SSE1 interpreter + execution-engine fallback | 53 checks passed |

The Stage 3L checks cover MMX register-image aliasing with the x87 physical register file, `MOVQ`, `PAND`/`POR`/`PXOR`, packed add/subtract and equality operations, `EMMS`, XMM reset state, `MOVUPS`, aligned and misaligned `MOVAPS`, `MOVSS` transfer behavior, `ANDPS`/`ORPS`/`XORPS`, checked vector memory bounds, unsupported instruction boundaries, and interpreter fallback when SIMD opcodes are encountered by the JIT execution engine.

## Reproduction

Run from the project root:

```sh
cmake -S app/src/main/cpp -B build-host-gcc \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host-gcc -j2
ctest --test-dir build-host-gcc --output-on-failure
./build-host-gcc/ogx_stage3l_simd_tests
```

Clang validation:

```sh
cmake -S app/src/main/cpp -B build-host-clang \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++
cmake --build build-host-clang -j2
ctest --test-dir build-host-clang --output-on-failure
```

AddressSanitizer and UndefinedBehaviorSanitizer validation:

```sh
cmake -S app/src/main/cpp -B build-host-asan \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_COMPILER=g++ \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-host-asan -j2
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-host-asan --output-on-failure
```

## Not validated in this environment

- Android Gradle/NDK build, JNI linkage, APK installation or launch.
- Native execution on ARM64 or a physical Helio G70 / Mali-G52 device.
- Android executable-page allocation and W^X behavior on device.
- Vulkan/OpenGL ES presentation, Xbox XBE loading, Xbox kernel behavior, NV2A graphics, MCPX audio, and commercial game compatibility.

The host tests are correctness checks for the source subsets listed in the Stage 3L implementation note. They are not a playable-game milestone.
