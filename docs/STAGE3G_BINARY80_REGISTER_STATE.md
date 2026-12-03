# Stage 3G — Canonical x87 Binary80 Register Images

## Scope
Stage 3G preserves the Stage 3F project and adds a canonical 10-byte little-endian binary80 image for each physical x87 stack register. The existing host `long double` values remain as a transitional arithmetic mirror. Architectural writes (`FLD`/push, register writes and stack overflow-indefinite writes) synchronize the raw image; `FSTP`/pop clears the vacated slot. `FNINIT` resets both representations through `X87State::Reset`.

## Binary layout
- Bytes 0–7: 64-bit explicit significand, little-endian.
- Bytes 8–9: sign bit in bit 15 and 15-bit biased exponent, little-endian.
- Example: +1.0 is significand `0x8000000000000000`, sign/exponent `0x3FFF` (bytes `00 00 00 00 00 00 00 80 FF 3F`).

## Important limitation
This is a canonical register-state representation, **not yet a software binary80 arithmetic engine**. Arithmetic, comparison and exception generation still use host `long double` and Stage 3F behavior. Results can therefore differ across ABIs/hosts, and this stage must not be described as bit-exact x87. The raw image is synchronized from the current host result and does not restore precision lost by host arithmetic.

## Next correctness work
Implement integer-significand/exponent arithmetic (including guard/round/sticky bits), exact binary80 classification and NaN payload handling, then differential-test against an independent x87 reference. Only after that should the interpreter switch arithmetic to the software engine.
