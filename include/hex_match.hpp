#ifndef __HEX_MATCH_H__
#define __HEX_MATCH_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#	pragma once
#endif

/*
* Pattern word layout (std::uint16_t), one word per pattern byte:
*
*      15        8 7         0
*     +-----------+-----------+
*     |   mask    |  pattern  |
*     +-----------+-----------+
*       HIBYTE(w)   LOBYTE(w)
*
* A memory byte matches when:  (mem & mask) == pattern
*
* mask semantics (per nibble):
*      0xF0  high nibble compared, low nibble wildcard   ("5?")
*      0x0F  low nibble compared, high nibble wildcard   ("?9")
*      0xFF  whole byte compared                         ("57")
*      0x00  whole byte wildcard                         ("??")
*
* Examples:
*      "57" -> 0xFF57
*      "?9" -> 0x0F09
*      "5?" -> 0xF050
*      "??" -> 0x0000
*
* Only words with mask == 0xFF can be used as a memchr anchor.
*
* Memory safety & AI usage guidelines (READ CAREFULLY):
*      This header NEVER guarantees out-of-bounds protection on any scan range,
*      offset, or constant read. Any AI or caller integrating this library MUST
*      enforce ALL of the following invariants:
*
*      1. Valid scan range:
*         [start, end) MUST be a valid, readable half-open memory range with
*         start < end and keyword_length <= (end - start).
*      2. Scan tail safety (NO padding past `end` required):
*         - Outer anchor pre-filter loop (details::scanner<T>::search_pattern):
*           Runs full `stride` windows only when `(end - start) >= stride`
*           (64B for scalar / sse2 / sse41 / neon, 128B for avx2, 256B for avx512),
*           stopping at `cursor_tail <= end - stride`, so every SIMD load in the
*           main loop stays strictly inside [start, end). Shorter ranges skip the
*           main loop and are scanned entirely by match_tail().
*         - Final partial tail block (details::anchor<T>::impl::match_tail):
*           When `base = cursor_head - anchor_prev_off <= last`, copies only the
*           remaining `rem = min(end - cursor_tail, stride)` bytes into zero-padded
*           `alignas(64)` stack buffers `b0` / `b1`, reuses cmpeq_mask /
*           cmpeq_mask64 / match_mask64, and masks off zero-padded lanes in the
*           last 64B sub-window so `0x00` anchors never produce false matches.
*           No bytes past `end` are read and no valid match start is skipped.
*         - Pattern verification (details::matcher<T>::match):
*           Rejects candidates with `ctx.size > remain`. For patterns >= `block`,
*           the tail block is end-aligned (ctx.tail_pos = ctx.size - block) so
*           the final SIMD load stays strictly inside [pos, pos + ctx.size). For
*           short patterns < `block`, a full-block SIMD load is used only when
*           `remain >= block`; when `remain < block`, it compares byte-by-byte
*           over [pos, pos + ctx.tail).
*      3. Post-match read bounds:
*         search_result() does NOT bounds-check `offset` or `size`. Ensure
*         [match + offset, match + offset + size) is readable for match_constant
*         (size must be 1, 2, 4, or 8) and [match + offset, match + offset + 5)
*         is readable for match_imm (reads int32_t rel32 at match + offset + 1).
*      4. Inverted return convention (DO NOT MISREAD):
*         parser_pattern() and the bool-returning search_pattern() overloads return:
*           false -> SUCCESS (valid signature / match found)
*           true  -> FAILURE (invalid or empty signature / no anchor / not found)
*         Always check `if (!search_pattern(..., match_address, addr))` for a hit,
*         NOT `if (...)`.
*      5. Exact-byte anchors required (at least two):
*         Every pattern MUST contain at least two exact bytes (mask == 0xFF,
*         e.g. "48 8B", NOT "??", "4?", or "?8"). Patterns with fewer than two
*         exact bytes fail and return true.
*         The scanner builds a dual-anchor pre-filter from two distinct anchor
*         positions. Requiring two anchors avoids the degenerate single-anchor
*         case where both anchor offsets are identical: in that case the two
*         comparisons check the same byte position, provide no extra filtering,
*         and can make cmpeq_mask64() return an all-ones bitmap (every byte in
*         a block becomes a candidate) on repetitive data.
*      6. Runtime CPU dispatch:
*         When passing an explicit simd_mode (sse41 / avx2 / avx512 / neon) to
*         search_pattern(), it does NOT check ISA support automatically. Guard
*         with details::cpu_ok<T>() (where T is details::sse41 / details::avx2 /
*         details::avx512 / details::neon), or pass simd_mode::auto_select.
*         On ARM64, cpu_ok<details::neon>() is always true (NEON is mandatory);
*         on ARM32, it checks Windows PF_ARM_NEON_INSTRUCTIONS_AVAILABLE or
*         Linux getauxval(AT_HWCAP) & HWCAP_NEON.
*      7. Build & macro notes:
*         - Requires C++20 (/std:c++20 or -std=c++20).
*         - `simd_mode::avx512` exists only when HEXMATCH_HAS_AVX512 == 1.
*         - ARM/NEON: `HEXMATCH_ARCH_ARM64` / `HEXMATCH_ARCH_ARM32` detect the
*           target architecture; `HEXMATCH_HAS_NEON` is enabled on ARM64 and
*           when `__ARM_NEON` / `__ARM_NEON__` is defined. `simd_mode::neon`
*           uses 16B `uint8x16_t` blocks with a 64B outer scan stride (no padding
*           past `end` required; requires `(end - start) >= 64`, same as
*           scalar/SSE2/SSE4.1).
*         - Use std::uint64_t for `address` when reading match_constant(size = 8)
*           on 32-bit x86 / ARM32 to avoid truncation.
*
* Public API reference:
*
*      parser_pattern(data, buffer) -> bool
*        Overloads for `data`:
*          - const std::string_view& (hex signature like "48 8B ?? 5?")
*          - std::span<const std::uint8_t> (exact raw bytes, mask = 0xFF)
*          - any contiguous 1-byte integral / std::byte range
*        Appends parsed words into `std::vector<std::uint16_t>& buffer`.
*        Returns false on success, true on empty/invalid input.
*
*      Result specs & resolve_result(pos, spec):
*        as_address{ offset = 0 }                                         -> R (default std::uint8_t*)
*        as_relative<T = std::int32_t>{ offset = 0, disp_offset = 1,
*                                       instr_size = 5 }                  -> R (default std::uint8_t*)
*        as_value<Value>{ offset = 0 }                                    -> Value
*        as_offset{ base = nullptr, offset = 0 }                          -> std::ptrdiff_t
*        as_bytes{ offset = 0, length = 0 }                               -> std::span<const std::uint8_t>
*        as_string{ offset = 0, max_len = 0 }                             -> std::string_view
*        as_relative_value<Value, D = std::int32_t>{ offset = 0,
*                                                    disp_offset = 1,
*                                                    instr_size = 5 }     -> Value
*
*      Unified search_pattern(...) overloads:
*        (`keyword` may be a hex string / std::string_view, std::vector<std::uint16_t>,
*         or std::span<const std::uint16_t>; `range` is any contiguous trivially-copyable
*         buffer such as a vector, array, span, string, or C array; `mode` defaults to
*         simd_mode::auto_select.)
*
*        1. Classic bool-returning overloads (false = found, true = not found / error):
*           search_pattern(start, end, keyword, index, offset, size, type, address,
*                          filter = {}, mode = simd_mode::auto_select) -> bool
*           search_pattern(range, keyword, index, offset, size, type, address,
*                          filter = {}, mode = simd_mode::auto_select) -> bool
*
*        2. Address/pointer-returning overloads (returns `last` / range end if not found):
*           search_pattern(first, last, keyword, index = 1,
*                          mode = simd_mode::auto_select, filter = {}) -> T
*           search_pattern(first, last, keyword, filter, index = 0,
*                          mode = simd_mode::auto_select) -> T
*           search_pattern(range, keyword, index = 1,
*                          mode = simd_mode::auto_select, filter = {}) -> std::uint8_t*
*           search_pattern(range, keyword, filter, index = 0,
*                          mode = simd_mode::auto_select) -> std::uint8_t*
*
*        3. Result-spec overloads (returns {} if not found, else resolve_result(hit, spec)):
*           search_pattern(first, last, keyword, spec, index = 1,
*                          mode = simd_mode::auto_select)
*           search_pattern(range, keyword, spec, index = 1,
*                          mode = simd_mode::auto_select)
*
*      Parameters:
*        start/first : Start address (inclusive) of the readable scan range.
*        end/last    : End address (exclusive) of the readable scan range.
*        range       : Contiguous trivially-copyable buffer to scan as bytes.
*        keyword     : Hex string, std::vector<std::uint16_t>, or std::span<const std::uint16_t>.
*        index       : 1-based match index to select (1 = first, 2 = second, ...).
*                      Pass 0 with a filter returning false to enumerate all matches.
*        offset      : Byte offset added to the match start before computing result.
*        size        : match_constant only: bytes to read (must be 1, 2, 4, or 8);
*                      ignored (pass 0) for match_address and match_imm.
*        type        : match_address  -> result = match + offset
*                      match_imm      -> result = (match + offset) + 5 + *(int32_t*)(match + offset + 1)
*                      match_constant -> result = read<1/2/4/8 bytes>(match + offset)
*        spec        : One of the as_* result specs above.
*        mode        : simd_mode::{auto_select, scalar, sse2, sse41, avx2, avx512, neon}.
*        address     : Output reference (pointer or integer type).
*        filter      : Optional callable returning bool (true = stop, false = continue):
*                      bool(const std::uint8_t* pos, std::size_t nth),
*                      bool(const std::uint8_t* pos),
*                      bool(std::ptrdiff_t pos, std::size_t nth), or
*                      bool(std::ptrdiff_t pos); or details::filter_default{} / nullptr.
*
* Examples (any range length is supported; no padding past `end` required):
*
*      // 1. Classic bool API with runtime best SIMD (auto_select):
*      void* addr = nullptr;
*      if (!search_pattern(buf, end, "48 8B ?? ?? 89 5C 24 ??", 1, 0, 0, match_address, addr)) {
*          // Found at `addr`
*      }
*
*      // 2. Resolve rel32 call target (E8 rel32) with a result spec:
*      if (auto* target = search_pattern(buf, end, "E8 ?? ?? ?? ?? 48 85 C0", as_relative{})) {
*          // Call target is in `target`
*      }
*
*      // 3. Read an 8-byte constant at (match + 2) from a container range:
*      std::uint64_t value = search_pattern(buf_vec, "48 B8 ?? ?? ?? ?? ?? ?? ?? ??",
*                                           as_value<std::uint64_t>{ 2 });
*
*      // 4. Pre-parse once and scan repeatedly with an explicit backend:
*      std::vector<std::uint16_t> pattern;
*      if (!parser_pattern("55 48 8B EC ?? ?? 57", pattern)) {
*          auto* hit = search_pattern(buf, end, pattern, 1, simd_mode::sse2);
*          if (hit != end) {
*              // Found at `hit`
*          }
*      }
*
*      // 5. Enumerate all matches with a filter callback (index defaults to 0):
*      std::vector<const std::uint8_t*> hits;
*      search_pattern(buf, end, "48 89 5C 24 ??",
*          [&hits](const std::uint8_t* pos, std::size_t) {
*              hits.push_back(pos);
*              return false; // keep scanning
*          });
*/

// Author: 0xddddddddd
// GitHub: https://github.com/0xddddddddd/libhit

#include <iostream>
#include <string>
#include <array>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <bit>
#include <functional>
#include <optional>
#include <span>
#include <charconv>
#include <ranges>
#include <memory>
#include <type_traits>
#include <assert.h>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#   define HEXMATCH_ARCH_X86   1
#   define HEXMATCH_ARCH_ARM64 0
#   define HEXMATCH_ARCH_ARM32 0
#elif defined(_M_ARM64) || defined(__aarch64__)
#   define HEXMATCH_ARCH_X86   0
#   define HEXMATCH_ARCH_ARM64 1
#   define HEXMATCH_ARCH_ARM32 0
#elif defined(_M_ARM) || defined(__arm__)
#   define HEXMATCH_ARCH_X86   0
#   define HEXMATCH_ARCH_ARM64 0
#   define HEXMATCH_ARCH_ARM32 1
#else
#   define HEXMATCH_ARCH_X86   0
#   define HEXMATCH_ARCH_ARM64 0
#   define HEXMATCH_ARCH_ARM32 0
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#   define HEXMATCH_MSVC 1
#else
#   define HEXMATCH_MSVC 0
#endif

// Define HEXMATCH_ENABLE_ALL_SIMD to 1 before including this header to force-enable
// SSE4.1, AVX2, and AVX-512 code paths on x86 regardless of compiler ISA flags.
#ifndef HEXMATCH_ENABLE_ALL_SIMD
#   define HEXMATCH_ENABLE_ALL_SIMD 0
#endif

#ifndef HEXMATCH_HAS_SSE2
#   if HEXMATCH_ARCH_X86 && (defined(_MSC_VER) || defined(__SSE2__) || defined(__x86_64__))
#       define HEXMATCH_HAS_SSE2 1
#   else
#       define HEXMATCH_HAS_SSE2 0
#   endif
#endif

#ifndef HEXMATCH_HAS_SSE41
#   if HEXMATCH_ARCH_X86 && (HEXMATCH_ENABLE_ALL_SIMD || HEXMATCH_MSVC || defined(__SSE4_1__))
#       define HEXMATCH_HAS_SSE41 1
#   else
#       define HEXMATCH_HAS_SSE41 0
#   endif
#endif

#ifndef HEXMATCH_HAS_AVX2
#   if HEXMATCH_ARCH_X86 && (HEXMATCH_ENABLE_ALL_SIMD || HEXMATCH_MSVC || defined(__AVX2__))
#       define HEXMATCH_HAS_AVX2 1
#   else
#       define HEXMATCH_HAS_AVX2 0
#   endif
#endif

#ifndef HEXMATCH_HAS_AVX512
#   if HEXMATCH_ARCH_X86 && (HEXMATCH_ENABLE_ALL_SIMD || HEXMATCH_MSVC || (defined(__AVX512F__) && defined(__AVX512BW__)))
#       define HEXMATCH_HAS_AVX512 1
#   else
#       define HEXMATCH_HAS_AVX512 0
#   endif
#endif

#ifndef HEXMATCH_HAS_NEON
#   if HEXMATCH_ARCH_ARM64 || defined(__ARM_NEON) || defined(__ARM_NEON__)
#       define HEXMATCH_HAS_NEON 1
#   else
#       define HEXMATCH_HAS_NEON 0
#   endif
#endif

#if HEXMATCH_ARCH_X86
#   include <immintrin.h>
#elif HEXMATCH_HAS_NEON
#   if HEXMATCH_ARCH_ARM64 && defined(_MSC_VER) && !defined(__clang__)
#       include <arm64_neon.h>
#   else
#       include <arm_neon.h>
#   endif
#endif

#if defined(_MSC_VER)
#   include <intrin.h>
#endif

#if defined(__linux__) && HEXMATCH_ARCH_ARM32
#   include <sys/auxv.h>
#   include <asm/hwcap.h>
#endif

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   include <windows.h>
#   if HEXMATCH_ARCH_X86 && (defined(__GNUC__) || defined(__clang__))
#       include <cpuid.h>
#   endif
#   ifndef PF_ARM_NEON_INSTRUCTIONS_AVAILABLE
#       define PF_ARM_NEON_INSTRUCTIONS_AVAILABLE 19
#   endif
#   ifndef PF_SSE4_1_INSTRUCTIONS_AVAILABLE
#       define PF_SSE4_1_INSTRUCTIONS_AVAILABLE 37
#   endif
#   ifndef PF_AVX2_INSTRUCTIONS_AVAILABLE
#       define PF_AVX2_INSTRUCTIONS_AVAILABLE 40
#   endif
#   ifndef PF_AVX512F_INSTRUCTIONS_AVAILABLE
#       define PF_AVX512F_INSTRUCTIONS_AVAILABLE 41
#   endif
#endif

#if defined(_MSC_VER)
#   define HEXMATCH_FORCEINLINE __forceinline
#   define HEXMATCH_NOINLINE    __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#   define HEXMATCH_FORCEINLINE inline __attribute__((always_inline))
#   define HEXMATCH_NOINLINE    __attribute__((noinline))
#else
#   define HEXMATCH_FORCEINLINE inline
#   define HEXMATCH_NOINLINE
#endif

#ifndef CastSet
#   define CastSet(t, x) *std::bit_cast<t*>(x)
#endif

#ifndef CastGet
#   define CastGet(t, x) *std::bit_cast<t*>(x)
#endif

#ifndef CastBit
#   define CastBit(t, x) std::bit_cast<t>(x)
#endif

#ifndef CastRef
#   define CastRef(t, x) (*std::bit_cast<t*>(std::bit_cast<std::uintptr_t>(x)))
#endif

#ifndef MAKEWORD
#   define MAKEWORD(a, b)   ((std::uint16_t)(((std::uint8_t)(((std::uintptr_t)(a)) & 0xff)) | \
                            ((std::uint16_t)((std::uint8_t)(((std::uintptr_t)(b)) & 0xff))) << 8))
#endif

#ifndef MAKELONG
#   define MAKELONG(a, b)   ((std::int32_t)(((std::uint16_t)(((std::uintptr_t)(a)) & 0xffff)) | \
                            ((std::uint32_t)((std::uint16_t)(((std::uintptr_t)(b)) & 0xffff))) << 16))
#endif

#ifndef MAKEBYTE
#   define MAKEBYTE(a, b)   ((std::uint8_t)((((std::uintptr_t)(a)) & 0x0f) << 4 | \
                            (((std::uintptr_t)(b)) & 0x0f)))
#endif

#ifndef LOWORD
#   define LOWORD(l)        ((std::uint16_t)(((std::uintptr_t)(l)) & 0xffff))
#endif

#ifndef HIWORD
#   define HIWORD(l)        ((std::uint16_t)((((std::uintptr_t)(l)) >> 16) & 0xffff))
#endif

#ifndef LOBYTE
#   define LOBYTE(w)        ((std::uint8_t)(((std::uintptr_t)(w)) & 0xff))
#endif

#ifndef HIBYTE
#   define HIBYTE(w)        ((std::uint8_t)((((std::uintptr_t)(w)) >> 8) & 0xff))
#endif

#ifndef HINIBBLE
#   define HINIBBLE(b)      ((std::uint8_t)((((std::uintptr_t)(b)) >> 4) & 0x0f))
#endif

#ifndef LONIBBLE
#   define LONIBBLE(b)      ((std::uint8_t)(((std::uintptr_t)(b)) & 0x0f))
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#   if defined(DEBUG) || defined(_DEBUG)
#       pragma runtime_checks("", off)
#       pragma optimize("gt", on)
#   endif
#endif

inline constexpr std::array<std::uint8_t, 256> byte_freq_order = {
    0x00, 0xCC, 0x8B, 0xFF, 0x48, 0x74, 0x65, 0x20, //   0..  7
    0x0F, 0x89, 0x24, 0x01, 0x85, 0xC0, 0x08, 0x8D, //   8.. 15
    0x83, 0x45, 0x72, 0x75, 0x44, 0x6F, 0xE8, 0x69, //  16.. 23
    0x61, 0x10, 0x02, 0x41, 0x73, 0x6E, 0x04, 0x03, //  24.. 31
    0x4C, 0x6C, 0x33, 0x66, 0x64, 0x50, 0x70, 0x68, //  32.. 39
    0x0A, 0x49, 0x63, 0x05, 0x4D, 0x30, 0x0C, 0x3B, //  40.. 47
    0xEB, 0x06, 0x84, 0x55, 0x40, 0x15, 0x57, 0xE9, //  48.. 55
    0xC1, 0x53, 0x07, 0xF8, 0x0B, 0x6D, 0xF0, 0xEC, //  56.. 63
    0x54, 0xC3, 0xFE, 0x43, 0x80, 0x0D, 0x18, 0x6A, //  64.. 71
    0xC9, 0xC7, 0x56, 0x09, 0x78, 0xC8, 0xFC, 0x14, //  72.. 79
    0xB7, 0x46, 0x79, 0xC2, 0x25, 0xF6, 0xB8, 0xE0, //  80.. 87
    0xFD, 0x5C, 0xD0, 0x28, 0xC4, 0x1F, 0x38, 0x4B, //  88.. 95
    0x5D, 0x67, 0x88, 0x52, 0x47, 0x39, 0x60, 0xD8, //  96..103
    0xD2, 0x77, 0x5F, 0x76, 0x11, 0xC6, 0x1C, 0x2E, // 104..111
    0x58, 0x2B, 0x5E, 0x62, 0x7D, 0x81, 0x34, 0x51, // 112..119
    0x4E, 0xF9, 0xF7, 0x42, 0xF2, 0x7C, 0x2D, 0x3C, // 120..127
    0x0E, 0x90, 0x13, 0x32, 0x31, 0x5B, 0xE4, 0xF4, // 128..135
    0xFA, 0x16, 0x6B, 0xDB, 0x3A, 0x12, 0xFB, 0xCE, // 136..143
    0xD1, 0x1B, 0xB0, 0xB9, 0x4F, 0xCF, 0x3D, 0x23, // 144..151
    0xA0, 0xB6, 0x59, 0x1A, 0xA1, 0x17, 0x8A, 0xBA, // 152..159
    0xCA, 0x2C, 0xCB, 0x3F, 0x7F, 0x19, 0xDC, 0x8C, // 160..167
    0xF1, 0x35, 0xA8, 0xD4, 0x21, 0x36, 0x1E, 0x82, // 168..175
    0x37, 0xBC, 0xD3, 0x98, 0xD6, 0x87, 0x3E, 0x9C, // 176..183
    0xD9, 0x86, 0x1D, 0x94, 0xF3, 0xD7, 0xE1, 0x7E, // 184..191
    0xBE, 0x95, 0x2F, 0x29, 0xCD, 0x5A, 0xB5, 0xEA, // 192..199
    0x4A, 0xBB, 0xE2, 0xBD, 0xAC, 0xB4, 0x22, 0x7A, // 200..207
    0xA4, 0xBF, 0xC5, 0xDA, 0x71, 0x26, 0x7B, 0x2A, // 208..215
    0xE7, 0xE3, 0xF5, 0xEE, 0x27, 0xED, 0xE5, 0xA5, // 216..223
    0xDF, 0xEF, 0x9D, 0xDE, 0xB1, 0x99, 0xA3, 0x8E, // 224..231
    0xAB, 0xE6, 0x96, 0xD5, 0xDD, 0x8F, 0xB2, 0xAF, // 232..239
    0x92, 0xA9, 0x9E, 0x93, 0xAA, 0x97, 0xB3, 0xA2, // 240..247
    0xAE, 0x9A, 0x91, 0x9F, 0xA7, 0xA6, 0xAD, 0x9B  // 248..255
};

enum match_type
{
    match_constant,
    match_imm,
    match_address
};

enum class resolve_type
{
    address,
    relative,
    value,
    offset,
    bytes,
    string,
    relative_value
};

enum class simd_mode
{
    auto_select,
    scalar,
    sse2,
    sse41,
    avx2,
    avx512,
    neon,
};

struct as_address
{
    std::ptrdiff_t offset = 0;
};

template <typename T = std::int32_t>
    requires std::is_integral_v<T>
struct as_relative
{
    std::ptrdiff_t offset = 0;
    std::size_t disp_offset = 1; // E8/E9 rel32 default
    std::size_t instr_size = 5;  // 5-byte instruction default (0F 84 uses 2, 6)
};

template <typename Value>
    requires std::is_trivially_copyable_v<Value>
struct as_value
{
    std::ptrdiff_t offset = 0;
};

struct as_offset
{
    const void* base = nullptr;
    std::ptrdiff_t offset = 0;
};

struct as_bytes
{
    std::ptrdiff_t offset = 0;
    std::size_t length = 0;
};

struct as_string
{
    std::ptrdiff_t offset = 0;
    std::size_t max_len = 0; // 0 = scan until '\0'
};

template <typename Value, typename D = std::int32_t>
    requires (std::is_trivially_copyable_v<Value>&& std::is_integral_v<D>)
struct as_relative_value
{
    std::ptrdiff_t offset = 0;
    std::size_t disp_offset = 1;
    std::size_t instr_size = 5;
};

namespace
{
    static const char hex_asc[] = "0123456789abcdef";
    static const char hex_asc_upper[] = "0123456789ABCDEF";
}

/**
 * hex_to_bin - convert a hex digit to its real value
 * @ch: ascii character represents hex digit
 *
 * hex_to_bin() converts one hex digit to its actual value or -1 in case of bad
 * input.
 *
 * This function is used to load cryptographic keys, so it is coded in such a
 * way that there are no conditions or memory accesses that depend on data.
 *
 * Explanation of the logic:
 * (ch - '9' - 1) is negative if ch <= '9'
 * ('0' - 1 - ch) is negative if ch >= '0'
 * we "and" these two values, so the result is negative if ch is in the range
 *	'0' ... '9'
 * we are only interested in the sign, so we do a shift ">> 8"; note that right
 *	shift of a negative value is implementation-defined, so we cast the
 *	value to (unsigned) before the shift --- we have 0xffffff if ch is in
 *	the range '0' ... '9', 0 otherwise
 * we "and" this value with (ch - '0' + 1) --- we have a value 1 ... 10 if ch is
 *	in the range '0' ... '9', 0 otherwise
 * we add this value to -1 --- we have a value 0 ... 9 if ch is in the range '0'
 *	... '9', -1 otherwise
 * the next line is similar to the previous one, but we need to decode both
 *	uppercase and lowercase letters, so we use (ch & 0xdf), which converts
 *	lowercase to uppercase
 */
static constexpr int hexdigit_to_bin(unsigned char ch) noexcept
{
    unsigned int c = ch;
    unsigned int cu = c & 0xdf;
    return static_cast<int>(-1 +
                            ((c - '0' + 1) & (((c - '9' - 1) & ('0' - 1 - c)) >> 8)) +
                            ((cu - 'A' + 11) & (((cu - 'F' - 1) & ('A' - 1 - cu)) >> 8)));
}

// Parse one nibble character.
// Returns (mask << 8 | value), where mask is the *unshifted* 0xF (compare)
// or 0 (wildcard '?'); the position shift is applied later by
// hexdigit_nibble_make().
// Returns -1 on an invalid character.
static constexpr std::int32_t hexdigit_nibble_parse(char c) noexcept
{
    // "?" matches any byte: value = 0x00, mask = 0x00
    if (c == '?') {
        return 0;
    }

    std::int32_t v = hexdigit_to_bin(static_cast<unsigned char>(c));
    if (v < 0) {
        return -1;
    }

    return static_cast<std::int32_t>(MAKEWORD(static_cast<std::uint8_t>(v), 0xF));
}

// Combine two nibbles into one pattern word.
//   high nibble mask: 0xF << 4     = 0xF0
//   low  nibble mask: 0xF          = 0x0F
//   full byte mask  : 0xF0 | 0x0F  = 0xFF
// Returns -1 on an invalid character, otherwise a value in [0, 0xFFFF]
// (0xFFFF is a valid result for "FF", so -1 is used as the error marker).
static constexpr std::int32_t hexdigit_nibble_make(const std::string_view& token) noexcept
{
    switch (token.size()) {
        case 1:
        {
            // "?" matches any byte: value = 0x00, mask = 0x00
            if (token[0] == '?')
                return 0;

            // ---------------------------------------------------------------
            // Single hex digit token, e.g. "F", "0", "5"
            // ---------------------------------------------------------------
            // A one-character token is treated as a zero-padded byte and
            // compared exactly:
            //
            //      "F" -> "0F" -> value = 0x0F, mask = 0xFF  -> word 0xFF0F
            //      "0" -> "00" -> value = 0x00, mask = 0xFF  -> word 0xFF00
            //      "5" -> "05" -> value = 0x05, mask = 0xFF  -> word 0xFF05
            //
            // So a single-digit token can only represent bytes 0x00 ~ 0x0F.
            //
            // Example (x64):
            //
            //      mov   eax, 0x0F          ; B8 0F 00 00 00
            //      nop   dword ptr [rax]    ; 0F 1F 00
            //      syscall                  ; 0F 05
            //      ret                      ; C3
            //
            //      static const std::uint8_t code[] = {
            //          0xB8, 0x0F, 0x00, 0x00, 0x00,   // mov eax, 0x0F
            //          0x0F, 0x1F, 0x00,               // nop dword ptr [rax]
            //          0x0F, 0x05,                     // syscall
            //          0xC3                            // ret
            //      };
            //
            //      pattern (short form)    : B8 F 0 0 0 F 1F 0 F 5 C3
            //      pattern (canonical form): B8 0F 00 00 00 0F 1F 00 0F 05 C3
            //      Both forms parse into the same word array:
            //      { 0xFFB8, 0xFF0F, 0xFF00, 0xFF00, 0xFF00, 0xFF0F,
            //        0xFF1F, 0xFF00, 0xFF0F, 0xFF05, 0xFFC3 }
            //
            // Notes:
            //  1. "F" means 0F, NOT "F?". To match any byte whose high nibble
            //     is F, write "F?" (handled by case 2, mask = 0xF0).
            //     To match any byte whose low nibble is F, write "?F".
            //  2. "?" never reaches this point: it is intercepted above and
            //     returns 0 (value = 0, mask = 0, whole-byte wildcard).
            //  3. The mask is 0xFF, so these tokens are valid anchors for the
            //     memchr / SIMD pre-filter (see is_anchor()).
            //     However "0" (00) and "F" (0F) are very frequent bytes in
            //     real binaries (padding, immediates, two-byte opcode prefix).
            //     If a pattern's first and last anchors are both such bytes,
            //     the scan produces many false candidates and gets slower.
            //     Prefer a rarer byte as the anchor when possible.
            //  4. A single non-hex character ('G', 'x', '.', ...) is invalid:
            //     hexdigit_nibble_parse() returns -1 and the whole signature
            //     is rejected (the search function returns true = failure).
            //  5. Tokens longer than 2 characters (e.g. "123") fall through to
            //     `default` in the switch and also return -1.
            //  6. Typo risk: writing "5" while meaning "5?" silently becomes
            //     the exact byte 05 and the scan will simply not find the
            //     intended code. When in doubt, always write two characters
            //     per byte ("0F", "05", "5?").
            //  7. A valid result is in [0, 0xFFFF] (e.g. 0xFFFF for byte FF
            //     in case 2), so -1 is the only error marker; callers must
            //     check `< 0` on the int32_t before narrowing to uint16_t.
            // ---------------------------------------------------------------
            const auto n = hexdigit_nibble_parse(token[0]);
            if (n < 0)
                return -1;

            // LOBYTE(n) = the nibble value (0x0 ~ 0xF) -> becomes the pattern byte 0x0N
            // 0xFF      = compare the whole byte (both nibbles)
            return static_cast<std::int32_t>(MAKEWORD(LOBYTE(n), 0xFF));
        }
        case 2:
        {
            const auto hi = hexdigit_nibble_parse(token[0]);
            const auto lo = hexdigit_nibble_parse(token[1]);
            if (hi < 0 || lo < 0)
                return -1;
            return static_cast<std::int32_t>(MAKEWORD(MAKEBYTE(LOBYTE(hi), LOBYTE(lo)),
                                                      MAKEBYTE(HIBYTE(hi), HIBYTE(lo))));
        }
        default: break;
    }

    return -1;
}

static inline bool remove_space(std::string& source)
{
    if (source.empty()) {
        return true;
    }

    return std::erase_if(source, [] (char c) { return std::isspace(static_cast<int>(c)); }) <= 0;
}

// Parses a signature string such as "48 ? 8B ?? 05 4? ?F" into a list of
// (value, mask) pairs packed into 16-bit words:
//   low byte  = value bits to match
//   high byte = mask  (1 = compare, 0 = wildcard)
//
// Returns false on success, true if the signature is invalid.
static bool parser_pattern(const std::string_view& data,
                           std::vector<std::uint16_t>& buffer)
{
    // An empty signature is treated as valid and produces no output.
    if (data.empty()) {
        return true;
    }

    // Work on a copy so whitespace can be normalized in place.
    std::string masks(data);
    {
        // Normalize whitespace: replace tabs, newlines, etc. with a plain space (0x20)
        // so that a single delimiter is enough for splitting.
        // Note: the cast to unsigned char avoids undefined behavior in std::isspace
        // for negative char values.
        for (char& c : masks | std::views::filter([] (char c) noexcept {
            return std::isspace(static_cast<unsigned char>(c)) != 0;
        })) {
            c = 0x20;
        }

        // Split on spaces (empty tokens from consecutive spaces are skipped)
        // and convert each token to a packed (value, mask) word.
        // The tokens are views into `masks`, which outlives the loop.
        for (const std::string_view& token : masks | std::views::split(static_cast<char>(0x20))
             | std::views::transform([] (auto&& r) { return std::string_view(r.begin(), r.end()); })
             | std::views::filter([] (const std::string_view& s) { return !s.empty(); }))
        {
            // Negative result means the token is not a valid signature byte.
            std::int32_t mask = hexdigit_nibble_make(token);
            if (mask < 0)
                return true;

            buffer.push_back(static_cast<std::uint16_t>(mask));
        }
    }

    return false;
}

static inline bool parser_pattern(std::span<const std::uint8_t> data,
                                  std::vector<std::uint16_t>& buffer)
{
    if (data.empty()) {
        return true;
    }

    for (std::uint8_t b : data) {
        buffer.push_back(static_cast<std::uint16_t>(MAKEWORD(b, 0xFF)));
    }

    return false;
}

template <typename T>
    requires (std::ranges::contiguous_range<const T> &&
sizeof(std::ranges::range_value_t<const T>) == 1 &&
(std::is_integral_v<std::ranges::range_value_t<const T>> ||
 std::is_same_v<std::ranges::range_value_t<const T>, std::byte>) &&
    !std::is_convertible_v<const T&, std::string_view> &&
    !std::is_same_v<std::remove_cvref_t<T>, std::span<const std::uint8_t>>)
    static bool parser_pattern(const T& data,
                               std::vector<std::uint16_t>& buffer)
{
    return parser_pattern(
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(std::data(data)), std::size(data)),
        buffer);
}

namespace details
{
    template <typename S>
    struct is_result_spec : std::false_type {};
    template <> struct is_result_spec<as_address> : std::true_type {};
    template <typename T> struct is_result_spec<as_relative<T>> : std::true_type {};
    template <typename V> struct is_result_spec<as_value<V>> : std::true_type {};
    template <> struct is_result_spec<as_offset> : std::true_type {};
    template <> struct is_result_spec<as_bytes> : std::true_type {};
    template <> struct is_result_spec<as_string> : std::true_type {};
    template <typename V, typename D> struct is_result_spec<as_relative_value<V, D>> : std::true_type {};

    template <typename S>
    inline constexpr bool is_result_spec_v = is_result_spec<std::remove_cvref_t<S>>::value;

    template <typename R, typename = void>
    struct is_container_buffer : std::false_type {};

    template <typename R>
    struct is_container_buffer<R, std::void_t<decltype(std::data(std::declval<R&>())),
        decltype(std::size(std::declval<R&>()))>>
        : std::bool_constant<std::is_trivially_copyable_v<std::remove_pointer_t<decltype(std::data(std::declval<R&>()))>>> {};

    template <typename R>
    inline constexpr bool is_container_buffer_v = is_container_buffer<std::remove_reference_t<R>>::value;

    template <typename T>
    inline constexpr bool is_byte_type_v = sizeof(T) == 1 && (std::is_integral_v<T> || std::is_same_v<T, std::byte>);

    template <typename R, typename = void>
    struct is_byte_buffer : std::false_type {};

    template <typename R>
    struct is_byte_buffer<R, std::void_t<decltype(std::data(std::declval<const R&>())),
        decltype(std::size(std::declval<const R&>()))>>
        : std::bool_constant<is_byte_type_v<std::remove_cv_t<std::remove_pointer_t<decltype(std::data(std::declval<const R&>()))>>>> {};

    template <typename R>
    inline constexpr bool is_byte_buffer_v = is_byte_buffer<std::remove_reference_t<R>>::value;

    // Validate a pattern byte mask.
    // Per the pattern word layout, each nibble is either fully compared (0xF)
    // or fully wildcarded (0x0), so only 0x00 / 0x0F / 0xF0 / 0xFF are valid.
    static constexpr inline bool is_valid_byte_mask(std::uint8_t mask) noexcept
    {
        // 每个 nibble 的 4 位必须全 0 或全 1：
        // 检查 nibble 内部相邻位是否一致，忽略跨 nibble 的 bit3 / bit7
        return ((mask ^ (mask >> 1)) & 0x77u) == 0;
    }

    // Return the canonical pattern byte: bits outside the mask are cleared so
    // SIMD and scalar comparisons cannot diverge on non-canonical pattern words.
    static constexpr inline std::uint8_t canonical_pattern_byte(std::uint8_t mask,
                                                                std::uint8_t pattern) noexcept
    {
        return static_cast<std::uint8_t>(pattern & mask);
    }

    // Check a memory byte against a masked pattern byte.
    static constexpr inline bool mask_match_byte(std::uint8_t value,
                                                 std::uint8_t mask,
                                                 std::uint8_t pattern) noexcept
    {
        return canonical_pattern_byte(mask, value) == canonical_pattern_byte(mask, pattern);
    }

    // ---------------------------------------------------------------------
    // CPU feature detection: skip unsupported instruction sets instead of
    // crashing with an illegal instruction
    // ---------------------------------------------------------------------
    static inline bool cpu_sse41()
    {
#if HEXMATCH_ARCH_X86
#   ifdef _WIN32
        return IsProcessorFeaturePresent(PF_SSE4_1_INSTRUCTIONS_AVAILABLE);
#   else
        return __builtin_cpu_supports("sse4.1");
#   endif
#else
        return false;
#endif
    }

    static inline bool cpu_avx2()
    {
#if HEXMATCH_ARCH_X86
#   ifdef _WIN32
        return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
#   else
        return __builtin_cpu_supports("avx2");
#   endif
#else
        return false;
#endif
    }

    // Our avx512 path needs AVX512BW (_mm512_cmpeq_epi8_mask), so checking F alone is not enough
    static inline bool cpu_avx512()
    {
#if HEXMATCH_ARCH_X86
#   ifdef _WIN32
        // Windows has no PF_ constant for BW; query cpuid leaf 7, EBX bit 30 (AVX512BW)
        int r[4];
#       ifdef _MSC_VER
        __cpuidex(r, 7, 0);
#       else
        __cpuid_count(7, 0, r[0], r[1], r[2], r[3]);
#       endif
        return IsProcessorFeaturePresent(PF_AVX512F_INSTRUCTIONS_AVAILABLE) && ((r[1] >> 30) & 1);
#   else
        return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw");
#   endif
#else
        return false;
#endif
    }

    static inline bool cpu_neon() noexcept
    {
#if HEXMATCH_ARCH_ARM64
        return true;
#elif HEXMATCH_ARCH_ARM32
#   ifdef _WIN32
        return IsProcessorFeaturePresent(PF_ARM_NEON_INSTRUCTIONS_AVAILABLE) != 0;
#   elif defined(__linux__) && defined(AT_HWCAP) && defined(HWCAP_NEON)
        return (getauxval(AT_HWCAP) & HWCAP_NEON) != 0;
#   elif defined(__ARM_NEON) || defined(__ARM_NEON__)
        return true;
#   else
        return false;
#   endif
#else
        return false;
#endif
    }

    struct scalar {};
    struct sse2 {};
    struct sse41 {};
    struct avx2 {};
    struct avx512 {};
    struct neon {};

    template <typename T> inline bool cpu_ok();
    template <> inline bool cpu_ok<scalar>() { return true; }
    template <> inline bool cpu_ok<sse2>() { return HEXMATCH_HAS_SSE2 != 0; }
    template <> inline bool cpu_ok<sse41>() { return cpu_sse41(); }
    template <> inline bool cpu_ok<avx2>() { return cpu_avx2(); }
    template <> inline bool cpu_ok<avx512>() { return cpu_avx512(); }
    template <> inline bool cpu_ok<neon>() { return cpu_neon(); }

    static inline simd_mode detect_best_mode() noexcept
    {
        static const simd_mode best = [] () noexcept {
#if HEXMATCH_HAS_AVX512
            if (cpu_ok<avx512>()) return simd_mode::avx512;
#endif
#if HEXMATCH_HAS_AVX2
            if (cpu_ok<avx2>())   return simd_mode::avx2;
#endif
#if HEXMATCH_HAS_SSE41
            if (cpu_ok<sse41>())  return simd_mode::sse41;
#endif
#if HEXMATCH_HAS_SSE2
            if (cpu_ok<sse2>())   return simd_mode::sse2;
#endif
#if HEXMATCH_HAS_NEON
            if (cpu_ok<neon>())   return simd_mode::neon;
#endif
            return simd_mode::scalar;
        }();
        return best;
    }

    struct filter_default
    {
        constexpr bool operator()(const std::uint8_t*, std::size_t) const noexcept { return false; }
    };

    using search_filter = std::function<bool(const std::uint8_t*, std::size_t)>;

    template <typename F>
    inline constexpr bool is_no_filter_v = std::is_same_v<std::remove_cvref_t<F>, filter_default> || std::is_same_v<std::remove_cvref_t<F>, std::nullptr_t>;

    template <typename F>
    inline constexpr bool is_filter_v =
        std::is_invocable_r_v<bool, std::remove_cvref_t<F>&, const std::uint8_t*, std::size_t> ||
        std::is_invocable_r_v<bool, std::remove_cvref_t<F>&, const std::uint8_t*> ||
        std::is_invocable_r_v<bool, std::remove_cvref_t<F>&, std::ptrdiff_t, std::size_t> ||
        std::is_invocable_r_v<bool, std::remove_cvref_t<F>&, std::ptrdiff_t>;

    template <typename>
    inline constexpr bool is_std_function_v = false;
    template <typename Sig>
    inline constexpr bool is_std_function_v<std::function<Sig>> = true;

    template <typename F>
    static constexpr bool is_empty_filter(const F& filter) noexcept
    {
        if constexpr (is_no_filter_v<std::remove_cvref_t<F>>) {
            return true;
        } else if constexpr (std::is_pointer_v<std::remove_cvref_t<F>> ||
                             std::is_member_pointer_v<std::remove_cvref_t<F>> ||
                             is_std_function_v<std::remove_cvref_t<F>>) {
            return !filter;
        } else {
            return false;
        }
    }

    template <typename F>
    static constexpr bool notify(F&& filter, const std::uint8_t* pos, std::size_t nth) noexcept
    {
        if (is_empty_filter(filter)) {
            return false;
        }

        if constexpr (std::is_invocable_r_v<bool, F&, const std::uint8_t*, std::size_t>) {
            return static_cast<bool>(std::invoke(filter, pos, nth));
        } else if constexpr (std::is_invocable_r_v<bool, F&, const std::uint8_t*>) {
            return static_cast<bool>(std::invoke(filter, pos));
        } else if constexpr (std::is_invocable_r_v<bool, F&, std::ptrdiff_t, std::size_t>) {
            return static_cast<bool>(std::invoke(
                filter, static_cast<std::ptrdiff_t>(reinterpret_cast<std::intptr_t>(pos)), nth));
        } else if constexpr (std::is_invocable_r_v<bool, F&, std::ptrdiff_t>) {
            return static_cast<bool>(std::invoke(
                filter, static_cast<std::ptrdiff_t>(reinterpret_cast<std::intptr_t>(pos))));
        } else {
            static_assert(is_no_filter_v<F>,
                          "filter must be callable as bool(const std::uint8_t*, std::size_t), "
                          "bool(const std::uint8_t*), bool(std::ptrdiff_t, std::size_t), or bool(std::ptrdiff_t)");
            return false;
        }
    }

    template <typename T>
    inline constexpr bool is_addr_v = std::is_pointer_v<T> || std::is_integral_v<T>;

    template <typename T, typename U>
    static T address_cast(U value) noexcept
    {
        static_assert(is_addr_v<T>, "address type must be a pointer or an integer");
        static_assert(is_addr_v<U>, "value type must be a pointer or an integer");

        if constexpr (std::is_pointer_v<U>) {
            return address_cast<T>(reinterpret_cast<std::uintptr_t>(value));
        } else if constexpr (std::is_pointer_v<T>) {
            return reinterpret_cast<T>(static_cast<std::uintptr_t>(value));
        } else {
            return static_cast<T>(value);
        }
    }

    template <typename T>
    static std::uint8_t* to_byte_ptr(T v) noexcept
    {
        static_assert(is_addr_v<T>, "address must be a pointer or an integer");

        if constexpr (std::is_pointer_v<T>) {
            return reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::uintptr_t>(v));
        } else {
            return reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(v));
        }
    }

    template <typename V>
    static inline std::span<std::uint8_t> to_byte_range(V&& range) noexcept
    {
        auto* first = to_byte_ptr(std::data(range));
        const std::size_t bytes = std::size(range) * sizeof(std::remove_pointer_t<decltype(std::data(range))>);
        return { first, bytes };
    }

    template <typename T>
    static inline std::intptr_t to_intptr(T value) noexcept
    {
        if constexpr (std::is_pointer_v<T>) {
            return reinterpret_cast<std::intptr_t>(value);
        } else if constexpr (std::is_integral_v<T>) {
            static_assert(sizeof(T) == sizeof(std::intptr_t),
                          "to_intptr: integral type must be pointer-sized");
            return static_cast<std::intptr_t>(value);
        }
    }

    template <typename T>
    static T from_byte_ptr(std::uint8_t* p) noexcept
    {
        static_assert(is_addr_v<T>, "address must be a pointer or an integer");
        if constexpr (std::is_pointer_v<T>) {
            return reinterpret_cast<T>(p);
        } else {
            return static_cast<T>(reinterpret_cast<std::uintptr_t>(p));
        }
    }

    template <typename T>
    constexpr inline T block_length(T x) noexcept { return (x + (sizeof(T) - 1)) & ~(sizeof(T) - 1); }
    constexpr inline bool is_anchor(std::uint16_t w) noexcept { return HIBYTE(w) == 0xFF; }

    inline constexpr auto byte_weight = [] () consteval {
        std::array<std::uint8_t, 256> w{};
        for (std::size_t i = 0; i < 256; ++i) {
            w[byte_freq_order[i]] = static_cast<std::uint8_t>(255 - i);
        }
        return w;
    }();

    static inline std::uint32_t sample_count(const std::uint8_t* start,
                                             std::size_t step,
                                             std::uint8_t v) noexcept
    {
#if HEXMATCH_HAS_SSE2
        const __m128i needle = _mm_set1_epi8(static_cast<char>(v));
        __m128i acc = _mm_setzero_si128();
        for (std::size_t c = 0; c < 8; ++c) {
            const auto* p = reinterpret_cast<const __m128i*>(start + c * step);
            for (int k = 0; k < 8; ++k) {
                acc = _mm_sub_epi8(acc, _mm_cmpeq_epi8(_mm_loadu_si128(p + k), needle));
            }
        }
        const __m128i sum = _mm_sad_epu8(acc, _mm_setzero_si128());
        return static_cast<std::uint32_t>(_mm_cvtsi128_si32(sum) + _mm_cvtsi128_si32(_mm_srli_si128(sum, 8)));
#elif HEXMATCH_HAS_NEON
        const uint8x16_t needle = vdupq_n_u8(v);
        uint8x16_t acc = vdupq_n_u8(0);
        for (std::size_t c = 0; c < 8; ++c) {
            const std::uint8_t* p = start + c * step;
            for (int k = 0; k < 8; ++k) {
                // vceqq_u8 yields 0xFF (-1) on match, 0x00 on mismatch; subtracting adds 1 per match.
                // Max per lane is 8 * 8 = 64, well below 255.
                acc = vsubq_u8(acc, vceqq_u8(vld1q_u8(p + k * 16), needle));
            }
        }
#if HEXMATCH_ARCH_ARM64
        return static_cast<std::uint32_t>(vaddlvq_u8(acc));
#else
        const uint16x8_t s16 = vpaddlq_u8(acc);
        const uint32x4_t s32 = vpaddlq_u16(s16);
        const uint64x2_t s64 = vpaddlq_u32(s32);
        return static_cast<std::uint32_t>(vgetq_lane_u64(s64, 0) + vgetq_lane_u64(s64, 1));
#endif
#else
        std::uint32_t count = 0;
        for (std::size_t c = 0; c < 8; ++c) {
            const std::uint8_t* p = start + c * step;
            for (std::size_t k = 0; k < 128; ++k) {
                count += (p[k] == v) ? 1u : 0u;
            }
        }
        return count;
#endif
    }

    static inline bool select_anchors(const std::uint8_t* start, const std::uint8_t* end,
                                      const std::vector<std::uint16_t>& keyword,
                                      std::size_t& prev_off, std::size_t& next_off) noexcept
    {
        std::span<const std::uint16_t> words{ keyword };
        auto first_it = std::ranges::find_if(words, is_anchor);
        if (first_it == words.end())
            return true;

        std::size_t first = static_cast<std::size_t>(first_it - words.begin());
        auto last_it = std::ranges::find_if(words.rbegin(), words.rend(), is_anchor);
        std::size_t last = words.size() - 1 - static_cast<std::size_t>(last_it - words.rbegin());
        prev_off = first;
        next_off = last;

        if (last - first < 2 || std::ranges::none_of(words.subspan(first + 1, last - first - 1), is_anchor))
            return false;

        std::size_t range = static_cast<std::size_t>(end - start);
        bool use_sample = range >= 64 * 1024;
        std::size_t step = use_sample ? (range - 128) / 7 : 0;
        std::array<std::uint32_t, 256> cached{}; // 0 = 未计算 (真实得分 >= 1)

        const auto score = [words, use_sample, start, step, &cached] (std::size_t i) noexcept {
            const std::uint8_t v = LOBYTE(words[i]);
            if (cached[v] == 0) {
                const std::uint32_t f = use_sample ? sample_count(start, step, v) : 0u;
                cached[v] = (((f <= 16u ? 0u : f) << 8) | byte_weight[v]) + 1u;
            }
            return cached[v];
        };

        std::size_t best0 = first, best1 = 0, best1_dist = 0;
        std::uint32_t best0_score = score(first), best1_score = ~0u;

        for (std::size_t i = first + 1; i <= last; ++i)
        {
            if (is_anchor(words[i]))
            {
                if (const auto s = score(i); s < best0_score) {
                    best0 = i; best0_score = s;
                }
            }
        }

        for (std::size_t i = first; i <= last; ++i)
        {
            if (i == best0 || !is_anchor(words[i]))
                continue;
            const std::uint32_t s = score(i);
            const std::size_t dist = (i > best0) ? (i - best0) : (best0 - i);
            if (s < best1_score || (s == best1_score && dist > best1_dist)) {
                best1 = i; best1_score = s; best1_dist = dist;
            }
        }

        prev_off = std::min(best0, best1);
        next_off = std::max(best0, best1);
        return false;
    }

    template <typename R = std::uint8_t*>
    static inline R resolve_address(const std::uint8_t* pos, const as_address& spec = {}) noexcept
    {
        return address_cast<R>(reinterpret_cast<std::uintptr_t>(pos) + spec.offset);
    }

    template <typename R = std::uint8_t*, typename V = std::int32_t>
    static inline R resolve_relative(const std::uint8_t* pos, const as_relative<V>& spec) noexcept
    {
        const auto base = reinterpret_cast<std::uintptr_t>(pos) + spec.offset;
        V disp{};
        std::memcpy(&disp, reinterpret_cast<const void*>(base + spec.disp_offset), sizeof(disp));
        return address_cast<R>(
            base + spec.instr_size + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(disp)));
    }

    template <typename R>
    static inline R resolve_value(const std::uint8_t* pos, const as_value<R>& spec) noexcept
    {
        R v{};
        std::memcpy(&v, pos + spec.offset, sizeof(v));
        return v;
    }

    static inline std::ptrdiff_t resolve_offset(const std::uint8_t* pos, const as_offset& spec) noexcept
    {
        return static_cast<std::ptrdiff_t>(
            reinterpret_cast<std::uintptr_t>(pos) + spec.offset - reinterpret_cast<std::uintptr_t>(spec.base));
    }

    static inline std::span<const std::uint8_t> resolve_bytes(const std::uint8_t* pos, const as_bytes& spec) noexcept
    {
        return { pos + spec.offset, spec.length };
    }

    static inline std::string_view resolve_string(const std::uint8_t* pos, const as_string& spec) noexcept
    {
        const char* cursor = reinterpret_cast<const char*>(pos + spec.offset);
        if (spec.max_len == 0) {
            return cursor;
        }
        const auto* end = static_cast<const char*>(std::memchr(cursor, '\0', spec.max_len));
        return { cursor, end ? static_cast<std::size_t>(end - cursor) : spec.max_len };
    }

    template <typename V, typename D = std::int32_t>
    static inline V resolve_relative_value(const std::uint8_t* pos, const as_relative_value<V, D>& spec) noexcept
    {
        const auto* target = resolve_relative<const std::uint8_t*>(
            pos, as_relative<D>{ spec.offset, spec.disp_offset, spec.instr_size });
        return resolve_value(target, as_value<V>{ 0 });
    }

    template <typename T>
    static HEXMATCH_NOINLINE bool search_result(std::uint8_t* pos,  // Match start address returned by the scanner
                                                std::size_t offset, // Byte offset from the match start; base = pos + offset
                                                T& address,         // Output: the resulting value or address (pointer or integer type)
                                                std::size_t size,   // match_constant only: bytes to read at base, one of 1/2/4/8
                                                match_type type     // How to interpret base: constant value / rel32 call-jmp target / raw address
    )
    {
        const auto off = static_cast<std::ptrdiff_t>(offset);

        switch (type) {
            case match_constant:
                switch (size) {
                    case 1: address = details::address_cast<T>(resolve_value(pos, as_value<std::uint8_t>{ off }));  return false;
                    case 2: address = details::address_cast<T>(resolve_value(pos, as_value<std::uint16_t>{ off })); return false;
                    case 4: address = details::address_cast<T>(resolve_value(pos, as_value<std::uint32_t>{ off })); return false;
                    case 8: address = details::address_cast<T>(resolve_value(pos, as_value<std::uint64_t>{ off })); return false;
                    default: break;
                }
                return true;
            case match_imm:
                address = resolve_relative<T>(pos, as_relative{ off });
                return false;
            case match_address:
                address = resolve_address<T>(pos, as_address{ off });
                return false;
            default: break;
        }

        return true;
    }

    template <typename T> struct mode_traits;
    template <> struct mode_traits<scalar> { using type = scalar; };
    template <> struct mode_traits<sse2> { using type = sse2; };
    template <> struct mode_traits<sse41> { using type = sse41; };
    template <> struct mode_traits<avx2> { using type = avx2; };
    template <> struct mode_traits<avx512> { using type = avx512; };
    template <> struct mode_traits<neon> { using type = neon; };

    template <typename T>
    inline constexpr bool is_text_v = std::is_convertible_v<const T&, std::string_view>;

    template <typename K, typename = void>
    struct pattern_traits;

    template <typename K>
    struct pattern_traits<K, std::enable_if_t<is_text_v<K>>>
    {
        static inline bool resolve(const K& keyword,
                                   std::vector<std::uint16_t>& buffer
        )
        {
            if constexpr (std::is_pointer_v<K>) {
                if (keyword == nullptr) {
                    return true;
                }
            }

            std::string_view sv(keyword);
            if (sv.empty() || parser_pattern(sv, buffer)) {
                return true;
            }

            return false;
        }
    };

    template <>
    struct pattern_traits<std::vector<std::uint16_t>>
    {
        static inline bool resolve(const std::vector<std::uint16_t>& keyword,
                                   std::vector<std::uint16_t>& buffer
        ) noexcept
        {
            if (keyword.empty() ||
                std::ranges::any_of(keyword, [] (std::uint16_t w) noexcept {
                return !is_valid_byte_mask(HIBYTE(w));
            })) {
                return true;
            }

            buffer = keyword;

            return false;
        }
    };

    template <>
    struct pattern_traits<std::span<const std::uint16_t>>
    {
        static inline bool resolve(const std::span<const std::uint16_t>& keyword,
                                   std::vector<std::uint16_t>& buffer
        )
        {
            if (keyword.empty() ||
                std::ranges::any_of(keyword, [] (std::uint16_t w) noexcept {
                return !is_valid_byte_mask(HIBYTE(w));
            })) {
                return true;
            }

            buffer.assign(keyword.begin(), keyword.end());

            return false;
        }
    };

    template <typename T> struct simd_traits;

    template <> struct simd_traits<scalar>
    {
        using type = std::conditional_t<sizeof(std::uintptr_t) == 8, std::uint64_t, std::uint32_t>;
        using mask_type = type;
        static constexpr std::size_t block = sizeof(type);

        static HEXMATCH_FORCEINLINE type zero() noexcept { return 0; }
        static HEXMATCH_FORCEINLINE type set1(std::uint8_t v) noexcept
        {
            return static_cast<type>(0x0101010101010101ULL) * v;
        }
        static HEXMATCH_FORCEINLINE type load(const void* p) noexcept
        {
            type v = 0;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }
        static HEXMATCH_FORCEINLINE void store(void* p, type v) noexcept
        {
            std::memcpy(p, &v, sizeof(v));
        }
        static HEXMATCH_FORCEINLINE void store_aligned(void* p, type v) noexcept
        {
            std::memcpy(p, &v, sizeof(v));
        }
        static HEXMATCH_FORCEINLINE bool is_zero(type a) noexcept { return a == 0; }
    };

#if HEXMATCH_HAS_SSE2
    template <> struct simd_traits<sse2>
    {
        using type = __m128i;
        using mask_type = std::uint16_t;

        static constexpr std::size_t block = sizeof(type);
        static inline type zero() noexcept { return _mm_setzero_si128(); }
        static inline type cmpeq(type a, type b) noexcept { return _mm_cmpeq_epi8(a, b); }
        static inline type band(type a, type b) noexcept { return _mm_and_si128(a, b); }
        static inline type bor(type a, type b) noexcept { return _mm_or_si128(a, b); }
        static inline mask_type movemask(type a) noexcept { return static_cast<mask_type>(_mm_movemask_epi8(a)); }
        static inline bool testz(type a) noexcept { return _mm_movemask_epi8(a) == 0; }
        static inline bool is_zero(type a) noexcept { return _mm_movemask_epi8(_mm_cmpeq_epi8(a, _mm_setzero_si128())) == 0xFFFF; }
        static inline type set1(std::uint8_t v) noexcept { return _mm_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm_loadu_si128(static_cast<const type*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return _mm_load_si128(static_cast<const type*>(p)); }
        static inline void store(void* p, type v) noexcept { _mm_storeu_si128(static_cast<type*>(p), v); }
        static inline void store_aligned(void* p, type v) noexcept { _mm_store_si128(static_cast<type*>(p), v); }
        static inline void stream(void* p, type v) noexcept { _mm_stream_si128(static_cast<type*>(p), v); }
        static inline void sfence() noexcept { _mm_sfence(); }
        static inline type unpacklo_epi8(type a, type b) noexcept { return _mm_unpacklo_epi8(a, b); }
        static inline type unpackhi_epi8(type a, type b) noexcept { return _mm_unpackhi_epi8(a, b); }
        static inline type unpacklo_epi16(type a, type b) noexcept { return _mm_unpacklo_epi16(a, b); }
        static inline type unpackhi_epi16(type a, type b) noexcept { return _mm_unpackhi_epi16(a, b); }
        static inline type unpacklo_epi32(type a, type b) noexcept { return _mm_unpacklo_epi32(a, b); }
        static inline type unpackhi_epi32(type a, type b) noexcept { return _mm_unpackhi_epi32(a, b); }
        static inline mask_type cmpeq_mask(type a, type b) noexcept
        {
            return static_cast<mask_type>(_mm_movemask_epi8(_mm_cmpeq_epi8(a, b)));  // 16 位
        }
        static inline mask_type cmpeq_mask(type a, type b, type c, type d) noexcept
        {
            return static_cast<mask_type>(_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, b),
                                                                          _mm_cmpeq_epi8(c, d))));
        }
        static inline bool equal(type a, type b) noexcept
        {
            return cmpeq_mask(a, b) == 0xFFFF;
        }
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_and_si128(_mm_xor_si128(mem, pat), mask), _mm_setzero_si128())) == 0xFFFF;
        }
    };
#endif

#if HEXMATCH_HAS_SSE41
    template <> struct simd_traits<sse41>
    {
        using type = __m128i;
        using mask_type = std::uint16_t;

        static constexpr std::size_t block = sizeof(type);
        static inline type zero() noexcept { return _mm_setzero_si128(); }
        static inline type cmpeq(type a, type b) noexcept { return _mm_cmpeq_epi8(a, b); }
        static inline type band(type a, type b) noexcept { return _mm_and_si128(a, b); }
        static inline type bor(type a, type b) noexcept { return _mm_or_si128(a, b); }
        static inline mask_type movemask(type a) noexcept { return static_cast<mask_type>(_mm_movemask_epi8(a)); }
        static inline bool testz(type a) noexcept { return _mm_testz_si128(a, a) != 0; }
        static inline bool is_zero(type a) noexcept { return _mm_testz_si128(a, a) != 0; }
        static inline type set1(std::uint8_t v) noexcept { return _mm_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm_loadu_si128(static_cast<const type*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return _mm_load_si128(static_cast<const type*>(p)); }
        static inline void store(void* p, type v) noexcept { _mm_storeu_si128(static_cast<type*>(p), v); }
        static inline void store_aligned(void* p, type v) noexcept { _mm_store_si128(static_cast<type*>(p), v); }
        static inline void stream(void* p, type v) noexcept { _mm_stream_si128(static_cast<type*>(p), v); }
        static inline void sfence() noexcept { _mm_sfence(); }
        static inline type unpacklo_epi8(type a, type b) noexcept { return _mm_unpacklo_epi8(a, b); }
        static inline type unpackhi_epi8(type a, type b) noexcept { return _mm_unpackhi_epi8(a, b); }
        static inline type unpacklo_epi16(type a, type b) noexcept { return _mm_unpacklo_epi16(a, b); }
        static inline type unpackhi_epi16(type a, type b) noexcept { return _mm_unpackhi_epi16(a, b); }
        static inline type unpacklo_epi32(type a, type b) noexcept { return _mm_unpacklo_epi32(a, b); }
        static inline type unpackhi_epi32(type a, type b) noexcept { return _mm_unpackhi_epi32(a, b); }
        static inline mask_type cmpeq_mask(type a, type b) noexcept
        {
            return static_cast<mask_type>(_mm_movemask_epi8(_mm_cmpeq_epi8(a, b)));
        }
        static inline mask_type cmpeq_mask(type a, type b, type c, type d) noexcept
        {
            return static_cast<mask_type>(_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, b),
                                                                          _mm_cmpeq_epi8(c, d))));
        }
        static inline bool equal(type a, type b) noexcept
        {
            return cmpeq_mask(a, b) == 0xFFFF;
        }
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return _mm_testz_si128(_mm_xor_si128(mem, pat), mask) != 0;
        }
    };
#endif

#if HEXMATCH_HAS_AVX2
    template <> struct simd_traits<avx2>
    {
        using type = __m256i;
        using mask_type = std::uint32_t;

        static constexpr std::size_t block = sizeof(type);
        static inline type zero() noexcept { return _mm256_setzero_si256(); }
        static inline type cmpeq(type a, type b) noexcept { return _mm256_cmpeq_epi8(a, b); }
        static inline type bor(type a, type b) noexcept { return _mm256_or_si256(a, b); }
        static inline mask_type movemask(type a) noexcept { return static_cast<mask_type>(_mm256_movemask_epi8(a)); }
        static inline bool testz(type a) noexcept { return _mm256_testz_si256(a, a) != 0; }
        static inline bool is_zero(type a) noexcept { return _mm256_testz_si256(a, a) != 0; }
        static inline type set1(std::uint8_t v) noexcept { return _mm256_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm256_loadu_si256(static_cast<const type*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return _mm256_load_si256(static_cast<const type*>(p)); }
        static inline void store(void* p, type v) noexcept { _mm256_storeu_si256(static_cast<type*>(p), v); }
        static inline void store_aligned(void* p, type v) noexcept { _mm256_store_si256(static_cast<type*>(p), v); }
        static inline void stream(void* p, type v) noexcept { _mm256_stream_si256(static_cast<type*>(p), v); }
        static inline void sfence() noexcept { _mm_sfence(); }
        static inline type unpacklo_epi8(type a, type b) noexcept { return _mm256_unpacklo_epi8(a, b); }
        static inline type unpackhi_epi8(type a, type b) noexcept { return _mm256_unpackhi_epi8(a, b); }
        static inline type unpacklo_epi16(type a, type b) noexcept { return _mm256_unpacklo_epi16(a, b); }
        static inline type unpackhi_epi16(type a, type b) noexcept { return _mm256_unpackhi_epi16(a, b); }
        static inline type unpacklo_epi32(type a, type b) noexcept { return _mm256_unpacklo_epi32(a, b); }
        static inline type unpackhi_epi32(type a, type b) noexcept { return _mm256_unpackhi_epi32(a, b); }
        static inline type band(type a, type b) noexcept { return _mm256_and_si256(a, b); }
        static inline mask_type cmpeq_mask(type a, type b) noexcept
        {
            return static_cast<mask_type>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(a, b)));  // 32 位
        }
        static inline mask_type cmpeq_mask(type a, type b, type c, type d) noexcept
        {
            return static_cast<mask_type>(_mm256_movemask_epi8(_mm256_and_si256(_mm256_cmpeq_epi8(a, b),
                                                                                _mm256_cmpeq_epi8(c, d))));
        }
        static inline bool equal(type a, type b) noexcept
        {
            return cmpeq_mask(a, b) == 0xFFFFFFFFu;
        }
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return _mm256_testz_si256(_mm256_xor_si256(mem, pat), mask) != 0;
        }
    };
#endif

#if HEXMATCH_HAS_AVX512
    template <> struct simd_traits<avx512>
    {
        using type = __m512i;
        using mask_type = std::uint64_t;
        static constexpr std::size_t block = sizeof(type);
        static inline type zero() noexcept { return _mm512_setzero_si512(); }
        static inline type set1(std::uint8_t v) noexcept { return _mm512_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm512_loadu_si512(p); }
        static inline type load_aligned(const void* p) noexcept { return _mm512_load_si512(static_cast<const type*>(p)); }
        static inline void store(void* p, type v) noexcept { _mm512_storeu_si512(p, v); }
        static inline void store_aligned(void* p, type v) noexcept { _mm512_store_si512(static_cast<type*>(p), v); }
        static inline void stream(void* p, type v) noexcept { _mm512_stream_si512(static_cast<type*>(p), v); }
        static inline void sfence() noexcept { _mm_sfence(); }
        static inline type unpacklo_epi8(type a, type b) noexcept { return _mm512_unpacklo_epi8(a, b); }
        static inline type unpackhi_epi8(type a, type b) noexcept { return _mm512_unpackhi_epi8(a, b); }
        static inline type unpacklo_epi16(type a, type b) noexcept { return _mm512_unpacklo_epi16(a, b); }
        static inline type unpackhi_epi16(type a, type b) noexcept { return _mm512_unpackhi_epi16(a, b); }
        static inline type unpacklo_epi32(type a, type b) noexcept { return _mm512_unpacklo_epi32(a, b); }
        static inline type unpackhi_epi32(type a, type b) noexcept { return _mm512_unpackhi_epi32(a, b); }
        static inline type band(type a, type b) noexcept { return _mm512_and_si512(a, b); }
        static inline type bor(type a, type b) noexcept { return _mm512_or_si512(a, b); }
        static inline bool is_zero(type a) noexcept { return _mm512_test_epi64_mask(a, a) == 0; }
        static inline mask_type kor(mask_type a, mask_type b) noexcept
        {
            return static_cast<mask_type>(_kor_mask64(static_cast<__mmask64>(a), static_cast<__mmask64>(b)));
        }
        static inline bool kortestz(mask_type a, mask_type b) noexcept
        {
            return _kortestz_mask64_u8(static_cast<__mmask64>(a), static_cast<__mmask64>(b)) != 0;
        }
        static inline mask_type cmpeq_mask(type a, type b) noexcept
        {
            return static_cast<mask_type>(_mm512_cmpeq_epi8_mask(a, b));
        }
        static inline mask_type cmpeq_mask(type a, type b, type c, type d) noexcept
        {
            return static_cast<mask_type>(_mm512_mask_cmpeq_epi8_mask(_mm512_cmpeq_epi8_mask(a, b), c, d));
        }
        static inline bool equal(type a, type b) noexcept
        {
            return cmpeq_mask(a, b) == ~static_cast<mask_type>(0);
        }
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return _mm512_test_epi8_mask(_mm512_xor_si512(mem, pat), mask) == 0;
        }
    };
#endif

#if HEXMATCH_HAS_NEON
    template <> struct simd_traits<neon>
    {
        using type = uint8x16_t;
        using mask_type = std::uint16_t;

        static constexpr std::size_t block = sizeof(type);
        static inline type zero() noexcept { return vdupq_n_u8(0); }
        static inline type cmpeq(type a, type b) noexcept { return vceqq_u8(a, b); }
        static inline type band(type a, type b) noexcept { return vandq_u8(a, b); }
        static inline type bor(type a, type b) noexcept { return vorrq_u8(a, b); }
        static inline mask_type movemask(type a) noexcept
        {
            alignas(16) static constexpr std::uint8_t weights[16] = {
                1, 2, 4, 8, 16, 32, 64, 128,
                1, 2, 4, 8, 16, 32, 64, 128
            };
            const uint8x16_t masked = vandq_u8(a, vld1q_u8(weights));
#if HEXMATCH_ARCH_ARM64
            const std::uint8_t lo = vaddv_u8(vget_low_u8(masked));
            const std::uint8_t hi = vaddv_u8(vget_high_u8(masked));
#else
            uint8x8_t lo_v = vpadd_u8(vget_low_u8(masked), vget_low_u8(masked));
            lo_v = vpadd_u8(lo_v, lo_v);
            lo_v = vpadd_u8(lo_v, lo_v);
            uint8x8_t hi_v = vpadd_u8(vget_high_u8(masked), vget_high_u8(masked));
            hi_v = vpadd_u8(hi_v, hi_v);
            hi_v = vpadd_u8(hi_v, hi_v);
            const std::uint8_t lo = vget_lane_u8(lo_v, 0);
            const std::uint8_t hi = vget_lane_u8(hi_v, 0);
#endif
            return static_cast<mask_type>(static_cast<std::uint16_t>(lo) | (static_cast<std::uint16_t>(hi) << 8));
        }
        static inline bool testz(type a) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vmaxvq_u8(a) == 0;
#else
            const uint32x4_t v = vreinterpretq_u32_u8(a);
            const uint32x2_t o = vorr_u32(vget_low_u32(v), vget_high_u32(v));
            return vget_lane_u32(vpmax_u32(o, o), 0) == 0;
#endif
        }
        static inline bool is_zero(type a) noexcept { return testz(a); }
        static inline type set1(std::uint8_t v) noexcept { return vdupq_n_u8(v); }
        static inline type load(const void* p) noexcept { return vld1q_u8(static_cast<const std::uint8_t*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return vld1q_u8(static_cast<const std::uint8_t*>(p)); }
        static inline void store(void* p, type v) noexcept { vst1q_u8(static_cast<std::uint8_t*>(p), v); }
        static inline void store_aligned(void* p, type v) noexcept { vst1q_u8(static_cast<std::uint8_t*>(p), v); }
        static inline type unpacklo_epi8(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vzip1q_u8(a, b);
#else
            return vzipq_u8(a, b).val[0];
#endif
        }
        static inline type unpackhi_epi8(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vzip2q_u8(a, b);
#else
            return vzipq_u8(a, b).val[1];
#endif
        }
        static inline type unpacklo_epi16(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vreinterpretq_u8_u16(vzip1q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
#else
            return vreinterpretq_u8_u16(vzipq_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)).val[0]);
#endif
        }
        static inline type unpackhi_epi16(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vreinterpretq_u8_u16(vzip2q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
#else
            return vreinterpretq_u8_u16(vzipq_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)).val[1]);
#endif
        }
        static inline type unpacklo_epi32(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vreinterpretq_u8_u32(vzip1q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
#else
            return vreinterpretq_u8_u32(vzipq_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)).val[0]);
#endif
        }
        static inline type unpackhi_epi32(type a, type b) noexcept
        {
#if HEXMATCH_ARCH_ARM64
            return vreinterpretq_u8_u32(vzip2q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
#else
            return vreinterpretq_u8_u32(vzipq_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)).val[1]);
#endif
        }
        static inline mask_type cmpeq_mask(type a, type b) noexcept
        {
            return movemask(vceqq_u8(a, b));
        }
        static inline mask_type cmpeq_mask(type a, type b, type c, type d) noexcept
        {
            return movemask(vandq_u8(vceqq_u8(a, b), vceqq_u8(c, d)));
        }
        static inline bool equal(type a, type b) noexcept
        {
            return cmpeq_mask(a, b) == 0xFFFF;
        }
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return testz(vandq_u8(veorq_u8(mem, pat), mask));
        }
    };
#endif

    template <typename T>
    struct matcher
    {
        using traits = simd_traits<T>;

        static constexpr std::size_t block = traits::block;

        struct alignas(block) block_pair
        {
            std::array<std::uint8_t, block> pattern{};
            std::array<std::uint8_t, block> mask{};
        };

        struct context
        {
            std::vector<block_pair> pairs;
            std::size_t size;
            std::size_t blocks;                                 // 完整块数
            std::size_t tail;                                   // 尾部字节数
            std::size_t tail_pos;
        };

        static inline context prepare(const std::vector<std::uint16_t>& keyword)
        {
            const std::size_t count = (keyword.size() + block - 1) / block;

            // Partition the pattern into `blocks` full SIMD blocks plus an optional
            // trailing partial block of `tail` bytes (0..block-1).
            const std::size_t size = keyword.size();
            const std::size_t blocks = size / block;
            const std::size_t tail = size % block;

            // Start offset of the tail block:
            // - For patterns >= block: align to the end of the pattern (size - block)
            //   so match() can load a full block strictly inside [pos, pos + size).
            // - For patterns < block: start at 0; remaining bytes stay zero-padded.
            const std::size_t tail_pos = (size >= block) ? (size - block) : 0;

            // Allocate zero-initialized, block-aligned pattern/mask pairs.
            context ctx{ std::vector<block_pair>(count),
                         size, blocks, tail, tail_pos };

            for (std::size_t i = 0; i < count; ++i) {
                // On the tail block (i == blocks, only reachable when tail != 0),
                // align to tail_pos (size - block for patterns >= block, or 0 otherwise).
                std::size_t block_offset = (i == blocks) ? tail_pos : (i * block);
                std::size_t block_size = std::min<std::size_t>(block, size - block_offset);
                for (std::size_t j = 0; j < block_size; ++j) {
                    std::uint16_t word = keyword[block_offset + j];
                    ctx.pairs[i].mask[j] = HIBYTE(word);        // mask, see "Pattern word layout"
                    ctx.pairs[i].pattern[j] = canonical_pattern_byte(
                        HIBYTE(word), LOBYTE(word));            // canonicalize value
                }
            }

            return ctx;
        }

        // Compares a single `block`-byte window at `pos` against a pre-packed pattern/mask pair.
        // Caller must guarantee at least `block` readable bytes starting at `pos`.
        static HEXMATCH_FORCEINLINE bool match_block(const std::uint8_t* pos,
                                                     const block_pair& pair) noexcept
        {
            return traits::match(traits::load(pos),
                                 traits::load_aligned(pair.pattern.data()),
                                 traits::load_aligned(pair.mask.data()));
        }

        // Fast SIMD tail check using the pre-aligned tail block at `ctx.tail_pos`.
        // Safe when `ctx.blocks != 0` (covers [pos + size - block, pos + size)) or
        // when `ctx.blocks == 0 && remain >= block` (trailing bytes have mask == 0).
        static HEXMATCH_FORCEINLINE bool match_tail_simd(const std::uint8_t* pos,
                                                         const context& ctx) noexcept
        {
            return match_block(pos + ctx.tail_pos, ctx.pairs[ctx.blocks]);
        }

        // Compares all complete `block`-byte chunks of the pattern in order.
        // Returns false on the first mismatch.
        static HEXMATCH_FORCEINLINE bool match_full_blocks(const std::uint8_t* pos,
                                                           const context& ctx) noexcept
        {
            for (std::size_t i = 0; i < ctx.blocks; ++i)
            {
                if (!match_block(pos + i * block, ctx.pairs[i])) {
                    return false;
                }
            }

            return true;
        }

        // Byte-by-byte tail fallback used only when `ctx.blocks == 0 && remain < block`,
        // where a full-block SIMD load would read past the end of the scan range.
        static inline bool match_tail_scalar(const std::uint8_t* pos,
                                             const context& ctx) noexcept
        {
            const auto& tail_pair = ctx.pairs[ctx.blocks];

            for (std::size_t i = 0; i < ctx.tail; ++i)
            {
                if (!mask_match_byte(pos[i], tail_pair.mask[i], tail_pair.pattern[i])) {
                    return false;
                }
            }

            return true;
        }

        // Verifies the full pattern starting at `pos` with `remain` readable bytes left.
        // Checks complete blocks first, then dispatches the trailing partial block to
        // either the full-block SIMD path or the bounds-safe scalar fallback.
        static inline bool match(const std::uint8_t* pos,
                                 std::size_t remain,
                                 const context& ctx) noexcept
        {
            if (!match_full_blocks(pos, ctx))
                return false;

            if (ctx.tail == 0)
                return true;

            if (ctx.size > remain) [[unlikely]]
                return false;

            if (ctx.blocks != 0 || remain >= block) [[likely]] {
                return match_tail_simd(pos, ctx);
            }

            return match_tail_scalar(pos, ctx);
        }
    };

    template <>
    struct matcher<scalar>
    {
        struct context
        {
            std::vector<std::uint8_t> patterns;
            std::vector<std::uint8_t> masks;
            std::size_t size;
        };

        static inline context prepare(const std::vector<std::uint16_t>& keyword)
        {
            context ctx =
            {
                std::vector<std::uint8_t>{},
                std::vector<std::uint8_t>{},
                keyword.size(),
            };

            for (std::size_t i = 0, n = keyword.size(); i < n; ++i)
            {
                std::uint16_t word = keyword[i];
                std::uint8_t mask = HIBYTE(word);
                ctx.masks.push_back(mask);                 // mask, see "Pattern word layout"
                ctx.patterns.push_back(
                    canonical_pattern_byte(mask, LOBYTE(word))); // canonicalized value
            }

            return ctx;
        }

        static inline bool match(const std::uint8_t* pos, std::size_t, const context& ctx) noexcept
        {
            for (std::size_t i = 0, n = ctx.size; i < n; ++i)
            {
                if (!mask_match_byte(pos[i], ctx.masks[i], ctx.patterns[i])) {
                    return false;
                }
            }

            return true;
        }
    };

    template <typename T>
    struct scan_traits;

    template <>
    struct scan_traits<scalar>
    {
        using traits = simd_traits<scalar>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 64;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 2048;       // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;       // L2
            if (bytes <= 64u * 1024 * 1024)  return 16384;      // L3
            return 4096;                                        // DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
#if HEXMATCH_ARCH_X86
            _mm_prefetch(reinterpret_cast<const char*>(cursor + distance), _MM_HINT_T0);
#elif defined(__GNUC__) || defined(__clang__)
            __builtin_prefetch(cursor + distance, 0, 3);
#elif defined(_MSC_VER) && (HEXMATCH_ARCH_ARM64 || HEXMATCH_ARCH_ARM32)
            __prefetch(cursor + distance);
#else
            (void)cursor;
            (void)distance;
#endif
        }

        /*
         * Cold path: builds the exact 64-bit candidate bitmap for one stride (64B) block.
         *
         * Parameters:
         *   p0, p1 : Start of each anchor's window in the current block;
         *            `stride` bytes are read from each
         *   v0, v1 : Anchor bytes broadcast across a full machine word
         *
         * Returns:
         *   Bit k is set when both p0[k] and p1[k] match their anchor bytes.
         *   This is an anchor hit only; matcher must still verify the full pattern.
         *
         * How it works:
         *   1. d = (w0 ^ v0) | (w1 ^ v1) has a zero byte wherever both anchors match.
         *   2. ~(((d & lo7) + lo7) | d | lo7) turns zero bytes into 0x80 and all
         *      others into 0x00. Each per-byte sum is at most 0xFE, so no carry
         *      crosses a byte boundary.
         *   3. Multiplying by `magic` and shifting right packs the per-byte flags
         *      into contiguous bits.
         *
         * Notes:
         *   - Supports both little-endian and big-endian byte order via std::endian::native.
         *   - No bounds checking: `stride` bytes must be readable at both p0 and p1.
         */
        static HEXMATCH_NOINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                            const std::uint8_t* p1,
                                                            vec_t v0,
                                                            vec_t v1) noexcept
        {
            static_assert(std::endian::native == std::endian::little ||
                          std::endian::native == std::endian::big,
                          "mixed-endian platforms are not supported");

            constexpr bool is_be = (std::endian::native == std::endian::big);
            constexpr vec_t lo7 = static_cast<vec_t>(0x7F7F7F7F7F7F7F7FULL);
            constexpr vec_t magic = static_cast<vec_t>(sizeof(vec_t) == 8
                                                       ? (is_be ? 0x8040201008040201ULL : 0x0102040810204080ULL)
                                                       : (is_be ? 0x08040201ULL : 0x01020408ULL));

            std::uint64_t bits = 0;

            for (std::size_t j = 0; j < stride; j += traits::block)
            {
                vec_t d = (traits::load(p0 + j) ^ v0) | (traits::load(p1 + j) ^ v1);
                vec_t z = static_cast<vec_t>(~(((d & lo7) + lo7) | d | lo7));
                bits |= static_cast<std::uint64_t>(static_cast<vec_t>((z >> 7) * magic)
                                                   >> (traits::block * 8 - 8)) << j;
            }

            return bits;
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            constexpr vec_t ones = static_cast<vec_t>(0x0101010101010101ULL);
            constexpr vec_t highs = static_cast<vec_t>(0x8080808080808080ULL);
            vec_t acc0 = 0, acc1 = 0;

            for (std::size_t j = 0; j < stride; j += traits::block * 2)
            {
                vec_t d0 = (traits::load(p0 + j) ^ v0) | (traits::load(p1 + j) ^ v1);
                vec_t d1 = (traits::load(p0 + j + traits::block) ^ v0) | (traits::load(p1 + j + traits::block) ^ v1);
                acc0 |= (d0 - ones) & ~d0;
                acc1 |= (d1 - ones) & ~d1;
            }

            return ((acc0 | acc1) & highs) != 0;
        }
    };

#if HEXMATCH_HAS_SSE2
    // SSE2 (4 x 16B = 64B)
    template <>
    struct scan_traits<sse2>
    {
        using traits = simd_traits<sse2>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 64;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 2048;       // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;       // L2
            if (bytes <= 64u * 1024 * 1024)  return 16384;      // L3
            return 8192;                                        // DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
            _mm_prefetch(reinterpret_cast<const char*>(cursor + distance), _MM_HINT_T0);
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            const auto h01 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 0), v0),
                                                      traits::cmpeq(traits::load(p1 + 0), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 16), v0),
                                                      traits::cmpeq(traits::load(p1 + 16), v1)));
            const auto h23 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 32), v0),
                                                      traits::cmpeq(traits::load(p1 + 32), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 48), v0),
                                                      traits::cmpeq(traits::load(p1 + 48), v1)));

            return _mm_movemask_epi8(traits::bor(h01, h23)) != 0;
        }

        static HEXMATCH_FORCEINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                               const std::uint8_t* p1,
                                                               vec_t v0,
                                                               vec_t v1) noexcept
        {
            return static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 0), v0, traits::load(p1 + 0), v1))
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 16), v0, traits::load(p1 + 16), v1)) << 16)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 32), v0, traits::load(p1 + 32), v1)) << 32)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 48), v0, traits::load(p1 + 48), v1)) << 48);
        }
    };
#endif

#if HEXMATCH_HAS_SSE41
    // SSE4.1 (4 x 16B = 64B, uses PTEST)
    template <>
    struct scan_traits<sse41>
    {
        using traits = simd_traits<sse41>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 64;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 2048;       // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;       // L2
            if (bytes <= 64u * 1024 * 1024)  return 16384;      // L3
            return 8192;                                        // DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
            _mm_prefetch(reinterpret_cast<const char*>(cursor + distance), _MM_HINT_T0);
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            const auto h01 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 0), v0),
                                                      traits::cmpeq(traits::load(p1 + 0), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 16), v0),
                                                      traits::cmpeq(traits::load(p1 + 16), v1)));
            const auto h23 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 32), v0),
                                                      traits::cmpeq(traits::load(p1 + 32), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 48), v0),
                                                      traits::cmpeq(traits::load(p1 + 48), v1)));

            const auto acc = traits::bor(h01, h23);
            return _mm_testz_si128(acc, acc) == 0;
        }

        static HEXMATCH_FORCEINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                               const std::uint8_t* p1,
                                                               vec_t v0,
                                                               vec_t v1) noexcept
        {
            return static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 0), v0, traits::load(p1 + 0), v1))
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 16), v0, traits::load(p1 + 16), v1)) << 16)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 32), v0, traits::load(p1 + 32), v1)) << 32)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 48), v0, traits::load(p1 + 48), v1)) << 48);
        }
    };
#endif

#if HEXMATCH_HAS_AVX2
    // AVX2 (4 x 32B = 128B)
    template <>
    struct scan_traits<avx2>
    {
        using traits = simd_traits<avx2>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 128;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 2048;       // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;       // L2
            if (bytes <= 64u * 1024 * 1024)  return 16384;      // L3
            return 8192;                                        // DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
            const char* pf = reinterpret_cast<const char*>(cursor + distance);
            _mm_prefetch(pf, _MM_HINT_T0);
            _mm_prefetch(pf + 64, _MM_HINT_T0);
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            const auto h01 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 0), v0),
                                                      traits::cmpeq(traits::load(p1 + 0), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 32), v0),
                                                      traits::cmpeq(traits::load(p1 + 32), v1)));
            const auto h23 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 64), v0),
                                                      traits::cmpeq(traits::load(p1 + 64), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 96), v0),
                                                      traits::cmpeq(traits::load(p1 + 96), v1)));

            return !traits::testz(traits::bor(h01, h23));
        }

        static HEXMATCH_FORCEINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                               const std::uint8_t* p1,
                                                               vec_t v0,
                                                               vec_t v1) noexcept
        {
            const std::uint64_t lo = traits::cmpeq_mask(traits::load(p0), v0, traits::load(p1), v1);
            const std::uint64_t hi = traits::cmpeq_mask(traits::load(p0 + 32), v0, traits::load(p1 + 32), v1);
            return lo | (hi << 32);
        }
    };
#endif

#if HEXMATCH_HAS_AVX512
    // AVX-512 (4 x 64B = 256B)
    template <>
    struct scan_traits<avx512>
    {
        using traits = simd_traits<avx512>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 256;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 1024;  // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;  // L2
            return 8192;                                   // L3 / DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
            const char* pf = reinterpret_cast<const char*>(cursor + distance);
            _mm_prefetch(pf, _MM_HINT_T0);
            _mm_prefetch(pf + 64, _MM_HINT_T0);
            _mm_prefetch(pf + 128, _MM_HINT_T0);
            _mm_prefetch(pf + 192, _MM_HINT_T0);
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            const auto m0 = traits::cmpeq_mask(traits::load(p0 + 0), v0, traits::load(p1 + 0), v1);
            const auto m1 = traits::cmpeq_mask(traits::load(p0 + 64), v0, traits::load(p1 + 64), v1);
            const auto m2 = traits::cmpeq_mask(traits::load(p0 + 128), v0, traits::load(p1 + 128), v1);
            const auto m3 = traits::cmpeq_mask(traits::load(p0 + 192), v0, traits::load(p1 + 192), v1);

            return !traits::kortestz(traits::kor(m0, m1), traits::kor(m2, m3));
        }

        static HEXMATCH_FORCEINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                               const std::uint8_t* p1,
                                                               vec_t v0,
                                                               vec_t v1) noexcept
        {
            return traits::cmpeq_mask(traits::load(p0), v0, traits::load(p1), v1);
        }
    };
#endif

#if HEXMATCH_HAS_NEON
    // NEON (4 x 16B = 64B)
    template <>
    struct scan_traits<neon>
    {
        using traits = simd_traits<neon>;
        using vec_t = typename traits::type;
        static constexpr std::size_t stride = 64;

        static constexpr std::size_t prefetch_distance(std::size_t bytes) noexcept
        {
            if (bytes <= 64u * 1024)         return 2048;       // L1 / small
            if (bytes <= 2u * 1024 * 1024)   return 4096;       // L2
            if (bytes <= 64u * 1024 * 1024)  return 16384;      // L3
            return 8192;                                        // DRAM
        }

        static HEXMATCH_FORCEINLINE void prefetch(const std::uint8_t* cursor, std::size_t distance) noexcept
        {
#if defined(__GNUC__) || defined(__clang__)
            __builtin_prefetch(cursor + distance, 0, 3);
#elif defined(_MSC_VER)
            __prefetch(cursor + distance);
#else
            (void)cursor;
            (void)distance;
#endif
        }

        static HEXMATCH_FORCEINLINE bool cmpeq_mask(const std::uint8_t* p0,
                                                    const std::uint8_t* p1,
                                                    vec_t v0,
                                                    vec_t v1) noexcept
        {
            const auto h01 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 0), v0),
                                                      traits::cmpeq(traits::load(p1 + 0), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 16), v0),
                                                      traits::cmpeq(traits::load(p1 + 16), v1)));
            const auto h23 = traits::bor(traits::band(traits::cmpeq(traits::load(p0 + 32), v0),
                                                      traits::cmpeq(traits::load(p1 + 32), v1)),
                                         traits::band(traits::cmpeq(traits::load(p0 + 48), v0),
                                                      traits::cmpeq(traits::load(p1 + 48), v1)));

            return !traits::testz(traits::bor(h01, h23));
        }

        static HEXMATCH_FORCEINLINE std::uint64_t cmpeq_mask64(const std::uint8_t* p0,
                                                               const std::uint8_t* p1,
                                                               vec_t v0,
                                                               vec_t v1) noexcept
        {
            return static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 0), v0, traits::load(p1 + 0), v1))
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 16), v0, traits::load(p1 + 16), v1)) << 16)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 32), v0, traits::load(p1 + 32), v1)) << 32)
                | (static_cast<std::uint64_t>(traits::cmpeq_mask(traits::load(p0 + 48), v0, traits::load(p1 + 48), v1)) << 48);
        }
    };
#endif

    template <typename T>
    struct anchor
    {
        struct simd_impl
        {
            using traits = simd_traits<T>;
            using mask_t = typename traits::mask_type;
            using type_t = typename traits::type;

            using matcher_t = matcher<T>;

            // Walks a 64-bit candidate bitmap for the 64B sub-window at `sub` from
            // lowest set bit to highest. Verifies each candidate with matcher_t::match()
            // and stops when `filter` returns true or the 1-based `index` is reached.
            // Returns the matched address, or nullptr if no candidate matches.
            template <typename F>
            static HEXMATCH_FORCEINLINE std::uint8_t* match_mask64(std::uint64_t m,
                                                                   std::uint8_t* sub,
                                                                   std::uint8_t* end,
                                                                   std::size_t remain,
                                                                   const typename matcher_t::context& ctx,
                                                                   std::size_t& matches,
                                                                   std::size_t index,
                                                                   F&& filter)
            {
                // Iterate over set bits using Brian Kernighan's trick (clears lowest set bit).
                for (; m; m &= (m - 1))
                {
                    std::size_t bit = static_cast<std::size_t>(std::countr_zero(m));
                    std::uint8_t* cursor = sub + bit;
                    // Candidates are strictly increasing; once one passes `end`, the rest do too.
                    if (cursor > end) [[unlikely]] {
                        return nullptr;
                    }

                    // Verify full pattern and notify filter / check target match index.
                    if (matcher_t::match(cursor, remain - bit, ctx) &&
                        (details::notify(filter, cursor, ++matches) || matches == index)) {
                        return cursor;
                    }
                }

                return nullptr;
            }

            // Shared 64B sub-window scanner for both full stride blocks
            // (`valid_len == stride`, no padding) and the final tail block
            // (`valid_len < stride`, zero-padded buffers supplied by match_tail).
            //
            // p0/p1 are readable for at least valid_len bytes; pos is the block
            // base, `end` is the last valid match start (inclusive), and `remain`
            // is the number of bytes from pos to the end of the scan range.
            //
            // Candidate bitmap values can be all ones (0xFFFFFFFFFFFFFFFF) when
            // every lane hits, or any partial shape such as low-bit prefixes like
            // 0x1FFFFFFFFFFFFFFF / 0x7FFFFFFFFFFFFFFF (illustrative shapes only,
            // not fixed results). For tail blocks, bits >= sub_rem correspond to
            // zero padding and are cleared so anchors matching padding bytes
            // (especially 0x00) never generate false candidates. A dense bitmap
            // only means anchor candidates exist; match_mask64() still verifies
            // the full pattern, applies filter/index semantics, checks

            // `cursor <= end`, and scanning continues across sub-windows.
            template <typename F>
            static HEXMATCH_FORCEINLINE std::uint8_t* match_basic(std::uint8_t* pos,
                                                                  std::uint8_t* last,
                                                                  std::size_t remain,
                                                                  const std::uint8_t* p0,
                                                                  const std::uint8_t* p1,
                                                                  std::size_t stride,
                                                                  type_t anchor_v_prev,
                                                                  type_t anchor_v_next,
                                                                  const typename matcher_t::context& ctx,
                                                                  std::size_t& matches,
                                                                  std::size_t index,
                                                                  F&& filter
            )
            {
                for (std::size_t off = 0; off < stride; off += 64)
                {
                    std::uint8_t* sub = pos + off;

                    // Stop once the sub-window starts past the last valid match start.
                    if (sub > last) [[unlikely]] {
                        break;
                    }

                    // Build the dual-anchor candidate bitmap for the 64B
                    // sub-window at `sub = pos + off`. Bit k is set iff
                    // p0[off + k] == anchor_prev && p1[off + k] == anchor_next.
                    std::uint64_t m = scan_traits<T>::cmpeq_mask64(p0 + off,
                                                                   p1 + off,
                                                                   anchor_v_prev,
                                                                   anchor_v_next);

                    // Mask out zero-padded lanes beyond the valid tail length.
                    const std::size_t sub_rem = stride - off;
                    if (sub_rem < 64) {
                        m &= (std::uint64_t{ 1 } << sub_rem) - 1;
                    }

                    if (std::uint8_t* hit = match_mask64(m, sub, last, remain - off,
                                                         ctx, matches, index, std::forward<F>(filter))) {
                        return hit;
                    }
                }

                return nullptr;
            }

            // Scans one full `stride` block in 64B sub-windows.
            // Caller must guarantee `stride` readable bytes at both cursor_head
            // and cursor_tail; no padding or tail mask is required here.
            template <typename F>
            static HEXMATCH_NOINLINE std::uint8_t* match(std::uint8_t* pos,                     // Start address of the current stride block
                                                         std::uint8_t* end,                     // Last valid match start (inclusive), i.e. range_end - pattern_size
                                                         std::size_t remain,                    // Bytes from `pos` to the end of the scan range
                                                         const std::uint8_t* cursor_head,
                                                         const std::uint8_t* cursor_tail,
                                                         type_t anchor_v_prev,
                                                         type_t anchor_v_next,
                                                         const typename matcher_t::context& ctx,
                                                         std::size_t& matches,
                                                         std::size_t index,
                                                         F&& filter
            )
            {
                return match_basic(pos, end, remain, cursor_head, cursor_tail,
                                   scan_traits<T>::stride,
                                   anchor_v_prev, anchor_v_next,
                                   ctx, matches, index, std::forward<F>(filter));
            }

            // SIMD tail path: copies the remaining (< stride) bytes into zero-padded
            // stack buffers and reuses cmpeq_mask / scan_window / match_mask64.
            // Zero-padded positions past `rem` are masked out by scan_window so
            // 0x00 anchors never produce false matches.
            template <typename F>
            static HEXMATCH_NOINLINE std::uint8_t* match_tail(std::uint8_t* pos,                     // cursor_head - anchor_prev_off
                                                              std::uint8_t* last,                    // end - keyword.size()
                                                              std::size_t remain,                    // end - pos
                                                              const std::uint8_t* cursor_head,       // pos + anchor_prev_off
                                                              const std::uint8_t* cursor_tail,       // pos + anchor_next_off
                                                              const std::uint8_t* end,
                                                              type_t anchor_v_prev,
                                                              type_t anchor_v_next,
                                                              const typename matcher_t::context& ctx,
                                                              std::size_t& matches,
                                                              std::size_t index,
                                                              F&& filter
            )
            {
                if (cursor_tail >= end)
                    return nullptr;

                constexpr std::size_t stride = scan_traits<T>::stride;
                const std::size_t rem = std::min<std::size_t>(static_cast<std::size_t>(end - cursor_tail), stride);

                alignas(64) std::uint8_t b0[stride]{};
                alignas(64) std::uint8_t b1[stride]{};
                std::memcpy(b0, cursor_head, rem);
                std::memcpy(b1, cursor_tail, rem);

                if (!scan_traits<T>::cmpeq_mask(b0, b1, anchor_v_prev, anchor_v_next))
                    return nullptr;

                return match_basic(pos, last, remain, b0, b1, rem,
                                   anchor_v_prev, anchor_v_next,
                                   ctx, matches, index, std::forward<F>(filter));
            }
        };

        using impl = simd_impl;
    };

    template <typename T>
    struct scanner
    {
        // Scans [start, end) using a pre-prepared matcher context and hoisted anchor
        // broadcasts so multi-window callers (e.g., hex_bitmap.hpp) pay preparation
        // cost once per query instead of once per candidate page.
        template <typename R, typename C, typename V, typename F>
        static inline bool search_pattern_impl(std::uint8_t* start,
                                               std::uint8_t* end,
                                               std::size_t pat_len,
                                               std::size_t anchor_prev_off,
                                               std::size_t anchor_next_off,
                                               const V& anchor_v_prev,
                                               const V& anchor_v_next,
                                               const C& matcher_context,
                                               std::size_t index,
                                               std::size_t offset,
                                               std::size_t size,
                                               match_type type,
                                               R& address,
                                               F&& filter)
        {
            constexpr std::size_t stride = details::scan_traits<T>::stride;

            // Matched start address; stays nullptr until a candidate passes full verification
            // and satisfies either the filter callback or the requested 1-based `index`.
            std::uint8_t* pos = nullptr;

            // Last valid match start address (inclusive). Any candidate strictly past `last`
            // would extend past `end` and cannot hold the full pattern.
            std::uint8_t* last = end - pat_len;

            // Running 1-based count of full pattern matches seen so far across both the
            // main loop and match_tail().
            std::size_t matches = 0;

            std::size_t range = static_cast<std::size_t>(end - start);

            // Software prefetch look-ahead distance (in bytes), tuned to the scan size
            // (L1 / L2 / L3 / DRAM) by scan_traits<T>::prefetch_distance().
            std::size_t pf_distance = details::scan_traits<T>::prefetch_distance(range);

            // Sliding window pointer for the earlier anchor (always equals `base + anchor_prev_off`).
            // Advances by `stride` bytes per iteration; subtract `anchor_prev_off` to recover `base`.
            std::uint8_t* cursor_head = start + anchor_prev_off;

            // Sliding window pointer for the later anchor (always equals `base + anchor_next_off`).
            // Because `anchor_next_off >= anchor_prev_off`, this hits `end` first and drives the loop bound.
            std::uint8_t* cursor_tail = start + anchor_next_off;

            // Upper bound (inclusive) for `cursor_tail` so every main-loop iteration satisfies
            // `cursor_tail + stride <= end`.
            // Declared before goto (avoids C2362); assigned after the range check
            // so `end - stride` is never evaluated when range < stride (pointer UB).
            std::uint8_t* cursor_last = nullptr;

            // Main scan loop (full `stride` windows only). Ranges shorter than
            // `stride` skip the loop and are handled entirely by match_tail().
            if (range < stride) {
                goto tail;
            }

            // - Prefetches ahead along the scan range to hide memory latency.
            // - Fast dual-anchor pre-filter: skips the entire `stride` block if no byte
            //   position matches both anchor bytes simultaneously.
            // - On a hit, delegates to anchor<T>::impl::match() to build exact 64B
            //   candidate bitmaps and verify the full pattern.
            // - Guaranteed in bounds because `cursor_tail <= end - stride` ensures
            //   `cursor_tail + stride <= end` on every iteration.
            for (cursor_last = end - stride; cursor_tail <= cursor_last; cursor_head += stride, cursor_tail += stride)
            {
                details::scan_traits<T>::prefetch(cursor_head, pf_distance);
                {
                    if (!details::scan_traits<T>::cmpeq_mask(cursor_head,
                                                             cursor_tail,
                                                             anchor_v_prev,
                                                             anchor_v_next)) [[likely]] {
                        continue;
                    }
                }

                pos = details::anchor<T>::impl::match(cursor_head - anchor_prev_off,
                                                      last,
                                                      static_cast<std::size_t>(end - (cursor_head - anchor_prev_off)),
                                                      cursor_head,
                                                      cursor_tail,
                                                      anchor_v_prev,
                                                      anchor_v_next,
                                                      matcher_context, matches, index, std::forward<F>(filter));
                if (pos) {
                    break;
                }
            }

            if (pos) {
                return search_result(pos, offset, address, size, type);
            }
tail:
            // Final partial tail block (fewer than `stride` bytes left after `cursor_tail`):
            // - Recovers the first unscanned pattern start address from `cursor_head`.
            // - If no match was found yet and at least one valid start remains (`base <= last`),
            //   copies only the remaining readable bytes into zero-padded stack buffers and
            //   reuses the SIMD anchor/bitmap pipeline without reading past `end`.
            if (std::uint8_t* base = cursor_head - anchor_prev_off; base <= last)
            {
                pos = details::anchor<T>::impl::match_tail(base, last, static_cast<std::size_t>(end - base),
                                                           cursor_head, cursor_tail, end,
                                                           anchor_v_prev, anchor_v_next,
                                                           matcher_context, matches, index,
                                                           std::forward<F>(filter));
            }

            return pos ? search_result(pos, offset, address, size, type) : true;
        }

        template <typename R, typename F>
        static inline bool search_pattern(std::uint8_t* start,                       // Start address of the scan range
                                          std::uint8_t* end,                         // End address of the scan range (exclusive)
                                          const std::vector<std::uint16_t>& keyword, // Pre-parsed pattern words, each is (mask << 8 | pattern)
                                          std::size_t index,                         // One-based index: which match to use when the pattern occurs multiple times
                                          std::size_t offset,                        // Byte offset from the match start; result is computed at (match + offset)
                                          std::size_t size,                          // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                          match_type type,                           // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                          R& address,                                // Output: the resulting value or address (pointer or integer type)
                                          F&& filter                                 // Per-match callback bool(const uint8_t* pos, size_t nth); return true to stop searchin
        )
        {
            if (start >= end || keyword.empty() ||
                keyword.size() > static_cast<std::size_t>(end - start)) {
                return true;
            }

            // Require at least two exact-byte anchors for the dual-anchor
            // pre-filter. A pattern with 0 or 1 exact anchors would either have
            // no anchor at all or force both anchor offsets to be identical
            // (degenerate single-anchor scan, no dual-anchor filtering).
            // Return true here, following this library's inverted convention:
            // true = rejected / not found, false = success.
            if (std::ranges::count_if(keyword, details::is_anchor) < 2)
                return true;

            auto matcher_context = details::matcher<T>::prepare(keyword);

            std::size_t anchor_prev_off = 0;
            std::size_t anchor_next_off = 0;

            if (details::select_anchors(start, end, keyword, anchor_prev_off, anchor_next_off))
                return true;

            // Exact byte values of the two chosen anchors (mask == 0xFF).
            // Extracted from the low byte of each pattern word.
            std::uint8_t anchor_b_prev = LOBYTE(keyword[anchor_prev_off]);
            std::uint8_t anchor_b_next = LOBYTE(keyword[anchor_next_off]);

            // Each anchor byte broadcast across all lanes of a SIMD register (or SWAR word)
            // for parallel equality checks in cmpeq_mask() / cmpeq_mask64().
            auto anchor_v_prev = details::simd_traits<T>::set1(anchor_b_prev);
            auto anchor_v_next = details::simd_traits<T>::set1(anchor_b_next);

            return search_pattern_impl(start, end, keyword.size(),
                                       anchor_prev_off, anchor_next_off,
                                       anchor_v_prev, anchor_v_next,
                                       matcher_context,
                                       index, offset, size, type, address,
                                       std::forward<F>(filter));
        }
    };

    template <typename K, typename R, typename F>
    static bool dispatch_search(std::uint8_t* start, // Start address of the scan range
                                std::uint8_t* end,   // End address of the scan range (exclusive)
                                const K& keyword,    // Pattern: hex string or pre-parsed vector/span<uint16_t>
                                std::size_t index,   // One-based index: which match to use
                                std::size_t offset,  // Byte offset from the match start
                                std::size_t size,    // match_constant only: 1/2/4/8
                                match_type type,     // match_constant / match_imm / match_address
                                simd_mode mode,     // auto_select / scalar / sse2 / sse41 / avx2 / avx512
                                R& address,          // Output: result value or address
                                F&& filter           // Per-match callback
    )
    {
        std::vector<std::uint16_t> buffer;
        {
            if (pattern_traits<std::remove_cvref_t<K>>::resolve(keyword, buffer)) {
                return true;
            }
        }

        if (mode == simd_mode::auto_select) {
            mode = detect_best_mode();
        }

        auto dispatch = [&]<typename T>(std::type_identity<T>) -> bool
        {
            return scanner<T>::search_pattern(start, end, buffer, index, offset, size,
                                              type, address, std::forward<F>(filter));
        };

        switch (mode)
        {
            case simd_mode::scalar: return dispatch(std::type_identity<scalar>{});
#if HEXMATCH_HAS_SSE2
            case simd_mode::sse2:   return dispatch(std::type_identity<sse2>{});
#endif
#if HEXMATCH_HAS_SSE41
            case simd_mode::sse41:  return dispatch(std::type_identity<sse41>{});
#endif
#if HEXMATCH_HAS_AVX2
            case simd_mode::avx2:   return dispatch(std::type_identity<avx2>{});
#endif
#if HEXMATCH_HAS_AVX512
            case simd_mode::avx512: return dispatch(std::type_identity<avx512>{});
#endif
#if HEXMATCH_HAS_NEON
            case simd_mode::neon:   return dispatch(std::type_identity<neon>{});
#endif
            default: break;
        }

        return true;
    }
}

template <typename R = std::uint8_t*, typename T>
    requires details::is_addr_v<T>
static inline R resolve_result(T pos, const as_address& spec = {}) noexcept
{
    return details::resolve_address<R>(details::to_byte_ptr(pos), spec);
}

template <typename R = std::uint8_t*, typename V = std::int32_t, typename T>
    requires details::is_addr_v<T>
static inline R resolve_result(T pos, const as_relative<V>& spec) noexcept
{
    return details::resolve_relative<R>(details::to_byte_ptr(pos), spec);
}

template <typename V, typename T>
    requires details::is_addr_v<T>
static inline V resolve_result(T pos, const as_value<V>& spec) noexcept
{
    return details::resolve_value(details::to_byte_ptr(pos), spec);
}

template <typename T>
    requires details::is_addr_v<T>
static inline std::ptrdiff_t resolve_result(T pos, const as_offset& spec) noexcept
{
    return details::resolve_offset(details::to_byte_ptr(pos), spec);
}

template <typename T>
    requires details::is_addr_v<T>
static inline std::span<const std::uint8_t> resolve_result(T pos, const as_bytes& spec) noexcept
{
    return details::resolve_bytes(details::to_byte_ptr(pos), spec);
}

template <typename T>
    requires details::is_addr_v<T>
static inline std::string_view resolve_result(T pos, const as_string& spec) noexcept
{
    return details::resolve_string(details::to_byte_ptr(pos), spec);
}

template <typename V, typename D = std::int32_t, typename T>
    requires details::is_addr_v<T>
static inline V resolve_result(T pos, const as_relative_value<V, D>& spec) noexcept
{
    return details::resolve_relative_value(details::to_byte_ptr(pos), spec);
}

template <typename T, typename K = std::string_view, typename R = void*, typename F = details::filter_default>
    requires details::is_addr_v<T>
static bool search_pattern(T start,                                   // Start address of the scan range
                           T end,                                     // End address of the scan range (exclusive)
                           const K& keyword,                          // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                           std::size_t index,                         // One-based index: which match to use when the pattern occurs multiple times
                           std::size_t offset,                        // Byte offset from the match start; result is computed at (match + offset)
                           std::size_t size,                          // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                           match_type type,                           // How to interpret the match: constant value / rel32 call-jmp target / raw address
                           R& address,                                // Output address
                           F&& filter = details::filter_default{},    // Per-match callback, return true to stop
                           simd_mode mode = simd_mode::auto_select  // Instruction set selection (defaults to runtime best)
)
{
    return details::dispatch_search(details::to_byte_ptr(start),
                                    details::to_byte_ptr(end),
                                    keyword, index, offset, size, type,
                                    mode, address, std::forward<F>(filter));
}

template <typename V, typename K = std::string_view, typename R = void*, typename F = details::filter_default>
    requires details::is_container_buffer_v<V>
static bool search_pattern(V&& range,                                 // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                           const K& keyword,                          // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                           std::size_t index,                         // One-based index: which match to use when the pattern occurs multiple times
                           std::size_t offset,                        // Byte offset from the match start; result is computed at (match + offset)
                           std::size_t size,                          // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                           match_type type,                           // How to interpret the match: constant value / rel32 call-jmp target / raw address
                           R& address,                                // Output address
                           F&& filter = details::filter_default{},    // Per-match callback, return true to stop
                           simd_mode mode = simd_mode::auto_select  // Instruction set selection (defaults to runtime best)
)
{
    const auto bytes = details::to_byte_range(range);
    return details::dispatch_search(bytes.data(), bytes.data() + bytes.size(), keyword, index, offset, size, type,
                                    mode, address, std::forward<F>(filter));
}

template <typename T, typename K = std::string_view, typename F = details::filter_default>
    requires (details::is_addr_v<T> && !details::is_result_spec_v<K>)
static T search_pattern(T first,                                    // Start address/pointer of the scan range
                        T last,                                     // End address/pointer of the scan range (exclusive)
                        const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                        std::size_t index = 1,                      // One-based match index (0 = let filter decide)
                        simd_mode mode = simd_mode::auto_select,  // Instruction set selection (defaults to runtime best)
                        F&& filter = details::filter_default{}      // Optional bool(const uint8_t*) or bool(const uint8_t*, size_t)
)
{
    std::uint8_t* found = nullptr;
    if (details::dispatch_search(details::to_byte_ptr(first),
                                 details::to_byte_ptr(last),
                                 keyword, index, 0, 0, match_address,
                                 mode, found, std::forward<F>(filter))) {
        return last;
    }
    return details::from_byte_ptr<T>(found);
}

template <typename T, typename K = std::string_view, typename F>
    requires (details::is_addr_v<T> && !details::is_result_spec_v<K>&& details::is_filter_v<F>)
static T search_pattern(T first,                                    // Start address/pointer of the scan range
                        T last,                                     // End address/pointer of the scan range (exclusive)
                        const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                        F&& filter,                                 // bool(const uint8_t*) or bool(const uint8_t*, size_t)
                        std::size_t index = 0,                      // Defaults to index = 0 so filter controls termination
                        simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
{
    return search_pattern(first, last, keyword, index, mode, std::forward<F>(filter));
}

template <typename V, typename K = std::string_view, typename F = details::filter_default>
    requires details::is_container_buffer_v<V>
static auto search_pattern(V&& range,                               // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                           const K& keyword,                        // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                           std::size_t index = 1,                   // One-based match index (0 = let filter decide)
                           simd_mode mode = simd_mode::auto_select, // Instruction set selection (defaults to runtime best)
                           F&& filter = details::filter_default{}   // Optional bool(const uint8_t*) or bool(const uint8_t*, size_t)
)
{
    const auto bytes = details::to_byte_range(range);
    return search_pattern(bytes.data(), bytes.data() + bytes.size(), keyword, index, mode, std::forward<F>(filter));
}

template <typename V, typename K = std::string_view, typename F>
    requires (details::is_container_buffer_v<V>&& details::is_filter_v<F>)
static auto search_pattern(V&& range,                               // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                           const K& keyword,                        // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                           F&& filter,                              // bool(const uint8_t*) or bool(const uint8_t*, size_t)
                           std::size_t index = 0,                   // Defaults to index = 0 so filter controls termination
                           simd_mode mode = simd_mode::auto_select // Instruction set selection (defaults to runtime best)
)
{
    const auto bytes = details::to_byte_range(range);
    return search_pattern(bytes.data(), bytes.data() + bytes.size(), keyword, index, mode, std::forward<F>(filter));
}

template <typename T, typename K = std::string_view, typename S>
    requires (details::is_addr_v<T>&& details::is_result_spec_v<S>)
static auto search_pattern(T first,
                           T last,
                           const K& keyword,
                           const S& spec,
                           std::size_t index = 1,
                           simd_mode mode = simd_mode::auto_select)
    -> decltype(resolve_result(std::declval<const std::uint8_t*>(), spec))
{
    const auto hit = search_pattern(first, last, keyword, index, mode);
    if (hit == last) {
        return {};
    }

    return resolve_result(details::to_byte_ptr(hit), spec);
}

template <typename V, typename K = std::string_view, typename S>
    requires (details::is_container_buffer_v<V>&& details::is_result_spec_v<S>)
static auto search_pattern(V&& range,
                           const K& keyword,
                           const S& spec,
                           std::size_t index = 1,
                           simd_mode mode = simd_mode::auto_select)
    -> decltype(resolve_result(std::declval<const std::uint8_t*>(), spec))
{
    const auto bytes = details::to_byte_range(range);
    return search_pattern(bytes.data(), bytes.data() + bytes.size(), keyword, spec, index, mode);
}

#if defined(_MSC_VER) && !defined(__clang__)
#   if defined(DEBUG) || defined(_DEBUG)
#       pragma optimize("", on)
#       pragma runtime_checks("", restore)
#   endif
#endif

#endif // __HEX_MATCH_H__