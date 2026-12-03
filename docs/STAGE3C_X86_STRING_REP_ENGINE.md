# OGX Mobile — Stage 3C: x86 String Instructions and REP Engine

## Scope

Stage 3C extends the exact Stage 3B tree. It preserves the dashboard, file library, JNI bridge, Vulkan/OpenGL ES renderer implementations, Stage 2D adaptive rendering code, GuestMemory, Stage 3A interpreter core and Stage 3B integer instruction support. The CPU change is localized to prefix decoding and the string instruction path, plus a new test suite and JNI diagnostic.

## Implemented opcodes

| Opcode | Instruction | Operand sizes |
|---|---|---|
| A4/A5 | MOVSB/MOVSW/MOVSD | 8/16/32 bit |
| A6/A7 | CMPSB/CMPSW/CMPSD | 8/16/32 bit |
| AA/AB | STOSB/STOSW/STOSD | 8/16/32 bit |
| AC/AD | LODSB/LODSW/LODSD | 8/16/32 bit |
| AE/AF | SCASB/SCASW/SCASD | 8/16/32 bit |

The low opcode bit chooses byte versus the current operand size. Operand-size override `66` selects 16-bit word operations; otherwise the default is 32-bit doubleword operations.

## REP behavior

- `F3` is modeled as REP/REPE. `F2` is modeled as REPNE.
- For MOVS/STOS/LODS, both prefix forms repeat until ECX becomes zero.
- For CMPS/SCAS, the first iteration runs whenever ECX is nonzero. F3 continues while ZF=1; F2 continues while ZF=0. ECX is decremented after each completed iteration.
- With ECX=0, the instruction performs no data access and advances EIP past the instruction.
- Without a repeat prefix, exactly one element is processed and ECX is not changed.

## Addressing and flags

- Source string addresses use `DS:ESI` unless a source segment override is present.
- Destination string addresses always use `ES:EDI`; a segment override does not replace ES for the destination.
- `DF=0` increments ESI/EDI by the element size. `DF=1` decrements them. Index arithmetic wraps as 32-bit arithmetic.
- CMPS computes source minus destination. SCAS computes accumulator minus destination, updating the arithmetic flags through the existing subtraction helper.
- MOVS/STOS/LODS leave arithmetic flags unchanged.
- Segment limits, segment bases, 32-bit linear-address overflow and GuestMemory bounds are checked before an iteration commits architectural state.

## Faults and execution quantum

Each individual iteration is transactional with respect to CPU registers and flags. If an element access faults, the failing iteration does not update ESI, EDI, ECX, accumulator or flags. Previously completed iterations of a REP sequence remain committed. EIP remains at the prefix byte so architectural restart semantics are preserved by the current simplified model.

A REP sequence is processed in chunks of at most 1024 completed iterations per `Step()` call. If ECX and the compare condition indicate more work, `Step()` returns `Executed` with EIP still at the instruction start. The caller must step the same EIP again. This is a cooperative quantum; it is not an interrupt implementation and does not yet dispatch pending Xbox interrupts.

## Explicit limitations

- 16-bit address-size override (`67`) remains unsupported; string indexing is 32-bit ESI/EDI and REP count is ECX.
- LOCK-prefixed string instructions are rejected.
- F2/F3 on non-string instructions is reported as unsupported by this subset.
- Exact segment descriptor privilege/type checks, page tables/TLB, precise x86 exception delivery, interrupt dispatch and Pentium III timing are not implemented.
- This is not full x86/Pentium III compatibility and does not load or execute XBE files or commercial Xbox games.

## Portable tests

```sh
cmake -S app/src/main/cpp -B build-stage3c \
  -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage3c --parallel
ctest --test-dir build-stage3c --output-on-failure
```

Stage 3C tests cover byte/word/dword MOVS, STOS and LODS; REP MOVS with zero count and operand-size override; repeated STOS/LODS; DF decrement; source segment override with ES destination; REPE/REPNE CMPS and SCAS termination across byte/word/dword operands; partial progress on a later memory fault; and the 1024-iteration cooperative yield.
