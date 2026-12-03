# Stage 3G Test Report

- Clean CMake Release host build: passed.
- CTest: 8/8 suites passed (Stage 2D, 3A, 3B, 3C, 3D, 3E, 3F, 3G).
- New Stage 3G test: executes guest `FLD1; HLT` and verifies the canonical binary80 image for +1.0 and the x87 tag.
- Android NDK/APK/device validation: not performed in this environment.
- Full software binary80 arithmetic: not implemented; host `long double` remains the arithmetic backend.
