from collections.abc import Callable
import sys
from typing import Literal, TypeAlias

if sys.version_info >= (3, 12):
    from collections.abc import Buffer as BufferLike
else:
    import mmap

    BufferLike: TypeAlias = bytes | bytearray | memoryview | mmap.mmap

ValueFmt: TypeAlias = Literal[
    "u8", "i8",
    "u16", "i16",
    "u32", "i32",
    "u64", "i64",
    "f32", "f64",
    "B", "b",
    "H", "h",
    "I", "i",
    "Q", "q",
    "f", "d",
]
FilterFunc: TypeAlias = Callable[[int, int], object]

match_constant: int
match_imm: int
match_address: int

auto: int
scalar: int
sse2: int
sse41: int
avx2: int
avx512: int
neon: int

def parser_pattern(pattern: str, /) -> list[int]:
    """Parse a hex signature string into 16-bit (mask << 8 | value) words."""
    ...

def search_pattern(
    data: BufferLike,
    pattern: str,
    index: int | None = None,
    mode: int = ...,
    filter: FilterFunc | None = None,
) -> int | None:
    """Find a hex pattern offset in a contiguous bytes-like object.

    When ``filter`` is given and ``index`` is ``None``, ``index`` defaults to ``0``.
    """
    ...

def search_pattern_range(
    start: int,
    end: int,
    pattern: str,
    index: int | None = None,
    offset: int = 0,
    size: int = 0,
    type: int = ...,
    filter: FilterFunc | None = None,
    mode: int = ...,
) -> tuple[bool, int | None]:
    """Scan a readable half-open raw address range ``[start, end)``.

    Returns ``(True, value_or_abs_address)`` on hit or ``(False, None)`` on miss/invalid pattern.
    """
    ...

def resolve_address(data: BufferLike, pos: int, offset: int = 0) -> int:
    """Resolve match offset via C++ ``resolve_result(as_address)``."""
    ...

def resolve_offset(data: BufferLike, pos: int, base: int = 0, offset: int = 0) -> int:
    """Resolve ``(pos + offset) - base`` via C++ ``resolve_result(as_offset)``."""
    ...

def resolve_relative(
    data: BufferLike,
    pos: int,
    offset: int = 0,
    disp_offset: int = 1,
    instr_size: int = 5,
    disp_size: int = 4,
    signed: bool = True,
) -> int:
    """Resolve a relative jump/call target offset."""
    ...

def resolve_value(
    data: BufferLike,
    pos: int,
    fmt: ValueFmt = "u32",
    offset: int = 0,
) -> int | float:
    """Read a typed scalar value at ``pos + offset``."""
    ...

def resolve_bytes(
    data: BufferLike,
    pos: int,
    length: int,
    offset: int = 0,
) -> bytes:
    """Read fixed-length bytes at ``pos + offset``."""
    ...

def resolve_string(
    data: BufferLike,
    pos: int,
    offset: int = 0,
    max_len: int = 0,
) -> bytes:
    """Read null-terminated or bounded bytes string."""
    ...

def resolve_relative_value(
    data: BufferLike,
    pos: int,
    fmt: ValueFmt = "u32",
    offset: int = 0,
    disp_offset: int = 1,
    instr_size: int = 5,
    disp_size: int = 4,
    signed: bool = True,
) -> int | float:
    """Resolve a relative target and read a typed scalar value there."""
    ...
