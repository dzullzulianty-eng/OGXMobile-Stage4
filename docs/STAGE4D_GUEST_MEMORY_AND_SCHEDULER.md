# Stage 4D — Guest Memory Protection, Kernel Pools and Cooperative CPU Contexts

## Goal

Stage 4D hardens the existing Stage 4A–4C XBE-to-interpreter diagnostic path. It does not replace the Vulkan/OpenGL ES renderers, dashboard, JNI bridge, CPU interpreter/JIT, x87/SIMD state, XBE loader, kernel HLE or read-only ISO/XISO layer.

## Guest memory access policy

`GuestMemory` now keeps one access byte per 4 KiB guest page. The access mask has read, write and execute bits. The default policy remains RWX for older stand-alone CPU unit tests; the XBE loader switches a newly mapped image to a strict baseline before returning it:

- Header pages are readable and non-writable/non-executable.
- Each section contributes read plus its XBE writable/executable attributes.
- Access from overlapping 4 KiB portions is combined because this implementation has page-level granularity.
- New memory grown after XBE mapping inherits the no-access default.
- Ordinary reads and writes check the matching access bit.
- Instruction decoding uses `Fetch8`, `Fetch16` and `Fetch32`, which require execute permission.

This is an emulator-owned protection map. It is **not** the Xbox MMU and does not implement page directories, CR3, PTE format, TLB behavior, page-fault delivery, user/supervisor mode, or a complete segmentation model. A cross-page memory operand is accepted only if every page in the range has the required permission.

`GuestMemory::GrowTo` reserves both byte backing and page metadata before changing the visible sizes. This prevents a host allocation failure from leaving the byte vector and page map with different logical extents. The XBE loader uses a narrow `LoaderPatch32` control-plane write to patch validated kernel thunk slots, including slots on guest read-only pages; this does not alter page permissions and is never used for guest CPU stores.

## Kernel guest allocator

`GuestMemoryAllocator` is a bounded first-fit allocator owned by `KernelHle`:

- The arena is page-aligned and placed after the mapped XBE/kernel data area, below the reserved synthetic HLE trap range.
- The default arena budget is 16 MiB, capped by kernel options and available guest virtual-address space.
- One allocation is capped at 4 MiB by default; the live-allocation count is bounded.
- Normal pool allocations use at least 16-byte alignment. The selected contiguous-memory export requests 4 KiB alignment.
- Allocated ranges are granted read/write and never execute permission (RW/NX).
- Allocation and free clear the reserved range. A complete 4 KiB page is revoked to no-access once the whole page is free. Failed bookkeeping paths use the same full-free-page check so a small failed allocation cannot revoke a page still shared by a live allocation.
- Free-list changes are prepared transactionally. A failed host allocation while updating bookkeeping does not silently remove the active ownership record.

The HLE maps selected kernel exports: `ExAllocatePool` (ordinal 14), `ExAllocatePoolWithTag` (15), `ExFreePool` (17), `MmAllocateContiguousMemory` (165) and `MmFreeContiguousMemory` (171). Pool type and tag arguments are accepted for ABI width/stack cleanup but are not yet modeled as separate pool classes or diagnostics. These functions allocate only from the OGX bounded arena; they are not a full Xbox memory manager.

## Execution-session and scheduler changes

`XbeExecutionSession::Prepare` obtains its initial stack from the kernel allocator rather than extending an untyped writable range. It verifies that the stack is fully RW/NX, initializes the CPU and registers the main context with `GuestThreadScheduler`.

The scheduler stores complete `CpuState` values per trusted emulator-registered context and supports:

- A main context and a bounded number of additional contexts.
- Cooperative round-robin `Yield`.
- `BlockCurrent`, `Unblock`, and `TerminateCurrent` state transitions.
- Per-context instruction accounting and snapshots.

The current XBE session still creates only the main context. No guest kernel API can create a new thread yet. The scheduler is **not** the Xbox dispatcher database and does not implement `PsCreateSystemThread`, APC/DPC delivery, waitable dispatcher objects, timers, preemption, quantum accounting or inter-processor synchronization.

A Stage 4B bug was corrected: after the only thread executed `HLT`, `XbeExecutionSession::Cpu()` could return the stale pre-scheduler CPU member instead of the state that had just executed. The session now snapshots the active context after each step, so the halted EIP/register state remains observable.

## Android diagnostics

- The Android build version is `0.4.0-stage4d`.
- Settings exposes **RUN STAGE 4D GUEST MEMORY / SCHEDULER TEST**.
- The JNI test verifies RW/NX allocation, page revocation after free, context switch, register restoration and instruction accounting.
- ISO/XISO import and read-only XDVDFS browsing remain available through the Stage 4C Library workflow.

## Still not implemented

- Xbox hardware paging, CR3/page-directory walks, PTE/PDE bits, TLB and page-fault/exception delivery.
- Full GDT/IDT, privilege transitions, interrupt arbitration and #PF/#GP/#SS delivery.
- Xbox kernel object manager, dispatcher database, events/semaphores/mutexes/timers, APC/DPC and actual `PsCreateSystemThread` ABI.
- TLS setup/callbacks, retail startup block and all required Xbox kernel/XAPI exports.
- Complete MMX/SSE/x87/Pentium III behavior and complete x86 exception/interrupt model.
- NV2A GPU, Direct3D 8 command/shader translation, game rendering, MCPX audio and controller integration.
- Android APK build validation and physical-device testing on Helio G70.

Passing Stage 4D diagnostics demonstrates only the bounded code paths listed here. It does not establish that a retail XBE can boot or that any Xbox game is playable.
