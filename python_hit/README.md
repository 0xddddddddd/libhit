# libhit

Fast C++20 SIMD hex pattern matching library for Python (powered by the official Python C API, `cp311-abi3`).

- **GitHub**: https://github.com/0xddddddddd/libhit
- **Supported platforms**: Windows (`x86` / `x64` / `ARM64`), Linux (`x86_64` / `aarch64` / `armv7l`) — Python 3.11+ (`abi3`). Other platforms coming later.

## Install

```sh
pip install libhit
```

## Quick Start

```python
import ctypes
import libhit

data = b"\x90" * 32 + b"\xE8\x0B\x00\x00\x00\x48\x85\xC0" + b"\x90" * 256

# 1. Find first match offset (returns int | None)
pos = libhit.search_pattern(data, "E8 ?? ?? ?? ?? 48 85 C0")

# 2. Find Nth match or pass an explicit SIMD mode
pos2 = libhit.search_pattern(data, "E8 ?? ?? ?? ?? 48 85 C0", index=2, mode=libhit.auto)

# 3. Filter callback (when index is None, index defaults to 0; return truthy to stop early)
hits: list[int] = []
libhit.search_pattern(
    data,
    "E8 ?? ?? ?? ?? 48 85 C0",
    filter=lambda offset, nth: (hits.append(offset), False)[1],
)

# 4. Scan a raw readable virtual address range [start, end)
buf = ctypes.create_string_buffer(data, len(data))
start = ctypes.addressof(buf)
found, target_addr = libhit.search_pattern_range(
    start,
    start + len(data),
    "E8 ?? ?? ?? ?? 48 85 C0",
    type=libhit.match_imm,
)

# 5. Parse hex pattern into 16-bit (mask << 8 | value) words
words = libhit.parser_pattern("48 8B ?? 5? ?9 F")

# 6. Resolve values, relative targets, offsets, bytes, or strings (delegates to C++ resolve_result)
assert pos is not None
target = libhit.resolve_relative(data, pos)
opcode = libhit.resolve_value(data, pos, "u8")
raw    = libhit.resolve_bytes(data, pos, 5)
```

## Pattern Format

| Token | Mask | Meaning | Example |
| --- | --- | --- | --- |
| `57` | `0xFF` | Exact byte | `0x57` |
| `A` | `0xFF` | Exact byte (`0x0A`) | `0x0A` |
| `??` / `?` | `0x00` | Full-byte wildcard | `0x00`–`0xFF` |
| `5?` | `0xF0` | High nibble fixed | `0x50`–`0x5F` |
| `?9` | `0x0F` | Low nibble fixed | `0x09`, `0x19`, ..., `0xF9` |

Every pattern must contain at least two exact-byte anchors (`mask == 0xFF`, e.g. `48 8B`, not `??` or `4?`).

## Features

- Zero-copy buffer protocol input (`bytes`, `bytearray`, `memoryview`, `mmap`).
- SIMD tail-safe scanning (no trailing padding required).
- Runtime ISA auto-selection (`auto` / `scalar` / `sse2` / `sse41` / `avx2` / `avx512` / `neon`) with CPU support checks.
- GIL released during scanning and re-acquired only inside Python `filter` callbacks.
- Exception propagation from Python `filter` callbacks.
- Raw address-range scanning via `search_pattern_range(start, end, ...)`.
- Direct bindings for C++ `resolve_result()` helpers.
- Ships with `libhit.pyi` type stubs for IDE autocomplete and static type checking.

## API Overview

| Symbol | Description |
| --- | --- |
| `auto`, `scalar`, `sse2`, `sse41`, `avx2`, `avx512`, `neon` | Mode constants (available per build/ISA) |
| `match_constant`, `match_imm`, `match_address` | Result type constants for `search_pattern_range` |
| `parser_pattern(pattern) -> list[int]` | Parse a hex signature string into 16-bit `(mask << 8 \| value)` words |
| `search_pattern(data, pattern, index=None, mode=auto, filter=None) -> int \| None` | Zero-copy scan over contiguous bytes-like objects |
| `search_pattern_range(start, end, pattern, index=None, offset=0, size=0, type=match_address, filter=None, mode=auto) -> tuple[bool, int \| None]` | Scan a readable half-open raw address range `[start, end)`; returns `(True, value_or_abs_address)` or `(False, None)` |
| `resolve_address(data, pos, offset=0) -> int` | Resolve match offset via C++ `resolve_result(as_address)` |
| `resolve_offset(data, pos, base=0, offset=0) -> int` | Resolve `(pos + offset) - base` via C++ `resolve_result(as_offset)` |
| `resolve_relative(data, pos, offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int` | Resolve a relative jump/call target offset |
| `resolve_value(data, pos, fmt='u32', offset=0) -> int \| float` | Read typed value (`u8`/`i8`/`u16`/`i16`/`u32`/`i32`/`u64`/`i64`/`f32`/`f64` or `B`/`b`/`H`/`h`/`I`/`i`/`Q`/`q`/`f`/`d`) |
| `resolve_bytes(data, pos, length, offset=0) -> bytes` | Read fixed-length bytes |
| `resolve_string(data, pos, offset=0, max_len=0) -> bytes` | Read null-terminated or bounded byte string |
| `resolve_relative_value(data, pos, fmt='u32', offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int \| float` | Resolve relative target and read typed value there |

## Notes

- Zero-copy reads via buffer protocol; because the GIL is released during scans, **do not mutate a scanned buffer (e.g. `bytearray`) concurrently from another thread**.
- Patterns require at least two exact-byte anchors (`mask == 0xFF`). Invalid patterns or patterns with fewer than two exact anchors return `None` / `(False, None)` from `search_pattern*`, and raise `ValueError` from `parser_pattern`.
- Unsupported SIMD mode raises `RuntimeError`; invalid mode, `index`, `offset`, `size`, `type`, `fmt`, `disp_size`, `disp_offset`, `instr_size`, `length`, or `max_len` raises `ValueError`.
- `resolve_*` matches C++ behavior with **no bounds checking**; callers must ensure read ranges are valid (`resolve_string` with `max_len=0` scans until `\0`).
- `search_pattern_range` requires `[start, end)` to be valid, readable memory; post-match reads for `match_constant` / `match_imm` are clipped to `[start, end)`.

## Testing

```sh
python python_hit/test_libhit.py
```
