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
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "hex_match.hpp"
#include "hex_pe.hpp"

// Packs (major, minor, patch) into a 32-bit integer: 8-bit major | 8-bit minor | 16-bit patch.
// Example: HEXBITMAP_MAKE_VERSION(1, 1, 1) == 0x01010001u (readable directly in hex).
#define HEXBITMAP_MAKE_VERSION(major, minor, patch)     \
    (((static_cast<std::uint32_t>(major) & 0xFFu) << 24) | \
     ((static_cast<std::uint32_t>(minor) & 0xFFu) << 16) | \
     (static_cast<std::uint32_t>(patch) & 0xFFFFu))

// Overridable binary format version (e.g. -DHEXBITMAP_FORMAT_VERSION=HEXBITMAP_MAKE_VERSION(1,1,1)).
#ifndef HEXBITMAP_FORMAT_VERSION
#   define HEXBITMAP_FORMAT_VERSION HEXBITMAP_MAKE_VERSION(1, 0, 0)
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
    inline constexpr std::uint32_t flag_block_header = 16u;  // Each word block starts with a 64-byte word_block_header (word-major only).
    inline constexpr std::uint32_t flag_summary_blk64 = 32u; // Optional 64B-block summary bitmap [65536][summary_words] follows payload (tile-major only).
}

enum class bitmap_layout : std::uint32_t
{
    by_tile = details::flag_dense_bitmap | details::flag_cardinality | details::flag_tile_major | details::flag_summary_blk64,
    by_word = details::flag_dense_bitmap | details::flag_cardinality | details::flag_word_major | details::flag_block_header,
};

struct tile_layout {};
struct word_layout {};

struct bitmap_gram_view
{
    const std::uint8_t* raw_base;      // Start of the raw index buffer (non-owning, read-only).
    std::size_t          raw_size;      // Total byte length of the raw index buffer.
    std::uint32_t        page_shift;    // Log2 of the indexed page size (10..16 for 1 KiB..64 KiB).
    std::uint32_t        flags;         // Header flag bits (dense bitmap, cardinality, layout mode).
    std::uint64_t        data_size;     // Byte size of the original indexed source buffer.
    std::uint64_t        num_pages;     // Total number of indexed pages: ceil(data_size / page_size).
    std::uint32_t* counts;        // Pointer to counts[65536] (total matched pages per 2-gram).
    std::uint64_t* words;         // Pointer to payload bitmap words (1 bit = 1 page, 64 pages/word).
    std::size_t          total_words;   // Total 64-page bitmap words: ceil(num_pages / 64).
    std::uint64_t* summary;       // Optional 64B-block summary bitmap [65536][summary_words] (nullptr if absent).
    std::size_t          summary_words; // Number of uint64_t summary words per 2-gram bucket (0 if absent).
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

    // Total number of distinct 2-gram buckets (all possible 16-bit byte pairs: 0x0000..0xFFFF).
    inline constexpr std::size_t buckets = 65536;
    // Byte size of the flat cardinality directory table (65536 * 4 B = 256 KiB).
    inline constexpr std::size_t counts_bytes = buckets * sizeof(std::uint32_t);
    // Number of pages per logical chunk (65536 = 1024 * 64, so 64-page words never split a chunk).
    inline constexpr std::size_t chunk_pages = 65536;
    // Maximum number of 64-page bitmap words grouped per tile in tile-major layout (4096 pages/tile).
    inline constexpr std::size_t tile_words = 64;
    // Number of indexed pages packed per uint64_t bitmap word (1 bit = 1 page).
    inline constexpr std::size_t pages_per_word = std::numeric_limits<std::uint64_t>::digits;
    // Supported page_shift bounds: [10, 16] corresponding to [1 KiB, 64 KiB] pages.
    inline constexpr std::uint32_t min_page_shift = 10;
    inline constexpr std::uint32_t max_page_shift = 16;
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

    struct word_block_location
    {
        std::size_t              word_index = 0;       // Zero-based 64-page word block index (0 .. total_words - 1).
        std::size_t              page_in_word = 0;       // Page index within this word block (0 .. 63).
        std::size_t              block_offset = 0;       // Byte offset from the start of this word block.
        std::uint64_t            file_offset = 0;       // Original file offset (FOA): header->data_offset + block_offset.
        word_block_header* header = nullptr; // Pointer to this block's 64-byte word_block_header in the view.
    };

    // Word-block stride constants (word-major layout with per-block 64-byte metadata header).
    inline constexpr std::size_t word_payload_bytes = buckets * sizeof(std::uint64_t);
    inline constexpr std::size_t word_header_bytes = sizeof(word_block_header);
    inline constexpr std::size_t word_stride_bytes = word_header_bytes + word_payload_bytes;
    inline constexpr std::size_t word_hdr_u64 = word_header_bytes / sizeof(std::uint64_t);
    inline constexpr std::size_t word_stride_u64 = word_stride_bytes / sizeof(std::uint64_t);

    inline word_block_header* bitmap_word_header(const bitmap_gram_view& view,
                                                 std::size_t word_index) noexcept
    {
        constexpr std::uint32_t required = details::flag_word_major | details::flag_block_header;
        if (!view.raw_base || !view.words || (view.flags & required) != required || word_index >= view.total_words)
            return nullptr;

        return reinterpret_cast<word_block_header*>(view.words + word_index * details::word_stride_u64);
    }

    inline bool bitmap_locate_word_block(const bitmap_gram_view& view,
                                         std::uint64_t linear_offset,
                                         word_block_location& out,
                                         word_layout) noexcept
    {
        if (view.page_shift < details::min_page_shift ||
            view.page_shift > details::max_page_shift ||
            linear_offset >= view.data_size)
            return false;

        std::uint64_t page_index = linear_offset >> view.page_shift;
        std::uint64_t word_idx = page_index / details::pages_per_word;

        if (word_idx >= view.total_words)
            return false;

        std::size_t w = static_cast<std::size_t>(word_idx);
        word_block_header* bh = bitmap_word_header(view, w);
        if (!bh)
            return false;

        std::uint64_t block_bytes = static_cast<std::uint64_t>(HEXBITMAP_WORD_BYTES(view.page_shift));
        std::uint64_t in_block_u64 = linear_offset & (block_bytes - 1ULL);

        if (in_block_u64 >= bh->data_size)
            return false;

        out.word_index = w;
        out.page_in_word = static_cast<std::size_t>(page_index % details::pages_per_word);
        out.block_offset = static_cast<std::size_t>(in_block_u64);
        out.file_offset = bh->data_offset + in_block_u64;
        out.header = bh;

        return true;
    }

    inline bool bitmap_locate_word_block(const bitmap_gram_view& view,
                                         std::uint64_t linear_offset,
                                         word_block_location& out,
                                         tile_layout) noexcept
    {
        if (!view.raw_base || !view.words ||
            (view.flags & flag_tile_major) == 0u ||
            view.page_shift < details::min_page_shift ||
            view.page_shift > details::max_page_shift ||
            linear_offset >= view.data_size)
            return false;

        std::uint64_t page_index = linear_offset >> view.page_shift;
        std::uint64_t word_idx = page_index / details::pages_per_word;

        if (word_idx >= view.total_words)
            return false;

        std::uint64_t block_bytes = static_cast<std::uint64_t>(HEXBITMAP_WORD_BYTES(view.page_shift));
        std::uint64_t in_block_u64 = linear_offset & (block_bytes - 1ULL);

        out.word_index = static_cast<std::size_t>(word_idx);
        out.page_in_word = static_cast<std::size_t>(page_index % details::pages_per_word);
        out.block_offset = static_cast<std::size_t>(in_block_u64);
        out.file_offset = linear_offset;
        out.header = nullptr;

        return true;
    }

    inline bool bitmap_locate_word_block(const bitmap_gram_view& view,
                                         std::uint64_t offset,
                                         word_block_location& out) noexcept
    {
        if (view.flags & flag_word_major)
            return bitmap_locate_word_block(view, offset, out, word_layout{});
        if (view.flags & flag_tile_major)
            return bitmap_locate_word_block(view, offset, out, tile_layout{});
        return false;
    }

    // Converts a hit offset inside a raw on-disk PE32/PE32+ buffer into an RVA
    // relative to the module's image base. Resolves the file offset (FOA) via
    // bitmap_locate_word_block (supporting both by_word and by_tile layouts)
    // and maps it through the PE section table using pe_foa_to_rva.
    // Returns true and writes `out_rva` on success; leaves `out_rva` unchanged
    // if the buffer/headers are invalid or the offset lies in an unmapped region.
    inline bool bitmap_locate_rip_rva(const bitmap_gram_view& view,
                                      std::uint8_t* base,
                                      std::size_t size,
                                      std::uint64_t offset,
                                      std::uint32_t& out_rva) noexcept
    {
        if (!base || offset >= size)
            return false;

        word_block_location loc{};
        if (!bitmap_locate_word_block(view, offset, loc))
            return false;

        return pe_foa_to_rva(base, size, loc.file_offset, out_rva);
    }

    // Converts a hit offset inside a raw on-disk PE32/PE32+ buffer into a
    // runtime virtual address (`runtime_base + rva`).
    // Returns true and writes `va` on success; leaves `va` unchanged if the
    // RVA lookup fails or the 64-bit addition would overflow.
    inline bool bitmap_locate_rip_va(const bitmap_gram_view& view,
                                     std::uint8_t* base,
                                     std::size_t size,
                                     std::uint64_t linear_offset,
                                     std::uint64_t runtime_base,
                                     std::uint64_t& va) noexcept
    {
        std::uint32_t rva = 0;
        if (!bitmap_locate_rip_rva(view, base, size, linear_offset, rva))
            return false;

        if (rva > std::numeric_limits<std::uint64_t>::max() - runtime_base)
            return false;

        va = runtime_base + rva;
        return true;
    }

    // Number of 64-page bitmap words summarized by each bit of the level-2 summary bitmap
    // (8 words = 64 bytes = 1 cache line = 512 pages per summary bit).
    inline constexpr std::size_t summary_block_words = 8;

    inline constexpr std::size_t layout_summary_words(std::uint64_t total_words, std::uint32_t flags) noexcept
    {
        if (!(flags & flag_summary_blk64) || total_words == 0)
            return 0;
        std::uint64_t num_blocks = (total_words + summary_block_words - 1) / summary_block_words;
        return static_cast<std::size_t>((num_blocks + 63) / 64);
    }

    inline constexpr std::uint64_t layout_summary_bytes(std::uint64_t total_words, std::uint32_t flags) noexcept
    {
        return static_cast<std::uint64_t>(layout_summary_words(total_words, flags)) * buckets * sizeof(std::uint64_t);
    }

    inline constexpr std::uint64_t layout_summary_bytes(std::uint64_t total_words, bitmap_layout layout) noexcept
    {
        return layout_summary_bytes(total_words, static_cast<std::uint32_t>(layout));
    }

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
        // 64B-block summary bitmaps are only defined for tile-major layout.
        if ((flags & flag_summary_blk64) && !(flags & flag_tile_major))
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
    inline bool bind_index_view(std::uint8_t* base, std::size_t total_size,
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
        std::size_t summary_words = layout_summary_words(total_words, hdr.flags);
        std::uint64_t summary_bytes = layout_summary_bytes(total_words, hdr.flags);
        // Reject truncated buffers or headers whose declared payload size disagrees
        // with num_pages (including the optional level-2 summary section after payload).
        if (hdr.payload_bytes != expected_payload ||
            expected_payload + summary_bytes > offset_mask ||
            hdr.payload_offset + expected_payload + summary_bytes > total_size)
            return false;

        std::uint64_t* summary_ptr = summary_words
            ? reinterpret_cast<std::uint64_t*>(base + hdr.payload_offset + expected_payload)
            : nullptr;

        out = {
            base,
            total_size,
            hdr.page_shift,
            hdr.flags,
            hdr.data_size,
            hdr.num_pages,
            reinterpret_cast<std::uint32_t*>(base + hdr.directory_offset),
            reinterpret_cast<std::uint64_t*>(base + hdr.payload_offset),
            static_cast<std::size_t>(total_words),
            summary_ptr,
            summary_words,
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

    // Packs two exact pattern entries into a native-order 2-gram bucket key.
    inline std::uint16_t pack_2gram(std::uint16_t w0, std::uint16_t w1) noexcept
    {
        return endian_traits<std::endian::native>::pair(LOBYTE(w0), LOBYTE(w1));
    }

    // Represents one exact 2-gram found in the pattern along with its pattern
    // offset, bucket key, and total matched page count from the index directory.
    struct byte_pair
    {
        std::size_t   off;   // Starting byte offset of this 2-gram within the pattern.
        std::uint16_t key;   // Native-order 16-bit bucket key indexing counts[] and words[].
        std::uint32_t count; // Number of indexed pages containing this 2-gram.
    };

    // Extracts every consecutive pair of exact (non-wildcard) bytes from `pattern`,
    // looks up its page cardinality, and records the rarest pair as the anchor.
    // Returns false if any 2-gram has zero pages (proving the pattern cannot match).
    // Returns true with an empty `grams` vector when no adjacent exact bytes exist
    // (for example, alternating byte wildcards), signaling a full-scan fallback.
    inline bool collect_grams(const bitmap_gram_view& bitmap,
                              const std::vector<std::uint16_t>& pattern,
                              std::vector<byte_pair>& grams,
                              std::size_t& anchor_idx)
    {
        for (std::size_t i = 0; i + 1 < pattern.size(); ++i) {
            // Skip any pair touching a byte or nibble wildcard.
            if (!details::is_anchor(pattern[i]) || !details::is_anchor(pattern[i + 1]))
                continue;

            std::uint16_t key = pack_2gram(pattern[i], pattern[i + 1]);
            std::uint32_t count = bitmap.counts[key];
            // A zero count guarantees this 2-gram is absent from the entire buffer.
            if (!count)
                return false;

            // Choose the least frequent 2-gram as the anchor to minimize candidate pages.
            if (grams.empty() || count < grams[anchor_idx].count)
                anchor_idx = grams.size();
            grams.push_back({ i, key, count });
        }
        return true;
    }

    // Per-ISA 64-bit-lane shift combiners for adjacent-page bit dilation; all other
    // SIMD primitives (load/store/band/bor/is_zero) are reused directly from
    // hex_match.hpp's details::simd_traits<T>.
    template <typename T>
    struct tile_shift_traits
    {
        static constexpr bool supported = false;
    };

#if HEXMATCH_HAS_SSE2
    struct tile_shift_sse
    {
        static constexpr bool supported = true;

        static HEXMATCH_FORCEINLINE __m128i combine_after(__m128i cur, __m128i nxt) noexcept
        {
            return _mm_or_si128(cur, _mm_or_si128(_mm_srli_epi64(cur, 1), _mm_slli_epi64(nxt, 63)));
        }

        static HEXMATCH_FORCEINLINE __m128i combine_before(__m128i cur, __m128i prv) noexcept
        {
            return _mm_or_si128(cur, _mm_or_si128(_mm_slli_epi64(cur, 1), _mm_srli_epi64(prv, 63)));
        }
    };

    template <> struct tile_shift_traits<details::sse2> : tile_shift_sse {};
    template <> struct tile_shift_traits<details::sse41> : tile_shift_sse {};
#endif

#if HEXMATCH_HAS_AVX2
    template <>
    struct tile_shift_traits<details::avx2>
    {
        static constexpr bool supported = true;

        static HEXMATCH_FORCEINLINE __m256i combine_after(__m256i cur, __m256i nxt) noexcept
        {
            return _mm256_or_si256(cur, _mm256_or_si256(_mm256_srli_epi64(cur, 1), _mm256_slli_epi64(nxt, 63)));
        }

        static HEXMATCH_FORCEINLINE __m256i combine_before(__m256i cur, __m256i prv) noexcept
        {
            return _mm256_or_si256(cur, _mm256_or_si256(_mm256_slli_epi64(cur, 1), _mm256_srli_epi64(prv, 63)));
        }
    };
#endif

#if HEXMATCH_HAS_AVX512
    template <>
    struct tile_shift_traits<details::avx512>
    {
        static constexpr bool supported = true;

        static HEXMATCH_FORCEINLINE __m512i combine_after(__m512i cur, __m512i nxt) noexcept
        {
            return _mm512_ternarylogic_epi64(cur, _mm512_srli_epi64(cur, 1), _mm512_slli_epi64(nxt, 63), 0xFE);
        }

        static HEXMATCH_FORCEINLINE __m512i combine_before(__m512i cur, __m512i prv) noexcept
        {
            return _mm512_ternarylogic_epi64(cur, _mm512_slli_epi64(cur, 1), _mm512_srli_epi64(prv, 63), 0xFE);
        }
    };
#endif

#if HEXMATCH_HAS_NEON
    template <>
    struct tile_shift_traits<details::neon>
    {
        static constexpr bool supported = true;

        static HEXMATCH_FORCEINLINE uint8x16_t combine_after(uint8x16_t cur, uint8x16_t nxt) noexcept
        {
            uint64x2_t c = vreinterpretq_u64_u8(cur);
            uint64x2_t n = vreinterpretq_u64_u8(nxt);
            return vreinterpretq_u8_u64(vorrq_u64(c, vorrq_u64(vshrq_n_u64(c, 1), vshlq_n_u64(n, 63))));
        }

        static HEXMATCH_FORCEINLINE uint8x16_t combine_before(uint8x16_t cur, uint8x16_t prv) noexcept
        {
            uint64x2_t c = vreinterpretq_u64_u8(cur);
            uint64x2_t p = vreinterpretq_u64_u8(prv);
            return vreinterpretq_u8_u64(vorrq_u64(c, vorrq_u64(vshlq_n_u64(c, 1), vshrq_n_u64(p, 63))));
        }
    };
#endif

    // Uniform 64-byte (8 x uint64_t = 1 cache line = 512 pages) SIMD block mirroring
    // hex_match.hpp's scan_traits<T>: 4x16B on SSE/NEON, 2x32B on AVX2, 1x64B on AVX-512.
    template <typename T>
    struct tile_block64
    {
        using simd = details::simd_traits<T>;
        using shift = tile_shift_traits<T>;
        using reg_t = typename simd::type;

        static constexpr std::size_t stride_bytes = 64;
        static constexpr std::size_t words = stride_bytes / sizeof(std::uint64_t);
        static constexpr std::size_t words_per_reg = simd::block / sizeof(std::uint64_t);
        static constexpr std::size_t regs = words / words_per_reg;

        reg_t v[regs];

        static HEXMATCH_FORCEINLINE tile_block64 load(const std::uint64_t* p) noexcept
        {
            tile_block64 r;
            for (std::size_t i = 0; i < regs; ++i)
                r.v[i] = simd::load(p + i * words_per_reg);
            return r;
        }

        static HEXMATCH_FORCEINLINE void store(std::uint64_t* p, const tile_block64& b) noexcept
        {
            for (std::size_t i = 0; i < regs; ++i)
                simd::store(p + i * words_per_reg, b.v[i]);
        }

        static HEXMATCH_FORCEINLINE tile_block64 bit_and(const tile_block64& a, const tile_block64& b) noexcept
        {
            tile_block64 r;
            for (std::size_t i = 0; i < regs; ++i)
                r.v[i] = simd::band(a.v[i], b.v[i]);
            return r;
        }

        static HEXMATCH_FORCEINLINE bool is_zero(const tile_block64& b) noexcept
        {
            reg_t acc = b.v[0];
            for (std::size_t i = 1; i < regs; ++i)
                acc = simd::bor(acc, b.v[i]);
            return simd::is_zero(acc);
        }

        static HEXMATCH_FORCEINLINE tile_block64 combine_after(const tile_block64& cur, const tile_block64& nxt) noexcept
        {
            tile_block64 r;
            for (std::size_t i = 0; i < regs; ++i)
                r.v[i] = shift::combine_after(cur.v[i], nxt.v[i]);
            return r;
        }

        static HEXMATCH_FORCEINLINE tile_block64 combine_before(const tile_block64& cur, const tile_block64& prv) noexcept
        {
            tile_block64 r;
            for (std::size_t i = 0; i < regs; ++i)
                r.v[i] = shift::combine_before(cur.v[i], prv.v[i]);
            return r;
        }
    };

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

        // Reads one 64-byte block (8 consecutive words) starting at `w` (guaranteed within
        // one tile when `w` is a multiple of 8 and `w + 8 <= total_words`).
        template <typename T>
        static HEXMATCH_FORCEINLINE tile_block64<T> read_vec(
            const bitmap_gram_view& bitmap,
            std::uint16_t key,
            std::size_t w) noexcept
        {
            std::size_t tb = w & ~(tile_words - 1);
            std::size_t tw = std::min(tile_words, bitmap.total_words - tb);
            std::size_t row_off = (tw == tile_words)
                ? (static_cast<std::size_t>(key) << 6)
                : (static_cast<std::size_t>(key) * tw);
            return tile_block64<T>::load(bitmap.words + tb * buckets + row_off + (w - tb));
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

    // Vectorized counterpart of adjacent_mask<tile_layout> over one 64-byte block (8 words).
    template <typename T>
    static HEXMATCH_FORCEINLINE tile_block64<T> adjacent_mask_vec(const bitmap_gram_view& bitmap,
                                                                  std::size_t w,
                                                                  std::uint16_t key, bool after) noexcept
    {
        using blk = tile_block64<T>;
        constexpr std::size_t block_words = blk::words;

        std::size_t tb = w & ~(tile_words - 1);
        std::size_t tw = std::min(tile_words, bitmap.total_words - tb);
        std::size_t off = w - tb;
        std::size_t row_off = (tw == tile_words)
            ? (static_cast<std::size_t>(key) << 6)
            : (static_cast<std::size_t>(key) * tw);
        const std::uint64_t* row = bitmap.words + tb * buckets + row_off;
        blk cur = blk::load(row + off);

        if (after) {
            if (off + block_words < tw) [[likely]]
                return blk::combine_after(cur, blk::load(row + off + 1));
            std::uint64_t tmp[block_words];
            for (std::size_t k = 0; k + 1 < block_words; ++k)
                tmp[k] = row[off + 1 + k];
            tmp[block_words - 1] = layout_traits<tile_layout>::read_word(bitmap, key, w + block_words);
            return blk::combine_after(cur, blk::load(tmp));
        }

        if (off > 0) [[likely]]
            return blk::combine_before(cur, blk::load(row + off - 1));

        std::uint64_t tmp[block_words];
        tmp[0] = (w > 0) ? layout_traits<tile_layout>::read_word(bitmap, key, w - 1) : 0ULL;

        for (std::size_t k = 1; k < block_words; ++k)
            tmp[k] = row[k - 1];

        return blk::combine_before(cur, blk::load(tmp));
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

        for (const byte_pair& bp : others)
        {
            m &= adjacent_mask<L>(bitmap, w, bp.key, bp.off > anchor_off);
            // Stop touching further bitmap rows once this 64-page word is empty.
            if (!m)
                return 0;
        }
        return m;
    }

    // Vectorized counterpart of filter_pages<tile_layout> over one 64-byte block (8 words).
    template <typename T>
    static HEXMATCH_FORCEINLINE tile_block64<T> filter_pages_vec(const bitmap_gram_view& bitmap,
                                                                 std::size_t w,
                                                                 tile_block64<T> m,
                                                                 std::size_t anchor_off,
                                                                 const std::vector<byte_pair>& others) noexcept
    {
        using blk = tile_block64<T>;
        if (blk::is_zero(m))
            return m;

        for (const byte_pair& bp : others)
        {
            m = blk::bit_and(m, adjacent_mask_vec<T>(bitmap, w, bp.key, bp.off > anchor_off));
            if (blk::is_zero(m))
                return m;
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

    // Scalar word-by-word scan loop (default for word_layout and scalar ISA).
    template <typename T, typename L,
        bool UseSimd = std::is_same_v<L, tile_layout>&& tile_shift_traits<T>::supported>
    struct index_scan
    {
        template <typename Verify>
        inline bool operator()(const bitmap_gram_view& bitmap,
                               byte_pair anchor,
                               const std::vector<byte_pair>& others,
                               std::size_t page_shift, std::size_t num_pages,
                               std::size_t range_size, std::size_t pat_len,
                               std::size_t span_tail, std::size_t& next_start,
                               Verify&& verify,
                               std::size_t w = 0) const
        {
            for (; w < bitmap.total_words; ++w)
            {
                std::uint64_t m = filter_pages<L>(
                    bitmap, w, layout_traits<L>::read_word(bitmap, anchor.key, w), anchor.off, others);

                if (m && !verify_pages(m, w << 6, page_shift, num_pages,
                                       range_size, anchor.off, pat_len,
                                       span_tail, next_start, verify))
                    return false;
            }
            return true;
        }
    };

    // Level-2 summary adjacent-block mask (mirrors adjacent_mask one level up:
    // each bit represents one 64B block = 8 bitmap words = 512 pages).
    inline std::uint64_t summary_adjacent_mask(const bitmap_gram_view& bitmap,
                                               std::size_t sw,
                                               std::uint16_t key, bool after) noexcept
    {
        const std::uint64_t* row = bitmap.summary + static_cast<std::size_t>(key) * bitmap.summary_words;
        std::uint64_t cur = row[sw];
        if (after) {
            std::uint64_t nxt = (sw + 1 < bitmap.summary_words) ? row[sw + 1] : 0ULL;
            return cur | (cur >> 1) | (nxt << 63);
        }

        std::uint64_t prv = (sw > 0) ? row[sw - 1] : 0ULL;
        return cur | (cur << 1) | (prv >> 63);
    }

    // Intersects the anchor's level-2 summary word against every non-anchor 2-gram,
    // returning a 64-bit mask of live 64B blocks (each bit = 8 bitmap words).
    inline std::uint64_t filter_summary(const bitmap_gram_view& bitmap,
                                        std::size_t sw,
                                        std::uint16_t anchor_key, std::size_t anchor_off,
                                        const std::vector<byte_pair>& others) noexcept
    {
        std::uint64_t live = bitmap.summary[static_cast<std::size_t>(anchor_key) * bitmap.summary_words + sw];
        for (const byte_pair& bp : others) {
            if (!live)
                return 0;
            live &= summary_adjacent_mask(bitmap, sw, bp.key, bp.off > anchor_off);
        }
        return live;
    }

    // Evaluates one 64-byte tile block (8 words = 512 pages) starting at `w`,
    // falling back to scalar words if `w` hits a partial final block (< 8 words).
    template <typename T, typename Verify>
    static HEXMATCH_FORCEINLINE bool scan_tile_block(const bitmap_gram_view& bitmap,
                                                     std::size_t w,
                                                     byte_pair anchor,
                                                     const std::vector<byte_pair>& others,
                                                     std::size_t page_shift, std::size_t num_pages,
                                                     std::size_t range_size, std::size_t pat_len,
                                                     std::size_t span_tail, std::size_t& next_start,
                                                     Verify& verify)
    {
        using blk = tile_block64<T>;
        constexpr std::size_t block_words = blk::words;

        if (w + block_words > bitmap.total_words)
            return index_scan<T, tile_layout, false>{}(
                bitmap, anchor, others, page_shift, num_pages,
                range_size, pat_len, span_tail, next_start, verify, w);

        blk m = filter_pages_vec<T>(
            bitmap, w, layout_traits<tile_layout>::template read_vec<T>(bitmap, anchor.key, w),
            anchor.off, others);

        if (!blk::is_zero(m)) {
            std::uint64_t lanes[block_words];
            blk::store(lanes, m);
            for (std::size_t k = 0; k < block_words; ++k) {
                if (lanes[k] && !verify_pages(lanes[k], (w + k) << 6, page_shift, num_pages,
                                              range_size, anchor.off, pat_len,
                                              span_tail, next_start, verify))
                    return false;
            }
        }
        return true;
    }

    // 64-byte SIMD tile-layout specialization: uses the optional level-2 summary bitmap
    // to skip empty 64B blocks (8 words = 512 pages) when present, or scans every 64B
    // block sequentially for legacy summary-free indexes.
    template <typename T>
    struct index_scan<T, tile_layout, true>
    {
        template <typename Verify>
        inline bool operator()(const bitmap_gram_view& bitmap,
                               byte_pair anchor,
                               const std::vector<byte_pair>& others,
                               std::size_t page_shift, std::size_t num_pages,
                               std::size_t range_size, std::size_t pat_len,
                               std::size_t span_tail, std::size_t& next_start,
                               Verify&& verify) const
        {
            if (bitmap.summary) {
                std::size_t num_blocks = (bitmap.total_words + summary_block_words - 1) / summary_block_words;
                for (std::size_t sw = 0; sw < bitmap.summary_words; ++sw) {
                    std::uint64_t live = filter_summary(bitmap, sw, anchor.key, anchor.off, others);
                    for (; live; live &= live - 1) {
                        std::size_t b = (sw << 6) + static_cast<std::size_t>(std::countr_zero(live));
                        if (b >= num_blocks)
                            break;
                        if (!scan_tile_block<T>(bitmap, b * summary_block_words, anchor, others,
                                                page_shift, num_pages, range_size, pat_len,
                                                span_tail, next_start, verify))
                            return false;
                    }
                }
                return true;
            }

            constexpr std::size_t block_words = tile_block64<T>::words;
            std::size_t w = 0;
            for (; w + block_words <= bitmap.total_words; w += block_words) {
                if (!scan_tile_block<T>(bitmap, w, anchor, others, page_shift, num_pages,
                                        range_size, pat_len, span_tail, next_start, verify))
                    return false;
            }

            return index_scan<T, tile_layout, false>{}(
                bitmap, anchor, others, page_shift, num_pages,
                range_size, pat_len, span_tail, next_start, verify, w);
        }
    };

    // Streaming indexed search with O(1) extra memory (no span vector):
    //   1. Sorts non-anchor 2-grams rarest-first for early short-circuiting.
    //   2. Delegates to index_scan<T, L> (64-byte SIMD on tile_layout, scalar otherwise).
    //   3. Immediately verifies each surviving page via `verify_pages` using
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
        others.reserve(grams.size());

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

        std::sort(others.begin(), others.end(), [] (const byte_pair& a, const byte_pair& b) noexcept {
            return a.count < b.count;
        });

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

        return index_scan<T, L>{}(
            bitmap, anchor, others, page_shift, num_pages,
            range_size, pattern.size(), span_tail, next_start, verify);
    }

    // Per-ISA indexed scanner mirroring hex_match.hpp's scanner<T>:
    // validates range/pattern preconditions, checks CPU ISA support, and routes
    // to either the 2-gram bitmap index or a direct full-buffer scan.
    template <typename T, typename L>
    struct bitmap_scanner
    {
        template <typename R, typename Filter>
        static inline bool search_pattern(const bitmap_gram_view& bitmap,
                                          std::uint8_t* start,
                                          std::uint8_t* end,
                                          const std::vector<std::uint16_t>& pattern,
                                          std::size_t index,
                                          std::size_t offset,
                                          std::size_t size,
                                          match_type type,
                                          R& address,
                                          Filter&& filter)
        {
            if (start >= end || !details::cpu_ok<T>())
                return true;

            std::size_t range_size = static_cast<std::size_t>(end - start);
            if (pattern.empty() || pattern.size() > range_size || pattern.size() > max_pattern_bytes)
                return true;

            // Match hex_match.hpp's requirement of at least two exact-byte anchors.
            if (std::ranges::count_if(pattern, details::is_anchor) < 2)
                return true;

            // Use the index only when it is bound and matches the exact scan range size;
            // otherwise fall back seamlessly to a full native scan.
            if (bitmap.raw_base && range_size == static_cast<std::size_t>(bitmap.data_size)) {
                std::vector<byte_pair> grams;
                std::size_t anchor_idx = 0;
                // False means at least one 2-gram has count == 0 (guaranteed miss).
                if (!collect_grams(bitmap, pattern, grams, anchor_idx))
                    return true;
                // Non-empty means we have at least one 2-gram anchor; if empty,
                // no adjacent exact bytes exist, so fall through to search_pattern below.
                if (!grams.empty())
                    return search_index_impl<T, L>(bitmap, start, end, pattern, grams, anchor_idx,
                                                   index, offset, size, type, address,
                                                   std::forward<Filter>(filter));
            }

            return details::scanner<T>::search_pattern(
                start, end, pattern, index, offset, size, type, address,
                std::forward<Filter>(filter));
        }
    };

    // Unified entry point mirroring hex_match.hpp's dispatch_search:
    // takes a pre-parsed pattern vector directly (zero-copy), resolves the SIMD backend,
    // and dispatches to bitmap_scanner<T, L>::search_pattern().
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
        std::vector<std::uint16_t> buffer;
        {
            if (details::pattern_traits<std::remove_cvref_t<K>>::resolve(keyword, buffer))
                return true;
        }

        if (mode == simd_mode::auto_select)
            mode = details::detect_best_mode();

        auto dispatch = [&]<typename T>(std::type_identity<T>) -> bool
        {
            return bitmap_scanner<T, L>::search_pattern(
                bitmap, start, end, buffer, index, offset, size, type, address,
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

// Resolves a match address `hit_addr` within a raw on-disk PE32/PE32+ buffer
// `[file_base, file_base + file_size)` to its RVA (relative to the image base).
// Supports both by_word and by_tile index views. Returns false (leaving
// `out_rva` unchanged) if `file_base` is null, `hit_addr < file_base`, the
// offset is out of range/unmapped, or the PE headers are invalid.
template <typename T, typename U>
    requires (details::is_addr_v<T>&& details::is_addr_v<U>)
inline bool bitmap_locate_rip_rva(const bitmap_gram_view& view,
                                  T file_base,
                                  std::size_t file_size,
                                  U hit_addr,
                                  std::uint32_t& out_rva) noexcept
{
    std::uint8_t* base_ptr = details::to_byte_ptr(file_base);
    std::uintptr_t base = details::address_cast<std::uintptr_t>(base_ptr);
    std::uintptr_t pos = details::address_cast<std::uintptr_t>(hit_addr);

    if (!base_ptr || pos < base) {
        return false;
    }

    return details::bitmap_locate_rip_rva(view,
                                          base_ptr,
                                          file_size,
                                          static_cast<std::uint64_t>(pos - base),
                                          out_rva);
}

// Container convenience overload of bitmap_locate_rip_rva.
// Derives `file_base` and `file_size` from the contiguous byte buffer `range`
// and converts `hit_addr` into an RVA. Leaves `out_rva` unchanged on failure.
template <typename V, typename U>
    requires (details::is_container_buffer_v<V> && !std::is_array_v<std::remove_cvref_t<V>>&& details::is_addr_v<U>)
inline bool bitmap_locate_rip_rva(const bitmap_gram_view& view,
                                  const V& range,
                                  U hit_addr,
                                  std::uint32_t& out_rva) noexcept
{
    auto bytes = details::to_byte_range(range);
    return bitmap_locate_rip_rva(view,
                                 bytes.data(),
                                 bytes.size(),
                                 hit_addr,
                                 out_rva);
}

// Resolves a match address `hit_addr` within a raw on-disk PE32/PE32+ buffer
// `[file_base, file_base + file_size)` to its runtime virtual address
// (`runtime_base + rva`). `runtime_base` is the module's loaded base address
// in the target process (pointer or integer; full 64-bit integer values are
// preserved on 32-bit builds). Leaves `out_va` unchanged on failure or overflow.
template <typename T, typename U, typename B>
    requires (details::is_addr_v<T>&& details::is_addr_v<U>&& details::is_addr_v<B>)
inline bool bitmap_locate_rip_va(const bitmap_gram_view& view,
                                 T file_base,
                                 std::size_t file_size,
                                 U hit_addr,
                                 B runtime_base,
                                 std::uint64_t& out_va) noexcept
{
    std::uint8_t* base_ptr = details::to_byte_ptr(file_base);
    std::uintptr_t base = details::address_cast<std::uintptr_t>(base_ptr);
    std::uintptr_t pos = details::address_cast<std::uintptr_t>(hit_addr);

    if (!base_ptr || pos < base)
        return false;

    return details::bitmap_locate_rip_va(view,
                                         base_ptr,
                                         file_size,
                                         static_cast<std::uint64_t>(pos - base),
                                         details::address_cast<std::uint64_t>(runtime_base),
                                         out_va);
}

// Container convenience overload of bitmap_locate_rip_va.
// Derives `file_base` and `file_size` from the contiguous byte buffer `range`
// and returns the runtime virtual address (`runtime_base + rva`) in `out_va`.
// Leaves `out_va` unchanged on failure or overflow.
template <typename V, typename U, typename B>
    requires (details::is_container_buffer_v<V> && !std::is_array_v<std::remove_cvref_t<V>>&& details::is_addr_v<U>&& details::is_addr_v<B>)
inline bool bitmap_locate_rip_va(const bitmap_gram_view& view,
                                 const V& range,
                                 U hit_addr,
                                 B runtime_base,
                                 std::uint64_t& out_va) noexcept
{
    auto bytes = details::to_byte_range(range);
    return bitmap_locate_rip_va(view,
                                bytes.data(),
                                bytes.size(),
                                hit_addr,
                                runtime_base,
                                out_va);
}

#endif /* __HEX_BITMAP_H__ */