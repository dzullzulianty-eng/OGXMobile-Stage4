# Stage 4E — Xbox kernel dispatcher, staged thread APIs and virtual-memory model

## Purpose

Stage 4E extends the Stage 4D memory-protection and cooperative CPU-context foundation. It does not replace the Android shell, Vulkan/OpenGL ES renderers, JNI bridge, x86 interpreter/JIT work, XBE loader, or read-only ISO/XISO XDVDFS layer.

The goal is to make a synthetic XBE execution session exercise real emulator-side kernel state transitions: initialize synchronization objects, block a guest thread, signal it from another guest thread, create and terminate guest thread contexts, translate guest linear addresses through an explicit x86 page-table model, and deliver a limited same-CPL exception through an IDT gate.

## 1. Dispatcher objects

`KernelDispatcher` maintains bounded host metadata keyed by guest object address and mirrors the legacy 32-bit `DISPATCHER_HEADER` prefix into guest memory. The object types implemented are:

- Notification event: remains signaled and wakes all queued eligible waiters.
- Synchronization event: wakes one waiter and auto-resets when a waiter consumes the signal; otherwise remains signaled until consumed/reset.
- Semaphore: tracks a count and limit; release wakes waiters while decrementing the count for each successful handoff.
- Mutant: supports one owner, recursive acquisition by that owner, explicit release, and abandoned-owner handoff when a thread exits while owning it.

Guest object storage must be DWORD-aligned, readable/writable, inside guest memory, and must not overlap an already initialized object. Object and waiter counts have explicit caps, and the configured object cap is enforced on all event/semaphore/mutant initializers. The implementation mirrors the header and a partial mutant extension, but ownership, recursion, wait queues and scheduler links remain in host-side emulator metadata. This is not a complete binary-compatible `KOBJECT`, `KSEMAPHORE`, `KEVENT` or `KMUTANT` implementation; in particular, an authentic `KTHREAD` owner pointer and kernel list topology are not yet represented.

Supported HLE ordinals include `KeInitializeEvent` (108), `KeInitializeMutant` (110), `KeInitializeSemaphore` (112), `KeReleaseMutant` (131), `KeReleaseSemaphore` (132), `KeResetEvent` (138), `KeSetEvent` (145) and `KeWaitForSingleObject` (159). Export ordinal declarations follow the OpenXDK Xbox kernel export map, while calling-convention details are still validated service by service rather than assumed for every kernel export.

`KeWaitForSingleObject` currently implements only a cooperative, non-alertable wait with a null timeout. For the `Wait` flag on `KeSetEvent`, `KeReleaseSemaphore` and `KeReleaseMutant`, `TRUE` suppresses an intermediate scheduler switch before the paired wait and `FALSE` permits a switch; this behavior is tested. Finite/relative timeout conversion, APC delivery, alertable waits, wait-all/multiple-object waits, priority boosts, DPC scheduling, IRQL restrictions and external interrupt interaction are not implemented. Unsupported combinations report `STATUS_NOT_SUPPORTED` rather than fabricating a successful wait.

## 2. Guest thread API profile

The staged HLE path implements:

- `PsCreateSystemThread` (ordinal 254): validates output pointers and an executable start routine; allocates a bounded per-thread RW/NX stack; creates a saved CPU context; places StartContext and a synthetic return trampoline on the guest stack; registers the thread with the cooperative scheduler; and writes a synthetic handle/thread ID.
- `PsTerminateSystemThread` (ordinal 258): stores the guest exit status, performs dispatcher rundown, releases the thread's private stack and lets the scheduler select another runnable context.
- Returning from a created thread reaches the synthetic trampoline and follows the same termination cleanup path.

The implementation currently selects a five-argument runtime profile. The configured stdcall cleanup may be 20 or 24 bytes, but only the five profile arguments are consumed. Xbox runtime/export-map variants disagree in public sources about the decorated stack byte count and exact parameter profile; this implementation therefore does not claim universal retail ABI compatibility. Object attributes, initial thread state, full kernel handle tables, thread priorities, suspend/resume, APCs, TLS, DPCs and preemptive time slicing remain incomplete.

The scheduler remains deterministic and single-vCPU/cooperative. It saves a full `CpuState` per guest thread and transitions runnable/blocked/terminated contexts. Terminated slots are reusable without reallocating the context vector; if no runnable thread remains, the first newly registered thread becomes current. A blocked thread resumes with the dispatcher result in EAX. This is a compatibility foundation, not a complete Xbox dispatcher scheduler.

## 3. Virtual address and page-table model

`GuestPaging` models 32-bit non-PAE page directories and page tables using 4 KiB pages. It validates CR3 against an address space created by the emulator, creates PDE/PTE mappings, checks present/write/user permissions, validates CPL as 0..3, and optionally translates 4 MiB pages when PSE is enabled in the context. Reserved 4 MiB PDE bits are rejected because PSE-36 is not implemented.

`GuestVirtualAddressAllocator` reserves a bounded guest linear range and performs first-fit allocations. Each allocation obtains backing guest physical frames from the Stage 4D `GuestMemoryAllocator`, maps those frames through `GuestPaging`, and records access permissions. Allocation and free paths attempt rollback on partial failure; physical frees are batched so page metadata and free-list updates remain consistent.

`CpuState` now stores CR0, CR3, GDTR and IDTR. The interpreter supports a limited 32-bit subset of MOV to/from CR0/CR3/CR4 and LGDT/LIDT/SGDT/SIDT. The `GuestPaging` walker is currently an explicit model/API, not yet the transparent memory translation path used by every instruction fetch, stack access and data load/store. CR0.PG activation is deliberately rejected by the interpreter until the CPU memory bus is routed through page translation and page-fault semantics are implemented. No TLB, PAE, PSE-36, global pages, accessed/dirty-bit policy, page-fault error code or CR2 integration is claimed.

## 4. GDT/IDT and exception delivery

`GuestExceptionDispatcher` supports pending no-error-code exceptions delivered through a present 32-bit interrupt gate (type 0xE) or trap gate (type 0xF). It validates IDT/GDT bounds, gate selector and descriptor, flat code-segment base, executable target address and same-CPL delivery. It pushes the modeled return EIP, CS and EFLAGS, clears TF, clears IF for interrupt gates, and records the delivered vector.

It does not implement privilege transitions, TSS stack switching, task gates, error-code frames, segment privilege/type corner cases, external interrupt arbitration, interrupt controller state or full x86 exception priority. Vectors whose architectural delivery requires an error code (including #DF, #TS, #NP, #SS, #GP, #PF and #AC) are rejected before any guest stack/CPU mutation until error-code state is represented. The CPU's pending #NM/#XM delivery path can use this dispatcher, but this is not an IDT-complete x86 core.

## 5. Android integration and diagnostics

The Android Settings panel exposes a native Stage 4E smoke test for bounded allocator setup, CR3/page translation and permission checks, synchronization-event wait/wake and saved guest-thread context. The host suite exercises a broader HLE integration path, including `PsCreateSystemThread`, worker startup, `KeSetEvent`, blocked-main wake, `PsTerminateSystemThread`, exit status and private-stack cleanup.

The UI and build version identify Stage 4E. The previous Stage 4D self-test remains available as a historical test. The renderer and import/library flow are preserved.

## 6. Explicit limits

Stage 4E does not make retail Xbox games playable. The following remain necessary:

- transparently route all CPU guest memory accesses through paging and deliver page faults;
- complete x86 descriptor/segment/privilege/interrupt semantics;
- expand the Xbox kernel ABI, thread object layouts, wait/time/APC/DPC/priority behavior, TLS and startup;
- complete the Pentium III instruction and CPU-system coverage required by real XBE code;
- integrate XISO/XDVDFS file I/O with the full kernel object model;
- emulate NV2A command processing and translate Xbox Direct3D 8 to Vulkan/OpenGL ES;
- emulate MCPX audio and Xbox controller/input semantics;
- build and validate the Android APK, then measure correctness, memory, thermal behavior and performance on physical devices including Helio G70.

The included XISO remains diagnostic-only. Synthetic tests validate interfaces and state transitions; they do not establish commercial-game compatibility or playable performance.
