# Stage 4A test report

## Host validation

The portable regression configuration contains 16 CTest suites: Stage 2D, Stage 3A through Stage 3N, and Stage 4A XBE loader.

Stage 4A's focused suite checks:

- Fixed XBE header parsing and `XBEH` signature validation.
- Section table bounds and 56-byte record parsing.
- Header/section virtual mapping, raw-file bounds and zero-filled section tails.
- Executable and writable section metadata.
- Section-name resolution from loaded virtual addresses.
- Retail, debug and beta entry-point XOR decoding.
- Retail kernel-thunk XOR decoding.
- Certificate size, title ID and UTF-16 title parsing.
- Image allocation budget and malformed section/table/entry/certificate/library-table rejection.
- TLS, logo-bitmap and section-name pointer range validation.
- Execution of `MOV EAX,42; HLT` from the mapped synthetic XBE entry point using the existing x86 interpreter.

The focused Stage 4A executable reports **31 focused checks**. The test image is synthesized and intentionally small; it is not a retail XBE or commercial game.

## Results

| Configuration | Result |
|---|---:|
| GCC Release | 16/16 CTest suites passed |
| Clang Release | 16/16 CTest suites passed |
| GCC AddressSanitizer + UndefinedBehaviorSanitizer | 16/16 CTest suites passed |
| Stage 4A focused checks | 31 checks passed |

The 16-suite regression comprises Stage 2D, Stage 3A–3N, and Stage 4A. All prior included host regression suites pass in each listed configuration.

## Android and device validation

- The Android Storage Access Framework (SAF) code path for selecting and inspecting a standalone `.xbe` is included in the source, with a 32 MiB input cap and worker-thread parsing.
- That SAF path has **not** been exercised on a physical Android device in this environment.
- Android Gradle/NDK build, APK packaging/install, JNI runtime, and ARM64 native execution have **not** been validated. Android SDK/NDK and a configured Gradle executable are not available in this build environment.
- No Helio G70 / Mali-G52 performance, memory, thermal or compatibility measurements have been made.

## Not implemented or validated

- ISO/XISO parsing, XDVDFS and extraction of `default.xbe`.
- XBE digital-signature cryptographic verification, per-section SHA-1 integrity checks, or retail certificate/security validation.
- Kernel thunk and non-kernel import resolution/patching to HLE services.
- TLS initialization, thread creation/scheduling, guest paging, IDT/interrupt delivery and complete exception delivery.
- Enforcement of per-section read/write/execute permissions by the existing interpreter/MMU.
- Xbox kernel HLE, NV2A GPU, Direct3D translation, MCPX audio, controller emulation or retail-game boot/playability.

Stage 4A therefore proves bounded XBE parsing/mapping and a synthetic interpreter smoke test only. It does not make OGX Mobile capable of booting or playing an Xbox game.
