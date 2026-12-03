# Stage 4B test report

## Host regression

The Stage 4B portable CMake regression contains 17 CTest suites: Stage 2D, Stage 3A–3N, Stage 4A and Stage 4B.

| Configuration | Result |
|---|---:|
| GCC 14.2 Release | 17/17 CTest suites passed |
| Clang 17 Release | 17/17 CTest suites passed |
| GCC AddressSanitizer + UndefinedBehaviorSanitizer | Stage 4B focused executable built and passed; full 17-suite sanitizer build was stopped by the environment's build-time limit before completion |

The focused Stage 4B executable reports **32 focused checks passed**.

## Stage 4B coverage

The focused test exercises:

- Missing, misaligned, malformed and unterminated thunk tables.
- Thunk entries outside mapped sections and pointers into the XBE header.
- The `0x80000000 | ordinal` encoding, invalid ordinals and maximum import count plus terminator.
- Function-versus-data export classification, including known data ordinals which must not be patched as functions.
- Supported data export mapping and HLE data-page allocation; no data page is allocated for function-only imports.
- Trap address patching, `CALL` dispatch, return-address validation and guest stack cleanup.
- Supported IRQL and deterministic virtual clock services.
- Guest output pointer validation, bounded virtual stall and unsupported function fail-closed behavior.
- Guest memory growth for a bounded stack.
- A synthetic XBE whose entry point calls `KeGetCurrentIrql`, returns to guest code and reaches `HLT` through `XbeExecutionSession`.

The XBE fixture is synthetic and contains only a few guest instructions and kernel imports. It is not a commercial XBE or a retail-game boot test.

## Android and device validation

- Java/JNI source integration has been updated with Stage 4B diagnostics and XBE import inspection.
- No Android APK was built in this environment: `ANDROID_HOME` and `ANDROID_SDK_ROOT` are unset and a configured Gradle executable/SDK installation is unavailable.
- The SAF picker, JNI runtime, native ARM64 call gate and Settings buttons have not been run on a physical Android device.
- No Helio G70 / Mali-G52 performance, RAM, thermal or game-compatibility measurements exist yet.

## Not implemented

Stage 4B does not provide full Xbox kernel compatibility, real paging/IDT/interrupt handling, TLS/process startup, a full thread scheduler, XDVDFS/ISO/XISO, NV2A/Direct3D, MCPX audio or retail-game execution. Passing host tests demonstrates the bounded code paths listed above, not that any Xbox game boots or is playable.
