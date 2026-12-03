# Stage 4B — Xbox Kernel HLE and XBE Execution Session

## Goal

Stage 4B connects the Stage 4A XBE image mapper to a bounded subset of Xbox kernel imports and to the existing x86 interpreter. It is a controlled diagnostic execution bootstrap, not a complete Xbox kernel implementation and not a retail-game boot milestone.

## Kernel thunk parsing and patching

`KernelHle::Install()` consumes the kernel-thunk virtual address decoded by `XbeLoader`. The current implementation:

- Requires a successfully parsed/mapped XBE and a nonzero, DWORD-aligned thunk VA.
- Requires each DWORD read, including the zero terminator, to be contained by one of the mapped XBE sections. A pointer into the XBE header or an unmapped gap is rejected.
- Accepts a bounded sequence of entries encoded as `0x80000000 | ordinal`, followed by a zero DWORD terminator. Ordinals outside 1..366, malformed high bits, missing terminators and truncated/misaligned tables are rejected.
- Defaults to a maximum of 366 nonzero imports. The terminator is checked in one additional DWORD, so exactly 366 imports can still be represented.
- Patches function imports to synthetic trap VAs starting at `0xFE000000 + slotIndex * 4`. The interpreter's `ExternalCallDispatcher` call gate recognizes only addresses owned by the installed import map.
- Never treats a known data export as a function. Known data exports without a safe data layout are rejected before thunk slots are patched.
- Allocates an HLE data page only if at least one supported data export is imported. Function-only imports therefore do not consume an extra 4 KiB guest page.

The ordinal values and function-versus-data classifications are based on the documented Xbox kernel export table. The implementation deliberately recognizes additional data exports that are not yet mapped, so their thunk slots cannot be incorrectly patched as function traps. See the XboxDevWiki kernel export table: <https://xboxdevwiki.net/Operating_System>.

## Implemented function imports

| Ordinal | Export | Convention | Stage 4B behavior |
|---:|---|---|---|
| 103 | `KeGetCurrentIrql` | stdcall, no stack args | Returns the tracked guest IRQL in EAX |
| 126 | `KeQueryPerformanceCounter` | stdcall, one 32-bit stack arg | Returns virtual counter in EDX:EAX; optional pointer receives frequency |
| 127 | `KeQueryPerformanceFrequency` | stdcall, no stack args | Returns configured frequency in EDX:EAX |
| 128 | `KeQuerySystemTime` | stdcall, one 32-bit stack arg | Writes a 64-bit deterministic NT-time value to a validated guest pointer |
| 129 | `KeRaiseIrqlToDpcLevel` | stdcall, no stack args | Returns previous IRQL and raises tracked level to at least 2 |
| 130 | `KeRaiseIrqlToSynchLevel` | stdcall, no stack args | Returns previous IRQL and raises tracked level to at least 12 |
| 151 | `KeStallExecutionProcessor` | stdcall, one 32-bit stack arg | Advances the virtual performance counter by a bounded number of microseconds |
| 160 | `KfRaiseIrql` | fastcall, ECX | Validates and raises the tracked IRQL; returns previous level |
| 161 | `KfLowerIrql` | fastcall, ECX | Validates and lowers the tracked IRQL |

The call gate checks the guest return address, stack argument read, stack adjustment overflow, and output pointers before committing guest register/stack state. Stdcall stack-argument cleanup is recorded in each export descriptor; fastcall entries use ECX and do not pop stack arguments. Unsupported function imports stop as `UnsupportedKernelCall` rather than returning made-up success values.

## Implemented data imports

The bounded HLE data page provides these guest addresses:

| Ordinal | Export | Layout |
|---:|---|---|
| 88 | `KdDebuggerEnabled` | DWORD, initialized to 0 |
| 89 | `KdDebuggerNotPresent` | DWORD, initialized to 1 |
| 120 | `KeInterruptTime` | 12-byte `KSYSTEM_TIME`-style high/low/high image |
| 154 | `KeSystemTime` | 12-byte `KSYSTEM_TIME`-style high/low/high image |
| 156 | `KeTickCount` | DWORD |
| 157 | `KeTimeIncrement` | DWORD, default 10,000 units of 100 ns |

The time exports use a deterministic virtual clock. Defaults are a 1 MHz performance-counter frequency, a 1 ms tick increment, and a system-time base corresponding to 1970-01-01 in NT 100 ns units. This is a reproducible test policy, not an emulation of measured Xbox clock hardware. The system-time triple is updated in high2/low/high1 order so a guest reader using the common high/low/high retry protocol can detect an inconsistent sample.

Other known data ordinals are classified but not mapped in this stage. These include `ExEventObjectType`, `ExMutantObjectType`, `ExSemaphoreObjectType`, `ExTimerObjectType`, `HalDiskCachePartitionCount`, `HalDiskModelNumber`, `HalDiskSerialNumber`, `IoCompletionObjectType`, `IoDeviceObjectType`, `IoFileObjectType`, `MmGlobalData`, `KiBugCheckData`, `LaunchDataPage`, `ObDirectoryObjectType`, `ObpObjectHandleTable`, `ObSymbolicLinkObjectType`, `PsThreadObjectType`, Xbox EEPROM/hardware/HD/signature/LAN key data, kernel-version/image-name data and selected hardware/channel objects. If one is imported, installation fails closed with `UnsupportedDataExport` until its correct guest representation is implemented.

## XBE execution bootstrap

`XbeExecutionSession` composes `XbeLoader`, `KernelHle`, `GuestMemory`, `CpuState` and `X86Interpreter`:

1. Takes a successfully loaded XBE image.
2. Verifies the decoded entry point is inside an executable XBE section.
3. Installs the kernel import resolver.
4. Reserves a bounded initial guest stack (256 KiB default; 1 MiB maximum).
5. Seeds the guest CPU EIP and ESP.
6. Executes instruction-budgeted slices, allowing the interpreter to dispatch a `CALL` that reaches an HLE trap and resume at the guest return address.

The `RunSlice()` result distinguishes yielding, HLT, unsupported kernel calls and CPU faults. This session does not construct all Xbox process/thread startup structures and is only validated with a synthetic XBE test image.

## Android integration

- The Library action is named `INSPECT XBE + IMPORTS`.
- A standalone `.xbe` is read through Android Storage Access Framework on a worker thread, with a 32 MiB input cap.
- The native code parses/maps the XBE temporarily and attempts kernel-thunk installation. The dashboard reports total imports, function/data counts, supported/unsupported function count, data-page presence and each resolved ordinal classification.
- The selected file is not launched. The temporary loaded guest image is released after inspection.
- Settings includes separate Stage 4B kernel-HLE and synthetic XBE execution-session JNI diagnostics.

## Explicit limitations

Stage 4B does **not** yet include:

- Full Xbox kernel export coverage or correct representations for every kernel data export.
- Non-kernel XBE import resolution, TLS callback/startup initialization or retail certificate/signature validation.
- Real guest virtual-memory paging, page permissions, GDT/IDT setup, interrupt/exception delivery or a complete scheduler.
- Full thread/object/event/semaphore/mutex/heap/file/device services.
- XDVDFS, ISO/XISO parsing or loading `default.xbe` from a disc image.
- NV2A command processing, Direct3D 8 translation, shader/texture pipeline or MCPX audio.
- Xbox controller input, game launch UI or retail-game compatibility.

At the Stage 4B milestone, the guest CPU still used flat `GuestMemory` and section flags were metadata only. **Stage 4D supersedes that limitation** by enforcing section-derived 4 KiB page permissions in guest reads, writes and instruction fetch. This remains a software access map, not hardware paging. Stage 4B itself proves only the tested thunk resolver, small HLE subset and synthetic interpreter call/return path; it does not make OGX Mobile playable.

## Suggested next milestone

Stage 4C should add bounded ISO/XISO and XDVDFS reading, directory/file access and extraction of `default.xbe` into the same XBE loader path. In parallel, the next kernel work should expand only the HLE services required by real boot traces and XBE samples, prioritizing memory allocation, virtual-memory APIs, thread startup, object synchronization and file I/O rather than returning generic success for unimplemented calls.
