# Stage 4C — Test Report

## Scope

Stage 4C adds read-only ISO/XISO XDVDFS mounting, bounded directory-tree traversal, file range reads, XBE extraction and a synthetic XBE execution-session bootstrap. The Android app includes a Storage Access Framework (SAF) fallback for document providers that expose non-seekable streams.

## Focused host checks

The dedicated `ogx_stage4c_xdvdfs_tests` target contains 26 focused checks covering:

1. standard sector-32 descriptor mount
2. layout/descriptor/root metadata
3. root directory listing
4. directory-vs-file attribute interpretation
5. case-insensitive `default.xbe` lookup
6. lazy XBE range read
7. XBE parser integration
8. XBE execution-session preparation from disc payload
9. interpreter reaches diagnostic `MOV EAX,'OGX'; HLT`
10. nested directory lookup
11. read clamping at declared file size
12. path traversal rejection
13. missing-file rejection
14. configured nested path-depth limit
15. rebuilt XISO descriptor at offset zero
16. GLOBAL partition layout via sparse random access
17. bounded metadata bytes read during mount
18. invalid leading/trailing signature rejection
19. root sector outside-image rejection
20. malformed child pointer rejection
21. child-pointer cycle/duplicate rejection
22. truncated/oversized filename rejection
23. empty XDVDFS volume handling
24. unaligned root table-size rejection
25. invalid resource-limit rejection
26. seekable `pread` descriptor and non-seekable pipe classification for Android cache fallback

The focused executable also accepts an image path and runs a file-backed smoke test over `samples/OGX_DIAGNOSTIC_ONLY.xiso`: mount image, find/extract `default.xbe`, parse XBE, prepare the Stage 4B execution session and run to HLT with `EAX=0x004F4758`. The output explicitly identifies this as a diagnostic and not a game.

## Regression and sanitizer validation

- GCC Release full regression: **18/18 CTest suites passed** (Stage 2D through Stage 4C).
- Clang Release full regression: **18/18 CTest suites passed** (Stage 2D through Stage 4C).
- GCC ASan + UBSan focused Stage 4C target: **26/26 checks passed**.
- ASan + UBSan file-backed diagnostic XISO smoke: passed; extracted the XBE and reached HLT with the expected `EAX=0x004F4758` marker.
- Clang focused Stage 4C target: **26/26 checks passed**, including file-backed diagnostic XISO smoke.
- GCC full build: all host-test targets built successfully.
- Clang full build: all host-test targets built successfully.

## Android and device validation

- Android Gradle/APK build: **not run**. Android SDK/NDK and a cached Gradle distribution are unavailable in the current environment.
- APK install/launch and SAF permission/cache-copy path: **not verified on Android**.
- Physical device/Helio G70 + 4 GB RAM: **not tested**.
- Vulkan/OpenGL ES driver integration for Xbox game rendering: **not implemented or tested**.

## Boundaries

Passing host tests proves the tested parser, random-access image source, XDVDFS directory/file access, XBE extraction and synthetic interpreter diagnostic paths. It does not prove XDVDFS compatibility with all retail disc dumps, complete XBE startup, complete Xbox kernel services, NV2A/Direct3D rendering, MCPX sound, controller input, stable FPS or playable retail-game behavior. The included `OGX_DIAGNOSTIC_ONLY.xiso` is a synthetic test fixture, not a game image.
