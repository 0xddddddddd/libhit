#ifndef __HEX_BITMAP_H__
#define __HEX_BITMAP_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
 * Role: FRONTEND (Query / Reader)
 * Consumes a prebuilt read-only 2-gram bitmap view (produced by the builder backend)
 * and runs layout-dispatched page filtering + exact signature verification.
 *
 * Streaming query pipeline (search_index_impl):
 *   1. Extract all exact 2-grams from the pattern (fail fast if count == 0).
 *   2. Intersect 2-gram bitmaps via layout_traits<L> (tile_layout / word_layout)
 *      and advance a `next_start` cursor to prevent duplicate boundary hits.
 *   3. Immediately verify each surviving page window with hex_match.hpp.
 *
 * Empty, invalid, or size-mismatched indexes (or patterns with < 2 exact-byte
 * anchors) fall back directly to hex_match.hpp.
 *
 * File / memory layout (same total size for both modes; only words[] order differs):
 *
 * +------------------+----------------------+-----------------------------------+
 * |   file_header    |    counts[65536]     |    words[total_words * 65536]     |
 * |     (128 B)      |  (uint32_t, 256 KiB) |   (uint64_t, 1 bit = 1 page)      |
 * +------------------+----------------------+-----------------------------------+
 * 0x00000            0x00080                0x40080                            EOF
 *
 *   file_header : magic="hitbitmap", version=1, page_shift=10..16, data_size,
 *                 num_pages, num_chunks, flags, directory_offset=128,
 *                 payload_offset=0x40080, payload_bytes=total_words*65536*8
 *   counts[key] : total matched pages for 2-gram `key` (0x0000..0xFFFF)
 *   1 word      : 64 consecutive pages (64 bits); 65536 keys/word = 512 KiB/word
 *   total_words : ceil(num_pages / 64)
 *
 * Mode 1: bitmap_layout::by_word (word_layout, flag_word_major)
 *   index: words[w * 65536 + key]   (zero transpose, ~512 KiB scratch)
 *
 * +------------------------------------+------------------------------------+-----+
 * |          word[0] (512 KiB)         |          word[1] (512 KiB)         | ... |
 * | +--------+--------+-----+--------+ | +--------+--------+-----+--------+ |     |
 * | | 0x0000 | 0x0001 | ... | 0xFFFF | | | 0x0000 | 0x0001 | ... | 0xFFFF | |     |
 * | +--------+--------+-----+--------+ | +--------+--------+-----+--------+ |     |
 * +------------------------------------+------------------------------------+-----+
 * pages 0..63                          pages 64..127                     word[N-1]
 *
 * Mode 2: bitmap_layout::by_tile (tile_layout, flag_tile_major, default)
 *   tb = w & ~63, tw = min(64, total_words - tb)   (tile_words = 64, <= 32 MiB)
 *   index: words[tb * 65536 + key * tw + (w - tb)]
 *
 * +----------------------------------------------------------+---------------+-----+
 * |                tile[0] (tb=0, tw words)                  |    tile[1]    | ... |
 * | +-------------------------+-------------------------+--+ | (tb=64, ...)  |     |
 * | |   key=0x0000 (tw * 8B)  |   key=0x0001 (tw * 8B)  |..| |               |     |
 * | |  [w0][w1]...[w(tw-1)]   |  [w0][w1]...[w(tw-1)]   |  | |  0x0000..FFFF |     |
 * | +-------------------------+-------------------------+--+ |               |     |
 * +----------------------------------------------------------+---------------+-----+
 * 0                                                 tw*512KiB             last tile
 */

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "hex_match.hpp"

// Packs (major, minor, patch) into a 32-bit integer: 8-bit major | 8-bit minor | 16-bit patch.
// Example: HEXBITMAP_MAKE_VERSION(1, 1, 1) == 0x01010001u (readable directly in hex).
#define HEXBITMAP_MAKE_VERSION(major, minor, patch)     \
    (((static_cast<std::uint32_t>(major) & 0xFFu) << 24) | \
     ((static_cast<std::uint32_t>(minor) & 0xFFu) << 16) | \
     (static_cast<std::uint32_t>(patch) & 0xFFFFu))

// Overridable binary format version (e.g. -DHEXBITMAP_FORMAT_VERSION=HEXBITMAP_MAKE_VERSION(2,1,0)).
#ifndef HEXBITMAP_FORMAT_VERSION
#   define HEXBITMAP_FORMAT_VERSION HEXBITMAP_MAKE_VERSION(2, 1, 0)
#endif

// Shared bitmap geometry & offset macros.
#ifndef HEXBITMAP_PAGES_TO_WORDS
#   define HEXBITMAP_PAGES_TO_WORDS(pages) \
        (((static_cast<std::uint64_t>(pages)) + 63ULL) >> 6)
#endif
#ifndef HEXBITMAP_SIZE_TO_PAGES
#   define HEXBITMAP_SIZE_TO_PAGES(size, shift) \
        (((static_cast<std::uint64_t>(size) - 1ULL) >> (shift)) + 1ULL)
#endif
#ifndef HEXBITMAP_PAGES_TO_CHUNKS
#   define HEXBITMAP_PAGES_TO_CHUNKS(pages) \
        (((pages) + details::chunk_pages - 1) / details::chunk_pages)
#endif
#ifndef HEXBITMAP_PAGE_SIZE
#   define HEXBITMAP_PAGE_SIZE(shift) \
        (std::size_t{ 1 } << (shift))
#endif
#ifndef HEXBITMAP_PAGES_TO_BYTES
#   define HEXBITMAP_PAGES_TO_BYTES(pages, shift) \
        (static_cast<std::uint64_t>(pages) << (shift))
#endif
#ifndef HEXBITMAP_WORD_BYTES
#   define HEXBITMAP_WORD_BYTES(shift) \
        (std::size_t{ 64 } << (shift))
#endif
#ifndef HEXBITMAP_ALIGN_UP
#   define HEXBITMAP_ALIGN_UP(val, align) \
        (((static_cast<std::uint64_t>(val)) + ((align) - 1)) & ~((static_cast<std::uint64_t>(align)) - 1))
#endif
// Alignment between file_header, counts directory, and bitmap payload (4 KiB page-aligned).
// Override with -DHEXBITMAP_SECTION_ALIGN=1 for compact legacy offsets (0x80 / 0x40080).
#ifndef HEXBITMAP_SECTION_ALIGN
#   define HEXBITMAP_SECTION_ALIGN std::uint64_t{ 4096 }
#endif
#ifndef HEXBITMAP_DIRECTORY_OFFSET
#   define HEXBITMAP_DIRECTORY_OFFSET \
        HEXBITMAP_ALIGN_UP(sizeof(details::file_header), HEXBITMAP_SECTION_ALIGN)
#endif
#ifndef HEXBITMAP_HEADER_AND_COUNTS
#   define HEXBITMAP_HEADER_AND_COUNTS \
        HEXBITMAP_ALIGN_UP(HEXBITMAP_DIRECTORY_OFFSET + details::counts_bytes, HEXBITMAP_SECTION_ALIGN)
#endif
#ifndef HEXBITMAP_WORD_BLOCK_OFFSET
#   define HEXBITMAP_WORD_BLOCK_OFFSET(payload_off, w) \
        ((payload_off) + static_cast<std::uint64_t>(w) * details::word_stride_bytes)
#endif

namespace details
{
    // Header flag bits describing payload encoding and metadata sections.
    inline constexpr std::uint32_t flag_dense_bitmap = 1u;  // Uncompressed 1-bit-per-page bitmap payload.
    inline constexpr std::uint32_t flag_word_major = 2u;    // Payload ordered as words[total_words][65536].
    inline constexpr std::uint32_t flag_tile_major = 4u;    // Payload ordered as tiles of tile[65536][tw].
    inline constexpr std::uint32_t flag_cardinality = 8u;   // Per-bucket uint32_t hit counts precede payload.
    inline constexpr std::uint32_t flag_block_header = 16u; // Each word block starts with a 64-byte word_block_header (word-major only).
}

enum class bitmap_layout : std::uint32_t
{
    by_tile = details::flag_dense_bitmap | details::flag_cardinality | details::flag_tile_major,
    by_word = details::flag_dense_bitmap | details::flag_cardinality | details::flag_word_major | details::flag_block_header,
};

struct tile_layout {};
struct word_layout {};

struct bitmap_gram_view
{
    const std::uint8_t*  raw_base;    // Start of the raw index buffer (non-owning, read-only).
    std::size_t          raw_size;    // Total byte length of the raw index buffer.
    std::uint32_t        page_shift;  // Log2 of the indexed page size (10..16 for 1 KiB..64 KiB).
    std::uint32_t        flags;       // Header flag bits (dense bitmap, cardinality, layout mode).
    std::uint64_t        data_size;   // Byte size of the original indexed source buffer.
    std::uint64_t        num_pages;   // Total number of indexed pages: ceil(data_size / page_size).
    const std::uint32_t* counts;      // Pointer to counts[65536] (total matched pages per 2-gram).
    const std::uint64_t* words;       // Pointer to payload bitmap words (1 bit = 1 page, 64 pages/word).
    std::size_t          total_words; // Total 64-page bitmap words: ceil(num_pages / 64).
};

struct bitmap_gram
{
    std::unique_ptr<std::uint8_t[]> data; // Owned heap buffer storing header, counts, and bitmap payload.
    std::size_t                     size; // Valid index bytes currently stored in `data`.
    std::size_t                     cap;  // Allocated capacity of `data` in bytes (may exceed `size` when reused).
};

namespace details
{
    // 16-byte ASCII signature (zero-padded) identifying a libhit 2-gram bitmap index file (.hit).
    inline constexpr std::array<std::uint8_t, 16> magic = {
        'h', 'i', 't', 'b', 'i', 't', 'm', 'a', 'p', 0, 0, 0, 0, 0, 0, 0
    };

    // Binary format version validated on load/bind to reject incompatible files.
    inline constexpr std::uint32_t format_version = HEXBITMAP_FORMAT_VERSION;

    // Partitioned multi-gram bucket space (65536 total buckets, 512 KiB/word):
    //   [    0, 16384) : 2-gram hash buckets (14-bit, fallback for 2-byte literal runs)
    //   [16384, 32768) : 3-gram hash buckets (14-bit, 3-byte literal runs)
    //   [32768, 65536) : 4-gram hash buckets (15-bit, >= 4-byte literal runs)
    inline constexpr std::size_t bucket_2_offset = 0;
    inline constexpr std::size_t bucket_2_bits   = 14;
    inline constexpr std::size_t bucket_3_offset = 16384;
    inline constexpr std::size_t bucket_3_bits   = 14;
    inline constexpr std::size_t bucket_4_offset = 32768;
    inline constexpr std::size_t bucket_4_bits   = 15;
    inline constexpr std::size_t buckets         = 65536;
    // Byte size of the flat cardinality directory table (65536 * 4 B = 256 KiB).
    inline constexpr std::size_t counts_bytes = buckets * sizeof(std::uint32_t);
    // Number of pages per logical chunk (65536 = 1024 * 64, so 64-page words never split a chunk).
    inline constexpr std::size_t chunk_pages = 65536;
    // Maximum number of 64-page bitmap words grouped per tile in tile-major layout (4096 pages/tile).
    inline constexpr std::size_t tile_words = 64;
    // Upper bound on pattern length. Since the minimum supported page_size is 1024 B
    // (page_shift >= 10), capping patterns at 512 B guarantees that every pair of
    // 2-grams satisfies |off_i - off_anchor| <= 510 < 1024 <= page_size.
    // Consequently, every 2-gram always falls within +/-1 page of the anchor so
    // `adjacent_mask` never skips a constraint, and each candidate window stays
    // bounded to at most page_size + 511 bytes.
    inline constexpr std::size_t max_pattern_bytes = 512;
    // 44-bit payload byte-offset ceiling (16 TiB - 1) used for overflow-safe size validation.
    inline constexpr std::uint64_t offset_mask = (std::uint64_t{ 1 } << 44) - 1;

    struct file_header
    {
        std::uint8_t  magic[16];        // Format signature ("hitbitmap", zero-padded).
        std::uint32_t version;          // Binary format version (must equal format_version).
        std::uint32_t page_shift;       // Log2 of page size in bytes (10..16).
        std::uint64_t data_size;        // Byte size of the indexed source data.
        std::uint64_t num_pages;        // Total indexed pages: ceil(data_size / page_size).
        std::uint32_t num_chunks;       // Total logical chunks: ceil(num_pages / chunk_pages).
        std::uint32_t flags;            // Bitmask of flag_dense_bitmap, flag_cardinality, and layout flag.
        std::uint64_t directory_offset; // Byte offset of counts[65536] from file start (always 128).
        std::uint64_t payload_offset;   // Byte offset of bitmap words[] from file start (always 128 + 256 KiB).
        std::uint64_t payload_bytes;    // Byte size of bitmap payload (total_words * buckets * 8).
        std::uint64_t reserved[7];      // Reserved for future header fields (zero-filled).
    };

    static_assert(sizeof(file_header) == 128, "file_header must be 128 bytes");

    struct word_block_header
    {
        std::uint64_t hash;        // 64-bit hash of the source bytes covered by this word (including +1 cross-page tail byte).
        std::uint64_t data_offset; // Starting FOA (file offset / linear offset from source start) of this word block.
        std::uint32_t data_size;   // Source byte length covered by this word block (clamped for the final word).
        std::uint32_t page_count;  // Number of indexed pages stored in this word block (1..64).
        std::uint32_t flags;       // Reserved per-block flags.
        std::uint32_t reserved0;   // Alignment padding.
        std::uint64_t reserved[4]; // Reserved for future metadata extensions.
    };

    static_assert(sizeof(word_block_header) == 64, "word_block_header must be 64 bytes");

    // Word-block stride constants (word-major layout with per-block 64-byte metadata header).
    inline constexpr std::size_t word_payload_bytes = buckets * sizeof(std::uint64_t);
    inline constexpr std::size_t word_header_bytes  = sizeof(word_block_header);
    inline constexpr std::size_t word_stride_bytes  = word_header_bytes + word_payload_bytes;
    inline constexpr std::size_t word_hdr_u64       = word_header_bytes / sizeof(std::uint64_t);
    inline constexpr std::size_t word_stride_u64    = word_stride_bytes / sizeof(std::uint64_t);

    inline constexpr std::size_t layout_word_bytes(std::uint32_t flags) noexcept
    {
        return (flags & flag_block_header) ? word_stride_bytes : word_payload_bytes;
    }

    inline constexpr std::size_t layout_word_bytes(bitmap_layout layout) noexcept
    {
        return layout_word_bytes(static_cast<std::uint32_t>(layout));
    }

    // Converts a power-of-two page size in [1 KiB, 64 KiB] to its log2 shift.
    // Returns 0 if the page size is out of range or not a power of two.
    inline std::uint32_t page_size_to_shift(std::size_t page_size) noexcept
    {
        if (page_size < 1024 || page_size > 65536 || !std::has_single_bit(page_size))
            return 0;
        return static_cast<std::uint32_t>(std::countr_zero(page_size));
    }

    // Verifies that the index has both required metadata flags (dense bitmap
    // and cardinality table) and selects exactly one storage layout.
    inline bool is_valid_layout_flags(std::uint32_t flags) noexcept
    {
        constexpr std::uint32_t required = flag_dense_bitmap | flag_cardinality;
        if ((flags & required) != required)
            return false;
        // Require XOR: tile-major and word-major layouts are mutually exclusive.
        if (static_cast<bool>(flags & flag_tile_major) ==
            static_cast<bool>(flags & flag_word_major))
            return false;
        // Per-word block headers are only defined for word-major layout.
        if ((flags & flag_block_header) && !(flags & flag_word_major))
            return false;
        return true;
    }

    // Validates the fixed 128-byte header fields and expected section offsets.
    inline bool valid_header(const file_header& hdr) noexcept
    {
        if (std::memcmp(hdr.magic, magic.data(), sizeof(hdr.magic)) != 0 ||
            hdr.version != format_version)
            return false;

        if (hdr.page_shift < 10 || hdr.page_shift > 16 ||
            hdr.num_chunks == 0 || hdr.data_size < 2 ||
            !is_valid_layout_flags(hdr.flags))
            return false;

        return hdr.directory_offset == HEXBITMAP_DIRECTORY_OFFSET &&
            hdr.payload_offset == HEXBITMAP_HEADER_AND_COUNTS;
    }

    // Validates a raw index buffer (e.g. from mmap or heap memory) and populates
    // a non-owning read-only view pointing into the directory and bitmap payload.
    inline bool bind_index_view(const std::uint8_t* base, std::size_t total_size,
                                bitmap_gram_view& out) noexcept
    {
        if (!base || total_size < HEXBITMAP_HEADER_AND_COUNTS)
            return false;

        file_header hdr{};
        std::memcpy(&hdr, base, sizeof(hdr));
        if (!valid_header(hdr))
            return false;

        // Ensure num_pages matches data_size and page_shift (overflow-safe because
        // valid_header guarantees data_size >= 2 and page_shift in [10, 16]).
        std::uint64_t expected_pages = HEXBITMAP_SIZE_TO_PAGES(hdr.data_size, hdr.page_shift);
        if (hdr.num_pages != expected_pages)
            return false;

        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(hdr.num_pages);
        std::uint64_t word_bytes = static_cast<std::uint64_t>(layout_word_bytes(hdr.flags));
        // Divide first to prevent uint64_t multiplication overflow when validating
        // that the payload stays within the 44-bit offset limit.
        if (total_words == 0 || total_words > offset_mask / word_bytes)
            return false;

        std::uint64_t expected_payload = total_words * word_bytes;
        // Reject truncated buffers or headers whose declared payload size disagrees
        // with num_pages.
        if (hdr.payload_bytes != expected_payload ||
            hdr.payload_offset + expected_payload > total_size)
            return false;

        out = {
            base,
            total_size,
            hdr.page_shift,
            hdr.flags,
            hdr.data_size,
            hdr.num_pages,
            reinterpret_cast<const std::uint32_t*>(base + hdr.directory_offset),
            reinterpret_cast<const std::uint64_t*>(base + hdr.payload_offset),
            static_cast<std::size_t>(total_words),
        };
        return true;
    }

    // Endian-aware 2-gram key extraction matching native uint16_t memory order.
    // Used by both the builder (8 overlapping pairs per 64-bit word) and the
    // query engine (packing adjacent exact bytes from the parsed pattern).
    template <std::endian>
    struct endian_traits;

    template <>
    struct endian_traits<std::endian::little>
    {
        static inline std::uint16_t pair(std::uint8_t b0, std::uint8_t b1) noexcept
        {
            return static_cast<std::uint16_t>(
                static_cast<std::uint32_t>(b0) | (static_cast<std::uint32_t>(b1) << 8));
        }

        static inline std::uint16_t key_at(std::uint64_t v, std::size_t k) noexcept
        {
            return static_cast<std::uint16_t>(v >> (k * 8));
        }

        static inline std::uint16_t key_tail(std::uint64_t v, std::uint8_t next) noexcept
        {
            return static_cast<std::uint16_t>(
                static_cast<std::uint32_t>(v >> 56) | (static_cast<std::uint32_t>(next) << 8));
        }
    };

    template <>
    struct endian_traits<std::endian::big>
    {
        static inline std::uint16_t pair(std::uint8_t b0, std::uint8_t b1) noexcept
        {
            return static_cast<std::uint16_t>(
                (static_cast<std::uint32_t>(b0) << 8) | static_cast<std::uint32_t>(b1));
        }

        static inline std::uint16_t key_at(std::uint64_t v, std::size_t k) noexcept
        {
            return static_cast<std::uint16_t>(v >> ((6 - k) * 8));
        }

        static inline std::uint16_t key_tail(std::uint64_t v, std::uint8_t next) noexcept
        {
            return static_cast<std::uint16_t>(
                (static_cast<std::uint32_t>(v & 0xFFu) << 8) | static_cast<std::uint32_t>(next));
        }
    };

    // Multiplicative hashes mapping little-endian byte windows
    // v32 = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24) into disjoint bucket partitions.
    static HEXMATCH_FORCEINLINE std::uint16_t hash_2gram(std::uint32_t v32) noexcept
    {
        std::uint32_t x = (v32 & 0xFFFFu) * 0x9E3779B1u;
        return static_cast<std::uint16_t>(bucket_2_offset + (x >> (32 - bucket_2_bits)));
    }

    static HEXMATCH_FORCEINLINE std::uint16_t hash_3gram(std::uint32_t v32) noexcept
    {
        std::uint32_t x = (v32 & 0xFFFFFFu) * 0x85EBCA77u;
        return static_cast<std::uint16_t>(bucket_3_offset + (x >> (32 - bucket_3_bits)));
    }

    static HEXMATCH_FORCEINLINE std::uint16_t hash_4gram(std::uint32_t v32) noexcept
    {
        std::uint32_t x = v32 * 0xC2B2AE3Du;
        return static_cast<std::uint16_t>(bucket_4_offset + (x >> (32 - bucket_4_bits)));
    }

    // Represents one exact 2/3/4-gram extracted from the pattern along with its pattern
    // offset, partitioned bucket key, and total matched page count from the directory.
    struct byte_pair
    {
        std::size_t   off;   // Starting byte offset of this n-gram within the pattern.
        std::uint16_t key;   // Partitioned bucket key [0, 32768) indexing counts[] and words[].
        std::uint32_t count; // Number of indexed pages containing this bucket key.
    };

    // Extracts all valid 2-gram, 3-gram, and 4-gram keys from every contiguous
    // exact-byte run in `pattern` (each order hashes into its own disjoint bucket
    // partition, acting as independent Bloom constraints so even short 3-4 byte
    // runs get multi-hash filtering). Looks up each bucket's page cardinality and
    // picks the globally rarest bucket as the anchor. Returns false immediately if
    // any count is zero; returns true with empty `grams` when no 2+ exact-byte run
    // exists (signaling a full-scan fallback).
    inline bool collect_grams(const bitmap_gram_view& bitmap,
                              const std::vector<std::uint16_t>& pattern,
                              std::vector<byte_pair>& grams,
                              std::size_t& anchor_idx)
    {
        auto push_gram = [&](std::size_t off, std::uint16_t key) -> bool {
            std::uint32_t count = bitmap.counts[key];
            if (!count)
                return false;

            if (grams.empty() || count < grams[anchor_idx].count)
                anchor_idx = grams.size();
            grams.push_back({ off, key, count });
            return true;
        };

        std::size_t pattern_len = pattern.size();
        std::size_t i = 0;

        while (i < pattern_len)
        {
            if (!details::is_anchor(pattern[i])) {
                ++i;
                continue;
            }

            std::size_t run_beg = i;
            while (i < pattern_len && details::is_anchor(pattern[i]))
                ++i;
            std::size_t run_len = i - run_beg;

            if (run_len < 2)
                continue;

            for (std::size_t p = run_beg; p + 1 < i; ++p)
            {
                std::uint32_t v = static_cast<std::uint32_t>(LOBYTE(pattern[p]))
                    | (static_cast<std::uint32_t>(LOBYTE(pattern[p + 1])) << 8);
                if (!push_gram(p, hash_2gram(v)))
                    return false;

                if (p + 2 < i)
                {
                    v |= (static_cast<std::uint32_t>(LOBYTE(pattern[p + 2])) << 16);
                    if (!push_gram(p, hash_3gram(v)))
                        return false;
                }

                if (p + 3 < i)
                {
                    v |= (static_cast<std::uint32_t>(LOBYTE(pattern[p + 3])) << 24);
                    if (!push_gram(p, hash_4gram(v)))
                        return false;
                }
            }
        }
        return true;
    }

    // Compile-time layout accessor mapping (key, word_index) to a 64-page bitmap word.
    template <typename L>
    struct layout_traits;

    // Word-major layout: words[w][65536]. Out-of-range words read as zero.
    template <>
    struct layout_traits<word_layout>
    {
        static inline std::uint64_t read_word(const bitmap_gram_view& bitmap,
                                              std::uint16_t key,
                                              std::size_t w) noexcept
        {
            if (w >= bitmap.total_words)
                return 0ULL;
            if (bitmap.flags & flag_block_header)
                return bitmap.words[w * word_stride_u64 + word_hdr_u64 + static_cast<std::size_t>(key)];
            return bitmap.words[w * buckets + static_cast<std::size_t>(key)];
        }
    };

    // Tile-major layout: each tile holds up to 64 words grouped contiguously by key
    // (tile[65536][tw], where tw = min(64, total_words - tile_base)).
    template <>
    struct layout_traits<tile_layout>
    {
        static inline std::uint64_t read_word(const bitmap_gram_view& bitmap,
                                              std::uint16_t key,
                                              std::size_t w) noexcept
        {
            if (w >= bitmap.total_words)
                return 0ULL;
            std::size_t tb = w & ~(tile_words - 1);
            std::size_t tw = std::min(tile_words, bitmap.total_words - tb);
            return bitmap.words[tb * buckets + static_cast<std::size_t>(key) * tw + (w - tb)];
        }
    };

    // Builds a 64-page mask where bit p is set if `key` appears on page p OR on the
    // adjacent page in the direction of `after`:
    //   - after == true  : `key` follows the anchor, so it may land on page p or p+1
    //                      (shifts word right by 1 and carries bit 0 from word w+1).
    //   - after == false : `key` precedes the anchor, so it may land on page p or p-1
    //                      (shifts word left by 1 and carries bit 63 from word w-1).
    template <typename L>
    inline std::uint64_t adjacent_mask(const bitmap_gram_view& bitmap,
                                       std::size_t w,
                                       std::uint16_t key, bool after) noexcept
    {
        std::uint64_t cur = layout_traits<L>::read_word(bitmap, key, w);
        if (after)
            return cur | (cur >> 1) | (layout_traits<L>::read_word(bitmap, key, w + 1) << 63);

        std::uint64_t prev = (w > 0) ? layout_traits<L>::read_word(bitmap, key, w - 1) : 0ULL;
        return cur | (cur << 1) | (prev >> 63);
    }

    // Intersects the anchor's 64-page bitmap word `m` against every nearby 2-gram
    // constraint in `others`, short-circuiting as soon as no candidate pages remain.
    template <typename L>
    inline std::uint64_t filter_pages(const bitmap_gram_view& bitmap,
                                      std::size_t w,
                                      std::uint64_t m, std::size_t anchor_off,
                                      const std::vector<byte_pair>& others) noexcept
    {
        if (!m)
            return 0;

        for (const byte_pair& bp : others) {
            m &= adjacent_mask<L>(bitmap, w, bp.key, bp.off > anchor_off);
            // Stop touching further bitmap rows once this 64-page word is empty.
            if (!m)
                return 0;
        }
        return m;
    }

    // Verifies every set bit in `m` immediately via `verify(safe_beg, end_off)`
    // with O(1) state (`next_start`), without allocating a span vector or needing
    // a post-loop flush. Advancing `next_start` to `end_off - pat_len + 1` ensures
    // consecutive windows share up to `pat_len - 1` context bytes (zero missed
    // boundary matches) while keeping tested start offsets strictly disjoint
    // (zero duplicate hits).
    template <typename F>
    inline bool verify_pages(std::uint64_t m, std::size_t page_base,
                             std::size_t page_shift, std::size_t num_pages,
                             std::size_t range_size, std::size_t anchor_off,
                             std::size_t pat_len, std::size_t span_tail,
                             std::size_t& next_start, F&& verify)
    {
        for (; m; m &= m - 1) {
            std::size_t page = page_base + static_cast<std::size_t>(std::countr_zero(m));
            // Ignore unused padding bits beyond the final indexed page.
            if (page >= num_pages)
                break;

            std::size_t lo = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_BYTES(page, page_shift));
            std::size_t beg = (lo > anchor_off) ? (lo - anchor_off) : 0;
            // Overflow-safe clamp to `range_size` for patterns ending past the buffer.
            std::size_t end_off = (lo < range_size && span_tail < range_size - lo)
                ? (lo + span_tail)
                : range_size;

            std::size_t safe_beg = std::max(beg, next_start);
            // Skip empty/inverted windows and ensure `end_off - pat_len + 1` cannot underflow.
            if (safe_beg >= end_off || pat_len > end_off - safe_beg)
                continue;

            if (!verify(safe_beg, end_off))
                return false;

            next_start = end_off - pat_len + 1;
        }
        return true;
    }

    // Tracks a single 1-based match count across disjoint byte spans because
    // scanner::search_pattern resets its local counter on every call.
    // The primary template forwards each hit with its global rank to `filter`
    // and stops when `filter` returns true or `nth == index`; the NoFilter
    // specialization skips invoking an empty filter on every hit.
    template <typename Filter, bool NoFilter = details::is_no_filter_v<std::remove_cvref_t<Filter>>>
    struct span_filter
    {
        std::remove_reference_t<Filter>& filter; // Caller-supplied per-match callback.
        std::size_t                      index;  // Target 1-based match rank to stop on (0 = unlimited).
        std::size_t                      matches; // Running global 1-based match count across pages.

        bool operator()(const std::uint8_t* pos, std::size_t)
        {
            std::size_t nth = ++matches;
            return details::notify(filter, pos, nth) || nth == index;
        }
    };

    template <typename Filter>
    struct span_filter<Filter, true>
    {
        std::size_t index;   // Target 1-based match rank to stop on (0 = unlimited).
        std::size_t matches; // Running global 1-based match count across pages.

        bool operator()(const std::uint8_t*, std::size_t) noexcept
        {
            return ++matches == index;
        }
    };

    template <typename Filter>
    inline auto make_span_filter(Filter& filter, std::size_t index) noexcept
    {
        if constexpr (details::is_no_filter_v<std::remove_cvref_t<Filter>>)
            return span_filter<Filter, true>{ index, 0 };
        else
            return span_filter<Filter, false>{ filter, index, 0 };
    }

    // Streaming indexed search with O(1) extra memory (no span vector):
    //   1. Walks 64-page bitmap words and intersects the rarest anchor with every
    //      other 2-gram (all guaranteed within +/-1 page by max_pattern_bytes).
    //   2. Immediately verifies each surviving page via `verify_pages` using
    //      a `next_start` cursor to prevent duplicate hits across overlapping pages.
    // Uses `span_filter` to preserve global `index` counting across pages.
    // Returns false to stop (match accepted) or true to indicate search finished.
    template <typename T, typename L, typename R, typename Filter>
    inline bool search_index_impl(const bitmap_gram_view& bitmap,
                                  std::uint8_t* start, std::uint8_t* end,
                                  const std::vector<std::uint16_t>& pattern,
                                  const std::vector<byte_pair>& grams,
                                  std::size_t anchor_idx,
                                  std::size_t index, std::size_t offset,
                                  std::size_t size, match_type type,
                                  R& address, Filter&& filter)
    {
        byte_pair anchor = grams[anchor_idx];
        std::size_t range_size = static_cast<std::size_t>(end - start);
        std::size_t page_shift = bitmap.page_shift;
        std::size_t page_size = HEXBITMAP_PAGE_SIZE(page_shift);
        std::size_t num_pages = static_cast<std::size_t>(bitmap.num_pages);
        std::size_t span_tail = page_size + (pattern.size() - anchor.off - 1);

        std::vector<byte_pair> others;
        {
            for (std::size_t i = 0; i < grams.size(); ++i)
            {
                if (i == anchor_idx)
                    continue;
                std::size_t dist = (grams[i].off > anchor.off)
                    ? (grams[i].off - anchor.off)
                    : (anchor.off - grams[i].off);
                // Guaranteed true for pattern.size() <= max_pattern_bytes; kept as a guard.
                if (dist < page_size)
                    others.push_back(grams[i]);
            }

            // Intersect rarest buckets first so dense 2/3-gram buckets are skipped
            // whenever the sparser 4-gram constraints already eliminate the word.
            std::sort(others.begin(), others.end(), [] (const byte_pair& a, const byte_pair& b) noexcept {
                return a.count < b.count;
            });
        }

        std::size_t total_words = bitmap.total_words;
        std::size_t next_start = 0;
        auto&& f = make_span_filter(filter, index);

        auto verify = [&] (std::size_t beg, std::size_t end_off) -> bool {
            // Pass index = 0 so scanner::search_pattern delegates counting and stopping
            // to `f`. It returns false when a match is accepted and true otherwise.
            // `type` and `size` are pre-validated in dispatch_search, so search_result
            // never returns true on an accepted match.
            return details::scanner<T>::search_pattern(start + beg, start + end_off, pattern,
                                                       0, offset, size, type, address, f);
        };

        for (std::size_t w = 0; w < total_words; ++w)
        {
            std::uint64_t m = filter_pages<L>(
                bitmap, w, layout_traits<L>::read_word(bitmap, anchor.key, w), anchor.off, others);

            if (m && !verify_pages(m, w << 6, page_shift, num_pages,
                                   range_size, anchor.off, pattern.size(),
                                   span_tail, next_start, verify))
                return false;
        }

        return true;
    }

    // Unified entry point mirroring hex_match.hpp's dispatch_search:
    // parses the pattern, validates preconditions, resolves the SIMD backend once,
    // and routes to either the 2-gram bitmap index or a direct full-buffer scan.
    // Returns false when a match stops the search; true otherwise (no match/error).
    template <typename L = tile_layout, typename K, typename R, typename Filter>
    inline bool dispatch_search(const bitmap_gram_view& bitmap,
                                std::uint8_t* start,
                                std::uint8_t* end,
                                const K& keyword,
                                std::size_t index,
                                std::size_t offset,
                                std::size_t size,
                                match_type type,
                                simd_mode mode,
                                R& address,
                                Filter&& filter
    )
    {
        if (start >= end)
            return true;

        // Pre-validate output mode and constant width so search_pattern's boolean
        // return unambiguously distinguishes "match accepted (false)" from "continue (true)".
        if (type != match_address && type != match_imm &&
            !(type == match_constant && (size == 1 || size == 2 || size == 4 || size == 8)))
            return true;

        std::vector<std::uint16_t> pattern;
        {
            // pattern_traits::resolve returns true on parse failure / invalid input.
            if (details::pattern_traits<std::remove_cvref_t<K>>::resolve(keyword, pattern))
                return true;
        }

        std::size_t range_size = static_cast<std::size_t>(end - start);
        if (pattern.empty() || pattern.size() > range_size || pattern.size() > max_pattern_bytes)
            return true;
        // Match hex_match.hpp's requirement of at least two exact-byte anchors.
        if (std::ranges::count_if(pattern, details::is_anchor) < 2)
            return true;

        if (mode == simd_mode::auto_select)
            mode = details::detect_best_mode();

        auto dispatch = [&]<typename T>(std::type_identity<T>) -> bool
        {
            if (!details::cpu_ok<T>())
                return true;

            // Use the index only when it is bound and matches the exact scan range size;
            // otherwise fall back seamlessly to a full native scan.
            if (bitmap.raw_base && range_size == static_cast<std::size_t>(bitmap.data_size)) {
                std::vector<byte_pair> grams;
                std::size_t anchor_idx = 0;
                // False means at least one 2-gram has count == 0 (guaranteed miss).
                if (!collect_grams(bitmap, pattern, grams, anchor_idx))
                    return true;
                // Non-empty means we have at least one indexed 2-gram anchor; if empty,
                // no adjacent exact bytes exist, so fall through to search_pattern below.
                if (!grams.empty())
                    return search_index_impl<T, L>(bitmap, start, end, pattern, grams, anchor_idx,
                                                   index, offset, size, type, address,
                                                   std::forward<Filter>(filter));
            }

            return details::scanner<T>::search_pattern(
                start, end, pattern, index, offset, size, type, address,
                std::forward<Filter>(filter));
        };

        switch (mode)
        {
            case simd_mode::scalar: return dispatch(std::type_identity<details::scalar>{});
#if HEXMATCH_HAS_SSE2
            case simd_mode::sse2:   return dispatch(std::type_identity<details::sse2>{});
#endif
#if HEXMATCH_HAS_SSE41
            case simd_mode::sse41:  return dispatch(std::type_identity<details::sse41>{});
#endif
#if HEXMATCH_HAS_AVX2
            case simd_mode::avx2:   return dispatch(std::type_identity<details::avx2>{});
#endif
#if HEXMATCH_HAS_AVX512
            case simd_mode::avx512: return dispatch(std::type_identity<details::avx512>{});
#endif
#if HEXMATCH_HAS_NEON
            case simd_mode::neon:   return dispatch(std::type_identity<details::neon>{});
#endif
            default: break;
        }

        return true;
    }
}

template <typename L = tile_layout, typename T, typename K = std::string_view, typename R = void*, typename F = details::filter_default>
    requires details::is_addr_v<T>
inline bool search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          T start,                                    // Start address of the scan range
                          T end,                                      // End address of the scan range (exclusive)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          std::size_t index,                          // One-based index: which match to use when the pattern occurs multiple times
                          std::size_t offset,                         // Byte offset from the match start; result is computed at (match + offset)
                          std::size_t size,                           // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                          match_type type,                            // How to interpret the match: constant value / rel32 call-jmp target / raw address
                          R& address,                                 // Output address
                          F&& filter = details::filter_default{},     // Per-match callback, return true to stop
                          simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
{
    return details::dispatch_search<L>(view,
                                       details::to_byte_ptr(start),
                                       details::to_byte_ptr(end),
                                       keyword, index, offset, size, type,
                                       mode, address, std::forward<F>(filter));
}

template <typename L = tile_layout, typename V, typename K = std::string_view, typename R = void*, typename F = details::filter_default>
    requires details::is_container_buffer_v<V>
inline bool search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          V&& range,                                  // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          std::size_t index,                          // One-based index: which match to use when the pattern occurs multiple times
                          std::size_t offset,                         // Byte offset from the match start; result is computed at (match + offset)
                          std::size_t size,                           // match_constant only: bytes to read at (match + offset), one of 1/2/4/8
                          match_type type,                            // How to interpret the match: constant value / rel32 call-jmp target / raw address
                          R& address,                                 // Output address
                          F&& filter = details::filter_default{},     // Per-match callback, return true to stop
                          simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
{
    auto bytes = details::to_byte_range(range);
    return details::dispatch_search<L>(view,
                                       bytes.data(), bytes.data() + bytes.size(),
                                       keyword, index, offset, size, type,
                                       mode, address, std::forward<F>(filter));
}

template <typename L = tile_layout, typename T, typename K = std::string_view, typename F = details::filter_default>
    requires (details::is_addr_v<T> && !details::is_result_spec_v<K>)
inline T search_bitmap(const bitmap_gram_view& view,                  // Prebuilt read-only 2-gram bitmap view
                       T first,                                       // Start address/pointer of the scan range
                       T last,                                        // End address/pointer of the scan range (exclusive)
                       const K& keyword,                              // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                       std::size_t index = 1,                         // One-based match index (0 = let filter decide)
                       simd_mode mode = simd_mode::auto_select,     // Instruction set selection (defaults to runtime best)
                       F&& filter = details::filter_default{}         // Optional bool(const uint8_t*) or bool(const uint8_t*, size_t)
)
{
    std::uint8_t* found = nullptr;
    if (details::dispatch_search<L>(view,
                                    details::to_byte_ptr(first),
                                    details::to_byte_ptr(last),
                                    keyword, index, 0, 0, match_address,
                                    mode, found, std::forward<F>(filter)))
        return last;
    return details::from_byte_ptr<T>(found);
}

template <typename L = tile_layout, typename T, typename K = std::string_view, typename F>
    requires (details::is_addr_v<T> && !details::is_result_spec_v<K>&& details::is_filter_v<F>)
inline T search_bitmap(const bitmap_gram_view& view,                  // Prebuilt read-only 2-gram bitmap view
                       T first,                                       // Start address/pointer of the scan range
                       T last,                                        // End address/pointer of the scan range (exclusive)
                       const K& keyword,                              // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                       F&& filter,                                    // bool(const uint8_t*) or bool(const uint8_t*, size_t)
                       std::size_t index = 0,                         // Defaults to index = 0 so filter controls termination
                       simd_mode mode = simd_mode::auto_select      // Instruction set selection (defaults to runtime best)
)
{
    return search_bitmap<L>(view, first, last, keyword, index, mode,
                            std::forward<F>(filter));
}

template <typename L = tile_layout, typename V, typename K = std::string_view, typename F = details::filter_default>
    requires details::is_container_buffer_v<V>
inline auto search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          V&& range,                                  // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          std::size_t index = 1,                      // One-based match index (0 = let filter decide)
                          simd_mode mode = simd_mode::auto_select,  // Instruction set selection (defaults to runtime best)
                          F&& filter = details::filter_default{}      // Optional bool(const uint8_t*) or bool(const uint8_t*, size_t)
)
{
    auto bytes = details::to_byte_range(range);
    return search_bitmap<L>(view, bytes.data(), bytes.data() + bytes.size(),
                            keyword, index, mode, std::forward<F>(filter));
}

template <typename L = tile_layout, typename V, typename K = std::string_view, typename F>
    requires (details::is_container_buffer_v<V>&& details::is_filter_v<F>)
inline auto search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          V&& range,                                  // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          F&& filter,                                 // bool(const uint8_t*) or bool(const uint8_t*, size_t)
                          std::size_t index = 0,                      // Defaults to index = 0 so filter controls termination
                          simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
{
    auto bytes = details::to_byte_range(range);
    return search_bitmap<L>(view, bytes.data(), bytes.data() + bytes.size(),
                            keyword, index, mode, std::forward<F>(filter));
}

template <typename L = tile_layout, typename T, typename K = std::string_view, typename S>
    requires (details::is_addr_v<T>&& details::is_result_spec_v<S>)
inline auto search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          T first,                                    // Start address/pointer of the scan range
                          T last,                                     // End address/pointer of the scan range (exclusive)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          const S& spec,                              // Result extractor (as_relative / as_value / as_offset / as_relative_value)
                          std::size_t index = 1,                      // One-based match index
                          simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
-> decltype(resolve_result(std::declval<const std::uint8_t*>(), spec))
{
    auto hit = search_bitmap<L>(view, first, last, keyword, index, mode);
    if (hit == last)
        return {};
    return resolve_result(details::to_byte_ptr(hit), spec);
}

template <typename L = tile_layout, typename V, typename K = std::string_view, typename S>
    requires (details::is_container_buffer_v<V>&& details::is_result_spec_v<S>)
inline auto search_bitmap(const bitmap_gram_view& view,               // Prebuilt read-only 2-gram bitmap view
                          V&& range,                                  // Contiguous trivially-copyable buffer (vector/array/span/string/C-array)
                          const K& keyword,                           // Hex string, std::vector<uint16_t>, or std::span<const uint16_t>
                          const S& spec,                              // Result extractor (as_relative / as_value / as_offset / as_relative_value)
                          std::size_t index = 1,                      // One-based match index
                          simd_mode mode = simd_mode::auto_select   // Instruction set selection (defaults to runtime best)
)
-> decltype(resolve_result(std::declval<const std::uint8_t*>(), spec))
{
    auto bytes = details::to_byte_range(range);
    return search_bitmap<L>(view, bytes.data(), bytes.data() + bytes.size(),
                            keyword, spec, index, mode);
}

#endif /* __HEX_BITMAP_H__ */