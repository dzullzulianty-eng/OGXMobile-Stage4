# Stage 3H Test Report

## Results

| Validation | Result |
|---|---:|
| GCC 14.2 Release, Stage 2D + Stage 3A–3H | 9/9 passed |
| Clang 17 Release, Stage 2D + Stage 3A–3H | 9/9 passed |
| AddressSanitizer + UndefinedBehaviorSanitizer, Stage 2D + Stage 3A–3H | 9/9 passed |
| Stage 3H focused cases | 33 checks |
| Development-only host differential add/sub check | 200,000 randomized pairs matched |

## Focus areas

- Exact 10-byte little-endian representation and classification of normal, zero, denormal, pseudo-denormal, infinity, NaN, unnormal and unsupported values.
- Addition/subtraction with carry, cancellation, opposite signs, signed zero and subnormal operands.
- Guard/round/sticky rounding, PC=24/53/64 and all four RC modes.
- Invalid, denormal, inexact, underflow and overflow result reporting.
- x86 interpreter execution of register `FADD` through the integrated software binary80 path.
- Byte-exact `FLD m80` followed by `FSTP m80` preservation of all significand bits.
- Regression coverage for all previous Stage 2D and Stage 3A–3G tests.

## Not verified

No Android NDK/Gradle APK build, install or device run was performed. The results above validate the portable host targets only and do not imply complete x86 or Original Xbox compatibility.
