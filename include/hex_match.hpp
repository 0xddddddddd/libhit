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
* Memory safety:
*      This header does not guarantee protection against out-of-bounds memory
*      accesses. Callers must ensure that the scan range [start, end) lies
*      within valid, readable memory (and, for SIMD paths, that memory near
*      `end` remains readable for up to one full SIMD block past `end`, e.g.
*      16/32/64 bytes for SSE/AVX2/AVX-512, since anchor/tail vector loads
*      may read beyond `end`).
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
#include <assert.h>
#include <immintrin.h>

#ifdef _WIN32
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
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
#	pragma warning(push)
#	pragma warning(disable: 4996) // C4996: deprecated or "unsafe" declaration (e.g. fopen, strcpy, std::getenv)
#	pragma warning(disable: 4819) // C4819: source file contains characters not representable in the current code page (e.g. UTF-8 without BOM on GBK systems)
#	pragma warning(disable: 4426) // C4426: optimization flags changed after including a header (caused by #pragma optimize inside headers)
#	pragma warning(disable: 5045) // C5045: compiler will insert Spectre mitigation for memory loads if /Qspectre is enabled (informational, /Wall only)
#endif

#if defined(_MSC_VER)
#   define HEXMATCH_FORCEINLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#   define HEXMATCH_FORCEINLINE inline __attribute__((always_inline))
#else
#   define HEXMATCH_FORCEINLINE inline
#endif

#if defined(_MSC_VER) || (defined(__AVX512F__) && defined(__AVX512BW__))
#   define HEXMATCH_HAS_AVX512 1
#else
#   define HEXMATCH_HAS_AVX512 0
#endif

#if defined(__GNUC__) || defined(__clang__)
#   define SIMD_DIAG_PUSH   _Pragma("GCC diagnostic push") \
                            _Pragma("GCC diagnostic ignored \"-Wignored-attributes\"")
#   define SIMD_DIAG_POP    _Pragma("GCC diagnostic pop")
#else
#   define SIMD_DIAG_PUSH
#   define SIMD_DIAG_POP
#endif

#ifndef TLB_PF_DISTANCE
#   define TLB_PF_DISTANCE 4096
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

#if defined(_MSC_VER)
#   if defined(DEBUG) || defined(_DEBUG)
#       pragma runtime_checks("", off)
#       pragma optimize("gt", on)
#   endif
#endif

enum match_type
{
    match_constant,
    match_imm,
    match_address
};

// 后续更新接口使用
struct match_options
{
    std::size_t index = 1;                  // 从 1 开始
    std::size_t offset = 0;                 // 相对匹配起点的偏移
    std::size_t size = 0;                   // 仅 match_constant 使用（1/2/4/8）
    match_type  type = match_address;       // 结果解析方式
};

enum class match_mode
{
    scalar,
    sse2,
    sse41,
    avx2,
    avx512,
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
static bool hexdigit_to_xdigit(const std::string_view& data,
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

namespace details
{
    template <typename R = void*>
    struct context
    {
        std::uint8_t* start;                      // Scan range start
        std::uint8_t* end;                        // Scan range end (exclusive)
        const std::string& keyword;               // Hexadecimal pattern
        std::size_t index;                        // One-based match index
        std::size_t offset;                       // Offset from the match
        std::size_t size;                         // Value width in bytes
        match_type type;                          // Address calculation mode
        match_mode mode;
        R& address;
    };

    // ---------------------------------------------------------------------
    // CPU feature detection: skip unsupported instruction sets instead of
    // crashing with an illegal instruction
    // ---------------------------------------------------------------------
    static inline bool cpu_sse41()
    {
#ifdef _WIN32
        return IsProcessorFeaturePresent(PF_SSE4_1_INSTRUCTIONS_AVAILABLE);
#else
        return __builtin_cpu_supports("sse4.1");
#endif
    }

    static inline bool cpu_avx2()
    {
#ifdef _WIN32
        return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
#else
        return __builtin_cpu_supports("avx2");
#endif
    }

    // Our avx512 path needs AVX512BW (_mm512_cmpeq_epi8_mask), so checking F alone is not enough
    static inline bool cpu_avx512()
    {
#ifdef _WIN32
        // Windows has no PF_ constant for BW; query cpuid leaf 7, EBX bit 30 (AVX512BW)
        int r[4];
#ifdef _MSC_VER
        __cpuidex(r, 7, 0);
#else
        __cpuid_count(7, 0, r[0], r[1], r[2], r[3]);
#endif
        return IsProcessorFeaturePresent(PF_AVX512F_INSTRUCTIONS_AVAILABLE) && ((r[1] >> 30) & 1);
#else
        return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw");
#endif
    }

    struct scalar {};
    struct sse2 {};
    struct sse41 {};
    struct avx2 {};
    struct avx512 {};

    template <typename T> inline bool cpu_ok();
    template <> inline bool cpu_ok<scalar>() { return true; }
    template <> inline bool cpu_ok<sse2>() { return true; }
    template <> inline bool cpu_ok<sse41>() { return cpu_sse41(); }
    template <> inline bool cpu_ok<avx2>() { return cpu_avx2(); }
    template <> inline bool cpu_ok<avx512>() { return cpu_avx512(); }

    struct filter_default
    {
        constexpr bool operator()(const std::uint8_t*, std::size_t) const noexcept { return false; }
    };

    using search_filter = std::function<bool(const std::uint8_t*, std::size_t)>;

    template <typename F>
    inline constexpr bool is_no_filter_v = std::is_same_v<std::remove_cvref_t<F>, filter_default> || std::is_same_v<std::remove_cvref_t<F>, std::nullptr_t>;

    template <typename F>
    static constexpr bool notify(F&& filter, const std::uint8_t* pos, std::size_t nth) noexcept
    {
        static_assert(std::is_invocable_v<F&, const std::uint8_t*, std::size_t>,
                      "filter must be callable as bool(const std::uint8_t*, std::size_t)");
        static_assert(std::is_same_v<std::invoke_result_t<F&, const std::uint8_t*, std::size_t>, bool>,
                      "filter must return bool (true = stop searching)");

        if constexpr (is_no_filter_v<F>) {
            return false;
        } else {
            return static_cast<bool>(filter(pos, nth));
        }
    }

    template <typename T>
    static T address_cast(std::uintptr_t value) noexcept
    {
        static_assert(std::is_pointer_v<T> || std::is_integral_v<T>,
                      "address type must be a pointer or an integer");

        if constexpr (std::is_pointer_v<T>) {
            return reinterpret_cast<T>(value);
        } else {
            return static_cast<T>(value);
        }
    }

    template <typename T>
    inline constexpr bool is_addr_v = std::is_pointer_v<T> || std::is_integral_v<T>;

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

    template <typename T>
    constexpr inline T block_length(T x) noexcept { return (x + (sizeof(T) - 1)) & ~(sizeof(T) - 1); }
    constexpr inline std::uint16_t is_anchor(std::uint16_t w) noexcept { return HIBYTE(w) == 0xFF; }

    template <typename T>
    static bool search_result(std::uint8_t* pos,  // Match start address returned by the scanner
                              std::size_t offset, // Byte offset from the match start; base = pos + offset
                              T& address,         // Output: the resulting value or address (pointer or integer type)
                              std::size_t size,   // match_constant only: bytes to read at base, one of 1/2/4/8
                              match_type type     // How to interpret base: constant value / rel32 call-jmp target / raw address
    )
    {
        std::uintptr_t base = reinterpret_cast<std::uintptr_t>(pos) + offset;

        switch (type) {
            case match_constant:
                switch (size) {
                    case 1: address = details::address_cast<T>(static_cast<std::uintptr_t>(CastGet(std::uint8_t, base)));  return false;
                    case 2: address = details::address_cast<T>(static_cast<std::uintptr_t>(CastGet(std::uint16_t, base))); return false;
                    case 4: address = details::address_cast<T>(static_cast<std::uintptr_t>(CastGet(std::uint32_t, base))); return false;
                    case 8: address = details::address_cast<T>(static_cast<std::uintptr_t>(CastGet(std::uint64_t, base))); return false;
                    default: break;
                }
                return true;
            case match_imm:
                address = details::address_cast<T>(base + 5 + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(CastGet(std::int32_t, base + 1))));
                return false;
            case match_address:
                address = details::address_cast<T>(base);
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
            if (sv.empty() || hexdigit_to_xdigit(sv, buffer)) {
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
            if (keyword.empty()) {
                return true;
            }

            buffer.assign(keyword.begin(), keyword.end());

            return false;
        }
    };

    template <typename T> struct simd_traits;

    template <> struct simd_traits<scalar>
    {
        using type = std::uint8_t*;
        static constexpr std::size_t block = 0;
    };

    template <> struct simd_traits<sse2>
    {
        using type = __m128i;
        using mask_type = std::uint16_t;

        static constexpr std::size_t block = sizeof(type);

        static inline type set1(std::uint8_t v) noexcept { return _mm_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm_loadu_si128(static_cast<const type*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return _mm_load_si128(static_cast<const type*>(p)); }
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

    template <> struct simd_traits<sse41> : simd_traits<sse2>
    {
        static inline bool match(type mem, type pat, type mask) noexcept
        {
            return _mm_testz_si128(_mm_xor_si128(mem, pat), mask) != 0;
        }
    };

    template <> struct simd_traits<avx2>
    {
        using type = __m256i;
        using mask_type = std::uint32_t;

        static constexpr std::size_t block = sizeof(type);

        static inline type set1(std::uint8_t v) noexcept { return _mm256_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm256_loadu_si256(static_cast<const type*>(p)); }
        static inline type load_aligned(const void* p) noexcept { return _mm256_load_si256(static_cast<const type*>(p)); }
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

#if HEXMATCH_HAS_AVX512
    template <> struct simd_traits<avx512>
    {
        using type = __m512i;
        using mask_type = std::uint64_t;
        static constexpr std::size_t block = sizeof(type);
        static inline type set1(std::uint8_t v) noexcept { return _mm512_set1_epi8(static_cast<char>(v)); }
        static inline type load(const void* p) noexcept { return _mm512_loadu_si512(p); }
        static inline type load_aligned(const void* p) noexcept { return _mm512_load_si512(static_cast<const type*>(p)); }
        static inline type band(type a, type b) noexcept { return _mm512_and_si512(a, b); }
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

    template <typename T>
    struct matcher
    {
        using traits = simd_traits<T>;

        static constexpr std::size_t block = traits::block;

        struct context
        {
            std::vector<std::array<std::uint8_t, block>> patterns;
            std::vector<std::array<std::uint8_t, block>> masks;
// Many [[gnu::vector_size(N)]] types might lead to a -Wpsabi warning which is
// irrelevant as those functions never appear on ABI borders
            SIMD_DIAG_PUSH
                std::vector<typename traits::type> patterns_v;
            std::vector<typename traits::type> masks_v;
            SIMD_DIAG_POP
                std::size_t size;
            std::size_t blocks;                                 // 完整块数
            std::size_t tail;                                   // 尾部字节数
            std::size_t tail_pos;
            std::size_t offset;
        };

        static inline context prepare(const std::vector<std::uint16_t>& keyword)
        {
            const std::size_t count = (keyword.size() + block - 1) / block;

            context ctx{ std::vector<std::array<std::uint8_t, block>>(count),
                         std::vector<std::array<std::uint8_t, block>>(count),
                         std::vector<typename traits::type>(0),
                         std::vector<typename traits::type>(0),
                         keyword.size(),
                         keyword.size() / block,
                         keyword.size() % block,
                         keyword.size() >= block ? keyword.size() - block : 0,
                         keyword.size() / block * block
            };

            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t block_offset = i * block;
                const std::size_t block_size = std::min<std::size_t>(block, keyword.size() - block_offset);
                for (std::size_t j = 0; j < block_size; ++j) {
                    const std::uint16_t word = keyword[block_offset + j];
                    ctx.patterns[i][j] = LOBYTE(word);      // value
                    ctx.masks[i][j] = HIBYTE(word);         // mask, see "Pattern word layout"
                }
                ctx.patterns_v.push_back(traits::load(ctx.patterns[i].data()));
                ctx.masks_v.push_back(traits::load(ctx.masks[i].data()));
            }

            return ctx;
        }

        static inline bool match(const std::uint8_t* pos,   // Candidate match start
                                 std::size_t cursor,        // Bytes remaining from `pos` to the end of the scan range
                                 const context& ctx         // Pre-split pattern/mask blocks (see prepare())
        ) noexcept
        {
            // Compare every complete block of the pattern with one vector operation.
            // These loads stay inside [pos, pos + pattern_size), so they are in range
            // as long as `pos` is a valid match start.
            for (std::size_t i = 0; i < ctx.blocks; ++i) {
                const typename traits::type mem = traits::load(pos + i * block);
                if (!traits::match(mem,
                                   ctx.patterns_v[i],
                                   ctx.masks_v[i])) {
                    return false;
                }
            }

            if (ctx.tail > cursor) {
                return false;
            }

            // Tail: the last `ctx.tail` pattern bytes (pattern_size % block), if any.
            // Fast path: load a whole block at the tail and compare it with a single
            // vector operation. The pattern/mask of the tail block are zero-padded,
            // so the bytes beyond the pattern are wildcards and never affect the result.
            // This reads up to (block - tail) bytes past the end of the pattern, so it is
            // only allowed when enough bytes remain after `pos + ctx.offset`.
            if (cursor >= block && ctx.tail != 0) {
                assert(ctx.blocks == ctx.patterns_v.size() - 1);
                return traits::match(traits::load(pos + ctx.offset),
                                     ctx.patterns_v[ctx.blocks],
                                     ctx.masks_v[ctx.blocks]);
            }

            // Slow path: compare the tail byte by byte, never touching memory beyond
            // the pattern. Used when a full-block load is not safe.
            for (std::size_t i = 0; i < ctx.tail; ++i) {
                if (static_cast<std::uint8_t>(pos[ctx.offset + i] & ctx.masks[ctx.blocks][i]) != ctx.patterns[ctx.blocks][i]) {
                    return false;
                }
            }

            return true;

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

            for (std::size_t i = 0, n = keyword.size(); i < n; ++i) {
                const std::uint16_t word = keyword[i];
                ctx.patterns.push_back(LOBYTE(word));      // value
                ctx.masks.push_back(HIBYTE(word));         // mask, see "Pattern word layout"
            }

            return ctx;
        }

        static inline bool match(const std::uint8_t* pos, const context& ctx) noexcept
        {
            for (std::size_t i = 0, n = ctx.size; i < n; ++i) {
                if (static_cast<std::uint8_t>(pos[i] & ctx.masks[i]) != ctx.patterns[i]) {
                    return false;
                }
            }

            return true;
        }
    };

    template <typename T>
    struct anchor
    {
        struct simd_impl
        {
            using traits = typename simd_traits<T>;
            using mask_t = typename traits::mask_type;
            using type_t = typename traits::type;

            using matcher_t = typename matcher<T>;

            template <typename U>
            static inline auto cmpeq_mask(std::uint8_t* prev_pos, std::uint8_t* next_pos, U prev, U next)
            {
                return static_cast<mask_t>(traits::cmpeq_mask(traits::load(prev_pos), prev,
                                                              traits::load(next_pos), next));
            }

            template <typename U>
            static inline std::uint8_t* match(std::uint8_t* pos,     // Start address of the current block
                                              std::uint8_t* end,     // Last valid match start (inclusive), i.e. range_end - pattern_size
                                              std::size_t remain,    // Bytes from `pos` to the end of the scan range
                                              U m,                   // Candidate bitmap, bit k corresponds to pos + k
                                              const typename matcher_t::context& ctx
            )
            {
                // Walk the bitmap from the lowest set bit to the highest.
                // Candidate addresses are therefore strictly increasing.
                for (; m; m = static_cast<mask_t>(m & (m - 1)))
                {
                    std::uint8_t* cursor = pos + static_cast<std::size_t>(std::countr_zero(m));
                    // The bitmap covers a whole block, but near the end of the scan range
                    // the high bits map to starts whose pattern would extend past the range.
                    // Candidates are increasing, so once one is out of range, all the
                    // remaining ones are too: stop here.
                    if (cursor > end) {
                        break;
                    }

                    if (matcher_t::match(cursor, remain, ctx)) {
                        return cursor;
                    }
                }

                return nullptr;
            }
        };

        struct scalar_impl
        {
            using matcher_t = typename matcher<T>;

            static inline std::uint8_t* match(std::uint8_t* pos,     // Start address of the current block
                                              std::uint8_t* end,     // Last valid match start (inclusive), i.e. range_end - pattern_size
                                              std::size_t offset,
                                              const typename matcher_t::context& ctx
            )
            {
                std::uint8_t* cursor = pos - offset;

                if (cursor > end) {
                    return nullptr;
                }

                if (details::matcher<details::scalar>::match(cursor, ctx)) {
                    return cursor;
                }

                return nullptr;
            }
        };

        using impl = std::conditional_t<std::is_same_v<T, scalar>, scalar_impl, simd_impl>;
    };

    template <typename T>
    struct scanner
    {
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

            const auto keyword_prev_it = std::ranges::find_if(keyword, details::is_anchor);
            if (keyword_prev_it == keyword.end())
                return true;

            const std::size_t anchor_prev_off = static_cast<std::size_t>(keyword_prev_it - keyword.begin());
            const std::size_t anchor_next_off = keyword.size() - 1 - static_cast<std::size_t>(
                std::ranges::find_if(keyword.rbegin(), keyword.rend(), details::is_anchor) - keyword.rbegin());

            const auto matcher_context = details::matcher<T>::prepare(keyword);

            const auto anchor_v_prev = details::simd_traits<T>::set1(LOBYTE(keyword[anchor_prev_off]));
            const auto anchor_v_next = details::simd_traits<T>::set1(LOBYTE(keyword[anchor_next_off]));

            std::uint8_t* pos = nullptr;
            std::uint8_t* cursor = start;
            std::uint8_t* last = end - keyword.size();

            constexpr std::size_t block = details::simd_traits<T>::block;
            using mask_t = typename details::simd_traits<T>::mask_type;
            constexpr mask_t bits = static_cast<mask_t>(~mask_t{ 0 });

            std::size_t misalign = reinterpret_cast<std::uintptr_t>(start + anchor_prev_off) & (block - 1);
            std::size_t step = misalign ? (block - misalign) : block;
            mask_t valid_mask = (step == block) ? bits
                : static_cast<mask_t>((static_cast<mask_t>(1) << step) - 1);

            for (std::size_t matches = 0; cursor <= last;
                 cursor += step, step = block, valid_mask = bits)
            {
                if ((reinterpret_cast<std::uintptr_t>(cursor) & (64 - 1)) < block)
                    _mm_prefetch(reinterpret_cast<const char*>(cursor + TLB_PF_DISTANCE), _MM_HINT_T0);

                mask_t hit = static_cast<mask_t>(details::anchor<T>::impl::cmpeq_mask(cursor + anchor_prev_off,
                                                                                      cursor + anchor_next_off,
                                                                                      anchor_v_prev,
                                                                                      anchor_v_next) & valid_mask);

                if (hit == 0) {
                    continue;
                }

                std::uint8_t* matched = details::anchor<T>::impl::match(cursor, last, static_cast<std::size_t>(end - cursor),
                                                                        hit,
                                                                        matcher_context);

                if (matched && (details::notify(filter, matched, ++matches) || matches == index)) {
                    pos = matched;
                    break;
                }
            }

            if (pos == nullptr) {
                return true;
            }

            return search_result(pos, offset, address, size, type);
        }
    };

    template <>
    struct scanner<details::scalar>
    {
        template <typename R, typename F>
        static inline bool search_pattern(std::uint8_t* start,
                                          std::uint8_t* end,
                                          const std::vector<std::uint16_t>& keyword,
                                          std::size_t index,
                                          std::size_t offset,
                                          std::size_t size,
                                          match_type type,
                                          R& address,
                                          F&& filter)
        {
            if (start >= end || keyword.empty() ||
                keyword.size() > static_cast<std::size_t>(end - start)) {
                return true;
            }

            const auto keyword_prev_it = std::ranges::find_if(keyword, details::is_anchor);
            if (keyword_prev_it == keyword.end()) {
                return true;
            }

            const std::size_t anchor_prev_off = static_cast<std::size_t>(keyword_prev_it - keyword.begin());
            const std::size_t anchor_next_off = keyword.size() - 1 - static_cast<std::size_t>(
                std::ranges::find_if(keyword.rbegin(), keyword.rend(), details::is_anchor) - keyword.rbegin());
            const std::size_t anchor_offset = anchor_next_off - anchor_prev_off;
            const auto anchor_v_prev = LOBYTE(keyword[anchor_prev_off]);
            const auto anchor_v_next = LOBYTE(keyword[anchor_next_off]);

            const auto ctx = details::matcher<details::scalar>::prepare(keyword);

            std::uint8_t* pos = nullptr;
            std::uint8_t* last = end - keyword.size();
            std::uint8_t* anchor_base = start + anchor_prev_off;
            std::size_t search_len = static_cast<std::size_t>(last - start) + 1;

            for (std::size_t matches = 0, consumed = 0; consumed < search_len; ) {
                std::uint8_t* hit = static_cast<std::uint8_t*>(std::memchr(anchor_base + consumed,
                                                                           anchor_v_prev,
                                                                           search_len - consumed));
                if (!hit)
                    break;

                if (hit[anchor_offset] == anchor_v_next) {
                    std::uint8_t* matched = details::anchor<details::scalar>::impl::match(hit,
                                                                                          last,
                                                                                          anchor_prev_off,
                                                                                          ctx);
                    if (matched && (details::notify(filter, matched, ++matches) || matches == index)) {
                        pos = matched;
                        break;
                    }
                }

                consumed = static_cast<std::size_t>(hit - anchor_base) + 1;
            }

            if (pos == nullptr) {
                return true;
            }

            return search_result(pos, offset, address, size, type);
        }
    };
}

template <typename T, typename K, typename R, typename F>
static bool search_pattern_simd(std::uint8_t* start, // Start address of the scan range
                                std::uint8_t* end,   // End address of the scan range (exclusive)
                                const K& keyword,    // Pattern: hex string (e.g. "48 8B ?? 5?") or pre-parsed std::vector<std::uint16_t>
                                std::size_t index,   // One-based index: which match to use when the pattern occurs multiple times
                                std::size_t offset,  // Byte offset from the match start; result is computed at (match + offset)
                                std::size_t size,    // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                match_type type,     // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                R& address,          // Output: the resulting value or address (pointer or integer type)
                                F&& filter           // Per-match callback bool(const uint8_t* pos, size_t nth); return true to stop searching
)
{
    std::vector<std::uint16_t> buffer;
    {
        if (details::pattern_traits<std::remove_cvref_t<K>>::resolve(keyword, buffer)) {
            return true;
        }
    }

    return details::scanner<T>::search_pattern(start, end,
                                               buffer,
                                               index, offset, size, type, address,
                                               std::forward<F>(filter));
}

template <typename K, typename R, typename F>
static bool search_pattern_simd(std::uint8_t* start, // Start address of the scan range
                                std::uint8_t* end,   // End address of the scan range (exclusive)
                                const K& keyword,    // Pattern: hex string (e.g. "48 8B ?? 5?") or pre-parsed std::vector<std::uint16_t>
                                std::size_t index,   // One-based index: which match to use when the pattern occurs multiple times
                                std::size_t offset,  // Byte offset from the match start; result is computed at (match + offset)
                                std::size_t size,    // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                match_type type,     // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                match_mode mode,     // Instruction set used for scanning: scalar / sse2 / sse41 / avx2
                                R& address,          // Output: the resulting value or address (pointer or integer type)
                                F&& filter           // Per-match callback bool(const uint8_t* pos, size_t nth); return true to stop searching
)
{
    switch (mode)
    {
        case match_mode::scalar:
            return search_pattern_simd<details::scalar>(start, end, keyword, index, offset, size, type, address, std::forward<F>(filter));
        case match_mode::sse2:
            return search_pattern_simd<details::sse2>(start, end, keyword, index, offset, size, type, address, std::forward<F>(filter));
        case match_mode::sse41:
            return search_pattern_simd<details::sse41>(start, end, keyword, index, offset, size, type, address, std::forward<F>(filter));
        case match_mode::avx2:
            return search_pattern_simd<details::avx2>(start, end, keyword, index, offset, size, type, address, std::forward<F>(filter));
#if HEXMATCH_HAS_AVX512
        case match_mode::avx512:
            return search_pattern_simd<details::avx512>(start, end, keyword, index, offset, size, type, address, std::forward<F>(filter));
#endif
        default: break;
    }

    return true;
}

template <typename T, typename R = void*, typename F = details::filter_default>
static bool search_pattern(T start,                   // Start address of the scan range
                           T end,                     // End address of the scan range (exclusive)
                           const std::string_view& keyword,       // Hex pattern string, e.g. "48 8B ?? 5?"
                           std::size_t index,                     // One-based index: which match to use when the pattern occurs multiple times
                           std::size_t offset,                    // Byte offset from the match start; result is computed at (match + offset)
                           std::size_t size,                      // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                           match_type type,                       // How to interpret the match: constant value / rel32 call-jmp target / raw address
                           R& address,                            // Output address
                           F&& filter = details::filter_default{} // Per-match callback, return true to stop
)
{
    return search_pattern_simd(details::to_byte_ptr(start), details::to_byte_ptr(end), keyword, index, offset, size, type,
                               match_mode::scalar, address, std::forward<F>(filter));
}

template <typename T, typename R = void*, typename F = details::filter_default>
static bool search_pattern_sse2(T start,                               // Start address of the scan range
                                T end,                                 // End address of the scan range (exclusive)
                                const std::string_view& keyword,       // Hex pattern string, e.g. "48 8B ?? 5?"
                                std::size_t index,                     // One-based index: which match to use when the pattern occurs multiple times
                                std::size_t offset,                    // Byte offset from the match start; result is computed at (match + offset)
                                std::size_t size,                      // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                match_type type,                       // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                R& address,                            // Output address
                                F&& filter = details::filter_default{} // Per-match callback, return true to stop
)
{
    return search_pattern_simd(details::to_byte_ptr(start), details::to_byte_ptr(end), keyword, index, offset, size, type,
                               match_mode::sse2, address, std::forward<F>(filter));
}

template <typename T, typename R = void*, typename F = details::filter_default>
static bool search_pattern_sse41(T start,                               // Start address of the scan range
                                 T end,                                 // End address of the scan range (exclusive)
                                 const std::string_view& keyword,       // Hex pattern string, e.g. "48 8B ?? 5?"
                                 std::size_t index,                     // One-based index: which match to use when the pattern occurs multiple times
                                 std::size_t offset,                    // Byte offset from the match start; result is computed at (match + offset)
                                 std::size_t size,                      // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                 match_type type,                       // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                 R& address,                            // Output address
                                 F&& filter = details::filter_default{} // Per-match callback, return true to stop
)
{
    return search_pattern_simd(details::to_byte_ptr(start), details::to_byte_ptr(end), keyword, index, offset, size, type,
                               match_mode::sse41, address, std::forward<F>(filter));
}

template <typename T, typename R = void*, typename F = details::filter_default>
static bool search_pattern_avx2(T start,                               // Start address of the scan range
                                T end,                                 // End address of the scan range (exclusive)
                                const std::string_view& keyword,       // Hex pattern string, e.g. "48 8B ?? 5?"
                                std::size_t index,                     // One-based index: which match to use when the pattern occurs multiple times
                                std::size_t offset,                    // Byte offset from the match start; result is computed at (match + offset)
                                std::size_t size,                      // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                match_type type,                       // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                R& address,                            // Output address
                                F&& filter = details::filter_default{} // Per-match callback, return true to stop
)
{
    return search_pattern_simd(details::to_byte_ptr(start), details::to_byte_ptr(end), keyword, index, offset, size, type,
                               match_mode::avx2, address, std::forward<F>(filter));
}

#if HEXMATCH_HAS_AVX512
template <typename T, typename R = void*, typename F = details::filter_default>
static bool search_pattern_avx512(T start,                               // Start address of the scan range
                                  T end,                                 // End address of the scan range (exclusive)
                                  const std::string_view& keyword,       // Hex pattern string, e.g. "48 8B ?? 5?"
                                  std::size_t index,                     // One-based index: which match to use when the pattern occurs multiple times
                                  std::size_t offset,                    // Byte offset from the match start; result is computed at (match + offset)
                                  std::size_t size,                      // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                                  match_type type,                       // How to interpret the match: constant value / rel32 call-jmp target / raw address
                                  R& address,                            // Output address
                                  F&& filter = details::filter_default{} // Per-match callback, return true to stop
)
{
    return search_pattern_simd(details::to_byte_ptr(start), details::to_byte_ptr(end), keyword, index, offset, size, type,
                               match_mode::avx512, address, std::forward<F>(filter));
}
#endif

#if defined(_MSC_VER)
#   if defined(DEBUG) || defined(_DEBUG)
#       pragma runtime_checks("", off)
#       pragma optimize("gt", on)
#   endif
#endif

#if defined(_MSC_VER)
#	pragma warning(pop)
#endif

#endif // __HEX_MATCH_H__