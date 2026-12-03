# OGX Mobile — Stage 3F Test Report

## Result

| Check | Result |
|---|---:|
| Portable CTest suites | 7/7 passed |
| Stage 3F x87 precision/exception assertions | 128 passed, 0 failed |
| Updated Stage 3E x87 regression assertions | 187 passed, 0 failed |
| GCC 14.2 Release | Passed |
| Clang Release | Passed |
| AddressSanitizer | Passed |
| UndefinedBehaviorSanitizer | Passed |
| ZIP integrity | Passed after packaging |

The seven portable suites are Stage 2D performance policies and Stage 3A, 3B, 3C, 3D, 3E and 3F CPU suites.

## Commands used

```sh
cmake -S app/src/main/cpp -B build-stage3f-gcc \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3f-gcc --parallel
ctest --test-dir build-stage3f-gcc --output-on-failure

cmake -S app/src/main/cpp -B build-stage3f-clang \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++
cmake --build build-stage3f-clang --parallel
ctest --test-dir build-stage3f-clang --output-on-failure

cmake -S app/src/main/cpp -B build-stage3f-sanitize \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-stage3f-sanitize --parallel
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-stage3f-sanitize --output-on-failure
```

## What these tests prove

They validate the listed portable C++ code paths and regression suites on the host compilers. They do not prove full x86/x87 compatibility or Original Xbox game compatibility.

## Not tested

Android JNI compilation, Android Gradle packaging, Vulkan device creation, OpenGL ES device rendering, APK installation, and physical-device execution remain unverified because the Android SDK/NDK toolchain and target Android device are not available in this build environment.
