#ifndef __HEX_BITMAP_BUILDER_H__
#define __HEX_BITMAP_BUILDER_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
* Role: BACKEND (Build / Compiler / Writer)
* Compiles raw source bytes into the serialized 2-gram bitmap format
* (file_header + counts + words) consumed by the frontend query engine.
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
*       * `build_index<T, S>`      : Single chunk x word driver for pluggable sinks
*   - Supports true zero-copy `required_bytes()` + `build_into()` and buffer reuse
*     via `build(idx, ...)`. Streaming disk build & file sync live in `hex_bitmap_file.hpp`.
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
*
* Quick start:
*
*   #include <hex_bitmap_builder.hpp>
*
*   // 1. Zero-copy build into caller-owned buffer (stack / arena / shm / mmap):
*   std::size_t need = bitmap_compiler::required_bytes(buf.size(), 4096);
*   bitmap_gram idx{};
*   bitmap_compiler::build_into(idx, buf, dst_ptr, need, 4096);
*
*   // 2. Owned build (reuses `idx`'s buffer across rebuilds; optional simd_mode):
*   bitmap_compiler::build(idx, buf, 4096, simd_mode::auto_select);
*
*   // 3. Streaming file build & sync live in <hex_bitmap_file.hpp>:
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
    std::uint8_t*              tile_summary = nullptr; // Optional per-tile 64B-block summary output (65536 bytes, 1 byte/bucket).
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

        if (num_chunks == 0 || num_chunks > (std::numeric_limits<std::uint32_t>::max)())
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
                                             std::uint64_t& total,
                                             bitmap_layout layout = bitmap_layout::by_tile) noexcept
    {
        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        const std::uint64_t word_bytes = static_cast<std::uint64_t>(details::layout_word_bytes(layout));

        if (total_words > details::offset_mask / word_bytes)
            return false;

        total = total_words * word_bytes;
        return true;
    }

    static inline std::uint64_t required_bytes_u64(std::size_t data_size,
                                                   std::size_t page_size,
                                                   bitmap_layout layout = bitmap_layout::by_tile) noexcept
    {
        std::uint32_t pshift = details::page_size_to_shift(page_size);

        if (data_size < 2 || pshift == 0)
            return 0;

        std::size_t num_pages = static_cast<std::size_t>(HEXBITMAP_SIZE_TO_PAGES(data_size, pshift));
        std::size_t num_chunks = HEXBITMAP_PAGES_TO_CHUNKS(num_pages);

        if (num_chunks == 0 || num_chunks > (std::numeric_limits<std::uint32_t>::max)())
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

        if (!compute_total_payload(ctx, total_payload, layout))
            return 0;

        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        std::uint64_t summary_bytes = details::layout_summary_bytes(total_words, layout);
        if (total_payload + summary_bytes > details::offset_mask)
            return 0;

        return HEXBITMAP_HEADER_AND_COUNTS + total_payload + summary_bytes;
    }

    // Fast zero-dependency 64-bit hash for per-word block metadata.
    static inline std::uint64_t hash_block_64(const std::uint8_t* p, std::size_t n) noexcept
    {
        auto mix = [] (std::uint64_t x) noexcept {
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return x;
        };

        std::uint64_t h = 0x9e3779b97f4a7c15ULL ^ static_cast<std::uint64_t>(n);
        std::size_t i = 0;
        for (; i + sizeof(std::uint64_t) <= n; i += sizeof(std::uint64_t)) {
            std::uint64_t v = 0;
            std::memcpy(&v, p + i, sizeof(v));
            h = mix(h ^ v);
        }
        if (i < n) {
            std::uint64_t tail = 0;
            std::memcpy(&tail, p + i, n - i);
            h = mix(h ^ tail);
        }
        return h;
    }

    static inline details::word_block_header make_word_block_header(const build_input& ctx,
                                                                    std::size_t first_page,
                                                                    std::uint64_t base_offset = 0) noexcept
    {
        const std::size_t page_count = std::min<std::size_t>(64, ctx.num_pages - first_page);
        const std::size_t beg = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_BYTES(first_page, ctx.page_shift));
        const std::size_t raw_len = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_BYTES(page_count, ctx.page_shift));
        const std::size_t data_len = (beg < ctx.size) ? std::min(raw_len, ctx.size - beg) : 0;
        // Include the +1 cross-page boundary byte so edits at the start of the next word invalidate this hash.
        const std::size_t hash_len = (beg < ctx.size) ? std::min(raw_len + 1, ctx.size - beg) : 0;

        details::word_block_header bh{};
        bh.hash = hash_block_64(ctx.bytes + beg, hash_len);
        bh.data_offset = base_offset + static_cast<std::uint64_t>(beg);
        bh.data_size = static_cast<std::uint32_t>(data_len);
        bh.page_count = static_cast<std::uint32_t>(page_count);

        return bh;
    }

    static inline details::file_header make_header(const build_input& ctx,
                                                   std::uint64_t total_payload,
                                                   std::uint32_t flags) noexcept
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
                                 bitmap_layout layout, bitmap_plan& bp) noexcept
    {
        if (!build_context_meta(data_size, page_size, bp.ctx) ||
            !compute_total_payload(bp.ctx, bp.payload_bytes, layout))
            return false;

        bp.hdr = make_header(bp.ctx, bp.payload_bytes, static_cast<std::uint32_t>(layout));
        bp.total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(bp.ctx.num_pages));
        bp.summary_words = details::layout_summary_words(bp.total_words, bp.hdr.flags);
        bp.summary_bytes = details::layout_summary_bytes(bp.total_words, bp.hdr.flags);
        if (bp.payload_bytes + bp.summary_bytes > details::offset_mask)
            return false;
        bp.file_bytes = HEXBITMAP_HEADER_AND_COUNTS + bp.payload_bytes + bp.summary_bytes;

        return true;
    }

    // Thread-local 512 KiB scratch buffer for a single bitmap word (used by sync paths).
    static inline std::uint64_t* thread_scratch_word(std::size_t slot)
    {
        static thread_local std::unique_ptr<std::uint64_t[]> tl_words[2];

        if (!tl_words[slot])
            tl_words[slot] = std::make_unique_for_overwrite<std::uint64_t[]>(buckets);

        return tl_words[slot].get();
    }

    static inline bool apply_counts_delta(std::uint32_t* counts,
                                          const std::uint64_t* old_w,
                                          const std::uint64_t* new_w) noexcept
    {
        bool changed = false;
        for (std::size_t k = 0; k < buckets; ++k) {
            const std::uint64_t ov = old_w[k];
            const std::uint64_t nv = new_w ? new_w[k] : 0ULL;
            if (nv != ov) {
                counts[k] = static_cast<std::uint32_t>(
                    static_cast<std::int64_t>(counts[k]) +
                    std::popcount(nv) - std::popcount(ov));
                changed = true;
            }
        }
        return changed;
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

    // Non-temporal stream-store dispatch traits shared by both layout engines:
    //   - `pack_to_u64` : direct stripe pack (used by layout_word_major).
    //   - `copy_strip`  : aligned 64B-multiple strip flush (used by layout_tile_major).
    template <typename T>
    struct stream_store_traits
    {
        static inline void pack_to_u64(const std::uint8_t* planes, std::uint64_t* dst, bool) noexcept
        {
            pack_8_bytes_loop<T, store_cached>(planes, dst);
        }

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
        static inline void pack_to_u64(const std::uint8_t* planes, std::uint64_t* dst, bool nt_stream) noexcept
        {
            constexpr std::uintptr_t kAlignMask = details::simd_traits<T>::block - 1;
            bool aligned = nt_stream &&
                ((reinterpret_cast<std::uintptr_t>(dst) & kAlignMask) == 0u);
            aligned ? pack_8_bytes_loop<T, store_stream>(planes, dst) : pack_8_bytes_loop<T, store_cached>(planes, dst);
        }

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

    // Endian-neutral SWAR per-byte popcount for 8 consecutive 2-gram buckets.
    static HEXMATCH_FORCEINLINE std::uint64_t popcount_bytes8(const std::uint8_t* p) noexcept
    {
        std::uint64_t x;
        std::memcpy(&x, p, sizeof(x));
        x -= (x >> 1) & 0x5555555555555555ULL;
        x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
        return (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
    }

    // Accumulates 64-page cardinalities directly from L2-hot `planes` without
    // reading back cold NT-streamed output stripes (used by `word_layout`).
    static inline void accumulate_counts_planes(const std::uint8_t* planes, std::uint32_t* counts) noexcept
    {
        const std::uint8_t* r0 = planes + 0 * buckets;
        const std::uint8_t* r1 = planes + 1 * buckets;
        const std::uint8_t* r2 = planes + 2 * buckets;
        const std::uint8_t* r3 = planes + 3 * buckets;
        const std::uint8_t* r4 = planes + 4 * buckets;
        const std::uint8_t* r5 = planes + 5 * buckets;
        const std::uint8_t* r6 = planes + 6 * buckets;
        const std::uint8_t* r7 = planes + 7 * buckets;

        for (std::size_t k = 0; k < buckets; k += 8) {
            std::uint64_t sum =
                popcount_bytes8(r0 + k) + popcount_bytes8(r1 + k) +
                popcount_bytes8(r2 + k) + popcount_bytes8(r3 + k) +
                popcount_bytes8(r4 + k) + popcount_bytes8(r5 + k) +
                popcount_bytes8(r6 + k) + popcount_bytes8(r7 + k);
            std::uint8_t lanes[8];
            std::memcpy(lanes, &sum, sizeof(lanes));
            for (std::size_t i = 0; i < 8; ++i)
                counts[k + i] += lanes[i];
        }
    }

    struct memory_sink
    {
        std::uint8_t* base;      // Start of the caller-provided destination buffer.
        std::uint64_t* cursor;    // Current write position within the payload region.
        bool           nt_stream; // True to emit non-temporal streaming stores for cold buffers.

        bool write_header(const details::file_header& hdr) noexcept
        {
            std::memcpy(base, &hdr, sizeof(hdr));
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

        // Direct stripe interface (layout_word_major with per-word block header)
        std::uint64_t* acquire_word_payload(const details::word_block_header& bh) noexcept
        {
            std::memcpy(cursor, &bh, sizeof(bh));
            return cursor + details::word_hdr_u64;
        }
        bool use_nt_stream() const noexcept { return nt_stream; }
        bool commit_word_with_header() noexcept
        {
            cursor += details::word_stride_u64;
            return true;
        }

        // Shared run_word_blocks hooks (build path: zero-overhead skip_word)
        bool begin(const build_input& ctx, std::uint64_t total_payload,
                   std::uint32_t flags, std::uint32_t* counts) noexcept
        {
            if (!write_header(make_header(ctx, total_payload, flags)))
                return false;
            std::memset(counts, 0, counts_bytes);
            return true;
        }
        static constexpr bool skip_word(std::size_t, const details::word_block_header&) noexcept { return false; }
        template <typename T>
        bool emit_word(std::size_t, const details::word_block_header& bh,
                       const std::uint8_t* planes, std::uint32_t* counts, bool nt) noexcept
        {
            accumulate_counts_planes(planes, counts);
            stream_store_traits<T>::pack_to_u64(planes, acquire_word_payload(bh), nt);
            return commit_word_with_header();
        }
        bool finish(const build_input&, std::uint64_t, std::uint32_t, std::uint32_t* counts) noexcept
        {
            return write_counts(counts);
        }

        // Transposed strip interface (layout_tile_major)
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

    struct mem_word_source
    {
        const build_input& ctx;

        bool load(std::size_t fp, build_input& wctx, std::size_t& local_fp, std::uint64_t& data_offset) const noexcept
        {
            wctx = ctx;
            local_fp = fp;
            data_offset = HEXBITMAP_PAGES_TO_BYTES(fp, ctx.page_shift);
            return true;
        }
    };

    // Unified word-block driver shared by full build, memory sync, and file sync.
    template <typename T, typename S, typename Src>
    static inline bool run_word_blocks_from(const build_input& ctx,
                                            std::uint64_t total_payload,
                                            std::uint32_t flags,
                                            S& sink,
                                            Src& src)
    {
        build_scratch scratch{};
        scratch.planes.resize(8 * buckets);
        scratch.counts.resize(buckets);
        std::uint8_t* planes = scratch.planes.data();
        std::uint32_t* counts = scratch.counts.data();

        if (!sink.begin(ctx, total_payload, flags, counts))
            return false;

        const bool nt_stream = sink.use_nt_stream();

        for (std::size_t fp = 0, w = 0; fp < ctx.num_pages; fp += 64, ++w)
        {
            build_input wctx{};
            std::size_t local_fp = 0;
            std::uint64_t data_offset = 0;

            if (!src.load(fp, wctx, local_fp, data_offset))
                return false;

            auto bh = make_word_block_header(wctx, local_fp);
            bh.data_offset = data_offset;

            if (sink.skip_word(w, bh))
                continue;

            scan_64_pages<T>(wctx, local_fp, planes);

            if (!sink.template emit_word<T>(w, bh, planes, counts, nt_stream))
                return false;
        }

        return sink.finish(ctx, total_payload, flags, counts);
    }

    template <typename T, typename S>
    static inline bool run_word_blocks(const build_input& ctx,
                                       std::uint64_t total_payload,
                                       std::uint32_t flags,
                                       S& sink)
    {
        mem_word_source src{ ctx };
        return run_word_blocks_from<T>(ctx, total_payload, flags, sink, src);
    }

    // Differential sync sink for fixed-size in-place memory / rw mmap updates.
    struct sync_memory_sink
    {
        std::uint32_t* counts_dst;
        std::uint64_t* words_dst;
        std::uint64_t* new_w;
        bool           counts_changed = false;

        bool use_nt_stream() const noexcept { return false; }

        bool begin(const build_input&, std::uint64_t, std::uint32_t, std::uint32_t* counts) noexcept
        {
            std::memcpy(counts, counts_dst, counts_bytes);
            return true;
        }

        bool skip_word(std::size_t w, const details::word_block_header& bh) const noexcept
        {
            details::word_block_header old_bh{};
            std::memcpy(&old_bh, words_dst + w * details::word_stride_u64, sizeof(old_bh));
            return old_bh.hash == bh.hash &&
                old_bh.data_size == bh.data_size &&
                old_bh.page_count == bh.page_count;
        }

        template <typename T>
        bool emit_word(std::size_t w, const details::word_block_header& bh,
                       const std::uint8_t* planes, std::uint32_t* counts, bool) noexcept
        {
            std::uint64_t* blk = words_dst + w * details::word_stride_u64;
            std::uint64_t* dst = blk + details::word_hdr_u64;
            pack_8_bytes_loop<T, store_cached>(planes, new_w);
            counts_changed |= apply_counts_delta(counts, dst, new_w);
            std::memcpy(blk, &bh, sizeof(bh));
            std::memcpy(dst, new_w, details::word_payload_bytes);
            return true;
        }

        bool finish(const build_input&, std::uint64_t, std::uint32_t, std::uint32_t* counts) noexcept
        {
            if (counts_changed)
                std::memcpy(counts_dst, counts, counts_bytes);
            return true;
        }
    };

    // Pluggable build layout engines (`build_layout<bitmap_layout>`):
    //   - word_layout : zero-transpose direct stripe stream (512 KiB scratch).
    //   - tile_layout : packs up to tile_words (64) words, then cache-blocked
    //                  transposes each tile into bucket-contiguous order.
    template <bitmap_layout>
    struct build_layout;

    template <>
    struct build_layout<bitmap_layout::by_word>
    {
        template <typename T, typename S>
        static inline bool execute(const build_input& ctx, std::uint64_t total_payload, S& sink)
        {
            return run_word_blocks<T>(
                ctx, total_payload, static_cast<std::uint32_t>(bitmap_layout::by_word), sink);
        }
    };

    template <>
    struct build_layout<bitmap_layout::by_tile>
    {
        template <typename T, typename S>
        static inline bool execute(const build_input& ctx, std::uint64_t total_payload, S& sink)
        {
            auto hdr = make_header(
                ctx, total_payload, static_cast<std::uint32_t>(bitmap_layout::by_tile));

            if (!sink.write_header(hdr))
                return false;

            std::size_t total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
            std::size_t max_tile_words = std::min(tile_words, total_words);
            std::size_t summary_words = details::layout_summary_words(total_words, hdr.flags);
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
    };

    template <typename T, typename S>
    static inline bool build_index(const build_input& ctx,
                                   std::uint64_t total_payload,
                                   bitmap_layout layout,
                                   S& sink)
    {
        switch (layout) {
            case bitmap_layout::by_tile: return build_layout<bitmap_layout::by_tile>::template execute<T>(ctx, total_payload, sink);
            case bitmap_layout::by_word: return build_layout<bitmap_layout::by_word>::template execute<T>(ctx, total_payload, sink);
            default: return false;
        }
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

    static inline std::size_t build_into_impl(const void* data,
                                              std::size_t size,
                                              void* dst,
                                              std::size_t dst_size,
                                              std::size_t page_size,
                                              bool nt_stream,
                                              simd_mode mode,
                                              bitmap_layout layout)
    {
        build_input ctx{};

        if (!dst || !build_context_from(data, size, page_size, ctx))
            return 0;

        std::uint64_t total_payload = 0;

        if (!compute_total_payload(ctx, total_payload, layout))
            return 0;

        std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
        std::uint64_t summary_bytes = details::layout_summary_bytes(total_words, layout);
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
                return build_index<T>(ctx, total_payload, layout, sink);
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

    static inline bitmap_buffer build_buffer_impl(const void* data,
                                                  std::size_t size,
                                                  std::size_t page_size,
                                                  simd_mode mode,
                                                  bitmap_layout layout,
                                                  std::unique_ptr<std::uint8_t[]> reuse_buf = nullptr,
                                                  std::size_t reuse_cap = 0)
    {
        std::uint64_t req_u64 = required_bytes_u64(size, page_size, layout);

        if (!data || req_u64 == 0 || req_u64 > (std::numeric_limits<std::size_t>::max)())
            return {};

        std::size_t req = static_cast<std::size_t>(req_u64);
        try
        {
            bitmap_buffer ctx{};
            bool reused = (reuse_buf != nullptr && reuse_cap >= req);

            if (reused) {
                ctx.data = std::move(reuse_buf);
                ctx.capacity = reuse_cap;
            }

            if (!reused) {
                reuse_buf.reset();
                ctx.data = std::make_unique_for_overwrite<std::uint8_t[]>(req);
                ctx.capacity = req;
            }

            // Use NT streaming stores on newly allocated buffers to avoid polluting CPU
            // caches with cold pages; keep reused buffers cacheable for immediate queries.
            ctx.size = build_into_impl(data, size, ctx.data.get(), req, page_size, !reused, mode, layout);

            if (!ctx.size)
                return {};

            return ctx;
        }
        catch (const std::bad_alloc&)
        {

        }

        return {};
    }

    static inline bool sync_into_impl(void* dst,
                                      std::size_t dst_size,
                                      const void* data,
                                      std::size_t size,
                                      simd_mode mode)
    {
        auto* base = static_cast<std::uint8_t*>(dst);
        bitmap_gram_view view{};

        if (!details::bind_index_view(base, dst_size, view) ||
            !(view.flags & details::flag_word_major) ||
            !(view.flags & details::flag_block_header) ||
            view.data_size != static_cast<std::uint64_t>(size))
            return false;

        build_input ctx{};
        std::uint64_t total_payload = 0;

        if (!build_context_from(data, size, HEXBITMAP_PAGE_SIZE(view.page_shift), ctx) ||
            !compute_total_payload(ctx, total_payload, bitmap_layout::by_word))
            return false;

        try
        {
            sync_memory_sink sink
            {
                const_cast<std::uint32_t*>(view.counts),
                const_cast<std::uint64_t*>(view.words),
                thread_scratch_word(0)
            };

            return dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return run_word_blocks<T>(ctx, total_payload, view.flags, sink);
            });
        }
        catch (const std::bad_alloc&)
        {
            return false;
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

    // Builds `word_count` consecutive 64-page word blocks starting at `word_begin`
    // in word-major layout (each block is a 64-byte header followed by a 512 KiB bitmap).
    // When `scratch.counts` has at least `buckets` elements, per-2-gram page counts
    // are accumulated into it.
    template <typename T>
    static inline bool build_word_range(const build_input& ctx,
                                        std::size_t word_begin,
                                        std::size_t word_count,
                                        std::uint8_t* dst,
                                        build_scratch& scratch,
                                        std::uint64_t base_offset = 0)
    {
        std::uint8_t* planes = scratch.planes.data();
        std::uint32_t* counts = (scratch.counts.size() >= buckets) ? scratch.counts.data() : nullptr;

        for (std::size_t i = 0; i < word_count; ++i)
        {
            std::size_t fp = (word_begin + i) << 6;
            auto bh = make_word_block_header(ctx, fp, base_offset);
            scan_64_pages<T>(ctx, fp, planes);

            if (counts)
                accumulate_counts_planes(planes, counts);

            std::uint8_t* blk = dst + i * details::word_stride_bytes;
            std::memcpy(blk, &bh, sizeof(bh));
            pack_8_bytes_loop<T, store_cached>(
                planes, reinterpret_cast<std::uint64_t*>(blk + details::word_header_bytes));
        }

        return true;
    }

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

    // Validates block bounds, layout invariants, and output capacity, then dispatches
    // to the word-major or tile-major block encoder. Returns bytes written, or 0 on error.
    // Thread-safe when each concurrent worker or coroutine owns its own `build_scratch`.
    static inline std::size_t build_block_impl(const void* data,
                                               std::size_t size,
                                               std::size_t word_begin,
                                               std::size_t word_count,
                                               void* dst,
                                               std::size_t dst_size,
                                               build_scratch& scratch,
                                               std::size_t page_size,
                                               simd_mode mode,
                                               bitmap_layout layout)
    {
        build_input ctx{};

        if (!dst || word_count == 0 || !build_context_from(data, size, page_size, ctx))
            return 0;

        std::size_t total_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
        if (word_begin >= total_words || word_count > total_words - word_begin)
            return 0;

        std::uint32_t flags = static_cast<std::uint32_t>(layout);
        if (!details::is_valid_layout_flags(flags))
            return 0;

        // Enforce tile-major invariants: `word_begin` must be aligned to `tile_words` (64),
        // and `word_count` must match the exact width of that tile (clamped at the tail).
        if ((flags & details::flag_tile_major) &&
            ((word_begin & (tile_words - 1)) != 0 ||
             word_count != std::min(tile_words, total_words - word_begin)))
            return 0;

        std::size_t stride = details::layout_word_bytes(flags);

        // Divide first to prevent integer overflow while verifying destination capacity.
        if (word_count > dst_size / stride)
            return 0;

        std::size_t out_bytes = word_count * stride;

        try
        {
            if (scratch.planes.size() < 8 * buckets)
                scratch.planes.resize(8 * buckets);
            if ((flags & details::flag_tile_major) && scratch.tile.size() < word_count * buckets)
                scratch.tile.resize(word_count * buckets);

            return dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return (flags & details::flag_word_major)
                    ? build_word_range<T>(ctx, word_begin, word_count, static_cast<std::uint8_t*>(dst), scratch)
                    : build_tile_block<T>(ctx, word_begin, word_count, static_cast<std::uint8_t*>(dst), scratch);
            }) ? out_bytes : 0;
        }
        catch (const std::bad_alloc&) {}

        return 0;
    }

    // Builds `word_count` consecutive word blocks from a standalone input slice starting
    // at global file byte offset `base_offset` (which must align to a 64-page word boundary).
    // Callers must include +1 lookahead byte beyond `word_count * 64 * page_size` whenever
    // the source file continues past this slice so cross-page 2-grams and block hashes match
    // full-buffer builds byte-for-byte.
    static inline std::size_t build_block_slice_impl(const void* slice_data,
                                                     std::size_t slice_size,
                                                     std::uint64_t base_offset,
                                                     std::size_t word_count,
                                                     void* dst,
                                                     std::size_t dst_size,
                                                     build_scratch& scratch,
                                                     std::size_t page_size,
                                                     simd_mode mode,
                                                     bitmap_layout layout)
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
        if (num_chunks == 0 || num_chunks > (std::numeric_limits<std::uint32_t>::max)())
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

        std::uint32_t flags = static_cast<std::uint32_t>(layout);
        if (!details::is_valid_layout_flags(flags))
            return 0;

        std::uint64_t base_word = base_offset / input_word_bytes;
        if ((flags & details::flag_tile_major) &&
            ((base_word & (tile_words - 1)) != 0 ||
             word_count > tile_words ||
             (word_count < tile_words && word_count != slice_words)))
            return 0;

        std::size_t stride = details::layout_word_bytes(flags);
        if (word_count > dst_size / stride)
            return 0;

        std::size_t out_bytes = word_count * stride;

        try
        {
            if (scratch.planes.size() < 8 * buckets)
                scratch.planes.resize(8 * buckets);
            if ((flags & details::flag_tile_major) && scratch.tile.size() < word_count * buckets)
                scratch.tile.resize(word_count * buckets);

            return dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return (flags & details::flag_word_major)
                    ? build_word_range<T>(ctx, 0, word_count, static_cast<std::uint8_t*>(dst), scratch, base_offset)
                    : build_tile_block<T>(ctx, 0, word_count, static_cast<std::uint8_t*>(dst), scratch);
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
                                        std::size_t page_size = 4096,
                                        bitmap_layout layout = bitmap_layout::by_tile) noexcept
    {
        return details::required_bytes_u64(data_size, page_size, layout);
    }

    // Zero-copy build directly into caller-owned buffer `dst` (returns bytes written, 0 on error)
    static std::size_t build_into(const void* data,
                                  std::size_t size,
                                  void* dst,
                                  std::size_t dst_size,
                                  std::size_t page_size = 4096,
                                  simd_mode mode = simd_mode::auto_select,
                                  bitmap_layout layout = bitmap_layout::by_tile)
    {
        return details::build_into_impl(data, size, dst, dst_size, page_size, false, mode, layout);
    }

    // Zero-copy build into `dst` and bind `out` as a read-only view (zero heap alloc for output)
    static bool build_into(bitmap_gram_view& bv,
                           const void* data,
                           std::size_t size,
                           void* dst,
                           std::size_t dst_size,
                           std::size_t page_size = 4096,
                           simd_mode mode = simd_mode::auto_select,
                           bitmap_layout layout = bitmap_layout::by_tile)
    {
        std::size_t written = build_into(data, size, dst, dst_size, page_size, mode, layout);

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
                           simd_mode mode = simd_mode::auto_select,
                           bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build_into(bv, bytes.data(), bytes.size(), dst, dst_size, page_size, mode, layout);
    }

    static bitmap_buffer build_buffer(const void* data,
                                      std::size_t size,
                                      std::size_t page_size = 4096,
                                      simd_mode mode = simd_mode::auto_select,
                                      bitmap_layout layout = bitmap_layout::by_tile)
    {
        return details::build_buffer_impl(data, size, page_size, mode, layout);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bitmap_buffer build_buffer(const V& range,
                                      std::size_t page_size = 4096,
                                      simd_mode mode = simd_mode::auto_select,
                                      bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build_buffer(bytes.data(), bytes.size(), page_size, mode, layout);
    }

    // Reuses `out`'s existing owned buffer when large enough (zero OS page-fault latency)
    static bool build(bitmap_gram& out,
                      const void* data,
                      std::size_t size,
                      std::size_t page_size = 4096,
                      simd_mode mode = simd_mode::auto_select,
                      bitmap_layout layout = bitmap_layout::by_tile)
    {
        std::size_t reuse_cap = 0;
        auto reuse_buf = bitmap_take_buffer(out, reuse_cap);
        auto buf = details::build_buffer_impl(
            data, size, page_size, mode, layout, std::move(reuse_buf), reuse_cap);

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
                      simd_mode mode = simd_mode::auto_select,
                      bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build(out, bytes.data(), bytes.size(), page_size, mode, layout);
    }

    static bitmap_gram build(const void* data,
                             std::size_t size,
                             std::size_t page_size = 4096,
                             simd_mode mode = simd_mode::auto_select,
                             bitmap_layout layout = bitmap_layout::by_tile)
    {
        bitmap_gram idx{};
        build(idx, data, size, page_size, mode, layout);
        return idx;
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bitmap_gram build(const V& range,
                             std::size_t page_size = 4096,
                             simd_mode mode = simd_mode::auto_select,
                             bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build(bytes.data(), bytes.size(), page_size, mode, layout);
    }

    // Differential in-place sync for fixed-size word_layout buffers (with flag_block_header).
    static bool sync_into(void* dst,
                          std::size_t dst_size,
                          const void* data,
                          std::size_t size,
                          simd_mode mode = simd_mode::auto_select)
    {
        return details::sync_into_impl(dst, dst_size, data, size, mode);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool sync_into(void* dst,
                          std::size_t dst_size,
                          const V& range,
                          simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return sync_into(dst, dst_size, bytes.data(), bytes.size(), mode);
    }

    static bool sync(bitmap_gram& dst,
                     const void* data,
                     std::size_t size,
                     simd_mode mode = simd_mode::auto_select)
    {
        return sync_into(dst.data.get(), dst.size, data, size, mode);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool sync(bitmap_gram& dst,
                     const V& range,
                     simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return sync(dst, bytes.data(), bytes.size(), mode);
    }

    // Exact serialized size (in bytes) for `word_count` bitmap words in the given layout.
    static std::size_t block_bytes(std::size_t word_count,
                                   bitmap_layout layout = bitmap_layout::by_tile) noexcept
    {
        return word_count * details::layout_word_bytes(layout);
    }

    // Starting byte offset of word block `word_begin` within a serialized index file
    // (includes `file_header` and `counts[65536]`).
    static std::uint64_t block_file_offset(std::size_t word_begin,
                                           bitmap_layout layout = bitmap_layout::by_tile) noexcept
    {
        return HEXBITMAP_HEADER_AND_COUNTS +
            static_cast<std::uint64_t>(word_begin) * details::layout_word_bytes(layout);
    }

    // Builds a single block range `[word_begin, word_begin + word_count)` directly into
    // caller-owned memory `dst` for parallel/chunked index construction.
    //   - `by_word` : `word_begin` may be any valid word index; `word_count >= 1`.
    //   - `by_tile` : `word_begin` must be a multiple of 64 (tile_words), and
    //                 `word_count` must equal `min(64, total_words - word_begin)`.
    //   - `scratch` : per-worker reusable scratch buffers (`planes` and, for `by_tile`, `tile`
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
                                   simd_mode mode = simd_mode::auto_select,
                                   bitmap_layout layout = bitmap_layout::by_tile)
    {
        return details::build_block_impl(
            data, size, word_begin, word_count, dst, dst_size,
            scratch, page_size, mode, layout);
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
                                   simd_mode mode = simd_mode::auto_select,
                                   bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build_block(bytes.data(), bytes.size(), word_begin, word_count,
                           dst, dst_size, scratch, page_size, mode, layout);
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
                                         simd_mode mode = simd_mode::auto_select,
                                         bitmap_layout layout = bitmap_layout::by_tile)
    {
        return details::build_block_slice_impl(
            slice_data, slice_size, base_offset, word_count, dst, dst_size,
            scratch, page_size, mode, layout);
    }
};

// Free-function shorthands
inline bitmap_gram build_bitmap(const void* data,
                                std::size_t size,
                                std::size_t page_size = 4096,
                                simd_mode mode = simd_mode::auto_select,
                                bitmap_layout layout = bitmap_layout::by_tile)
{
    return bitmap_compiler::build(data, size, page_size, mode, layout);
}

template <typename V>
    requires details::is_container_buffer_v<V>
inline bitmap_gram build_bitmap(const V& range,
                                std::size_t page_size = 4096,
                                simd_mode mode = simd_mode::auto_select,
                                bitmap_layout layout = bitmap_layout::by_tile)
{
    return bitmap_compiler::build(range, page_size, mode, layout);
}

#endif // __HEX_BITMAP_BUILDER_H__