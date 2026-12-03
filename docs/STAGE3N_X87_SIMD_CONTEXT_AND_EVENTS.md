# Stage 3N — x87/SIMD Context, CR0/CR4 Gates, and Deferred Exceptions

## Goal

Stage 3N adds a deterministic legacy 32-bit x86 floating-point/SIMD context image and improves the instruction-availability rules around x87, MMX, and the implemented SSE1 subset. It is an additive CPU-interpreter milestone. It does not replace Stage 3A–3M, the bounded ARM64 JIT, the Android dashboard, JNI bridge, Vulkan renderer, or OpenGL ES renderer.

The implementation is intentionally limited to the current Xbox-oriented 32-bit guest profile. It is not a complete Pentium III core and it is not yet connected to an Xbox XBE loader or kernel.

## Files introduced or extended

- `app/src/main/cpp/emulator/cpu/x86/FxState.h/.cpp`: state-image serialization and transactional restore.
- `CpuState.h`: XMM state, CR0.EM/MP/TS modeling, CR4 SIMD bits, and deferred guest exception metadata.
- `X86Interpreter.cpp`: FXSAVE/FXRSTOR, CR4 register access, CR0 availability gates, and precise #NM/#XM latching.
- `tests/stage3n_fxsave_test.cpp`: focused state-image and exception-gating tests.
- `native_bridge.cpp`, `NativeBridge.java`, `MainActivity.java`: JNI diagnostic entry point and dashboard self-test.

## Legacy 32-bit FXSAVE image

The Stage 3N profile models the 512-byte legacy, non-64-bit FXSAVE/FXRSTOR memory image and requires 16-byte alignment.

| Offset | Size | Contents |
|---:|---:|---|
| 0 | 2 | x87 control word (FCW) |
| 2 | 2 | x87 status word (FSW), including TOP |
| 4 | 1 | x87 abridged tag word (FTW) |
| 5 | 1 | Reserved |
| 6 | 2 | x87 opcode (FOP, low 11 bits) |
| 8 | 4 | x87 instruction offset (FIP) |
| 12 | 2 | x87 code selector (FCS) |
| 14 | 2 | Reserved |
| 16 | 4 | x87 data offset (FDP) |
| 20 | 2 | x87 data selector (FDS) |
| 22 | 2 | Reserved |
| 24 | 4 | MXCSR |
| 28 | 4 | MXCSR_MASK |
| 32 | 128 | ST0–ST7, 16-byte slots with 10 significant Binary80 bytes each |
| 160 | 128 | XMM0–XMM7, 16 bytes each |
| 288 | 176 | Processor-reserved region, written as zero by this implementation |
| 464 | 48 | Software-reserved region, not written by FXSAVE |

`SaveFxState` creates a deterministic scratch image, but the interpreter commits only bytes 0–463 to guest memory. Bytes 464–511 remain unchanged. `FXRSTOR` reads the full 512-byte region and ignores the software-reserved tail.

### x87 register ordering

- The abridged FTW uses **physical R0–R7 order**. A set bit means the register is non-empty.
- The eight data slots use **logical ST0–ST7 order**. Logical ST0 maps to physical R[TOP], with subsequent slots wrapping modulo eight.
- `FXRSTOR` reconstructs the full internal x87 tag classification (valid, zero, special, empty) by combining the abridged FTW with the restored 80-bit value images.
- The host `long double` fields are compatibility mirrors only. The 10-byte Binary80 images remain authoritative.

### MXCSR validation and restore atomicity

The Stage 3N profile advertises `MXCSR_MASK = 0x0000FFBF` (DAZ is not advertised). `FXRSTOR` validates reserved MXCSR bits before changing any architectural CPU state. An invalid MXCSR image reports #GP and leaves x87, XMM, and MXCSR unchanged.

After restoring the x87 status and control words, the implementation reconstructs its internal pending-unmasked-exception summary from the FSW ES bit and the combination of exception flags and masks. The external CPU event queue is not part of the FXSAVE image and is deliberately preserved across `FXRSTOR`.

## CR0 and CR4 availability rules

Stage 3N models only the control bits needed for the current FPU/SIMD subset:

- CR0.EM (`cr0Em`)
- CR0.MP (`cr0Mp`)
- CR0.TS (`cr0Ts`)
- CR4.OSFXSR (bit 9)
- CR4.OSXMMEXCPT (bit 10)

The CR0 bits are state fields used by the interpreter; guest `MOV CR0`, full CR0 read/write behavior, and all other CR0 bits are not implemented yet. `MOV CR4` is implemented only for register-form access at CPL0 and only accepts the two modeled SIMD bits. This is deliberately not presented as full Pentium III CR4 support.

| Operation | Stage 3N gate/behavior |
|---|---|
| x87 floating-point instruction | #NM when CR0.EM=1 or CR0.TS=1 |
| MMX instruction / EMMS | #UD when CR0.EM=1; #NM when CR0.TS=1 (with EM clear) |
| Implemented legacy SSE instruction | #UD when CR0.EM=1 or CR4.OSFXSR=0; #NM when CR0.TS=1 (with EM clear) |
| LDMXCSR / STMXCSR | Require CR4.OSFXSR=1; apply the SSE CR0.EM/TS rules |
| FXSAVE / FXRSTOR | #NM when CR0.EM=1 or CR0.TS=1; require 16-byte alignment; do not require OSFXSR in this profile |
| FWAIT | #NM only when CR0.MP=1, CR0.TS=1, and CR0.EM=0; otherwise it proceeds to the modeled x87 pending-exception check |

CR4.OSXMMEXCPT is independent of CR4.OSFXSR in the model. For an unmasked SIMD floating-point exception, the implemented SSE arithmetic subset latches vector 19 (#XM) when OSXMMEXCPT=1; with OSXMMEXCPT=0 it reports #UD, consistent with the selected Pentium III/SSE exception model.

### Implementation-dependent FXSAVE choice

Intel documents XMM/MXCSR save/restore behavior with OSFXSR clear as implementation-dependent. To make save-state behavior deterministic, Stage 3N always serializes and restores the XMM and MXCSR slots, even when OSFXSR is clear. OSFXSR still gates the implemented SSE instructions and LDMXCSR/STMXCSR. This is an explicit emulator policy, not a claim that every physical processor behaves identically.

## Deferred exception model

- #NM is latched as vector 7.
- #XM is latched as vector 19.
- The faulting instruction's EIP remains unchanged when an event is queued.
- A pending event blocks later interpreter steps so guest instructions cannot run through an undelivered exception.
- The queue is core/interrupt metadata and is not serialized in FXSAVE/FXRSTOR.

The guest IDT/GDT exception-delivery path does not yet exist. Therefore these events can be detected and held precisely, but the guest exception handler cannot run yet. This is a CPU foundation, not completed exception delivery.

## Validation and limitations

The host regression suite validates the image format, alignment, FTW/TOP ordering, x87 pointer fields, XMM/MXCSR round-trip, transactional MXCSR rejection, CPU event queue preservation, CR0/CR4 gating, MP/TS FWAIT behavior, and deferred #NM/#XM latching.

Still outside Stage 3N:

- full CR0/CR4 instruction and reserved-bit semantics;
- CPUID feature enumeration and FXSR/SSE capability discovery;
- guest IDT/GDT exception delivery and interrupt arbitration;
- complete Pentium III instruction coverage;
- full segmentation and paging;
- SIMD execution in the ARM64 JIT (implemented SIMD remains interpreter-only);
- XBE loader, Xbox kernel/HAL services, Xbox filesystem, NV2A GPU/Direct3D translation, MCPX audio;
- Android NDK build and physical-device validation.

## Architectural reference

Implementation choices were checked against Intel's *64 and IA-32 Architectures Software Developer's Manual*, especially Volume 3A, Chapter 2 (CR0.EM/MP/TS and x87 WAIT/FWAIT behavior), and the FXSAVE/FXRSTOR instruction descriptions in the instruction-reference volume. The manual explicitly distinguishes x87, MMX, SSE, and FWAIT availability rules; Stage 3N tests those distinctions rather than applying one generic gate to all instruction families.
