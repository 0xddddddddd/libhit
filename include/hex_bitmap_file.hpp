#ifndef __HEX_BITMAP_FILE_H__
#define __HEX_BITMAP_FILE_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
 * Role: FILE I/O ADAPTER (Streaming Disk Build)
 * Decouples all <filesystem> / <fstream> operations from the pure-memory
 * core builder engine in `hex_bitmap_builder.hpp`.
 *
 * Reuses `details::build_index` and `details::dispatch_mode` directly via Sink adapters:
 *   - `file_sink` : streaming output sink (<= 33 MiB RAM for by_tile)
 *
 * Quick start:
 *
 *   #include <hex_bitmap_file.hpp>
 *
 *   bitmap_file::build_to_file(buf, "module.hit", 4096);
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

#include <hex_bitmap_builder.hpp>

namespace details
{
    struct file_sink
    {
        std::ofstream& ofs;  // Destination binary output stream.
        std::uint64_t* buf;  // Staging buffer (65536 uint64_t words = 512 KiB).
        std::size_t    used; // Number of uint64_t words currently buffered in `buf`.

        bool write_header(const details::file_header& hdr)
        {
            ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(details::file_header));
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

        // Transposed strip interface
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

    // Streaming file writer: fixed scratch RAM (<= 33 MiB)
    // regardless of input size (safe on 32-bit x86 for multi-GiB files).
    static inline bool build_to_file_impl(void* data,
                                          std::size_t size,
                                          const std::filesystem::path& path,
                                          std::size_t page_size,
                                          simd_mode mode)
    {
        build_input ctx{};

        if (!build_context_from(data, size, page_size, ctx))
            return false;

        std::uint64_t total_payload = 0;

        if (!compute_total_payload(ctx, total_payload))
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
                return build_index<T>(ctx, total_payload, sink);
            }))
            {
                return false;
            }

            std::vector<block_header> block_headers;
            try_pe_block_headers(data, size, page_size, block_headers);
            if (!block_headers.empty()) {
                ofs.flush();
                std::uint64_t total_words = HEXBITMAP_PAGES_TO_WORDS(ctx.num_pages);
                std::uint64_t summary_bytes = details::summary_byte_size(total_words);
                std::uint64_t meta_end = HEXBITMAP_HEADER_AND_COUNTS + total_payload + summary_bytes;
                std::uint64_t tail_off = HEXBITMAP_ALIGN_UP(meta_end, HEXBITMAP_SECTION_ALIGN);
                std::size_t bh_bytes = block_headers.size() * sizeof(block_header);

                ofs.seekp(static_cast<std::streamoff>(tail_off), std::ios::beg);
                ofs.write(reinterpret_cast<const char*>(block_headers.data()),
                          static_cast<std::streamsize>(bh_bytes));

                details::file_header hdr = make_header(ctx, total_payload, details::default_flags);
                hdr.flags |= details::flag_block_headers;
                hdr.block_headers_offset = tail_off;
                hdr.block_headers_count = static_cast<std::uint64_t>(block_headers.size());

                ofs.seekp(0, std::ios::beg);
                ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(details::file_header));
            }

            ofs.flush();

            return static_cast<bool>(ofs);
        }
        catch (const std::bad_alloc&)
        {

        }
        return false;
    }
} // namespace details

struct bitmap_file
{
    static bool build_to_file(void* data,
                              std::size_t size,
                              const std::filesystem::path& path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select)
    {
        return details::build_to_file_impl(data, size, path, page_size, mode);
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool build_to_file(const V& range,
                              const std::filesystem::path& path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select)
    {
        auto bytes = details::to_byte_range(range);
        return build_to_file(bytes.data(), bytes.size(), path, page_size, mode);
    }
};

#endif // __HEX_BITMAP_FILE_H__
