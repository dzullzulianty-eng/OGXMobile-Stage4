# Stage 4E stabilization test report

## Scope

This report covers a stability/failure-path pass on the supplied `OGXMobile-Stage4E.zip`. No new Xbox hardware feature milestone was added. The work focused on correctness of dispatcher limits, HLE call contracts, thread lifecycle, guest virtual memory teardown, XBE session ownership and fail-closed exception/page-walk behavior.

## Focused test

Target: `ogx_stage4e_kernel_dispatcher_paging_tests`

Latest focused result (GCC Release, Clang 17 Release, AddressSanitizer + UndefinedBehaviorSanitizer):

```text
PASS | Stage 4E 56 checks: dispatcher events/semaphores/mutants, wait/wake, CR3/page-table walk, virtual VA allocator, LGDT/LIDT, IDT exception delivery and PsCreateSystemThread lifecycle.
```

Coverage includes the earlier Stage 4E checks plus:

- enforced maximum dispatcher object count;
- guest semaphore header `SignalState` mirror after an immediate successful wait;
- `KeSetEvent`, `KeReleaseSemaphore` and `KeReleaseMutant` `Wait` argument behavior: `TRUE` suppresses the intermediate scheduler switch, `FALSE` allows it;
- bounded guest virtual allocator teardown when a PTE has been externally removed;
- scheduler slot reuse after a thread terminates, including the case where no runnable thread remains and a newly registered context must become current;
- explicit scheduler reset and session reset behavior;
- rejection of invalid CPL values and unsupported/reserved bits in non-PAE 4 MiB PDEs where PSE-36 is not modeled;
- rejection of exception vectors that architecturally push an error code until the CPU state and delivery frame support those codes;
- `PsCreateSystemThread` rejection of a non-executable start routine and overlapping output pointers without creating an orphan thread or publishing partial output;
- `XbeExecutionSession::Prepare` rollback when page-directory allocation exhausts the bounded kernel pool;
- safe session re-prepare after an invalid image, clearing old kernel references and scheduler contexts;
- `KernelHle::Install` leaves original XBE thunk slots unchanged if bounded allocator setup fails;
- XISO sample mount/extraction/bootstrap smoke test remains successful.

## Defects fixed

1. `KernelDispatcher::maximumObjects_` was configured but not enforced by event/semaphore/mutant initialization. All object creation paths now enforce the configured cap.
2. HLE `Wait` flag handling was inverted. The implementation now treats `TRUE` as an immediate paired-wait hint that suppresses an intermediate context switch, while `FALSE` permits the cooperative scheduler to switch. This matches the documented kernel API contract for the corresponding event/semaphore/mutant release APIs.
3. `GuestVirtualAddressAllocator` teardown could retry indefinitely if a tracked mapping had disappeared. Teardown is now bounded and only frees backing frames after tracked mappings are removed or confirmed absent.
4. Scheduler slot reuse did not select a recycled thread when all earlier threads had terminated. The reused context is now selected when no current runnable context exists.
5. `PsCreateSystemThread` did not validate its output locations/start routine before resource allocation and could leave partial output state on a late write failure. It now checks output memory, rejects overlapping slots, requires an executable start routine, tracks the stack before publication and rolls back thread/output state on failure.
6. Kernel import installation could patch thunk slots before all HLE resources were available. Installation is now ordered transactionally and restores original thunk contents after a partial patch or data-export synchronization failure. Allocation failures during dispatcher/import-table setup are reported as bounded install failures.
7. Failed `XbeExecutionSession::Prepare` could keep its main stack allocation; re-preparing after replacing an image could leave stale kernel pointers to the previous `GuestMemory`. Explicit kernel/scheduler reset, session teardown and rollback on failed page-directory/virtual allocator setup now clear these states.
8. Page walker accepted invalid CPL values as supervisor mode and ignored reserved bits in large-page PDEs even though PSE-36 is not implemented. Both conditions now fail closed.
9. Exception delivery could form a three-dword frame for vectors whose architectural delivery requires an error code. Such vectors are now rejected with `UnsupportedErrorCode` before changing guest CPU/stack state.
10. MainActivity background document reads now check cancellation and route UI completion through an activity-liveness guard; the worker is stopped on activity destruction.

## Full regression

GCC Release: **20/20 CTest suites passed** after the final source changes, covering Stage 2D, Stage 3A–3N and Stage 4A–4E.

Clang 17 Release: focused Stage 4E target built with `-Wall -Wextra -Wpedantic -Werror` and passed all **56 checks**. A full Clang rebuild of all historical targets is not claimed.

AddressSanitizer + UndefinedBehaviorSanitizer: focused Stage 4E target passed all **56 checks** with leak detection and halt-on-error enabled. An ASan/UBSan full 20-suite run is not claimed.

The diagnostic sample `samples/OGX_DIAGNOSTIC_ONLY.xiso` still passes the XDVDFS/XBE smoke test: mount → extract `default.xbe` → bounded interpreter diagnostic → `HLT` with `EAX=0x004F4758`. It is not a game.

## Android/device validation boundary

The source tree and JNI declarations are retained, but an APK was not built in this environment because Android SDK/NDK and a working Gradle distribution are unavailable. No physical-device validation has been performed. JNI packaging, Android lifecycle behavior, Vulkan/OpenGL ES surfaces, W^X memory availability, actual RAM use, thermal behavior and performance on Helio G70 remain unverified.

The guest page-table walker is still an explicit model and is not routed through every CPU instruction fetch, stack access and data load/store; CR0.PG remains gated. Exception delivery is limited to same-CPL flat 32-bit gates for no-error-code exceptions. The `PsCreateSystemThread` profile remains a staged five-argument compatibility profile, not universal retail Xbox ABI support. Dispatcher objects mirror only a partial guest layout. These boundaries are intentional and are not reported as complete Xbox kernel behavior.

No finite test suite can prove the absence of all bugs. The results above mean the named tests and failure paths passed in the listed host environments; retail-game correctness and Android hardware behavior still require separate validation.
