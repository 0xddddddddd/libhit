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
import libhit

data = b"\x90" * 32 + b"\xE8\xFB\x00\x00\x00\x48\x85\xC0" + b"\x90" * 256

# 1. find first match offset (returns int or None)
pos = libhit.find(data, "E8 ?? ?? ?? ?? 48 85 C0")

# 2. pre-compile a pattern for repeated scans
pat = libhit.compile("E8 ?? ?? ?? ?? 48 85 C0")
pos = libhit.find(data, pat, mode=libhit.auto)

# 3. find all matches (GIL released)
all_hits = libhit.find_all(data, pat)

# 4. filter callback: return True to stop early
def on_hit(offset, nth):
    return nth == 1

pos = libhit.find(data, pat, index=0, filter=on_hit)

# 5. resolve relative call/jmp target, scalar values, bytes, or strings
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

## API Overview

| Symbol | Description |
| --- | --- |
| `auto`, `scalar`, `sse2`, `sse41`, `avx2`, `avx512`, `neon` | Mode constants (available per build/ISA) |
| `best_mode() -> int` | Best supported SIMD mode for the current CPU |
| `cpu_ok(mode) -> bool` | Whether the current CPU supports `mode` |
| `compile(pattern) -> pattern` | Pre-parse a hex signature string (supports `len(pat)`) |
| `find(data, pattern, index=1, mode=auto, filter=None) -> int \| None` | Zero-copy scan over `bytes` / `bytearray` / `memoryview` / `mmap` |
| `find_all(data, pattern, mode=auto) -> list[int]` | Collect all matching offsets (GIL released) |
| `resolve_address(data, pos, offset=0) -> int` | Bounds-checked offset calculation |
| `resolve_relative(data, pos, offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int` | Relative jump/call target offset |
| `resolve_value(data, pos, fmt='u32', offset=0) -> int \| float` | Read typed value (`u8`/`i8`/`u16`/`i16`/`u32`/`i32`/`u64`/`i64`/`f32`/`f64`) |
| `resolve_bytes(data, pos, length, offset=0) -> bytes` | Read fixed-length slice |
| `resolve_string(data, pos, offset=0, max_len=0) -> bytes` | Read null-terminated or bounded byte string |
| `resolve_relative_value(data, pos, fmt='u32', ...) -> int \| float` | Resolve relative target and read typed value there |

## Notes

- Zero-copy reads via buffer protocol; **the caller must ensure the scan region is valid, readable, and not freed/resized during the call.**
- SIMD only scans the safe prefix; `scalar` handles the tail window (no trailing padding required).
- On Windows MSVC builds, SEH faults during scan raise `RuntimeError`.
- Unsupported ISA raises `RuntimeError`; out-of-bounds `resolve_*` raises `IndexError`; invalid patterns or patterns with fewer than two exact anchors raise `ValueError`.
