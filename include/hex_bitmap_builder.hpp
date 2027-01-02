#ifndef __HEX_BITMAP_BUILDER_H__
#define __HEX_BITMAP_BUILDER_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
* Role: BACKEND (Build / Compiler / Writer)
* Compiles raw source bytes into the serialized 2-gram bitmap format
* (file_header + counts + words + optional summary + optional block_header[])
* consumed by the frontend query engine.
*
* Zero-Copy, Single-Threaded, Template-Dispatched Builder
*
* Zero <thread> dependency, zero 512 MiB partition pool, zero intermediate copies:
*   - Fixed 512 KiB scratch (`planes[8 * 65536]`) for ANY input size (1 MiB ~ multi-GiB).
*   - Reuses hex_match.hpp's `details::simd_traits<T>` (`scalar` / `sse2` / `avx2` /
*     `avx512` / `neon`) and dispatches once at the entry point via `simd_mode`.
*   - Unified templates eliminate duplication across:
*       * `zero_traits<T>`          : 4x unrolled SIMD zeroing (64B/128B/256B) & scalar specialization
*       * `endian_traits<E>`        : Extracts 8 2-gram keys/word via `std::endian` (in hex_bitmap.hpp)
*       * `bitmap_packer<T>`        : Packs 8 byte stripes into uint64_t bitmap words via `details::simd_traits<T>`
*       * `build_index<T, S>`       : Single chunk x word driver for pluggable sinks
*   - Supports true zero-copy `required_bytes()` + `build_into()` and buffer reuse
*     via `build(idx, ...)`. Streaming disk build lives in `hex_bitmap_file.hpp`.
*
* File / memory layout (tile-major, default HEXBITMAP_SECTION_ALIGN = 4096):
*
* +------------------+-----------+--------------------+--------------------+--------------------+
* |   file_header    | counts[]  |    words payload   | summary (optional) | block_header[]     |
* |     (128 B)      | (256 KiB) | total_words*512KiB |  (blk64, optional) |  (64 B/entry, opt) |
* +------------------+-----------+--------------------+--------------------+--------------------+
* 0x00000            0x01000     0x41000              payload_end          bh_offset         EOF
*        ^-- pad to 4 KiB        ^-- pad to 4 KiB     ^-- meta_end         ^-- 4 KiB aligned
*                                                                              on file builds
*
*   Override -DHEXBITMAP_SECTION_ALIGN=1 for legacy compact offsets (0x00080 / 0x40080).
*
*   Section 1 - file_header (128 B, offset 0x00000):
*     0x00  magic[16]             : "hitbitmap", zero-padded
*     0x10  version (u32)         : HEXBITMAP_FORMAT_VERSION (default 0x01000000)
*     0x14  page_shift (u32)      : log2(page_size), valid range 10..16 (1 KiB..64 KiB)
*     0x18  data_size (u64)       : source byte length (>= 2)
*     0x20  num_pages (u64)       : ceil(data_size / page_size)
*     0x28  num_chunks (u32)      : ceil(num_pages / 65536)
*     0x2C  flags (u32)           : 1=dense, 4=tile_major, 8=cardinality,
*                                   32=summary_blk64, 64=block_headers
*     0x30  directory_offset (u64): HEXBITMAP_DIRECTORY_OFFSET (default 0x01000)
*     0x38  payload_offset (u64)  : HEXBITMAP_HEADER_AND_COUNTS (default 0x41000)
*     0x40  payload_bytes (u64)   : total_words * 65536 * 8
*     0x48  block_headers_offset  : file offset of block_header[] (0 if absent)
*     0x50  block_headers_count   : entry count of block_header[] (0 if absent)
*     0x58  reserved[5] (40 B)    : zero-filled
*
*   Section 2 - counts[65536] (256 KiB, offset directory_offset):
*     uint32_t counts[key] : total matched pages for 2-gram `key` (0x0000..0xFFFF)
*
*   Section 3 - words payload (payload_bytes, offset payload_offset, tile-major):
*     1 word      : 64 consecutive pages (uint64_t, 1 bit = 1 page)
*     total_words : ceil(num_pages / 64); 65536 keys/word = 512 KiB/word
*     tb = w & ~63, tw = min(64, total_words - tb)   (tile_words = 64, <= 32 MiB)
*     index: words[tb * 65536 + key * tw + (w - tb)]
*
*     +----------------------------------------------------------+---------------+-----+
*     |                tile[0] (tb=0, tw words)                  |    tile[1]    | ... |
*     | +-------------------------+-------------------------+--+ | (tb=64, ...)  |     |
*     | |   key=0x0000 (tw * 8B)  |   key=0x0001 (tw * 8B)  |..| |               |     |
*     | |  [w0][w1]...[w(tw-1)]   |  [w0][w1]...[w(tw-1)]   |  | |  0x0000..FFFF |     |
*     | +-------------------------+-------------------------+--+ |               |     |
*     +----------------------------------------------------------+---------------+-----+
*     0                                                 tw*512KiB             last tile
*
*   Section 4 - summary[65536][summary_words] (optional, flag_summary_blk64):
*     offset        : payload_offset + payload_bytes (payload_end)
*     1 summary bit : 8 bitmap words = 64 B = 1 cache line = 512 pages
*     num_blocks    : ceil(total_words / 8)
*     summary_words : ceil(num_blocks / 64)
*     summary_bytes : summary_words * 65536 * 8 (bucket-major)
*
*   Section 5 - block_header[] (optional, flag_block_headers, little-endian):
*     offset : block_headers_offset (>= payload_end + summary_bytes; file builders
*              align up to HEXBITMAP_SECTION_ALIGN, in-memory build_buffer appends
*              directly at meta_end; omitted with offset/count = 0 for non-PE inputs)
*     entries: flat array sorted by data_offset, split at both tile and PE section
*              boundaries so each entry covers at most one section (O(log N) lookup).
*     64 B entry layout:
*       0x00  hash (u64)        : 64-bit hash of covered source bytes (0 when unused)
*       0x08  data_offset (u64) : starting FOA
*       0x10  rva_offset (u64)  : starting RVA relative to module base
*       0x18  data_size (u32)   : mapped raw byte length
*       0x1C  page_count (u32)  : indexed pages spanned by this block
*       0x20  reserved[4] (32 B): zero-filled
*
* Quick start:
*
*   #include <hex_bitmap_builder.hpp>
*
*   // 1. Zero-copy build into caller-owned buffer (stack / arena / shm / mmap):
*   std::uint64_t need = bitmap_compiler::required_bytes(buf.size(), 4096);
*   bitmap_gram_view view{};
*   bitmap_compiler::build_into(view, buf, dst_ptr, static_cast<std::size_t>(need), 4096);
*
*   // 2. Owned build (reuses `idx`'s buffer across rebuilds; embeds block_header[] for PE):
*   bitmap_gram idx{};
*   bitmap_compiler::build(idx, buf, 4096, simd_mode::auto_select);
*
*   // 3. Streaming file build lives in <hex_bitmap_file.hpp>:
*   //    bitmap_file::build_to_file(buf, "module.hit", 4096);
*/

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "hex_bitmap_utils.hpp"

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#endif

struct bitmap_buffer
{
    std::unique_ptr<std::uint8_t[]> data;     // Owned raw buffer holding the serialized index.
    std::size_t                     size;     // Valid index bytes written into `data`.
    std::size_t                     capacity; // Allocated capacity of `data` in bytes.

    bool empty() const noexcept { return !data || size == 0; }
    explicit operator bool() const noexcept { return !empty(); }
};

// Reusable per-worker scratch buffers for block and index builds.
// Replaces persistent `thread_local` storage so memory is freed when the owner exits.
struct build_scratch
{
    std::vector<std::uint8_t>  planes;       // Planar 8 x 65536 scratch buffer (512 KiB).
    std::vector<std::uint64_t> tile;         // Tile staging buffer (cur_tile_words * 65536, <= 32 MiB; by_tile only).
    std::vector<std::uint32_t> counts;       // Optional cardinality table (65536 counters, 256 KiB).
    std::uint8_t* tile_summary = nullptr; // Optional per-tile 64B-block summary output (65536 bytes, 1 byte/bucket).
};

namespace details
{
    struct build_input
    {
        const std::uint8_t* bytes;      // Start of the source buffer being indexed.
        std::size_t         size;       // Byte length of the source buffer (guaranteed >= 2).
        std::uint32_t       page_shift; // Log2 of page size in bytes (10..16).
        std::size_t         page_size;  // Page size in bytes (1 KiB..64 KiB, power of two).
        std::size_t         num_pages;  // Total pages covering `size`: ceil(size / page_size).
        std::size_t         num_chunks; // Total logical chunks: ceil(num_pages / chunk_pages).
    };

    struct bitmap_plan
    {
        details::file_header hdr;
        details::build_input ctx;
        std::uint64_t        payload_bytes;
        std::uint64_t        summary_bytes;
        std::uint64_t        file_bytes;
        std::size_t          total_words;
        std::size_t          summary_words;
    };

    static inline bool build_context_meta(std::size_t size,
                                          std::size_t page_size,
                                          build_input& ctx) noexcept
    {
        std::uint32_t pshift = details::page_size_to_shift(page_size);

        if (size < 2 || pshift == 0)
            return false;

        std::size_t num_pages = static_cast<std::size_t>(HEXBITMAP_SIZE_TO_PAGES(size, pshift));
        std::size_t num_chunks = HEXBITMAP_PAGES_TO_CHUNKS(num_pages);

        if (num_chunks == 0 || num_chunks > std::numeric_limits<std::uint32_t>::max())
            return false;

        ctx =
        {
            nullptr,
            size,
            pshift,
            page_size,
            num_pages,
            num_chunks
        };

        return true;
    }

    static inline bool build_context_from(const void* data,
                                          std::size_t size,
                                          std::size_t page_size,
                                          build_input& ctx) noexcept
    {
        if (!data || !build_context_meta(size, page_size, ctx))
            return false;

        ctx.bytes = static_cast<const std::uint8_t*>(data);
        return true;
    }

    // Computes total flat bitmap payload in O(1).
    // Because each chunk holds chunk_pages = 65536 = 1024 * 64 pages, a 64-page
    // bitmap word never crosses a chunk boundary, so total words across all
    // chunks equals ceil(num_pages / 64). Each word stores 65536 uint64_t buckets
    // (512 KiB). Division check guards against uint64_t multiplication overflow.
    static inline bool compute_total_payload(const build_input& ctx,
                                             std::uint64_t& ref_total) noexcept
    {
        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        const std::uint64_t word_bytes = static_cast<std::uint64_t>(details::tile_word_bytes);

        if (total_words > details::offset_mask / word_bytes)
            return false;

        ref_total = total_words * word_bytes;
        return true;
    }

    static inline std::uint64_t required_bytes_u64(std::size_t data_size,
                                                   std::size_t page_size) noexcept
    {
        std::uint32_t pshift = details::page_size_to_shift(page_size);

        if (data_size < 2 || pshift == 0)
            return 0;

        std::size_t num_pages = static_cast<std::size_t>(HEXBITMAP_SIZE_TO_PAGES(data_size, pshift));
        std::size_t num_chunks = HEXBITMAP_PAGES_TO_CHUNKS(num_pages);

        if (num_chunks == 0 || num_chunks > std::numeric_limits<std::uint32_t>::max())
            return 0;

        build_input ctx
        {
            nullptr,
            data_size,
            pshift,
            page_size,
            num_pages,
            num_chunks
        };

        std::uint64_t total_payload = 0;

        if (!compute_total_payload(ctx, total_payload))
            return 0;

        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        std::uint64_t summary_bytes = details::summary_byte_size(total_words);
        if (total_payload + summary_bytes > details::offset_mask)
            return 0;

        return HEXBITMAP_HEADER_AND_COUNTS + total_payload + summary_bytes;
    }

    static inline details::file_header make_header(const build_input& ctx,
                                                   std::uint64_t total_payload,
                                                   std::uint32_t flags = details::default_flags) noexcept
    {
        details::file_header hdr{};
        std::memcpy(hdr.magic, details::magic.data(), sizeof(hdr.magic));
        hdr.version = details::format_version;
        hdr.page_shift = ctx.page_shift;
        hdr.data_size = static_cast<std::uint64_t>(ctx.size);
        hdr.num_pages = static_cast<std::uint64_t>(ctx.num_pages);
        hdr.num_chunks = static_cast<std::uint32_t>(ctx.num_chunks);
        hdr.flags = flags | details::flag_cardinality;
        hdr.directory_offset = HEXBITMAP_DIRECTORY_OFFSET;
        hdr.payload_offset = HEXBITMAP_HEADER_AND_COUNTS;
        hdr.payload_bytes = total_payload;

        return hdr;
    }

    static inline bool make_plan(std::size_t data_size,
                                 std::size_t page_size,
                                 bitmap_plan& ref_bp) noexcept
    {
        if (!build_context_meta(data_size, page_size, ref_bp.ctx) ||
            !compute_total_payload(ref_bp.ctx, ref_bp.payload_bytes))
            return false;

        ref_bp.hdr = make_header(ref_bp.ctx, ref_bp.payload_bytes);
        ref_bp.total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ref_bp.ctx.num_pages));
        ref_bp.summary_words = details::summary_word_count(ref_bp.total_words, ref_bp.hdr.flags);
        ref_bp.summary_bytes = details::summary_byte_size(ref_bp.total_words, ref_bp.hdr.flags);
        if (ref_bp.payload_bytes + ref_bp.summary_bytes > details::offset_mask)
            return false;
        ref_bp.file_bytes = HEXBITMAP_HEADER_AND_COUNTS + ref_bp.payload_bytes + ref_bp.summary_bytes;

        return true;
    }

    // Store policy tags selected at compile time to avoid branches in inner loops:
    //   - store_cached : unaligned cacheable store (storeu); keeps output hot in cache.
    //   - store_stream : aligned non-temporal streaming store (vmovntdq + sfence);
    //                    bypasses cache to avoid write-allocate (RFO) bandwidth on cold buffers.
    struct store_cached {};
    struct store_stream {};

    template <typename T, typename S>
    struct store_traits;

    template <typename T>
    struct store_traits<T, store_cached>
    {
        using simd = details::simd_traits<T>;
        static HEXMATCH_FORCEINLINE void write(void* p, typename simd::type v) noexcept { simd::store(p, v); }
        static HEXMATCH_FORCEINLINE void fence() noexcept {}
    };

    template <typename T>
    struct store_traits<T, store_stream>
    {
        using simd = details::simd_traits<T>;
        static HEXMATCH_FORCEINLINE void write(void* p, typename simd::type v) noexcept { simd::stream(p, v); }
        static HEXMATCH_FORCEINLINE void fence() noexcept { simd::sfence(); }
    };

    // Writes 8 transposed SIMD vectors contiguously to `dst`.
    // Each vector holds `U = block / 8` uint64_t bitmap words, so 8 vectors
    // cover `block` consecutive 2-gram buckets (16 for SSE2, 32 for AVX2, 64 for AVX-512).
    template <typename T, typename S>
    static HEXMATCH_FORCEINLINE void store_8_vecs(std::uint64_t* dst,
                                                  typename details::simd_traits<T>::type o0,
                                                  typename details::simd_traits<T>::type o1,
                                                  typename details::simd_traits<T>::type o2,
                                                  typename details::simd_traits<T>::type o3,
                                                  typename details::simd_traits<T>::type o4,
                                                  typename details::simd_traits<T>::type o5,
                                                  typename details::simd_traits<T>::type o6,
                                                  typename details::simd_traits<T>::type o7) noexcept
    {
        using store = store_traits<T, S>;
        constexpr std::size_t U = details::simd_traits<T>::block / sizeof(std::uint64_t);
        store::write(dst + U * 0, o0);
        store::write(dst + U * 1, o1);
        store::write(dst + U * 2, o2);
        store::write(dst + U * 3, o3);
        store::write(dst + U * 4, o4);
        store::write(dst + U * 5, o5);
        store::write(dst + U * 6, o6);
        store::write(dst + U * 7, o7);
    }

    // 8-way planar byte-interleave transposer (`bitmap_packer<T>`):
    //   Input  : 8 planar 64 KiB byte stripes `r0..r7`, where `rB[k]` holds
    //            the 8 page-presence bits for pages [B*8 .. B*8+7] of 2-gram `k`.
    //   Output : `dst[k] = uint64_t(r0[k] | r1[k]<<8 | ... | r7[k]<<56)`,
    //            forming one 64-page bitmap word per 2-gram bucket `k`.
    template <typename T>
    struct bitmap_packer {};

    // 128-bit single-lane transposer shared by SSE2 and NEON: 16 buckets -> 128B per step.
    // 3 unpack stages (8-bit -> 16-bit -> 32-bit) transpose 8x16 bytes directly
    // into 8 vectors of 2 uint64_t words each in bucket order 0..15.
    template <typename T>
    struct bitmap_packer_128
    {
        using simd = details::simd_traits<T>;
        static constexpr std::size_t kStepBuckets = simd::block;

        template <typename S>
        static HEXMATCH_FORCEINLINE void pack(const std::uint8_t* r0, const std::uint8_t* r1,
                                              const std::uint8_t* r2, const std::uint8_t* r3,
                                              const std::uint8_t* r4, const std::uint8_t* r5,
                                              const std::uint8_t* r6, const std::uint8_t* r7,
                                              std::size_t k,
                                              std::uint64_t* dst) noexcept
        {
            using V = typename simd::type;
            V b0 = simd::load(r0 + k), b1 = simd::load(r1 + k);
            V b2 = simd::load(r2 + k), b3 = simd::load(r3 + k);
            V b4 = simd::load(r4 + k), b5 = simd::load(r5 + k);
            V b6 = simd::load(r6 + k), b7 = simd::load(r7 + k);

            V w01_l = simd::unpacklo_epi8(b0, b1), w01_h = simd::unpackhi_epi8(b0, b1);
            V w23_l = simd::unpacklo_epi8(b2, b3), w23_h = simd::unpackhi_epi8(b2, b3);
            V w45_l = simd::unpacklo_epi8(b4, b5), w45_h = simd::unpackhi_epi8(b4, b5);
            V w67_l = simd::unpacklo_epi8(b6, b7), w67_h = simd::unpackhi_epi8(b6, b7);

            V d03_0 = simd::unpacklo_epi16(w01_l, w23_l), d03_1 = simd::unpackhi_epi16(w01_l, w23_l);
            V d03_2 = simd::unpacklo_epi16(w01_h, w23_h), d03_3 = simd::unpackhi_epi16(w01_h, w23_h);
            V d47_0 = simd::unpacklo_epi16(w45_l, w67_l), d47_1 = simd::unpackhi_epi16(w45_l, w67_l);
            V d47_2 = simd::unpacklo_epi16(w45_h, w67_h), d47_3 = simd::unpackhi_epi16(w45_h, w67_h);

            store_8_vecs<T, S>(
                dst + k,
                simd::unpacklo_epi32(d03_0, d47_0), simd::unpackhi_epi32(d03_0, d47_0),
                simd::unpacklo_epi32(d03_1, d47_1), simd::unpackhi_epi32(d03_1, d47_1),
                simd::unpacklo_epi32(d03_2, d47_2), simd::unpackhi_epi32(d03_2, d47_2),
                simd::unpacklo_epi32(d03_3, d47_3), simd::unpackhi_epi32(d03_3, d47_3));
        }
    };

#if HEXMATCH_HAS_SSE2
    template <>
    struct bitmap_packer<details::sse2> : bitmap_packer_128<details::sse2> {};
#endif

#if HEXMATCH_HAS_NEON
    template <>
    struct bitmap_packer<details::neon> : bitmap_packer_128<details::neon> {};
#endif

    template <>
    struct bitmap_packer<details::scalar>
    {
        static constexpr std::size_t kStepBuckets = 1;

        template <typename S>
        static HEXMATCH_FORCEINLINE void pack(const std::uint8_t* r0, const std::uint8_t* r1,
                                              const std::uint8_t* r2, const std::uint8_t* r3,
                                              const std::uint8_t* r4, const std::uint8_t* r5,
                                              const std::uint8_t* r6, const std::uint8_t* r7,
                                              std::size_t k,
                                              std::uint64_t* dst) noexcept
        {
            dst[k] = static_cast<std::uint64_t>(r0[k]) | (static_cast<std::uint64_t>(r1[k]) << 8) |
                (static_cast<std::uint64_t>(r2[k]) << 16) | (static_cast<std::uint64_t>(r3[k]) << 24) |
                (static_cast<std::uint64_t>(r4[k]) << 32) | (static_cast<std::uint64_t>(r5[k]) << 40) |
                (static_cast<std::uint64_t>(r6[k]) << 48) | (static_cast<std::uint64_t>(r7[k]) << 56);
        }
    };

#if HEXMATCH_HAS_AVX2
    template <>
    struct bitmap_packer<details::avx2>
    {
        using simd = details::simd_traits<details::avx2>;
        static constexpr std::size_t kStepBuckets = simd::block; // 32 buckets -> 256B

        template <typename S>
        static HEXMATCH_FORCEINLINE void pack(const std::uint8_t* r0, const std::uint8_t* r1,
                                              const std::uint8_t* r2, const std::uint8_t* r3,
                                              const std::uint8_t* r4, const std::uint8_t* r5,
                                              const std::uint8_t* r6, const std::uint8_t* r7,
                                              std::size_t k,
                                              std::uint64_t* dst) noexcept
        {
            using V = simd::type;
            V b0 = simd::load(r0 + k), b1 = simd::load(r1 + k);
            V b2 = simd::load(r2 + k), b3 = simd::load(r3 + k);
            V b4 = simd::load(r4 + k), b5 = simd::load(r5 + k);
            V b6 = simd::load(r6 + k), b7 = simd::load(r7 + k);

            V w01_l = simd::unpacklo_epi8(b0, b1), w01_h = simd::unpackhi_epi8(b0, b1);
            V w23_l = simd::unpacklo_epi8(b2, b3), w23_h = simd::unpackhi_epi8(b2, b3);
            V w45_l = simd::unpacklo_epi8(b4, b5), w45_h = simd::unpackhi_epi8(b4, b5);
            V w67_l = simd::unpacklo_epi8(b6, b7), w67_h = simd::unpackhi_epi8(b6, b7);

            V d03_0 = simd::unpacklo_epi16(w01_l, w23_l), d03_1 = simd::unpackhi_epi16(w01_l, w23_l);
            V d03_2 = simd::unpacklo_epi16(w01_h, w23_h), d03_3 = simd::unpackhi_epi16(w01_h, w23_h);
            V d47_0 = simd::unpacklo_epi16(w45_l, w67_l), d47_1 = simd::unpackhi_epi16(w45_l, w67_l);
            V d47_2 = simd::unpacklo_epi16(w45_h, w67_h), d47_3 = simd::unpackhi_epi16(w45_h, w67_h);

            V q0 = simd::unpacklo_epi32(d03_0, d47_0), q1 = simd::unpackhi_epi32(d03_0, d47_0);
            V q2 = simd::unpacklo_epi32(d03_1, d47_1), q3 = simd::unpackhi_epi32(d03_1, d47_1);
            V q4 = simd::unpacklo_epi32(d03_2, d47_2), q5 = simd::unpackhi_epi32(d03_2, d47_2);
            V q6 = simd::unpacklo_epi32(d03_3, d47_3), q7 = simd::unpackhi_epi32(d03_3, d47_3);

            // AVX2 unpack instructions operate independently within each 128-bit lane:
            //   q0..q7 low  128-bit halves hold buckets  0..15 (2 words per vector)
            //   q0..q7 high 128-bit halves hold buckets 16..31 (2 words per vector)
            // permute2x128(0x20) gathers low lanes (0..15); (0x31) gathers high lanes (16..31).
            store_8_vecs<details::avx2, S>(
                dst + k,
                _mm256_permute2x128_si256(q0, q1, 0x20), _mm256_permute2x128_si256(q2, q3, 0x20),
                _mm256_permute2x128_si256(q4, q5, 0x20), _mm256_permute2x128_si256(q6, q7, 0x20),
                _mm256_permute2x128_si256(q0, q1, 0x31), _mm256_permute2x128_si256(q2, q3, 0x31),
                _mm256_permute2x128_si256(q4, q5, 0x31), _mm256_permute2x128_si256(q6, q7, 0x31));
        }
    };
#endif

#if HEXMATCH_HAS_AVX512
    template <>
    struct bitmap_packer<details::avx512>
    {

        using simd = details::simd_traits<details::avx512>;
        static constexpr std::size_t kStepBuckets = simd::block; // 64 buckets -> 512B

        template <typename S>
        static HEXMATCH_FORCEINLINE void pack(const std::uint8_t* r0, const std::uint8_t* r1,
                                              const std::uint8_t* r2, const std::uint8_t* r3,
                                              const std::uint8_t* r4, const std::uint8_t* r5,
                                              const std::uint8_t* r6, const std::uint8_t* r7,
                                              std::size_t k,
                                              std::uint64_t* dst) noexcept
        {
            using V = simd::type;
            V b0 = simd::load(r0 + k), b1 = simd::load(r1 + k);
            V b2 = simd::load(r2 + k), b3 = simd::load(r3 + k);
            V b4 = simd::load(r4 + k), b5 = simd::load(r5 + k);
            V b6 = simd::load(r6 + k), b7 = simd::load(r7 + k);

            V w01_l = simd::unpacklo_epi8(b0, b1), w01_h = simd::unpackhi_epi8(b0, b1);
            V w23_l = simd::unpacklo_epi8(b2, b3), w23_h = simd::unpackhi_epi8(b2, b3);
            V w45_l = simd::unpacklo_epi8(b4, b5), w45_h = simd::unpackhi_epi8(b4, b5);
            V w67_l = simd::unpacklo_epi8(b6, b7), w67_h = simd::unpackhi_epi8(b6, b7);

            V d03_0 = simd::unpacklo_epi16(w01_l, w23_l), d03_1 = simd::unpackhi_epi16(w01_l, w23_l);
            V d03_2 = simd::unpacklo_epi16(w01_h, w23_h), d03_3 = simd::unpackhi_epi16(w01_h, w23_h);
            V d47_0 = simd::unpacklo_epi16(w45_l, w67_l), d47_1 = simd::unpackhi_epi16(w45_l, w67_l);
            V d47_2 = simd::unpacklo_epi16(w45_h, w67_h), d47_3 = simd::unpackhi_epi16(w45_h, w67_h);

            V q0 = simd::unpacklo_epi32(d03_0, d47_0), q1 = simd::unpackhi_epi32(d03_0, d47_0);
            V q2 = simd::unpacklo_epi32(d03_1, d47_1), q3 = simd::unpackhi_epi32(d03_1, d47_1);
            V q4 = simd::unpacklo_epi32(d03_2, d47_2), q5 = simd::unpackhi_epi32(d03_2, d47_2);
            V q6 = simd::unpacklo_epi32(d03_3, d47_3), q7 = simd::unpackhi_epi32(d03_3, d47_3);

            // AVX-512 unpack instructions operate independently inside each of the four
            // 128-bit lanes (L0: 0..15, L1: 16..31, L2: 32..47, L3: 48..63):
            //   q0..q3 hold the first 8 buckets of every lane; q4..q7 hold the last 8.
            // Two rounds of shuffle_i64x2 perform a 4x4 128-bit lane transpose:
            //   Round 1 (0x44 / 0xEE): pair lanes (L0,L1) and (L2,L3) across adjacent q's
            //   Round 2 (0x88 / 0xDD): assemble contiguous 8-bucket vectors o0..o7 (0..63).
            V a0 = _mm512_shuffle_i64x2(q0, q1, 0x44), a1 = _mm512_shuffle_i64x2(q2, q3, 0x44);
            V a2 = _mm512_shuffle_i64x2(q0, q1, 0xEE), a3 = _mm512_shuffle_i64x2(q2, q3, 0xEE);
            V c0 = _mm512_shuffle_i64x2(q4, q5, 0x44), c1 = _mm512_shuffle_i64x2(q6, q7, 0x44);
            V c2 = _mm512_shuffle_i64x2(q4, q5, 0xEE), c3 = _mm512_shuffle_i64x2(q6, q7, 0xEE);

            store_8_vecs<details::avx512, S>(
                dst + k,
                _mm512_shuffle_i64x2(a0, a1, 0x88), _mm512_shuffle_i64x2(c0, c1, 0x88),
                _mm512_shuffle_i64x2(a0, a1, 0xDD), _mm512_shuffle_i64x2(c0, c1, 0xDD),
                _mm512_shuffle_i64x2(a2, a3, 0x88), _mm512_shuffle_i64x2(c2, c3, 0x88),
                _mm512_shuffle_i64x2(a2, a3, 0xDD), _mm512_shuffle_i64x2(c2, c3, 0xDD));
        }
    };
#endif

    // 4x unrolled cacheable SIMD zeroing + scalar memset specialization.
    // Explicitly uses cacheable stores (not NT-store) so the cleared 64 KiB
    // stripe stays hot in L1d/L2 for the immediately following random scatter.
    template <typename T>
    struct zero_traits
    {
        static HEXMATCH_FORCEINLINE void zero_64k(std::uint8_t* p) noexcept
        {
            using simd = details::simd_traits<T>;
            constexpr std::size_t V = simd::block;
            auto z = simd::zero();
            for (std::size_t i = 0; i < buckets; i += V * 4) {
                simd::store(p + i + V * 0, z);
                simd::store(p + i + V * 1, z);
                simd::store(p + i + V * 2, z);
                simd::store(p + i + V * 3, z);
            }
        }
    };

    template <>
    struct zero_traits<details::scalar>
    {
        static HEXMATCH_FORCEINLINE void zero_64k(std::uint8_t* p) noexcept
        {
            std::memset(p, 0, buckets);
        }
    };

    using native_endian_traits = endian_traits<std::endian::native>;

    // Extracts 8 overlapping 2-gram keys from the 9-byte window p[0..8]:
    //   - `std::memcpy(&v, p, 8)` is a strict-aliasing & unaligned-safe 64-bit load
    //     (compiles to a single `mov` on x86/ARM).
    //   - The fixed 7-iteration loop is fully unrolled by -O2/-O3 into immediate shifts
    //     (`shr reg, 8/16/24/32/40/48`), plus `key_tail` for the cross-word pair (p[7], p[8]).
    static HEXMATCH_FORCEINLINE void mark_8_bytes(const std::uint8_t* p,
                                                  std::uint8_t* stripe8,
                                                  std::uint8_t bit) noexcept
    {
        std::uint64_t v;
        std::memcpy(&v, p, sizeof(v));

        for (std::size_t k = 0; k < 7; ++k)
            stripe8[native_endian_traits::key_at(v, k)] |= bit;
        stripe8[native_endian_traits::key_tail(v, p[8])] |= bit;
    }

    // Marks all 2-grams starting at offsets [beg, end) into `stripe8` with `bit`.
    // Safety contract: caller guarantees `end <= buffer_size - 1` (with `buffer_size >= 2`),
    // so both `p[8]` (when `stop - p >= 8`) and `p[1]` (when `p < stop`) never read past
    // `bytes[end] <= bytes[buffer_size - 1]`. Note `end` includes the cross-page boundary
    // pair (page_end - 1, page_end) on non-final pages so cross-page matches are never missed.
    static inline void mark_page(const std::uint8_t* bytes,
                                 std::size_t beg,
                                 std::size_t end,
                                 std::uint8_t* stripe8,
                                 std::uint8_t bit) noexcept
    {
        const std::uint8_t* p = bytes + beg;
        const std::uint8_t* stop = bytes + end;

        // Use pointer subtraction (`stop - p >= 8`) rather than `p + 8 <= stop`
        // to avoid forming an out-of-bounds pointer past the end of the buffer.
        for (; stop - p >= 8; p += 8)
            mark_8_bytes(p, stripe8, bit);

        for (; p < stop; ++p)
            stripe8[native_endian_traits::pair(p[0], p[1])] |= bit;
    }

    // Scans up to 8 pages into one 64 KiB byte stripe (1 bit per page per 2-gram).
    // Uses a single unified `|= bit` loop so the hot scanner stays resident in the CPU uop cache (DSB).
    template <typename T>
    static inline void scan_8_pages(const build_input& ctx,
                                    std::size_t first_page,
                                    std::uint8_t* stripe8) noexcept
    {
        zero_traits<T>::zero_64k(stripe8);
        std::size_t last_page = std::min(ctx.num_pages, first_page + 8);
        for (std::size_t p = first_page; p < last_page; ++p) {
            std::uint8_t bit = static_cast<std::uint8_t>(1u << (p - first_page));
            std::size_t beg = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_BYTES(p, ctx.page_shift));
            std::size_t end = std::min(ctx.size - 1, beg + ctx.page_size);
            mark_page(ctx.bytes, beg, end, stripe8, bit);
        }
    }

    template <typename T>
    static inline void scan_64_pages(const build_input& ctx,
                                     std::size_t first_page,
                                     std::uint8_t* planes) noexcept
    {
        for (std::size_t i = 0; i < 8; ++i)
        {
            scan_8_pages<T>(ctx, first_page + i * 8, planes + i * buckets);
        }
    }

    template <typename T, typename S>
    static inline void pack_8_bytes_loop(const std::uint8_t* planes, std::uint64_t* dst) noexcept
    {
        using packer = bitmap_packer<T>;
        const std::uint8_t* r0 = planes + 0 * buckets;
        const std::uint8_t* r1 = planes + 1 * buckets;
        const std::uint8_t* r2 = planes + 2 * buckets;
        const std::uint8_t* r3 = planes + 3 * buckets;
        const std::uint8_t* r4 = planes + 4 * buckets;
        const std::uint8_t* r5 = planes + 5 * buckets;
        const std::uint8_t* r6 = planes + 6 * buckets;
        const std::uint8_t* r7 = planes + 7 * buckets;

        for (std::size_t k = 0; k < buckets; k += packer::kStepBuckets)
        {
            packer::template pack<S>(r0, r1, r2, r3, r4, r5, r6, r7, k, dst);
        }

        store_traits<T, S>::fence();
    }

    // Non-temporal stream-store dispatch traits for aligned 64B-multiple strip flushes.
    template <typename T>
    struct stream_store_traits
    {
        static HEXMATCH_FORCEINLINE void copy_strip(std::uint64_t* dst,
                                                    const std::uint64_t* src,
                                                    std::size_t count_u64,
                                                    bool) noexcept
        {
            std::memcpy(dst, src, count_u64 * sizeof(std::uint64_t));
        }

        static HEXMATCH_FORCEINLINE void fence() noexcept {}
    };

    template <typename T>
    struct stream_store_enabled
    {
        static HEXMATCH_FORCEINLINE void copy_strip(std::uint64_t* dst,
                                                    const std::uint64_t* src,
                                                    std::size_t count_u64,
                                                    bool nt_stream) noexcept
        {
            using simd = details::simd_traits<T>;
            constexpr std::uintptr_t kAlignMask = simd::block - 1;
            bool aligned = nt_stream &&
                ((reinterpret_cast<std::uintptr_t>(dst) & kAlignMask) == 0u);

            if (!aligned) {
                std::memcpy(dst, src, count_u64 * sizeof(std::uint64_t));
                return;
            }

            auto* d = reinterpret_cast<std::uint8_t*>(dst);
            auto* s = reinterpret_cast<const std::uint8_t*>(src);
            std::size_t bytes = count_u64 * sizeof(std::uint64_t);
            for (std::size_t i = 0; i < bytes; i += simd::block)
                simd::stream(d + i, simd::load_aligned(s + i));
        }

        static HEXMATCH_FORCEINLINE void fence() noexcept { details::simd_traits<T>::sfence(); }
    };

#if HEXMATCH_HAS_SSE2
    template <> struct stream_store_traits<details::sse2> : stream_store_enabled<details::sse2> {};
#endif
#if HEXMATCH_HAS_AVX2
    template <> struct stream_store_traits<details::avx2> : stream_store_enabled<details::avx2> {};
#endif
#if HEXMATCH_HAS_AVX512
    template <> struct stream_store_traits<details::avx512> : stream_store_enabled<details::avx512> {};
#endif

    struct memory_sink
    {
        std::uint8_t* base;      // Start of the caller-provided destination buffer.
        std::uint64_t* cursor;    // Current write position within the payload region.
        bool           nt_stream; // True to emit non-temporal streaming stores for cold buffers.

        bool write_header(const details::file_header& hdr) noexcept
        {
            std::memcpy(base, &hdr, sizeof(details::file_header));
            cursor = reinterpret_cast<std::uint64_t*>(base + hdr.payload_offset);
            return true;
        }

        bool write_counts(const std::uint32_t* counts) noexcept
        {
            std::memcpy(base + HEXBITMAP_DIRECTORY_OFFSET, counts, counts_bytes);
            return true;
        }

        bool write_summary(const std::uint64_t* summary, std::size_t summary_bytes) noexcept
        {
            if (summary_bytes > 0)
                std::memcpy(cursor, summary, summary_bytes);
            return true;
        }

        // Transposed strip interface
        template <typename T>
        bool write_strip(const std::uint64_t* src, std::size_t count_u64) noexcept
        {
            stream_store_traits<T>::copy_strip(cursor, src, count_u64, nt_stream);
            cursor += count_u64;
            return true;
        }

        template <typename T>
        bool flush_tile() noexcept
        {
            if (nt_stream)
                stream_store_traits<T>::fence();

            return true;
        }
    };

    // Cache-blocked tile transpose: `src[tile_words][65536]` -> `dst[65536][tile_words]`.
    // Consumes all 8 uint64_t lanes (64B = 1 full cache line) of each 512 KiB-strided
    // source row before advancing, simultaneously accumulating exact per-bucket page
    // cardinalities and optional 64B-block summary bytes in registers with zero extra loads.
    template <typename T, typename S>
    static inline bool transpose_tile_to_sink(const std::uint64_t* src,
                                              std::size_t cur_tile_words,
                                              std::uint32_t* counts,
                                              S& sink,
                                              std::uint8_t* tile_summary = nullptr)
    {
        constexpr std::size_t kStrip = 8; // 8 x uint64_t = 64B (1 full cache line)
        alignas(64) std::uint64_t blk[kStrip * tile_words];
        std::size_t strip_u64 = kStrip * cur_tile_words;

        for (std::size_t k = 0; k < buckets; k += kStrip) {
            std::uint32_t c0 = 0, c1 = 0, c2 = 0, c3 = 0;
            std::uint32_t c4 = 0, c5 = 0, c6 = 0, c7 = 0;
            std::uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
            std::uint64_t a4 = 0, a5 = 0, a6 = 0, a7 = 0;
            std::uint8_t  m0 = 0, m1 = 0, m2 = 0, m3 = 0;
            std::uint8_t  m4 = 0, m5 = 0, m6 = 0, m7 = 0;

            for (std::size_t tw = 0; tw < cur_tile_words; ++tw) {
                const std::uint64_t* row = src + tw * buckets + k;
                std::uint64_t v0 = row[0]; blk[0 * cur_tile_words + tw] = v0; c0 += static_cast<std::uint32_t>(std::popcount(v0)); a0 |= v0;
                std::uint64_t v1 = row[1]; blk[1 * cur_tile_words + tw] = v1; c1 += static_cast<std::uint32_t>(std::popcount(v1)); a1 |= v1;
                std::uint64_t v2 = row[2]; blk[2 * cur_tile_words + tw] = v2; c2 += static_cast<std::uint32_t>(std::popcount(v2)); a2 |= v2;
                std::uint64_t v3 = row[3]; blk[3 * cur_tile_words + tw] = v3; c3 += static_cast<std::uint32_t>(std::popcount(v3)); a3 |= v3;
                std::uint64_t v4 = row[4]; blk[4 * cur_tile_words + tw] = v4; c4 += static_cast<std::uint32_t>(std::popcount(v4)); a4 |= v4;
                std::uint64_t v5 = row[5]; blk[5 * cur_tile_words + tw] = v5; c5 += static_cast<std::uint32_t>(std::popcount(v5)); a5 |= v5;
                std::uint64_t v6 = row[6]; blk[6 * cur_tile_words + tw] = v6; c6 += static_cast<std::uint32_t>(std::popcount(v6)); a6 |= v6;
                std::uint64_t v7 = row[7]; blk[7 * cur_tile_words + tw] = v7; c7 += static_cast<std::uint32_t>(std::popcount(v7)); a7 |= v7;

                if (((tw & (summary_block_words - 1)) == (summary_block_words - 1)) || (tw + 1 == cur_tile_words)) {
                    std::uint8_t bit = static_cast<std::uint8_t>(1u << (tw / summary_block_words));
                    if (a0) { m0 |= bit; a0 = 0; }
                    if (a1) { m1 |= bit; a1 = 0; }
                    if (a2) { m2 |= bit; a2 = 0; }
                    if (a3) { m3 |= bit; a3 = 0; }
                    if (a4) { m4 |= bit; a4 = 0; }
                    if (a5) { m5 |= bit; a5 = 0; }
                    if (a6) { m6 |= bit; a6 = 0; }
                    if (a7) { m7 |= bit; a7 = 0; }
                }
            }
            counts[k + 0] += c0; counts[k + 1] += c1;
            counts[k + 2] += c2; counts[k + 3] += c3;
            counts[k + 4] += c4; counts[k + 5] += c5;
            counts[k + 6] += c6; counts[k + 7] += c7;

            if (tile_summary) {
                tile_summary[k + 0] = m0; tile_summary[k + 1] = m1;
                tile_summary[k + 2] = m2; tile_summary[k + 3] = m3;
                tile_summary[k + 4] = m4; tile_summary[k + 5] = m5;
                tile_summary[k + 6] = m6; tile_summary[k + 7] = m7;
            }

            if (!sink.template write_strip<T>(blk, strip_u64))
                return false;
        }
        return sink.template flush_tile<T>();
    }

    // Packs per-tile 64B-block summary bytes (`tile_summaries[t * 65536 + key]`) into
    // the endian-neutral bucket-major summary table `dst[key * summary_words + sw]`.
    static inline void pack_tile_summaries(const std::uint8_t* tile_summaries,
                                           std::size_t num_tiles,
                                           std::size_t summary_words,
                                           std::uint64_t* dst) noexcept
    {
        std::memset(dst, 0, buckets * summary_words * sizeof(std::uint64_t));
        for (std::size_t t = 0; t < num_tiles; ++t) {
            std::size_t sw = t >> 3;
            std::size_t shift = (t & 7) << 3;
            const std::uint8_t* src = tile_summaries + t * buckets;
            for (std::size_t key = 0; key < buckets; ++key) {
                if (src[key])
                    dst[key * summary_words + sw] |= static_cast<std::uint64_t>(src[key]) << shift;
            }
        }
    }

    // Tile-major build engine: packs up to tile_words (64) words, then
    // cache-blocked transposes each tile into bucket-contiguous order.
    template <typename T, typename S>
    static inline bool build_index(const build_input& ctx,
                                   std::uint64_t total_payload,
                                   S& sink)
    {
        auto hdr = make_header(ctx, total_payload);

        if (!sink.write_header(hdr))
            return false;

        std::size_t total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
        std::size_t max_tile_words = std::min(tile_words, total_words);
        std::size_t summary_words = details::summary_word_count(total_words, hdr.flags);
        std::vector<std::uint64_t> summary(buckets * summary_words, 0ULL);
        std::vector<std::uint8_t> tile_summary(summary_words ? buckets : 0);

        build_scratch scratch{};
        scratch.planes.resize(8 * buckets);
        scratch.counts.resize(buckets);
        scratch.tile.resize(max_tile_words * buckets);
        std::uint8_t* planes = scratch.planes.data();
        std::uint32_t* counts = scratch.counts.data();
        std::uint64_t* tile_src = scratch.tile.data();

        for (std::size_t tile_beg = 0, tile_idx = 0; tile_beg < total_words; tile_beg += tile_words, ++tile_idx) {
            std::size_t cur_tile_words = std::min(tile_words, total_words - tile_beg);
            for (std::size_t tw = 0; tw < cur_tile_words; ++tw) {
                scan_64_pages<T>(ctx, (tile_beg + tw) << 6, planes);
                pack_8_bytes_loop<T, store_cached>(planes, tile_src + tw * buckets);
            }

            if (!transpose_tile_to_sink<T>(tile_src, cur_tile_words, counts, sink,
                                           summary_words ? tile_summary.data() : nullptr))
                return false;

            if (summary_words) {
                std::size_t sw = tile_idx >> 3;
                std::size_t shift = (tile_idx & 7) << 3;
                for (std::size_t key = 0; key < buckets; ++key) {
                    if (tile_summary[key])
                        summary[key * summary_words + sw] |= static_cast<std::uint64_t>(tile_summary[key]) << shift;
                }
            }
        }

        if (summary_words && !sink.write_summary(summary.data(), summary.size() * sizeof(std::uint64_t)))
            return false;

        return sink.write_counts(counts);
    }

    template <typename F>
    static inline bool dispatch_mode(simd_mode mode, F&& func)
    {
        if (mode == simd_mode::auto_select)
            mode = details::detect_best_mode();

        auto dispatch = [&]<typename T>(std::type_identity<T>) -> bool
        {
            if (!details::cpu_ok<T>())
                return false;

            return func(std::type_identity<T>{});
        };

        switch (mode)
        {
            case simd_mode::scalar: return dispatch(std::type_identity<details::scalar>{});
#if HEXMATCH_HAS_SSE2
            case simd_mode::sse2:   return dispatch(std::type_identity<details::sse2>{});
            case simd_mode::sse41:  return dispatch(std::type_identity<details::sse2>{});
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
            default: return false;
        }
    }

    static inline std::size_t build_into_impl(void* data,
                                              std::size_t size,
                                              void* dst,
                                              std::size_t dst_size,
                                              std::size_t page_size,
                                              bool nt_stream,
                                              simd_mode mode)
    {
        build_input ctx{};

        if (!dst || !build_context_from(data, size, page_size, ctx))
            return 0;

        std::uint64_t total_payload = 0;

        if (!compute_total_payload(ctx, total_payload))
            return 0;

        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        std::uint64_t summary_bytes = details::summary_byte_size(total_words);
        if (total_payload + summary_bytes > details::offset_mask)
            return 0;

        std::uint64_t total_u64 = HEXBITMAP_HEADER_AND_COUNTS + total_payload + summary_bytes;

        if (total_u64 > dst_size)
            return 0;

        try
        {
            memory_sink sink{ static_cast<std::uint8_t*>(dst), nullptr, nt_stream };

            if (!dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return build_index<T>(ctx, total_payload, sink);
            }))
            {
                return 0;
            }

            return static_cast<std::size_t>(total_u64);
        }
        catch (const std::bad_alloc&)
        {

        }

        return 0;
    }

    // Extracts PE32/PE32+ FOA->RVA mappings and splits any section spanning
    // multiple tiles along tile boundaries into flat `block_header` entries
    // sorted by `data_offset` (stored in little-endian order for .hit output).
    // Returns false (leaving `ref_out` empty) for non-PE inputs.
    static inline bool try_pe_block_headers(void* data,
                                            std::size_t size,
                                            std::size_t page_size,
                                            std::vector<block_header>& ref_out)
    {
        if (!data || size < sizeof(dos_header))
            return false;

        std::uint32_t pshift = details::page_size_to_shift(page_size);
        if (pshift == 0)
            return false;

        std::uint8_t* bytes = static_cast<std::uint8_t*>(data);
        if (bytes[0] != static_cast<std::uint8_t>(dos_magic & 0xFFu) ||
            bytes[1] != static_cast<std::uint8_t>(dos_magic >> 8))
            return false;

        std::vector<block_header> raw_sections;
        if (!pe_build_section_map(bytes, size, raw_sections))
            return false;

        std::uint64_t tile_bytes = static_cast<std::uint64_t>(details::tile_words) *
            static_cast<std::uint64_t>(details::pages_per_word) *
            static_cast<std::uint64_t>(page_size);

        for (block_header sec : raw_sections)
        {
            decode_endian(sec);
            if (sec.data_size == 0)
                continue;

            std::uint64_t sec_end = sec.data_offset + sec.data_size;
            std::uint64_t cur_off = sec.data_offset;
            while (cur_off < sec_end)
            {
                std::uint64_t tile_end = ((cur_off / tile_bytes) + 1) * tile_bytes;
                std::uint64_t chunk_end = std::min(sec_end, tile_end);
                std::uint64_t first_page = cur_off >> pshift;
                std::uint64_t last_page = (chunk_end - 1) >> pshift;

                block_header bh{};
                bh.data_offset = cur_off;
                bh.rva_offset = sec.rva_offset + (cur_off - sec.data_offset);
                bh.data_size = static_cast<std::uint32_t>(chunk_end - cur_off);
                bh.page_count = static_cast<std::uint32_t>(last_page - first_page + 1);
                decode_endian(bh);
                ref_out.push_back(bh);

                cur_off = chunk_end;
            }
        }

        return !ref_out.empty();
    }

    static inline void append_block_headers(bitmap_buffer& ref_buf,
                                            const std::vector<block_header>& block_headers) noexcept
    {
        if (block_headers.empty())
            return;

        details::file_header hdr{};
        std::memcpy(&hdr, ref_buf.data.get(), sizeof(details::file_header));

        std::size_t bh_bytes = block_headers.size() * sizeof(block_header);
        std::memcpy(ref_buf.data.get() + ref_buf.size, block_headers.data(), bh_bytes);
        hdr.flags |= details::flag_block_headers;
        hdr.block_headers_offset = static_cast<std::uint64_t>(ref_buf.size);
        hdr.block_headers_count = static_cast<std::uint64_t>(block_headers.size());
        ref_buf.size += bh_bytes;

        std::memcpy(ref_buf.data.get(), &hdr, sizeof(details::file_header));
    }

    static inline bitmap_buffer build_buffer_impl(void* data,
                                                  std::size_t size,
                                                  std::size_t page_size,
                                                  simd_mode mode,
                                                  std::unique_ptr<std::uint8_t[]> reuse_buf = nullptr,
                                                  std::size_t reuse_cap = 0)
    {
        std::uint64_t req_u64 = required_bytes_u64(size, page_size);
        if (!data || req_u64 == 0 || req_u64 > std::numeric_limits<std::size_t>::max())
            return {};

        try
        {
            std::vector<block_header> block_headers;
            try_pe_block_headers(data, size, page_size, block_headers);

            std::uint64_t extra_u64 = static_cast<std::uint64_t>(block_headers.size()) * sizeof(block_header);
            if (extra_u64 > std::numeric_limits<std::size_t>::max() - req_u64)
                return {};

            std::size_t base_req = static_cast<std::size_t>(req_u64);
            std::size_t total_req = base_req + static_cast<std::size_t>(extra_u64);

            bool reused = (reuse_buf != nullptr && reuse_cap >= total_req);

            bitmap_buffer ctx{};
            if (reused) {
                ctx.data = std::move(reuse_buf);
                ctx.capacity = reuse_cap;
            } else {
                reuse_buf.reset();
                ctx.data = std::make_unique_for_overwrite<std::uint8_t[]>(total_req);
                ctx.capacity = total_req;
            }

            // Use NT streaming stores on newly allocated buffers to avoid polluting CPU
            // caches with cold pages; keep reused buffers cacheable for immediate queries.
            ctx.size = build_into_impl(data, size, ctx.data.get(), base_req, page_size, !reused, mode);
            if (!ctx.size)
                return {};

            append_block_headers(ctx, block_headers);
            return ctx;
        }
        catch (const std::bad_alloc&)
        {
            return {};
        }
    }

    // Lightweight memory sink for `transpose_tile_to_sink` that appends
    // transposed strips directly into a caller-supplied output buffer.
    struct block_sink
    {
        std::uint64_t* cursor; // Current write position in the destination buffer.

        template <typename T>
        bool write_strip(const std::uint64_t* src, std::size_t count_u64) noexcept
        {
            std::memcpy(cursor, src, count_u64 * sizeof(std::uint64_t));
            cursor += count_u64;
            return true;
        }

        template <typename T>
        static constexpr bool flush_tile() noexcept { return true; }
    };

    // Builds a single tile-major block covering `cur_tile_words` words starting at
    // `tile_word_begin`, packing into `scratch.tile` and transposing directly into `dst`.
    template <typename T>
    static inline bool build_tile_block(const build_input& ctx,
                                        std::size_t tile_word_begin,
                                        std::size_t cur_tile_words,
                                        std::uint8_t* dst,
                                        build_scratch& scratch)
    {
        std::uint8_t* planes = scratch.planes.data();
        std::uint64_t* tile_src = scratch.tile.data();

        for (std::size_t i = 0; i < cur_tile_words; ++i)
        {
            scan_64_pages<T>(ctx, (tile_word_begin + i) << 6, planes);
            pack_8_bytes_loop<T, store_cached>(planes, tile_src + i * buckets);
        }

        // Fall back to a temporary zeroed table when `scratch.counts` is not sized,
        // avoiding uninitialized reads without complicating `transpose_tile_to_sink`.
        std::vector<std::uint32_t> tmp_counts;
        std::uint32_t* counts = nullptr;

        if (scratch.counts.size() >= buckets) {
            counts = scratch.counts.data();
        } else {
            tmp_counts.resize(buckets);
            counts = tmp_counts.data();
        }

        block_sink sink{ reinterpret_cast<std::uint64_t*>(dst) };
        return transpose_tile_to_sink<T>(tile_src, cur_tile_words, counts, sink, scratch.tile_summary);
    }

    // Validates block bounds, tile-major invariants, and output capacity, then encodes
    // the tile block. Returns bytes written, or 0 on error.
    // Thread-safe when each concurrent worker or coroutine owns its own `build_scratch`.
    static inline std::size_t build_block_impl(const void* data,
                                               std::size_t size,
                                               std::size_t word_begin,
                                               std::size_t word_count,
                                               void* dst,
                                               std::size_t dst_size,
                                               build_scratch& scratch,
                                               std::size_t page_size,
                                               simd_mode mode)
    {
        build_input ctx{};

        if (!dst || word_count == 0 || !build_context_from(data, size, page_size, ctx))
            return 0;

        std::size_t total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
        if (word_begin >= total_words || word_count > total_words - word_begin)
            return 0;

        // Enforce tile-major invariants: `word_begin` must be aligned to `tile_words` (64),
        // and `word_count` must match the exact width of that tile (clamped at the tail).
        if ((word_begin & (tile_words - 1)) != 0 ||
            word_count != std::min(tile_words, total_words - word_begin))
            return 0;

        std::size_t stride = details::tile_word_bytes;

        // Divide first to prevent integer overflow while verifying destination capacity.
        if (word_count > dst_size / stride)
            return 0;

        std::size_t out_bytes = word_count * stride;

        try
        {
            if (scratch.planes.size() < 8 * buckets)
                scratch.planes.resize(8 * buckets);
            if (scratch.tile.size() < word_count * buckets)
                scratch.tile.resize(word_count * buckets);

            return dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return build_tile_block<T>(ctx, word_begin, word_count, static_cast<std::uint8_t*>(dst), scratch);
            }) ? out_bytes : 0;
        }
        catch (const std::bad_alloc&) {}

        return 0;
    }

    // Builds `word_count` consecutive word blocks from a standalone input slice starting
    // at global file byte offset `base_offset` (which must align to a 64-page word boundary).
    // Callers must include +1 lookahead byte beyond `word_count * 64 * page_size` whenever
    // the source file continues past this slice so cross-page 2-grams match full-buffer builds.
    static inline std::size_t build_block_slice_impl(const void* slice_data,
                                                     std::size_t slice_size,
                                                     std::uint64_t base_offset,
                                                     std::size_t word_count,
                                                     void* dst,
                                                     std::size_t dst_size,
                                                     build_scratch& scratch,
                                                     std::size_t page_size,
                                                     simd_mode mode)
    {
        std::uint32_t pshift = details::page_size_to_shift(page_size);
        if (!slice_data || !dst || word_count == 0 || pshift == 0)
            return 0;

        // A 1-byte trailing slice at EOF is valid when preceded by earlier words
        // (total file size >= 2), while a 1-byte file starting at offset 0 is not.
        if (slice_size == 0 || (base_offset == 0 && slice_size < 2))
            return 0;

        std::uint64_t input_word_bytes = static_cast<std::uint64_t>(page_size) << 6;
        if ((base_offset & (input_word_bytes - 1)) != 0)
            return 0;

        std::size_t num_pages = static_cast<std::size_t>(HEXBITMAP_SIZE_TO_PAGES(slice_size, pshift));
        std::size_t num_chunks = HEXBITMAP_PAGES_TO_CHUNKS(num_pages);
        if (num_chunks == 0 || num_chunks > std::numeric_limits<std::uint32_t>::max())
            return 0;

        build_input ctx
        {
            static_cast<const std::uint8_t*>(slice_data),
            slice_size,
            pshift,
            page_size,
            num_pages,
            num_chunks
        };

        std::size_t slice_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
        if (word_count > slice_words)
            return 0;

        std::uint64_t base_word = base_offset / input_word_bytes;
        if ((base_word & (tile_words - 1)) != 0 ||
            word_count > tile_words ||
            (word_count < tile_words && word_count != slice_words))
            return 0;

        std::size_t stride = details::tile_word_bytes;
        if (word_count > dst_size / stride)
            return 0;

        std::size_t out_bytes = word_count * stride;

        try
        {
            if (scratch.planes.size() < 8 * buckets)
                scratch.planes.resize(8 * buckets);
            if (scratch.tile.size() < word_count * buckets)
                scratch.tile.resize(word_count * buckets);

            return dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return build_tile_block<T>(ctx, 0, word_count, static_cast<std::uint8_t*>(dst), scratch);
            }) ? out_bytes : 0;
        }
        catch (const std::bad_alloc&) {}

        return 0;
    }

} // namespace details

struct bitmap_compiler
{
    // Exact flat index size in bytes (O(1), 0 on invalid parameters)
    static std::uint64_t required_bytes(std::size_t data_size,
                                        std::size_t page_size = 4096) noexcept
    {
        return details::required_bytes_u64(data_size, page_size);
    }

    // Zero-copy build directly into caller-owned buffer `dst` (returns bytes written, 0 on error)
    static std::size_t build_into(void* data,
                                  std::size_t size,
                                  void* dst,
                                  std::size_t dst_size,
                                  std::size_t page_size = 4096,
                                  simd_mode mode = simd_mode::auto_select)
    {
        return details::build_into_impl(data, size, dst, dst_size, page_size, false, mode);
    }

    // Zero-copy build into `dst` and bind `out` as a read-only view (zero heap alloc for output)
    static bool build_into(bitmap_gram_view& bv,
                           void* data,
                           std::size_t size,
                           void* dst,
                           std::size_t dst_size,
                           std::size_t page_size = 4096,
                           simd_mode mode = simd_mode::auto_select)
    {
        std::size_t written = build_into(data, size, dst, dst_size, page_size, mode);

        if (written == 0) {
            bv = {};
            return false;
        }

        bv = bitmap_view(dst, written);
        return !bitmap_empty(bv);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool build_into(bitmap_gram_view& bv,
                           const V& range,
                           void* dst,
                           std::size_t dst_size,
                           std::size_t page_size = 4096,
                           simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build_into(bv, bytes.data(), bytes.size(), dst, dst_size, page_size, mode);
    }

    static bitmap_buffer build_buffer(void* data,
                                      std::size_t size,
                                      std::size_t page_size = 4096,
                                      simd_mode mode = simd_mode::auto_select)
    {
        return details::build_buffer_impl(data, size, page_size, mode);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bitmap_buffer build_buffer(const V& range,
                                      std::size_t page_size = 4096,
                                      simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build_buffer(bytes.data(), bytes.size(), page_size, mode);
    }

    // Reuses `out`'s existing owned buffer when large enough (zero OS page-fault latency)
    static bool build(bitmap_gram& out,
                      void* data,
                      std::size_t size,
                      std::size_t page_size = 4096,
                      simd_mode mode = simd_mode::auto_select)
    {
        std::size_t reuse_cap = 0;
        auto reuse_buf = bitmap_take_buffer(out, reuse_cap);
        auto buf = details::build_buffer_impl(
            data, size, page_size, mode, std::move(reuse_buf), reuse_cap);

        if (!buf) {
            bitmap_close(out);
            return false;
        }

        return bitmap_adopt(out, std::move(buf.data), buf.size, buf.capacity);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool build(bitmap_gram& out,
                      const V& range,
                      std::size_t page_size = 4096,
                      simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build(out, bytes.data(), bytes.size(), page_size, mode);
    }

    static bitmap_gram build(void* data,
                             std::size_t size,
                             std::size_t page_size = 4096,
                             simd_mode mode = simd_mode::auto_select)
    {
        bitmap_gram idx{};
        build(idx, data, size, page_size, mode);
        return idx;
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bitmap_gram build(const V& range,
                             std::size_t page_size = 4096,
                             simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build(bytes.data(), bytes.size(), page_size, mode);
    }

    // Exact serialized size (in bytes) for `word_count` bitmap words.
    static std::size_t block_bytes(std::size_t word_count) noexcept
    {
        return word_count * details::tile_word_bytes;
    }

    // Starting byte offset of word block `word_begin` within a serialized index file
    // (includes `file_header` and `counts[65536]`).
    static std::uint64_t block_file_offset(std::size_t word_begin) noexcept
    {
        return HEXBITMAP_HEADER_AND_COUNTS +
            static_cast<std::uint64_t>(word_begin) * details::tile_word_bytes;
    }

    // Builds a single tile-major block range `[word_begin, word_begin + word_count)` directly
    // into caller-owned memory `dst` for parallel/chunked index construction.
    //   - `word_begin` must be a multiple of 64 (tile_words), and
    //     `word_count` must equal `min(64, total_words - word_begin)`.
    //   - `scratch` : per-worker reusable scratch buffers (`planes` and `tile`
    //                 are resized on demand; pre-size `counts` to 65536 to accumulate).
    // Returns bytes written to `dst`, or 0 on invalid arguments or allocation failure.
    static std::size_t build_block(const void* data,
                                   std::size_t size,
                                   std::size_t word_begin,
                                   std::size_t word_count,
                                   void* dst,
                                   std::size_t dst_size,
                                   build_scratch& scratch,
                                   std::size_t page_size = 4096,
                                   simd_mode mode = simd_mode::auto_select)
    {
        return details::build_block_impl(
            data, size, word_begin, word_count, dst, dst_size,
            scratch, page_size, mode);
    }

    // Container-range convenience overload for `build_block`.
    template <typename V>
        requires details::is_container_buffer_v<V>
    static std::size_t build_block(const V& range,
                                   std::size_t word_begin,
                                   std::size_t word_count,
                                   void* dst,
                                   std::size_t dst_size,
                                   build_scratch& scratch,
                                   std::size_t page_size = 4096,
                                   simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build_block(bytes.data(), bytes.size(), word_begin, word_count,
                           dst, dst_size, scratch, page_size, mode);
    }

    // Builds `word_count` consecutive word blocks from a sliced input buffer starting at
    // global byte offset `base_offset` (must align to `64 * page_size`). Enables streaming
    // file indexing without memory-mapping the full input file. Include +1 lookahead byte
    // in `slice_size` whenever more file bytes follow this slice.
    static std::size_t build_block_slice(const void* slice_data,
                                         std::size_t slice_size,
                                         std::uint64_t base_offset,
                                         std::size_t word_count,
                                         void* dst,
                                         std::size_t dst_size,
                                         build_scratch& scratch,
                                         std::size_t page_size = 4096,
                                         simd_mode mode = simd_mode::auto_select)
    {
        return details::build_block_slice_impl(
            slice_data, slice_size, base_offset, word_count, dst, dst_size,
            scratch, page_size, mode);
    }
};

// Free-function shorthands
inline bitmap_gram build_bitmap(void* data,
                                std::size_t size,
                                std::size_t page_size = 4096,
                                simd_mode mode = simd_mode::auto_select)
{
    return bitmap_compiler::build(data, size, page_size, mode);
}

template <typename V>
    requires details::is_container_buffer_v<V>
inline bitmap_gram build_bitmap(const V& range,
                                std::size_t page_size = 4096,
                                simd_mode mode = simd_mode::auto_select)
{
    return bitmap_compiler::build(range, page_size, mode);
}

#endif // __HEX_BITMAP_BUILDER_H__