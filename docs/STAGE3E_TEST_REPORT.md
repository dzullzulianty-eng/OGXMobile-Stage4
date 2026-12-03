# OGX Mobile — Stage 3E Test Report

## Summary

| Validation | Result |
|---|---:|
| Portable CTest suites (Stage 2D + Stage 3A–3E) | 6/6 passed |
| Stage 3E x87 assertions | 186 passed, 0 failed |
| GCC 14.2 strict-warning build | Passed |
| Clang 17 strict-warning build | Passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | 6/6 suites passed |
| ZIP integrity | Passed |
| Android NDK build / APK install | Not run in this environment |

## Stage 3E coverage

- `FLD`, `FST`, `FSTP` for m32/m64 and `FLD`/`FSTP` for explicit m80 extended values.
- Binary80 memory encoding/decoding and round-trip of exactly representable values.
- Eight-register x87 stack, TOP-relative indexing, tag word, valid/zero/special/empty tags, push/pop and overflow/underflow handling.
- Memory arithmetic `FADD`, `FMUL`, `FSUB`, `FSUBR`, `FDIV`, `FDIVR` with operand-order checks.
- Register `FADD`, pop arithmetic (`FADDP`, `FMULP`, `FSUBRP`) and stack-register copies.
- `FCOM`, `FCOMP`, less/equal/greater/unordered condition states.
- `FLD1`, `FLDZ`, `FCHS`, `FABS`, `FTST`, `FNOP`.
- `FLDCW`, `FNSTCW`, `FNSTSW m16`, `FNSTSW AX`, `FNCLEX` and `FNINIT`.
- Divide-by-zero ZE and unmasked ES status behavior.
- Out-of-range guest-memory operands leave EIP and FPU stack uncommitted.
- JNI guest micro-program source integration for `2.5 + 1.25 = 3.75`.

## Scope caveat

The current FPU stack is quantized to binary80 after architectural writes, but arithmetic uses the host `long double` type as an intermediate. Host `long double` representation differs across x86-64 and ARM64. Tests prove the listed instruction cases only; they do not establish bit-exact Intel x87 arithmetic or compatibility with Xbox game binaries. Exact software floating point, complete exception delivery and Android-device testing remain necessary.
