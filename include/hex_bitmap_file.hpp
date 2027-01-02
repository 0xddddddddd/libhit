#ifndef __HEX_BITMAP_FILE_H__
#define __HEX_BITMAP_FILE_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
 * Role: FILE I/O ADAPTER (Streaming Disk Build & Differential File Sync)
 * Decouples all <filesystem> / <fstream> operations from the pure-memory
 * core builder/sync engine in `hex_bitmap_builder.hpp`.
 *
 * Reuses `details::build_index`, `details::run_word_blocks_from`, and
 * `details::dispatch_mode` directly via Sink / Source adapters:
 *   - `file_sink`        : streaming output sink (1 MiB RAM for by_word, <= 33 MiB for by_tile)
 *   - `file_word_source` : single-word (+1 cross-page byte) streaming input reader
 *   - `sync_file_sink`   : differential in-place / append / truncate updater for word_layout files
 *
 * Quick start:
 *
 *   #include <hex_bitmap_file.hpp>
 *
 *   bitmap_file::build_to_file(buf, "module.hit", 4096, simd_mode::auto_select, bitmap_layout::by_word);
 *   bitmap_file::sync_file("module.hit", "module.bin");
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>

#include "hex_bitmap_builder.hpp"

namespace details
{
    struct file_sink
    {
        std::ofstream& ofs;  // Destination binary output stream.
        std::uint64_t* buf;  // Staging buffer (65536 uint64_t words = 512 KiB).
        std::size_t    used; // Number of uint64_t words currently buffered in `buf`.

        bool write_header(const details::file_header& hdr)
        {
            ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
            ofs.seekp(static_cast<std::streamoff>(hdr.payload_offset), std::ios::beg);
            return static_cast<bool>(ofs);
        }

        bool write_counts(const std::uint32_t* counts)
        {
            ofs.seekp(static_cast<std::streamoff>(HEXBITMAP_DIRECTORY_OFFSET), std::ios::beg);
            ofs.write(reinterpret_cast<const char*>(counts), static_cast<std::streamsize>(counts_bytes));
            return static_cast<bool>(ofs);
        }

        bool write_summary(const std::uint64_t* summary, std::size_t summary_bytes)
        {
            if (summary_bytes == 0)
                return true;
            ofs.write(reinterpret_cast<const char*>(summary), static_cast<std::streamsize>(summary_bytes));
            return static_cast<bool>(ofs);
        }

        bool flush_buf()
        {
            if (used == 0)
                return true;

            ofs.write(reinterpret_cast<const char*>(buf),
                      static_cast<std::streamsize>(used * sizeof(std::uint64_t)));
            used = 0;
            return static_cast<bool>(ofs);
        }

        // Direct stripe interface (layout_word_major with per-word block header)
        std::uint64_t* acquire_word_payload(const details::word_block_header& bh)
        {
            ofs.write(reinterpret_cast<const char*>(&bh), sizeof(bh));
            return buf;
        }
        bool use_nt_stream() const noexcept { return false; }
        bool commit_word_with_header()
        {
            constexpr std::streamsize kStripeBytes =
                static_cast<std::streamsize>(details::word_payload_bytes);
            if (!ofs)
                return false;
            ofs.write(reinterpret_cast<const char*>(buf), kStripeBytes);
            return static_cast<bool>(ofs);
        }

        // Shared run_word_blocks hooks (build path: zero-overhead skip_word)
        bool begin(const build_input& ctx, std::uint64_t total_payload,
                   std::uint32_t flags, std::uint32_t* counts)
        {
            if (!write_header(make_header(ctx, total_payload, flags)))
                return false;
            std::memset(counts, 0, counts_bytes);
            return true;
        }
        static constexpr bool skip_word(std::size_t, const details::word_block_header&) noexcept { return false; }
        template <typename T>
        bool emit_word(std::size_t, const details::word_block_header& bh,
                       const std::uint8_t* planes, std::uint32_t* counts, bool nt)
        {
            accumulate_counts_planes(planes, counts);
            stream_store_traits<T>::pack_to_u64(planes, acquire_word_payload(bh), nt);
            return commit_word_with_header();
        }
        bool finish(const build_input&, std::uint64_t, std::uint32_t, std::uint32_t* counts)
        {
            return write_counts(counts);
        }

        // Transposed strip interface (layout_tile_major)
        template <typename T>
        bool write_strip(const std::uint64_t* src, std::size_t count_u64)
        {
            if (used + count_u64 > buckets) {
                if (!flush_buf())
                    return false;
            }

            std::memcpy(buf + used, src, count_u64 * sizeof(std::uint64_t));
            used += count_u64;
            return true;
        }

        template <typename T>
        bool flush_tile()
        {
            return flush_buf();
        }
    };

    struct file_word_source
    {
        std::ifstream&                  ifs;
        const build_input&              ctx;
        std::unique_ptr<std::uint8_t[]> buf;

        bool load(std::size_t fp, build_input& wctx, std::size_t& local_fp, std::uint64_t& data_offset)
        {
            const std::size_t pc = std::min<std::size_t>(64, ctx.num_pages - fp);
            const std::uint64_t beg = HEXBITMAP_PAGES_TO_BYTES(fp, ctx.page_shift);
            const std::size_t raw_len = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_BYTES(pc, ctx.page_shift));
            const std::size_t rlen = static_cast<std::size_t>(
                std::min<std::uint64_t>(raw_len + 1, static_cast<std::uint64_t>(ctx.size) - beg));

            ifs.clear();
            ifs.seekg(static_cast<std::streamoff>(beg), std::ios::beg);
            if (!ifs.read(reinterpret_cast<char*>(buf.get()), static_cast<std::streamsize>(rlen)))
                return false;

            wctx = { buf.get(), rlen, ctx.page_shift, ctx.page_size, pc, 1 };
            local_fp = 0;
            data_offset = beg;
            return true;
        }
    };

    // Differential sync sink for on-disk word-major index files
    // (supports in-place edits, middle inserts/deletes, tail appends, and truncation).
    struct sync_file_sink
    {
        std::fstream&               fs;
        const details::file_header& old_hdr;
        std::size_t                 old_words;
        std::size_t                 new_words;
        bool                        size_changed;
        std::uint64_t*              old_w;
        std::uint64_t*              new_w;
        bool                        counts_changed = false;

        bool read_at(std::uint64_t off, void* dst, std::size_t n)
        {
            fs.clear();
            fs.seekg(static_cast<std::streamoff>(off), std::ios::beg);
            return static_cast<bool>(fs.read(static_cast<char*>(dst), static_cast<std::streamsize>(n)));
        }

        bool write_at(std::uint64_t off, const void* src, std::size_t n)
        {
            fs.clear();
            fs.seekp(static_cast<std::streamoff>(off), std::ios::beg);
            return static_cast<bool>(fs.write(static_cast<const char*>(src), static_cast<std::streamsize>(n)));
        }

        std::uint64_t block_off(std::size_t w) const noexcept
        {
            return HEXBITMAP_WORD_BLOCK_OFFSET(old_hdr.payload_offset, w);
        }

        bool use_nt_stream() const noexcept { return false; }

        bool begin(const build_input&, std::uint64_t, std::uint32_t, std::uint32_t* counts)
        {
            return read_at(old_hdr.directory_offset, counts, counts_bytes);
        }

        bool skip_word(std::size_t w, const details::word_block_header& bh)
        {
            if (w >= old_words || (size_changed && w == old_words - 1))
                return false;
            details::word_block_header old_bh{};
            return read_at(block_off(w), &old_bh, sizeof(old_bh)) &&
                old_bh.hash == bh.hash &&
                old_bh.data_size == bh.data_size &&
                old_bh.page_count == bh.page_count;
        }

        template <typename T>
        bool emit_word(std::size_t w, const details::word_block_header& bh,
                       const std::uint8_t* planes, std::uint32_t* counts, bool)
        {
            pack_8_bytes_loop<T, store_cached>(planes, new_w);
            if (w < old_words) {
                if (!read_at(block_off(w) + details::word_header_bytes, old_w, details::word_payload_bytes))
                    return false;
                counts_changed |= apply_counts_delta(counts, old_w, new_w);
            } else {
                accumulate_counts_planes(planes, counts);
                counts_changed = true;
            }
            return write_at(block_off(w), &bh, sizeof(bh)) &&
                write_at(block_off(w) + details::word_header_bytes, new_w, details::word_payload_bytes);
        }

        bool finish(const build_input& ctx, std::uint64_t total_payload,
                    std::uint32_t flags, std::uint32_t* counts)
        {
            for (std::size_t w = new_words; w < old_words; ++w) {
                if (!read_at(block_off(w) + details::word_header_bytes, old_w, details::word_payload_bytes))
                    return false;
                counts_changed |= apply_counts_delta(counts, old_w, nullptr);
            }
            if (counts_changed && !write_at(old_hdr.directory_offset, counts, counts_bytes))
                return false;
            if (size_changed) {
                const auto new_hdr = make_header(ctx, total_payload, flags);
                return write_at(0, &new_hdr, sizeof(new_hdr));
            }
            return true;
        }
    };

    // Streaming file writer: fixed scratch RAM (1 MiB for word_layout, <= 33 MiB for
    // tile_layout) regardless of input size (safe on 32-bit x86 for multi-GiB files).
    static inline bool build_to_file_impl(const void* data,
                                          std::size_t size,
                                          const std::filesystem::path& path,
                                          std::size_t page_size,
                                          simd_mode mode,
                                          bitmap_layout layout)
    {
        build_input ctx{};

        if (!build_context_from(data, size, page_size, ctx))
            return false;

        std::uint64_t total_payload = 0;

        if (!compute_total_payload(ctx, total_payload, layout))
            return false;

        try
        {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);

            if (!ofs)
                return false;

            auto word_buf = std::make_unique_for_overwrite<std::uint64_t[]>(buckets);

            file_sink sink{ ofs, word_buf.get(), 0 };

            if (!dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return build_index<T>(ctx, total_payload, layout, sink);
            }))
            {
                return false;
            }

            ofs.flush();

            return static_cast<bool>(ofs);
        }
        catch (const std::bad_alloc&)
        {

        }
        return false;
    }

    template <typename MakeSrc>
    static inline bool sync_file_with_source(const std::filesystem::path& path,
                                             std::size_t size,
                                             simd_mode mode,
                                             MakeSrc&& make_src)
    {
        try
        {
            std::fstream fs(path, std::ios::binary | std::ios::in | std::ios::out);
            details::file_header hdr{};

            if (!fs || !fs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)) ||
                !details::valid_header(hdr) ||
                !(hdr.flags & details::flag_word_major) ||
                !(hdr.flags & details::flag_block_header))
                return false;

            build_input ctx{};
            std::uint64_t new_payload = 0;

            if (!build_context_meta(size, HEXBITMAP_PAGE_SIZE(hdr.page_shift), ctx) ||
                !compute_total_payload(ctx, new_payload, bitmap_layout::by_word))
                return false;

            auto src = make_src(ctx);
            const std::size_t old_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(hdr.num_pages));
            const std::size_t new_words = static_cast<std::size_t>(HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages));
            const bool size_changed = (static_cast<std::uint64_t>(size) != hdr.data_size);

            sync_file_sink sink{
                fs, hdr, old_words, new_words, size_changed,
                thread_scratch_word(0), thread_scratch_word(1)
            };

            const bool ok = dispatch_mode(mode, [&]<typename T>(std::type_identity<T>)
            {
                return run_word_blocks_from<T>(ctx, new_payload, hdr.flags, sink, src);
            });

            if (!ok)
                return false;

            fs.flush();
            const bool flushed = static_cast<bool>(fs);
            fs.close();

            if (flushed && new_words < old_words) {
                std::error_code ec;
                std::filesystem::resize_file(path, hdr.payload_offset + new_payload, ec);
                return !ec;
            }

            return flushed;
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
    }

    static inline bool sync_to_file_impl(const void* data,
                                         std::size_t size,
                                         const std::filesystem::path& path,
                                         simd_mode mode)
    {
        if (!data)
            return false;

        return sync_file_with_source(path, size, mode, [data](build_input& ctx) {
            ctx.bytes = static_cast<const std::uint8_t*>(data);
            return mem_word_source{ ctx };
        });
    }

    static inline bool sync_file_impl(const std::filesystem::path& bitmap_path,
                                      const std::filesystem::path& target_path,
                                      simd_mode mode)
    {
        try
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(target_path, ec) || ec)
                return false;

            const auto fsize = std::filesystem::file_size(target_path, ec);
            if (ec || fsize < 2 ||
                fsize > static_cast<std::uintmax_t>((std::numeric_limits<std::size_t>::max)()) ||
                fsize > static_cast<std::uintmax_t>((std::numeric_limits<std::streamoff>::max)()))
                return false;

            std::ifstream data_fs(target_path, std::ios::binary);
            if (!data_fs)
                return false;

            return sync_file_with_source(bitmap_path, static_cast<std::size_t>(fsize), mode, [&data_fs](const build_input& ctx) {
                const std::size_t max_word_bytes = HEXBITMAP_WORD_BYTES(ctx.page_shift);
                return file_word_source{
                    data_fs, ctx, std::make_unique_for_overwrite<std::uint8_t[]>(max_word_bytes + 1)
                };
            });
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
    }
} // namespace details

struct bitmap_file
{
    static bool build_to_file(const void* data,
                              std::size_t size,
                              const std::filesystem::path& path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select,
                              bitmap_layout layout = bitmap_layout::by_tile)
    {
        return details::build_to_file_impl(data, size, path, page_size, mode, layout);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool build_to_file(const V& range,
                              const std::filesystem::path& path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select,
                              bitmap_layout layout = bitmap_layout::by_tile)
    {
        auto bytes = details::to_byte_range(range);
        return build_to_file(bytes.data(), bytes.size(), path, page_size, mode, layout);
    }

    // Differential on-disk sync for word_layout files (with flag_block_header).
    // Handles unchanged, in-place edits, middle inserts/deletes, tail appends, and truncation.
    static bool sync_to_file(const void* data,
                             std::size_t size,
                             const std::filesystem::path& path,
                             simd_mode mode = simd_mode::auto_select)
    {
        return details::sync_to_file_impl(data, size, path, mode);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool sync_to_file(const V& range,
                             const std::filesystem::path& path,
                             simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return sync_to_file(bytes.data(), bytes.size(), path, mode);
    }

    // Differential on-disk sync updating `bitmap_path` (.hit) against `target_path`
    // in single-word chunks (<= 4 MiB + 1 B RAM; zero mmap / full-file allocation).
    static bool sync_file(const std::filesystem::path& bitmap_path,
                          const std::filesystem::path& target_path,
                          simd_mode mode = simd_mode::auto_select)
    {
        return details::sync_file_impl(bitmap_path, target_path, mode);
    }
};

#endif // __HEX_BITMAP_FILE_H__
