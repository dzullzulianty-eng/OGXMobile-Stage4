# OGX Mobile diagnostic sample

`OGX_DIAGNOSTIC_ONLY.xiso` is a synthetic 1 MiB XDVDFS/XISO test image for Stage 4C. Its `default.xbe` runs only `MOV EAX, 0x004F4758; HLT`.

This is **not a game**, does not contain commercial game data and does not demonstrate retail gameplay. It exists to validate the Android file picker, ISO/XISO mount, XDVDFS directory parsing, XBE extraction and bounded interpreter diagnostic.

Regenerate it with:

```sh
python3 create_diagnostic_xiso.py
```
