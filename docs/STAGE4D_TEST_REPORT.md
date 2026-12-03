# Stage 4D — Test Report

## Focused Stage 4D suite

The new `ogx_stage4d_guest_memory_scheduler_tests` executable validates:

1. 4 KiB page map setup, no-access default, read-only header, RX code and RW data.
2. Rejection of writes to code/read-only pages, instruction fetch from NX data and accesses beyond the guest window.
3. Interpreter-level rejection when an HLT byte exists on a readable but non-executable page.
4. Bounded first-fit allocations, 16-byte pool alignment, page-aligned contiguous allocation, read/write non-executable policy, zero-on-reuse, invalid-size/foreign-free rejection and page revocation after all sub-page allocations are freed.
5. Main and worker CPU-state registration, round-robin context selection, register restoration, instruction accounting, block/unblock/termination and single-thread no-runnable transitions.
6. XBE loader section flags enforced by the guest memory access map.
7. XBE session stack allocation from the kernel allocator and a protected `MOV EAX,42; HLT` interpreter bootstrap. The session's final CPU snapshot is checked after HLT.
8. Kernel HLE dispatch for `ExAllocatePool`, `ExAllocatePoolWithTag`, `ExFreePool`, `MmAllocateContiguousMemory` and `MmFreeContiguousMemory`, including a bounded oversized-allocation failure.
9. Loader-only thunk patching into a read-only guest section without granting the guest write permission.

The focused executable currently reports **36 Stage 4D checks passed**. The result is a synthetic native test and is not a retail Xbox game test.

## Regression suite

The project CMake test matrix adds one Stage 4D suite to the preceding Stage 2D–Stage 4C suites, for **19 CTest suites** in the full host regression.

- GCC 14.2 Release: **19/19 CTest suites passed** after rebuilding the Stage 4D target.
- Clang 17 Release: the Stage 4D target compiled and passed **36/36 focused checks**. The full 19-suite Clang build was attempted but exceeded the environment's 300-second build window while recompiling duplicated CPU sources; the available output showed process termination by the time limit, not a Clang diagnostic. Therefore a full Clang 19/19 result is not claimed.
- GCC AddressSanitizer + UndefinedBehaviorSanitizer: the Stage 4D target compiled and passed **36/36 focused checks** with leak detection and halt-on-error enabled.
- Stage 4C diagnostic image: the retained `samples/OGX_DIAGNOSTIC_ONLY.xiso` was mounted by the Stage 4C test executable, `default.xbe` was extracted, and the synthetic session reached `HLT` with `EAX=0x004F4758`. The output explicitly states `NOT A GAME`.

## Android validation boundary

JNI and dashboard source now expose a Stage 4D self-test. The Android library/ APK has not been built in the current environment because a usable Android SDK/NDK/Gradle toolchain is unavailable here. The JNI self-test therefore has not been run on Android. No Helio G70 performance, RAM, thermal or playable-game claim is made.
