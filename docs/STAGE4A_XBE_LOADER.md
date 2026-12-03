# Stage 4A — Original Xbox XBE loader and guest-image mapping

## Goal

Stage 4A starts the end-to-end path from an Original Xbox executable file to the existing x86 interpreter. It does not claim to start a retail game: XBE import resolution, kernel HLE, guest paging/interrupt delivery, NV2A graphics, MCPX audio and disc filesystem support remain later milestones.

## Implemented

- `emulator/xbox/XbeLoader.h/.cpp` defines a bounded parser/mapper for little-endian `XBEH` images.
- Validates the minimum fixed image header (`0x178` bytes), `SizeOfImageHeader`, `SizeOfHeaders`, `SizeOfImage`, 32-bit image-address overflow, section count, section-header array bounds and configured image-allocation ceiling.
- Uses the XBE base virtual address to translate the section-header-array VA into its file/header offset.
- Parses each 56-byte section header and validates raw-file bounds, virtual-image bounds, nonzero virtual size, raw-size <= virtual-size, header overlap and pairwise virtual-section overlap.
- Maps `SizeOfHeaders` bytes at `BaseAddress`, copies each section's `RawSize` bytes to its `VirtualAddress`, and relies on zero-initialized guest memory for the `VirtualSize - RawSize` tail.
- Resolves bounded ASCII section names after all payloads have been mapped.
- Decodes entry point using supported retail (`0xA8FC57AB`), debug (`0x94859D4B`) and beta (`0xE682F45B`) keys. A candidate is accepted only when it is inside a section with the executable flag.
- Best-effort decodes kernel thunk address using retail (`0x5B6D40B6`), debug (`0xEFB1F152`) and beta (`0x46437DCD`) keys; it is metadata only and is not patched into HLE function pointers.
- Parses certificate size, title ID and the 40-character UTF-16 title when a certificate pointer is present.
- Validates optional TLS directory, non-kernel import pointer, library-version table and logo-bitmap ranges when present.
- Exposes section `IsExecutable`, `IsWritable`, `Contains`, and loaded-image query helpers.
- Android CPU diagnostics include a synthetic XBE test that maps an executable section and executes `MOV EAX,42; HLT` using the existing interpreter.
- Default per-image allocation ceiling is 64 MiB. This is an explicit safety/resource limit for the target phone profile and can be changed with `XbeLoadOptions` when validating other images.

## Important limitations

- Section access flags are recorded as metadata, but the Stage 3 interpreter still uses the existing flat `GuestMemory`; read/write/execute permission faults are not enforced yet.
- The 256-byte digital signature is retained in mapped header bytes but is not cryptographically verified. Per-section SHA-1 integrity hashes are also not checked yet.
- Certificate parsing is limited to declared size, title ID and UTF-16 title; retail signature/security validation is not implemented.
- Kernel thunk and non-kernel import metadata are not resolved or patched to host HLE services.
- TLS is range-checked but not initialized; thread creation/context setup is not available.
- The loader accepts a byte span. Android Storage Access Framework imports remain library references; a standalone `.xbe` can be selected from Library and validated in a worker thread (32 MiB input cap). No ISO/XISO file is opened and no `default.xbe` is extracted by this stage.
- Guest CPU state is not automatically scheduled or run from the loaded XBE. The test explicitly seeds EIP and runs a synthetic program only.
- No XDVDFS, Xbox kernel, NV2A GPU, Direct3D translation, MCPX audio, controller mapping or retail-game compatibility is delivered.

## Synthetic smoke test

The host test synthesizes a minimal retail-flavor XBE image containing:

- A fixed `XBEH` image header and a two-entry section-header table.
- An executable `.text` section and a writable `.data` section.
- A certificate title ID and UTF-16 title.
- A retail-encoded entry point and kernel-thunk pointer.
- A six-byte guest program (`MOV EAX,42; HLT`) placed at the decoded entry point.

The test verifies parsing, bounded mapping, section names and flags, zero-fill, certificate metadata, XOR-key variants, malformed-image rejection and execution of the mapped diagnostic through `X86Interpreter`.

## Build and test

```bash
cmake -S app/src/main/cpp -B build-stage4a \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage4a --parallel
ctest --test-dir build-stage4a --output-on-failure
```

Android NDK/JNI and physical Android validation are separate and must be run on a configured Android build environment/device.
