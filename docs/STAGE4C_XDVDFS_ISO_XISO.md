# Stage 4C — Read-only Original Xbox ISO/XISO and XDVDFS

## Goal

Add a bounded, read-only image layer to OGX Mobile without replacing the existing Stage 1–4B CPU, x87/SIMD, ARM64 JIT, Vulkan, OpenGL ES, JNI or dashboard work. The goal is to open supported Original Xbox ISO/XISO images, browse the XDVDFS filesystem and locate/read `default.xbe` without allocating RAM proportional to disc-image size.

## Implemented modules

- `emulator/xbox/DiscImage.h/.cpp`
  - `RandomAccessImage` defines exact bounded random-access reads.
  - `FileDescriptorImage` borrows an already-open POSIX/Android fd, obtains its size with `fstat`, verifies seekability and uses `pread` with EINTR handling. It never closes the borrowed descriptor; Java must keep `ParcelFileDescriptor` alive until the synchronous JNI operation returns.
  - `XdvdfsVolume::Mount` validates the leading/trailing `MICROSOFT*XBOX*MEDIA` signatures, root-directory sector/size, alignment and partition/image bounds.
  - Directory/file APIs provide `ListDirectory`, `FindFile` and bounded `ReadFile` operations.

## Descriptor and image layout handling

A sector is 2048 bytes. The standard XDVDFS volume descriptor is probed at sector 32 relative to the selected partition. The implementation also probes a rebuilt-XISO descriptor at file offset zero and selected known partition offsets:

| Layout probe | Partition offset | Descriptor offset |
|---|---:|---:|
| Standard Original Xbox ISO | `0x00000000` | `partition + 0x10000` |
| Rebuilt XISO | `0x00000000` | `0x00000000` |
| GLOBAL | `0x0FD90000` | `partition + 0x10000` |
| XGD3 game partition | `0x02080000` | `partition + 0x10000` |
| XGD2 hybrid game partition | `0x89D80000` | `partition + 0x10000` |
| XGD1 dual-layer game partition | `0x18300000` | `partition + 0x10000` |

The descriptor is 2048 bytes. The parser checks the 20-byte magic at offset `0x00` and its trailing copy at `0x7EC`; it reads the root directory sector at `0x14`, the root table byte count at `0x18` and the volume timestamp at `0x1C`. Root-table size must be a 2048-byte multiple and remain within the selected image partition.

## XDVDFS directory parsing

Each directory record has a 14-byte fixed prefix followed by a filename and padding to a four-byte boundary:

- left child index: `u16` at `+0x00`
- right child index: `u16` at `+0x02`
- data start sector: `u32` at `+0x04`
- file/directory size: `u32` at `+0x08`
- attributes: `u8` at `+0x0C`
- filename byte count: `u8` at `+0x0D`
- filename bytes begin at `+0x0E`

Child indices are four-byte units relative to the directory-table base. Bit `0x10` identifies a directory. Paths are matched case-insensitively; traversal components, separators embedded in filenames, malformed names, invalid sector ranges, duplicate/cyclic child pointers and paths exceeding the configured depth are rejected. This is a read-only filesystem: no file creation, deletion or write support exists.

Default safety limits:

- directory table: 4 MiB maximum
- entries per directory: 16,384
- total entries traversed per path resolution: 100,000
- nested path depth: 32
- XBE extracted from disc for validation/bootstrap: 32 MiB maximum

## Android app integration

1. Select **ADD GAME** in the dashboard and choose an `.iso` or `.xiso` document.
2. The app stores the user-granted SAF URI in its library; it does not import/copy the entire image into application RAM.
3. Open the library entry's **DETAILS** action and press **MOUNT / SCAN XISO**.
4. The native layer mounts the image read-only, reports the detected layout/size/root entries and checks for root `default.xbe`.
5. If a root XBE is found and passes the size bound, it is read lazily and validated with the existing Stage 4A XBE parser.
6. **TRY XBE BOOTSTRAP** loads the selected XBE through the Stage 4B bounded execution session and runs at most 4096 interpreter instructions. This is a diagnostic only.

### Non-seekable document provider fallback

Some Storage Access Framework providers expose a pipe instead of a seekable fd. Because XDVDFS needs random access, the native fd adapter identifies this case with `SEEKABLE_SOURCE_REQUIRED`. Java then streams the document to a private app-cache file using a 1 MiB fixed buffer (not a byte-array of the whole image), enforces a 16 GiB maximum and a 64 MiB free-space reserve, and opens the cached file for native `pread` operations. Only one large cached image is retained. If storage is insufficient or the stream is larger than the bound, the operation fails with an explicit message. The cache copy is not a second library import and can be removed by Android when app cache is cleared.

## Diagnostic XISO sample

`samples/OGX_DIAGNOSTIC_ONLY.xiso` is a synthetic 1 MiB XDVDFS image. It contains one root file named `default.xbe`; that tiny synthetic XBE executes `MOV EAX, 0x004F4758; HLT`. It is supplied only to test the app's file picker, read-only mount, root-file search, extraction, XBE parser and interpreter bootstrap. It is **not an Original Xbox retail game**, has no game assets and must not be described as playable. Regenerate it with:

```sh
python3 samples/create_diagnostic_xiso.py
```

## Explicit limitations

- No compressed CISO/CCI or split-image parsing.
- Not every optical dump layout or unusual partition arrangement is covered; unsupported images report a mount failure rather than being treated as valid.
- No virtual DVD timing/commands, media-change state, DMA or optical drive emulation.
- No writable filesystem.
- XBE signature/section SHA-1 cryptographic verification and non-kernel imports remain incomplete.
- XBE retail startup/TLS/exception/interrupt environment remains incomplete.
- Full Xbox kernel, guest paging/IDT, NV2A GPU command processor, Direct3D 8 translation, MCPX audio and controller integration are not implemented.
- The included bootstrap does not render game graphics or output game audio. Stage 4C does not make retail games playable.
- Android Gradle/NDK APK build and Helio G70 device test remain unverified in this environment.

## References used for format implementation

- XboxDevWiki, XDVDFS overview and volume descriptor fields.
- XboxDevWiki, filesystem directory record and traversal notes.
- `extract-xiso` source references for known XISO partition-offset probes.

See the Stage 4C test report for exact host validation results.


## Later-stage update

Stage 4D now consumes the mapped XBE section flags to enforce 4 KiB page access permissions, adds bounded RW/NX kernel pool allocations, allocates the XBE diagnostic stack from that arena, and introduces a cooperative saved-CPU-context scheduler. This does not add Xbox MMU paging, retail thread-start ABI, IDT delivery, graphics or audio. See `STAGE4D_GUEST_MEMORY_AND_SCHEDULER.md`.
