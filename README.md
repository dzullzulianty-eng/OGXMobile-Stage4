# OGX Mobile — Original Xbox Android Project

OGX Mobile is an Android ARM64 project being developed incrementally toward an Original Xbox emulator. The current source is **Stage 4E Stabilization — kernel dispatcher objects, staged guest thread APIs, a bounded non-PAE page-table model and limited IDT exception delivery**. It preserves Stage 1–4D, including Vulkan/OpenGL ES diagnostics, the x86 interpreter/JIT foundation, x87/MMX/SSE state, XBE loader, limited kernel HLE, read-only ISO/XISO XDVDFS support, protected guest pages, bounded kernel allocations and cooperative CPU contexts. Stage 4E adds notification/synchronization events, semaphores and mutants; bounded wait/wake; staged `PsCreateSystemThread`/`PsTerminateSystemThread`; explicit 32-bit non-PAE page-directory/page-table walking and virtual-address allocation; CR0/CR3/GDTR/IDTR state and selected descriptor-table instructions; and same-CPL 32-bit IDT gate delivery for pending no-error-code exceptions. The Stage 4E stabilization pass fixes dispatcher object-cap enforcement, `Wait` handoff semantics, allocator teardown progress, scheduler slot reuse/current-thread selection, thread-output validation/rollback, kernel-install thunk rollback, failed-session cleanup and stale `GuestMemory` pointer lifecycle; page-walk and exception delivery now fail closed for unsupported/reserved cases. The project remains **not playable for retail Xbox games**: transparent paging through every interpreter memory access, full x86 segmentation/privilege/interrupt semantics, complete Xbox kernel/startup/ABI, NV2A/Direct3D graphics, MCPX audio, complete input integration and on-device validation remain incomplete.

## Implemented milestones

### Stage 1 — Android foundation

- Java Android dashboard and game-library shell.
- Android Storage Access Framework import of user-selected `.iso`, `.xiso` and `.xbe` files as library references. Stage 4C mounts supported Xbox XDVDFS images read-only, lists root entries, locates root `default.xbe`, and offers a bounded XBE bootstrap diagnostic. Standalone `.xbe` inspection remains limited to 32 MiB.
- C++20/JNI bridge for `arm64-v8a`.
- Vulkan capability query and OpenGL ES capability detection.

### Stage 2A/2B — Native renderers and offscreen resolution

- Vulkan renderer with Android surface, physical-device/queue checks, swapchain, render pass, shader modules, graphics pipeline and presentation.
- OpenGL ES 3.x renderer using EGL, GLSL compilation and presentation.
- Both backends render into an offscreen target before presenting to Android.
- OpenGL ES uses an RGBA8 texture-backed framebuffer and `glBlitFramebuffer`.
- Vulkan uses a device-local color image, framebuffer and `vkCmdBlitImage` to a transfer-destination swapchain image.
- Internal diagnostic resolutions range from 520p (924×520) through 4K UHD (3840×2160), subject to GPU and allocation limits.

### Stage 2C — Texture resources and shader/pipeline cache

- Both backends upload and sample a deterministic RGBA8 diagnostic texture.
- OpenGL ES uses a bounded 8 MiB texture residency cache with least-recently-used eviction.
- Vulkan uses a host-visible staging buffer, sampled RGBA8 image, image view, sampler and descriptor set.
- OpenGL program binaries are cached on drivers that expose a program-binary format, keyed by shader source and GL vendor/renderer/version.
- Vulkan graphics pipelines use a persistent `VkPipelineCache`, validated by vendor/device/driver identifiers and `pipelineCacheUUID`.

### Stage 2D — Adaptive performance foundation

- Shared steady-clock frame pacing with drift recovery.
- Optional dynamic resolution scaling using a moving average and hysteresis to avoid rapid oscillation.
- OpenGL ES resizes its offscreen texture and checks framebuffer completeness.
- Vulkan replaces only its offscreen render image/framebuffer when the adaptive resolution changes; it keeps the swapchain and pipeline.
- OGX-owned GPU allocation budget accounting, including Vulkan image allocation requirements.
- A thread-safe, byte-bounded texture upload staging queue with input validation and back-pressure.
- Android overlay reports available system RAM and OS thermal status where supported.
- Portable CMake tests cover the adaptive policy, allocation budget and upload queue.

### Stage 3A/3B — x86-32 interpreter and integer foundation

- Guest CPU state with eight 32-bit general-purpose registers, EIP, EFLAGS and segment base/limit state.
- Bounded little-endian guest memory with checked 8/16/32-bit accesses.
- Correctness-first interpreter for a documented integer instruction subset: MOV, LEA, ADD, OR, AND, SUB, XOR, CMP, TEST, INC, DEC, PUSH, POP, CALL, RET, JMP, conditional branches and HLT.
- ModRM/SIB 32-bit effective-address decoding, signed displacements, 8-bit high registers and 16-bit operand-size override.
- Arithmetic flag handling for CF, PF, AF, ZF, SF and OF.
- Group-2 `ROL`, `ROR`, `RCL`, `RCR`, `SHL/SAL`, `SHR` and `SAR` with immediate, one and CL counts for 8/16/32-bit operands; reserved `/6` is rejected.
- F6/F7 one-operand `MUL`, `IMUL`, `DIV` and `IDIV` for 8/16/32-bit operands, including implicit accumulator/high-half behavior.
- Divide-by-zero and quotient-overflow detection with guest-state preservation on faults.
- Explicit unsupported-instruction and memory-fault reporting; unsupported opcodes are never silently treated as NOP.
- Native CMake integration, Stage 3A regression tests and a separate Stage 3B extended-integer CPU suite.
- JNI diagnostics expose the feature summary and run a combined SHL/MUL/DIV guest micro-program.


### Stage 3C — x86 string instructions and REP engine

- Adds `MOVS` (`A4/A5`), `CMPS` (`A6/A7`), `STOS` (`AA/AB`), `LODS` (`AC/AD`) and `SCAS` (`AE/AF`) for byte, word and doubleword operands.
- Supports `REP`/`REPE` (`F3`) and `REPNE` (`F2`) using the 32-bit count register `ECX`.
- `MOVS`, `STOS` and `LODS` repeat while ECX is nonzero; `CMPS` and `SCAS` additionally stop according to ZF and the repeat prefix.
- Uses `ESI` and `EDI`, honors the Direction Flag for forward/backward index changes, and wraps index arithmetic at 32 bits.
- Source operands use DS by default or the encoded segment override. String destinations always use ES.
- Resolves segment base/limit and guest-memory bounds for every iteration. A faulting iteration does not partially update CPU registers or flags; previously completed REP iterations remain committed and EIP stays at the REP instruction so it can be restarted.
- Bounds each `Step()` call to 1024 REP iterations. When work remains, it returns `Executed` with EIP still at the instruction start and a message indicating that the same EIP must be stepped again. This provides a cooperative execution quantum for the future scheduler.
- Adds a native JNI micro-test for REP MOVSB and a dedicated Stage 3C host regression suite.

### Stage 3D — x86 bit, conditional, double-shift and IMUL extensions

- Adds register and immediate-index `BT`, `BTS`, `BTR` and `BTC`, including signed negative bit offsets for memory bit strings and checked segment/guest-memory address adjustment.
- Adds `BSF`, `BSR`, 32-bit `BSWAP`, all 16 `SETcc` conditions and 16/32-bit `CMOVcc` conditions.
- Adds `SHLD` and `SHRD` immediate-count and CL-count forms for 16/32-bit operands. Undefined oversized counts are explicitly rejected without mutating architectural state.
- Adds two-operand `0F AF` IMUL and three-operand `69`/`6B` IMUL, including sign extension of `imm8` and CF/OF overflow reporting.
- Shares the condition decoder across conditional branches, SETcc and CMOVcc. The test suite validates all condition codes against all combinations of CF/PF/ZF/SF/OF.
- Adds a Stage 3D JNI diagnostic micro-program and Settings self-test action. This is source integration only until an Android NDK build and on-device run are performed.


### Stage 3E — x87 FPU foundation

- Adds an eight-register x87 stack to guest CPU state, with logical ST(0)–ST(7) indexing, TOP, two-bit physical tag state, tag word, control word and status word.
- Initializes the x87 state to the architectural reset defaults (`FCW=037Fh`, empty register tags, `TOP=0`).
- Adds 32-bit, 64-bit and 80-bit extended-real memory conversion. The 80-bit extended format is explicitly encoded/decoded as a 64-bit significand plus sign/exponent word.
- Quantizes x87 stack writes to the binary80 extended representation. Arithmetic uses the host `long double` intermediate; deterministic soft-float rounding and full x87 precision-control semantics remain future work.
- Adds `FLD` m32/m64/m80, `FST` m32/m64, `FSTP` m32/m64/m80, `FLD ST(i)`, `FST ST(i)` and `FSTP ST(i)`.
- Adds basic memory and register forms of `FADD`, `FMUL`, `FSUB`, `FSUBR`, `FDIV`, `FDIVR`, plus `FADDP`, `FMULP`, `FSUBP`, `FSUBRP`, `FDIVP`, `FDIVRP`, `FCOM` and `FCOMP`.
- Adds `FLD1`, `FLDZ`, `FCHS`, `FABS`, `FTST`, `FNOP`, `FLDCW`, `FNSTCW`, `FNSTSW m16`, `FNSTSW AX`, `FNCLEX` and `FNINIT`.
- Tracks x87 invalid-operation, zero-divide and stack-fault status, compare condition bits C0/C1/C2/C3, TOP and tag-word updates. Masked divide by zero produces the expected infinity/indefinite result class; unmasked conditions set the x87 error-summary flag but #MF delivery is not yet connected to the guest exception system.
- Adds an Android Settings self-test that executes `FLD m32; FADD m32; FSTP m32; HLT` through JNI and verifies `2.5 + 1.25 = 3.75` plus balanced stack state.
- Adds a dedicated Stage 3E host suite covering memory forms, arithmetic operand order, stack copies/pops, compare classes, control/status instructions, stack overflow/underflow, divide-by-zero status and guest-memory faults.

### Stage 3F — x87 precision and exception foundation

- Implements x87 precision-control decoding for requested 24-bit, 53-bit and 64-bit significands, plus rounding-control modes: nearest-even, toward negative infinity, toward positive infinity and toward zero.
- Arithmetic results are rounded to the effective precision selected by the x87 control word. The implementation reports the host `long double` significand width and caps effective precision at that width; this is deliberately not described as a portable, bit-exact binary80 implementation.
- Adds denormal-operand detection for binary32/binary64 and extended80 loads, sticky precision/denormal/zero-divide/invalid/overflow/underflow flags, exception-summary recomputation when `FLDCW` unmasks a sticky exception, and pending-unmasked-exception state.
- Adds rounding-aware binary32/binary64 stores. Inexact stores set PE; tiny inexact results set UE; finite values outside the destination format set OE. An unmasked store exception suppresses the memory write and `FSTP` pop.
- Prevents arithmetic destination updates and stack push/pop completion when a newly raised exception is unmasked.
- Implements `FWAIT` pending-exception reporting and blocks subsequent waiting x87 instructions while an unmasked exception is pending. No-wait forms `FNSTCW`, `FNSTSW`, `FNCLEX` and `FNINIT` remain usable for status inspection/clearing.
- The interpreter surfaces `StepStatus::FpuExceptionPending` and holds EIP at the waiting instruction. Actual guest #MF vector delivery, exception priority arbitration and full restart/environment semantics remain unimplemented.
- Adds an Android Settings self-test that runs a precision-control micro-program through JNI and checks PC=24 nearest-even tie handling plus the PE flag.
- Adds a dedicated Stage 3F host suite for PC/RC modes, denormal operands, `FWAIT`, no-wait instructions, sticky-exception unmasking, and masked/unmasked store overflow/underflow.

## Important limits and terminology

- The adaptive controller measures the render iteration through `eglSwapBuffers` / Vulkan present submission completion. This is not GPU-only hardware timestamp telemetry.
- The memory ceiling is a conservative OGX-owned allocation policy, not exact VRAM or driver-wide memory telemetry. Integrated mobile Mali/Adreno GPUs commonly share system memory.
- The texture upload queue is staging/back-pressure infrastructure. Background asset decoding, asynchronous GPU streaming, mip streaming and game texture streaming are not yet implemented.
- The 520p–4K selector is an internal diagnostic render-target size. It is not a promise that an Xbox game will render or run at that resolution.
- The diagnostic triangle/texture proves only that a graphics backend can create a context/swapchain, render to an offscreen target, scale and present frames.
- Stages 3H–3I add deterministic integer Binary80 arithmetic for x87 `FADD`, `FSUB`, `FSUBR`, `FMUL`, `FDIV`, `FDIVR` and their supported pop/register/memory forms. PC=24/53/64, all four x87 rounding modes, guard/round/sticky handling and the implemented arithmetic exception flags are covered. Host `long double` remains as a compatibility mirror for selected comparison/conversion paths; binary32/binary64 narrowing stores are not yet fully integer-only. Transcendental operations, BCD, environment save/restore, full x87 exception priority, guest #MF vector delivery and complete restart semantics remain unavailable. Selected SSE1 floating arithmetic and MXCSR exception behavior are implemented in software; SSE2, 16-bit address-size mode, full Pentium III behavior, complete CR0/CR4 semantics, transparent paging and general exception/interrupt delivery remain unavailable. Stage 4E adds only the separately documented non-PAE page-walk model and limited same-CPL exception gates.
- Stage 4B provides only a small explicit subset of Xbox kernel HLE services and a bounded interpreter diagnostic session. It is not a complete Xbox kernel, startup or scheduler.
- Stage 4C provides read-only XDVDFS mounting and file lookup for supported raw ISO/XISO layouts. It does not support compressed containers, split images, all disc-dump variants, writable filesystems, or every optical-disc layout. It reads sector-based metadata/file payloads lazily; the image is not copied into RAM.
- The included `samples/OGX_DIAGNOSTIC_ONLY.xiso` is a synthetic test image containing a tiny `default.xbe` (`MOV EAX,'OGX'; HLT`). It is **not a game**, is not derived from a commercial title and only validates the import/mount/XBE diagnostic path.
- Full Xbox kernel/startup, guest paging/IDT/interrupt delivery, NV2A GPU emulation, Xbox Direct3D translation, MCPX audio, controller/input mapping and retail Xbox game execution remain unavailable.


## Stage 4D — protected guest memory, kernel pools and cooperative contexts

Stage 4D audits and strengthens the Stage 4A–4C execution path without replacing the existing CPU, renderer, dashboard, JNI or disc-image modules.

- `GuestMemory` tracks access rights in 4 KiB pages. The XBE loader starts with no access, grants the header read-only access and grants each mapped section the union of its read/write/execute section attributes at page granularity. Page rights are merged for sections that touch the same page; this is a software protection map, not the Xbox MMU.
- `X86Interpreter` instruction cursor fetches use execute-checked `Fetch8/16/32`; guest data operands use read/write-checked memory methods. A readable data/header page cannot be executed, and a read-only page cannot be written by guest instructions.
- `GuestMemory::GrowTo` reserves host backing and page metadata before changing logical sizes so an allocation failure cannot leave the byte array and access map out of sync.
- `GuestMemoryAllocator` provides bounded first-fit allocations for selected kernel pool exports. General pool allocations use at least 16-byte alignment; contiguous allocations are page-aligned. Each allocation is zeroed, marked RW/NX, bounded by configured arena/single-allocation/live-allocation caps, and zeroed on free. Free 4 KiB pages become inaccessible once the whole page is coalesced into free space. Free-list updates are staged before ownership is changed so a host allocation failure does not silently lose the allocation record.
- The limited Stage 4B kernel HLE now supports selected ordinal services for `ExAllocatePool`, `ExAllocatePoolWithTag`, `ExFreePool`, `MmAllocateContiguousMemory` and `MmFreeContiguousMemory`. Pool type/tag policy is not a complete Xbox pool implementation; all supported allocations use the bounded emulator-owned arena. Unsupported kernel exports still fail closed.
- `XbeExecutionSession` allocates its guest stack from the bounded kernel allocator, verifies RW/NX page access, and preserves the most recent CPU state when a guest thread halts. This fixes a Stage 4B session bug where `Cpu()` could return a stale pre-scheduler copy after the only thread terminated.
- `GuestThreadScheduler` stores independent full `CpuState` contexts and supports trusted-emulator registration, cooperative round-robin yield, block/unblock, termination and instruction accounting. It is not yet wired to the Xbox `PsCreateSystemThread` ABI, DPC/APC dispatch, wait objects, timers, or a preemptive Xbox dispatcher.
- Android build version is updated to `0.4.0-stage4d`. Settings exposes a Stage 4D diagnostic for page permissions, RW/NX allocation, free-page revocation and saved-context scheduling.

The Stage 4D host suite includes XBE section protection, interpreter fetch rejection on NX pages, memory allocator bounds/alignment/zeroing/free behavior, single- and multi-thread scheduler transitions, pool HLE dispatch and a protected XBE bootstrap. The suite is a deterministic native diagnostic; it does not run a retail Xbox XBE or prove Android/Helio G70 performance.

## Stage 4E — Xbox kernel dispatcher, guest thread APIs and virtual-memory model

Stage 4E extends the Stage 4D guest-memory and cooperative-context foundation without replacing the existing CPU interpreter, limited ARM64 JIT, renderer, dashboard, JNI, XBE loader or read-only XDVDFS layer.

- `KernelDispatcher` maintains bounded host-side dispatcher metadata keyed by guest object address and mirrors the documented 32-bit `DISPATCHER_HEADER` fields into guest memory. It supports notification events, synchronization events, semaphores and mutants. Object storage must be aligned, writable and non-overlapping; object and waiter counts are capped, and the configured object maximum is enforced across all initializers. Notification events wake all eligible waiters, synchronization events wake one and auto-reset, semaphore releases wake waiters while consuming the released count, and mutants model recursive ownership plus abandoned-owner acquisition.
- `KeInitializeEvent`, `KeInitializeSemaphore`, `KeInitializeMutant`, `KeSetEvent`, `KeResetEvent`, `KeReleaseSemaphore`, `KeReleaseMutant` and `KeWaitForSingleObject` are implemented as a deterministic cooperative single-vCPU subset. Waits with a non-null timeout or alertable/APC behavior return `STATUS_NOT_SUPPORTED`; timed waits, APC delivery, priority boosts, IRQL scheduling rules and the complete Xbox dispatcher ABI are not implemented. Guest KOBJECT/KTHREAD layouts are partial; authoritative ownership, wait queues and scheduler state remain in bounded host metadata.
- `PsCreateSystemThread` creates a guest thread context with a private bounded RW/NX stack, a start routine/context frame, synthetic handle/thread ID outputs and a return trampoline. `PsTerminateSystemThread` records exit status, performs dispatcher rundown (including mutant abandonment), releases the private stack and selects the next runnable context. This is a staged five-argument runtime profile; stdcall cleanup can be configured for 20 or 24 bytes, but only the five documented profile arguments are consumed. It is **not** a universal retail Xbox ABI implementation; other retail/OpenXDK export-map variants and object-attribute conventions need separate compatibility profiles.
- `GuestPaging` is an explicit 32-bit non-PAE page-directory/page-table model with CR3 validation, 4 KiB PTE mappings, user/write checks and optional PSE 4 MiB-page translation. `GuestVirtualAddressAllocator` performs bounded first-fit linear allocation and maps backing frames from the Stage 4D physical guest allocator. Physical and virtual ranges are bounded, with rollback on failed allocations/frees. Teardown stops after a bounded cleanup attempt if mapping metadata is corrupt, rather than retrying indefinitely.
- `CpuState` now stores CR0, CR3, GDTR and IDTR. The interpreter supports selected MOV-to/from-CR0/CR3/CR4 and LGDT/LIDT/SGDT/SIDT forms. CR0.PG activation is deliberately rejected until the interpreter's complete instruction/data memory bus uses the page walker; the page walker is currently an explicit model/API and is not transparent hardware paging.
- `GuestExceptionDispatcher` can deliver pending no-error-code exceptions through present 32-bit interrupt/trap gates to a flat same-CPL code segment. It validates IDT/GDT bounds, gate type, selector and executable target, pushes the modeled return EIP/CS/EFLAGS, clears TF and clears IF for interrupt gates. Vectors with architectural error-code frames are rejected before state changes. TSS stack switching, privilege transitions, task gates, exception error-code frames, page-fault delivery and external interrupt prioritization remain unsupported.
- The Android Settings smoke action checks bounded allocation, CR3/page-walk permission behavior, synchronization-event wait/wake and saved contexts. The comprehensive host Stage 4E suite additionally exercises kernel HLE calls that create a worker thread, block the main thread on an event, wake it from the worker, and terminate/release the worker.

The Stage 4E stabilization suite reports 56 focused checks. GCC 14.2 Release and Clang Release each pass all 20 CTest suites from Stage 2D through Stage 4E. The focused Stage 4E target also passes all 56 checks under AddressSanitizer + UndefinedBehaviorSanitizer. Android SDK/NDK packaging remains a separate CI/device validation gate. It is a deterministic synthetic test—not a retail game. The page-table walker is not connected to every CPU read/write/fetch; the HLE thread profile, dispatcher object mirrors and exception gate delivery are deliberately partial. Android SDK/NDK packaging, Android-native JNI execution, Vulkan/GL surface behavior and physical-device performance are not verified unless separately reported by a device build/test.

## Project configuration

- Package: `com.ogx.mobile`
- App label: `OGX Mobile`
- Minimum Android: API 29 (Android 10)
- Compile SDK: API 37
- Target SDK: API 35
- Native ABI: `arm64-v8a`
- Java language compatibility: 17
- Native code: C++20
- Android Gradle Plugin: 9.4.0
- Gradle: 9.6.1 (pinned and SHA-256 verified; meets AGP 9.4 minimum 9.6.0)
- JDK: 17
- Android NDK: `30.0.16248370` (r30 LTS)
- Android Build Tools: `36.0.0`
- CMake: `3.22.1` (pinned)

## Build APK

Install JDK 17, Android SDK Platform 37, Build-Tools `36.0.0`, NDK `30.0.16248370`, and CMake `3.22.1`. Set `ANDROID_HOME`/`ANDROID_SDK_ROOT` or let Android Studio create the ignored `local.properties` file. The project pins Gradle `9.6.1`; `gradlew` and `gradlew.bat` download that exact distribution and verify its SHA-256 before extracting it. A network connection is required the first time the pinned Gradle distribution is needed.

```sh
chmod +x gradlew
./gradlew --version
./gradlew --no-daemon --max-workers=2 :app:assembleDebug
```

On Windows use `gradlew.bat --version` and `gradlew.bat --no-daemon --max-workers=2 :app:assembleDebug`.

Expected APK: `app/build/outputs/apk/debug/app-debug.apk`. The debug package ID is `com.ogx.mobile.debug`. The APK is ARM64-only (`arm64-v8a`). The checked-in `.github/workflows/main.yml` installs the same SDK/NDK/CMake versions, runs native host regressions, builds the APK, verifies `libogx_native.so` and both SPIR-V shader assets are packaged, and uploads the APK as a workflow artifact.

## Android project preflight

Run the static build-wiring check before opening Android Studio or launching a CI build. It verifies Gradle pinning/checksums, SDK/NDK/CMake configuration, launcher manifest, CMake source paths, shader asset paths and exact Java-to-JNI native method parity.

```sh
python3 ci/validate_android_project.py
```

## Run portable Stage 2D and Stage 3A–4E tests

These tests do not need Android SDK/NDK or a graphics driver. They run the Stage 2D policy suite, CPU regression suites through Stage 3N, the Stage 4A XBE loader suite, the Stage 4B kernel HLE/execution-session suite, and the Stage 4C XDVDFS/image suite:

```sh
cmake -S app/src/main/cpp -B build-stage4e \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage4e --parallel 2
ctest --test-dir build-stage4e --output-on-failure

# Optional: build and run the focused Stage 4E target with ASan + UBSan.
cmake -S app/src/main/cpp -B build-stage4e-sanitize \
  -DOGX_BUILD_HOST_TESTS=ON -DOGX_ENABLE_SANITIZERS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build-stage4e-sanitize --target ogx_stage4e_kernel_dispatcher_paging_tests --parallel 2
ctest --test-dir build-stage4e-sanitize -R ogx_stage4e_kernel_dispatcher_paging --output-on-failure

# Optional: mount and execute the synthetic diagnostic XISO through the host test harness.
./build-stage4e/ogx_stage4c_xdvdfs_tests samples/OGX_DIAGNOSTIC_ONLY.xiso
```

## Physical-device test

1. Install the debug APK.
2. Open Settings → Run Native Graphics Test.
3. Test Auto Detect, Vulkan and OpenGL ES separately.
4. Try DRS Off and DRS On at 520p and 1080p base resolutions.
5. Read FPS, frame duration, current internal resolution and OGX allocation accounting in the live status.
6. Open Settings → Experimental x86-32 CPU Core and run the CPU, extended-integer, string/REP, bit/conditional, x87 precision/exception, Stage 3J/3K JIT, Stage 3L MMX/SSE1, Stage 3M SSE/MXCSR, Stage 3N FXSAVE/FXRSTOR/CR0-CR4/exception-gate, Stage 4A XBE loader, Stage 4B kernel HLE/session, Stage 4C XDVDFS and Stage 4D guest memory/scheduler tests and Stage 4E dispatcher/thread/page-table/exception-delivery tests. In Library, import a supported `.iso` or `.xiso`, open Details and choose **MOUNT / SCAN XISO**. The optional **TRY XBE BOOTSTRAP** action runs only the bounded XBE diagnostic; it is not retail gameplay. The included sample XISO is a diagnostics-only fixture.
7. On arm64-v8a, confirm the Stage 3K report says whether any instructions executed through native JIT or fell back to the interpreter. MMX/SSE instructions, including Stage 3M arithmetic, currently execute through the interpreter. Stage 3N state operations are interpreter-only; Stage 4E adds limited same-CPL delivery for no-error-code exceptions such as #NM/#XM, while full privilege transitions and error-code exception delivery remain unsupported. W^X executable-page allocation may be unavailable on a device; fallback is expected and must remain correct.
8. Repeat pause/resume and surface recreation on at least one Mali and one Adreno device.

A Vulkan loader being present does not prove a working Vulkan renderer can create and present a surface. OpenGL ES is the fallback where supported.

## Build/test honesty

GCC Release, Clang Release, and AddressSanitizer + UndefinedBehaviorSanitizer validation are tracked in the milestone test reports. Android APK compilation is separately verified by `.github/workflows/main.yml`; it is not inferred from host tests. Stage 3J/3K add focused ARM64 JIT suites; Stage 3L adds MMX/SSE1; Stage 3M adds deterministic SSE binary32 arithmetic and MXCSR tests; Stage 3N adds FXSAVE/FXRSTOR serialization and x87/MMX/SSE availability gates; Stage 4A adds bounded XBE parsing/mapping and a synthetic XBE-to-interpreter smoke test; Stage 4B adds a guarded kernel thunk resolver, a subset of HLE services/data exports, and a synthetic XBE-to-interpreter call/return session test; Stage 4C adds read-only ISO/XISO XDVDFS mounting, bounded directory-tree parsing, `default.xbe` lookup/extraction, seekable file-descriptor reads and non-seekable Android document-stream cache fallback; Stage 4D adds page-enforced guest access, bounded kernel memory pools, allocator-backed stacks and cooperative saved CPU contexts; Stage 4E adds bounded dispatcher objects, staged guest thread creation/termination, a non-PAE virtual-memory model and limited same-CPL exception delivery. Stage 3M's focused suite compares 9,898 deterministic randomized finite vectors against host IEEE binary32 results. Stage 3N validates the legacy 512-byte state image, physical abridged FTW, TOP-relative register payload ordering, MXCSR validation and event-queue preservation. Stage 4A tests retail/debug/beta entry-point XOR keys, raw/virtual ranges, zero-fill, section names and permissions metadata, certificate title, image budget, malformed files and interpreter execution from a mapped XBE entry point. Stage 4B tests XBE thunk-table encoding/termination, data-vs-function export classification, guest data-page mapping, synthetic HLE traps, calling convention/stack handling for the implemented service subset, deterministic clock/IRQL operations, unsupported-import fail-closed behavior, bounded stack setup and a synthetic XBE-to-HLE-to-guest return path. Host tests inspect generated AArch64 instruction words but do not execute AArch64 code on this x86-64 host. Android NDK/JNI, W^X executable-memory availability, EGL/OpenGL ES, Vulkan, APK packaging and physical-device behavior have not been validated in this environment; passing host tests does not establish complete x86 or Xbox compatibility.

See `docs/STAGE2D_ADAPTIVE_PERFORMANCE.md`, the Stage 3A–3N design notes, and Stage 4A–4E documentation and test reports under `docs/`. Stage 3N details are documented in `docs/STAGE3N_X87_SIMD_CONTEXT_AND_EVENTS.md` and `docs/STAGE3N_TEST_REPORT.md`; Stage 4A details are in `docs/STAGE4A_XBE_LOADER.md` and `docs/STAGE4A_TEST_REPORT.md`; Stage 4B details are in `docs/STAGE4B_XBOX_KERNEL_HLE.md` and `docs/STAGE4B_TEST_REPORT.md`; Stage 4C details are in `docs/STAGE4C_XDVDFS_ISO_XISO.md` and `docs/STAGE4C_TEST_REPORT.md`; Stage 4D details are in `docs/STAGE4D_GUEST_MEMORY_AND_SCHEDULER.md` and `docs/STAGE4D_TEST_REPORT.md`; Stage 4E details are in `docs/STAGE4E_KERNEL_DISPATCHER_THREAD_VIRTUAL_MEMORY.md` and `docs/STAGE4E_TEST_REPORT.md`.

## Current milestone boundary

The CPU execution engine remains an embeddable interpreter/JIT diagnostic component. Stage 4A loads standalone XBE byte buffers into the existing flat guest-memory window: it validates the fixed 0x178-byte header, section table and section ranges; maps header bytes at BaseAddress; copies raw section payloads to VirtualAddress; leaves VirtualSize-RawSize zero-filled; resolves section names; parses basic certificate title metadata; decodes retail/debug/beta entry-point XOR keys and best-effort kernel-thunk keys; and records section read/write/execute metadata. Stage 4B adds a bounded kernel thunk resolver and an XBE execution-session bootstrap. Its supported function exports are deliberately limited to KeGetCurrentIrql, KeQueryPerformanceCounter, KeQueryPerformanceFrequency, KeQuerySystemTime, KeRaiseIrqlToDpcLevel, KeRaiseIrqlToSynchLevel, KeStallExecutionProcessor, KfRaiseIrql and KfLowerIrql. Its supported data exports are KdDebuggerEnabled, KdDebuggerNotPresent, KeInterruptTime, KeSystemTime, KeTickCount and KeTimeIncrement. Function imports are patched to synthetic trap addresses handled by the interpreter; unsupported functions stop explicitly and known data exports without an implemented representation cause import installation to fail closed. The HLE clock/IRQL behavior is deterministic diagnostic policy, not measured Xbox hardware timing. XbeExecutionSession creates a bounded initial stack and executes instruction-budgeted slices from the XBE entry point, but it does not perform TLS callbacks, full Xbox startup, kernel thread scheduling, paging, IDT/interrupt delivery or device initialization. Stage 4D now enforces section-derived access rights at 4 KiB granularity: instruction byte fetches require execute permission, normal reads require read permission and guest writes require write permission. This is a bounded software protection map, not x86 hardware paging. Stage 4E adds a separate explicit CR3/non-PAE page-directory walker and guest virtual allocator, but the interpreter does not yet route every instruction fetch, stack access or data read/write through it; CR0.PG is therefore gated. Page-fault error-code delivery, TLB behavior and complete segmentation/privilege semantics remain absent. XBE cryptographic signature verification, per-section SHA-1 verification, non-kernel import resolution, NV2A/Direct3D and MCPX audio remain unimplemented. Stage 4C adds read-only XDVDFS access for supported raw ISO/XISO layouts; compressed/split disc containers and optical drive emulation remain unsupported. Android SAF supports read-only ISO/XISO mounting, root directory listing and `default.xbe` extraction. Its XBE bootstrap action executes only a bounded interpreter diagnostic and does not launch a retail game. Stage 4B's synthetic test demonstrates one small XBE calling supported HLE traps and returning to guest code; Stage 4C's synthetic XISO demonstrates file mount/extraction and a tiny XBE HLT marker; Stage 4D tests page permissions, bounded pools, allocator-backed stacks and cooperative saved CPU contexts. Stage 4E tests dispatcher wait/wake, a staged `PsCreateSystemThread` lifecycle, guest virtual allocation/page-table translation and limited same-CPL exception delivery. The Stage 4E stabilization report adds failure-path coverage for invalid thread outputs/start routines, scheduler reuse with no runnable threads, session re-prepare, allocator-exhaustion rollback and error-code exception rejection. The Stage 4E page walker is not yet used by every interpreter memory access; CR0.PG remains gated. The stabilization pass adds explicit rejection of invalid CPL values, unsupported reserved bits in non-PAE 4 MiB PDEs (PSE-36 is not implemented), and exception vectors whose architectural error codes are not yet represented. None of these synthetic tests represents a playable game. Do not label a game playable based on these milestones.


## Stage 4B — Xbox Kernel HLE and XBE execution-session foundation

Stage 4B builds on the Stage 4A XBE parser/mapper without replacing the existing CPU, renderer, dashboard or JNI foundation. `KernelHle` reads the decoded XBE kernel thunk table from mapped guest memory, checks DWORD alignment, validates every slot and the zero terminator against mapped XBE sections, accepts the ordinal encoding `0x80000000 | ordinal` within the configured 1..366 range, and patches function imports to synthetic trap VAs. A bounded 4 KiB guest data page is allocated only when a supported data export is imported; function-only images do not incur that allocation.

The implemented kernel function subset is `KeGetCurrentIrql`, `KeQueryPerformanceCounter`, `KeQueryPerformanceFrequency`, `KeQuerySystemTime`, `KeRaiseIrqlToDpcLevel`, `KeRaiseIrqlToSynchLevel`, `KeStallExecutionProcessor`, `KfRaiseIrql` and `KfLowerIrql`. The implemented data exports are `KdDebuggerEnabled`, `KdDebuggerNotPresent`, `KeInterruptTime`, `KeSystemTime`, `KeTickCount` and `KeTimeIncrement`. Known kernel data ordinals that do not yet have a safe guest representation are classified as data and rejected rather than patched as functions. Other unresolved function ordinals get a trap that reports `UnsupportedKernelCall`; they do not return fabricated success values. The descriptor table records stdcall/fastcall behavior and stack argument cleanup for implemented services.

The HLE clock is a deterministic virtual policy (default 1 MHz performance-counter frequency, 1 ms tick increment and a Unix-epoch-based system-time base expressed in NT 100 ns units). It is not a claim of Xbox hardware timing. IRQL is represented as a small guest CPU field for the supported services; there is not yet a real interrupt controller or scheduler.

`XbeExecutionSession` composes the existing XBE loader, kernel resolver, guest memory and x86 interpreter. It validates the executable entry point, installs thunk handling, reserves a bounded 256 KiB initial stack by default (maximum 1 MiB), initializes CPU EIP/ESP and runs instruction-budgeted slices. The interpreter dispatches a `CALL` that reaches a synthetic kernel trap and resumes at the guest return address after a supported service. This is a synthetic execution bootstrap only: TLS/startup structures, full kernel exports, thread/scheduler services, paging/IDT/interrupt delivery, NV2A/Direct3D, MCPX audio and retail-game startup are not included.

The Android Library action `INSPECT XBE + IMPORTS` reads a separately selected standalone `.xbe` on a worker thread (32 MiB cap), validates and maps it temporarily, attempts kernel thunk installation, and reports imports and supported/unsupported classifications. It does not launch the XBE. A separate Settings diagnostic runs a synthetic XBE execution-session test through JNI. Android SDK/NDK packaging and physical-device execution remain unvalidated in this environment. See `docs/STAGE4B_XBOX_KERNEL_HLE.md` and `docs/STAGE4B_TEST_REPORT.md`.

## Stage 4C — Read-only ISO/XISO and XDVDFS mounting

Stage 4C adds `DiscImage` as a read-only, random-access disc layer. `RandomAccessImage` abstracts bounded random reads; `FileDescriptorImage` uses `fstat`, a seekability check and `pread`, so mounting a multi-gigabyte image does not allocate a buffer proportional to image size. The Android SAF integration passes a borrowed `ParcelFileDescriptor` only while it remains open. If a document provider returns a pipe/non-seekable stream, Java streams the source to a private app-cache file using a fixed 1 MiB buffer, a 16 GiB hard limit and a free-space reserve, then opens that cached file for native random-access reads. Only one cached large image is retained to limit storage use.

The XDVDFS mount checks the leading and trailing `MICROSOFT*XBOX*MEDIA` signatures, reads the root directory sector/size and validates image/partition bounds. It probes the standard descriptor at sector 32, rebuilt XISO at file offset zero and the configured GLOBAL/XGD partition offsets. Directory parsing handles the 14-byte record header, four-byte name alignment, left/right tree indices in four-byte units, the directory attribute bit, case-insensitive path lookup, bounded directory-table allocations, duplicate/cycle rejection, invalid path components and a configurable nesting limit. `ReadFile` reads only the requested file range. The default safety policy caps one directory table at 4 MiB, one directory at 16,384 entries, total traversed entries at 100,000 and nested path depth at 32.

In Android Library, import a user-owned `.iso` or `.xiso`, open Details and choose **MOUNT / SCAN XISO**. The app reports the detected layout, image size, partition/descriptor offsets, root entries and whether root `default.xbe` exists. When found, it reads that XBE under a 32 MiB cap and validates it with Stage 4A. **TRY XBE BOOTSTRAP** loads it into the existing bounded Stage 4B session and executes at most 4,096 interpreter instructions. This action is only an early diagnostic, not game launch.

`samples/OGX_DIAGNOSTIC_ONLY.xiso` is an included synthetic one-megabyte test image generated by `samples/create_diagnostic_xiso.py`. Its `default.xbe` only executes `MOV EAX, 0x004F4758; HLT`; it is deliberately not a game and contains no commercial game content. The Stage 4C host suite also tests malformed descriptors, bad sector ranges, nested paths/depth limits, tree cycles, missing files, non-seekable descriptors, sparse large-image partition probing, file-range clamping and XBE-to-interpreter bootstrap from the image. Read-only mounting does not imply support for compressed/split formats, every optical-disc layout, complete XBE startup, GPU rendering or audio.

See `docs/STAGE4C_XDVDFS_ISO_XISO.md` and `docs/STAGE4C_TEST_REPORT.md`. Android Gradle/NDK packaging and testing on Helio G70 are not yet verified.


## Stage 3G — Canonical x87 Binary80 Register State

Stage 3G adds a 10-byte canonical binary80 image for each physical x87 register while preserving Stage 3F and all earlier renderer/dashboard/CPU modules. At the end of Stage 3G this was a state-representation milestone only; Stage 3H builds on it with deterministic software addition/subtraction. See `docs/STAGE3G_BINARY80_REGISTER_STATE.md` and `docs/STAGE3G_TEST_REPORT.md`.

## Stage 3H — Deterministic Binary80 Add/Subtract

Stage 3H introduces an integer-only binary80 codec/classifier and correctly rounded addition/subtraction paths using a 128-bit intermediate with guard, round and sticky information. x87 `FADD`, `FSUB`, `FSUBR` and corresponding pop forms now use this engine for register and m32/m64 memory operands. The implementation also preserves raw 80-bit payloads through `FLD m80`, `FSTP m80` and x87 register copies instead of routing those payloads through host floating-point values. PC=24/53/64 and RC=nearest/down/up/chop are handled by the software add/sub engine.

This is not a complete software x87 FPU yet: multiply/divide, IEEE32/64 narrowing conversions, transcendental instructions, environment save/restore and complete exception delivery remain outside this milestone. See `docs/STAGE3H_BINARY80_SOFTWARE_ARITHMETIC.md` and `docs/STAGE3H_TEST_REPORT.md`.


## Stage 3I — Deterministic Binary80 Multiply/Divide

Stage 3I extends the Stage 3H integer-only Binary80 core with exact 64×64→128-bit significand multiplication and 67-bit quotient generation for division. Both operations share deterministic guard/round/sticky packing, all four x87 rounding modes and PC=24/53/64. The engine handles signed zero, infinities, quiet/signaling NaNs, unsupported/unnormal encodings, denormal operands, divide-by-zero, overflow, underflow and inexact flags without host floating-point arithmetic in the arithmetic core.

x87 `FMUL`, `FDIV`, `FDIVR`, `FMULP`, `FDIVP` and `FDIVRP` are integrated for D8/DC memory/register forms and DE pop forms; DC register multiply/divide writes `ST(i)`. The existing Stage 3H FADD/FSUB/FSUBR engine and prior modules remain in place. Host `long double` remains a compatibility mirror for selected comparison/conversion paths; binary32/binary64 narrowing stores are not yet fully integer-only. See `docs/STAGE3I_BINARY80_MUL_DIV.md` and `docs/STAGE3I_TEST_REPORT.md`.


## Stage 3J — ARM64 JIT Foundation for Low-Memory Android

Stage 3J adds an optional ARM64 dynamic-recompiler path alongside the existing x86 interpreter. The first translated basic-block subset is intentionally narrow: `NOP`, `MOV r32,imm32`, `ADD EAX,imm32`, `SUB EAX,imm32` and register-only `XOR r32,r32`. The AArch64 emitter writes native instruction words and calls small native helpers to preserve x86 arithmetic flags.

`CpuExecutionEngine` tries a translated block first, then runs the existing interpreter whenever an instruction is outside the JIT subset, the ABI is not AArch64, or executable memory cannot be created. The runtime uses a W^X mapping transition (RW while copying, then RX before execution); it never requests an RWX page. If Android denies executable mappings, it falls back to the interpreter.

The default cache is deliberately bounded for 4 GB devices: at most 16 blocks and 128 KiB of OGX-owned mapped code, with a maximum of 24 guest instructions per block. A single monotonic `GuestMemory` write generation conservatively invalidates every cached block after any guest write. This is safe but may cause unnecessary recompilation; finer executable-page tracking belongs to a later stage.

The Stage 3J host test checks supported decoding, block boundaries, AArch64 instruction encoding, memory-write generation invalidation and interpreter fallback. It does not execute emitted ARM64 code on an x86-64 host. Physical ARM64 validation is required before considering the JIT trusted or measuring any speedup. The CPU engine remains disconnected from XBE/game loading, so Stage 3J does not make Xbox games playable. See `docs/STAGE3J_ARM64_JIT_FOUNDATION.md` and `docs/STAGE3J_TEST_REPORT.md`.

## Stage 3K — Expanded ARM64 JIT Subset for Low-Memory Android

Stage 3K expands the optional ARM64 JIT while preserving the Stage 3J foundation and the interpreter fallback. New translations include register/register MOV; absolute 32-bit `GuestMemory` MOV loads/stores; register/register and selected immediate forms of ADD, SUB, AND, OR and XOR; CMP/TEST; and short/near Jcc/JMP. The immediate groups `81` and `83` are limited to `/0`, `/1`, `/4`, `/5`, `/6` and `/7` with register operands. SIB, base/index, segment-aware, indirect and unsupported forms are declined for interpreter execution.

Absolute guest-memory operations use checked `GuestMemory` helpers. A translated store ends its block and advances the global memory generation; the cache is cleared at the next JIT entry so code is not continued from a stale translated block. Branches also end the current block and are dispatched by the existing execution engine. The default cache remains capped at 16 blocks, 128 KiB of mapped code and 24 guest instructions per block, with W^X executable-page handling and interpreter fallback.

The Stage 3K Android CPU panel includes a dedicated micro-program self-test that reports JIT versus interpreter instruction counts and checks register, branch, memory and HLT state. Host regression results are 12/12 suites with GCC Release, 12/12 with Clang Release, and 12/12 under AddressSanitizer + UndefinedBehaviorSanitizer. The focused Stage 3K suite reports 33 checks passed. Host tests do not execute emitted ARM64 code; Android NDK/APK packaging and physical Helio G70 validation remain outstanding. See `docs/STAGE3K_ARM64_JIT_EXPANSION.md` and `docs/STAGE3K_TEST_REPORT.md`.



## Stage 3L — Pentium III MMX and SSE1 Foundation

Stage 3L extends the existing x86 interpreter without changing the Stage 3J/3K ARM64 JIT. `CpuState` now includes XMM0–XMM7 and initializes MXCSR to `0x1F80`. The MMX subset includes `MOVQ`, `PAND`, `POR`, `PXOR`, packed byte/word/dword add and subtract, packed byte/word/dword equality compares and `EMMS`. MMX register writes update the aliased physical x87 Binary80 image/tag representation; `EMMS` marks all eight x87/MMX register tags empty.

The SSE1 subset includes unaligned `MOVUPS`, aligned `MOVAPS` with a #GP result for misaligned memory operands, scalar `MOVSS` load/store semantics, and packed `ANDPS`, `ORPS` and `XORPS`. Vector loads/stores use checked 16-byte `GuestMemory` accesses. Unsupported encodings, including SSE2-prefixed variants and SSE floating arithmetic, remain explicit interpreter boundaries rather than being approximated. SIMD execution is interpreter-only in this milestone; ARM64 JIT lowering for MMX/SSE is not present.

The Stage 3L Android CPU panel adds a native micro-test for MMX `MOVQ/PXOR/EMMS` and SSE1 `MOVUPS/MOVAPS/XORPS`. The focused host suite covers 53 checks for vector bounds, alignment, scalar MOVSS behavior, MMX/x87 register-image aliasing, packed operations, reset state, explicit unsupported fallbacks and JIT-to-interpreter SIMD fallback. Passing host tests does not verify Android NDK/JNI packaging or physical Helio G70 performance. Stage 3L does not load XBE files or boot Xbox games. See `docs/STAGE3L_PENTIUM3_SIMD_FOUNDATION.md` and `docs/STAGE3L_TEST_REPORT.md`.


## Stage 3M — Deterministic SSE1 Binary32 Arithmetic and MXCSR

Stage 3M extends the Stage 3L interpreter path without changing the Vulkan/OpenGL ES renderers, dashboard library model, x87 Binary80 implementation or Stage 3J/3K ARM64 JIT. It adds SSE1 `ADDPS`/`ADDSS`, `SUBPS`/`SUBSS`, `MULPS`/`MULSS` and `DIVPS`/`DIVSS`. Packed forms operate on all four binary32 lanes; scalar `SS` forms update only the low 32-bit lane and preserve the upper 96 destination bits. Register and checked memory-source forms are supported.

`Binary32.cpp` converts binary32 operands into the established integer-only Binary80 arithmetic core, performs the operation without host floating-point arithmetic, then rounds to binary32. MXCSR rounding control selects nearest-even, down, up or toward-zero. The modeled status bits include invalid, denormal operand, divide-by-zero, overflow, underflow and precision/inexact; flags are sticky. Masked exceptions commit the result. An unmasked exception returns `StepStatus::SimdExceptionPending`, updates sticky flags, and suppresses destination/EIP commit. Guest #XM vector delivery is not implemented yet.

`LDMXCSR` and `STMXCSR` memory forms (`0F AE /2` and `/3`) are supported. The modeled MXCSR writable mask is `0x0000FFBF`; bit 6 (DAZ) and bits 16–31 are rejected as reserved in this Pentium III profile. FTZ (bit 15) is modeled for output subnormals. DAZ input flushing is deliberately not enabled. SSE instructions remain interpreter-only; the ARM64 JIT declines them and the execution engine falls back to the interpreter.

The focused Stage 3M suite covers 44 focused checks/groups plus 9,898 deterministic randomized finite binary32 differential vectors across ADD/SUB/MUL/DIV. It tests rounding controls, signed zero, NaN/infinity, denormals, overflow/underflow, FTZ, MXCSR load/store validation, masked/unmasked exceptions, packed/scalar register forms, checked memory-source forms and JIT fallback. Full regression passes 14/14 with GCC Release, Clang Release and GCC ASan+UBSan. Android Gradle/NDK/JNI build, APK installation, native execution on a Helio G70, and Xbox game boot remain unverified. This milestone does not make games playable. See `docs/STAGE3M_SSE_BINARY32_MXCSR.md` and `docs/STAGE3M_TEST_REPORT.md`.
