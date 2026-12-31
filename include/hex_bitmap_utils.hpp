#ifndef __HEX_BITMAP_UTILS_H__
#define __HEX_BITMAP_UTILS_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
 * View inspection, buffer ownership, and file I/O helpers
 * for bitmap_gram_view and bitmap_gram (decoupled from the core query engine).
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <utility>

#include "hex_bitmap.hpp"

inline bool bitmap_empty(const bitmap_gram_view& bitmap) noexcept
{
    return bitmap.raw_base == nullptr;
}

inline bool bitmap_is_dense(const bitmap_gram_view& bitmap) noexcept
{
    return (bitmap.flags & details::flag_dense_bitmap) != 0u;
}

inline bool bitmap_is_tile_major(const bitmap_gram_view& bitmap) noexcept
{
    return (bitmap.flags & details::flag_tile_major) != 0u;
}

inline bool bitmap_is_word_major(const bitmap_gram_view& bitmap) noexcept
{
    return (bitmap.flags & details::flag_word_major) != 0u;
}

inline bitmap_layout bitmap_layout_of(const bitmap_gram_view& bitmap) noexcept
{
    return bitmap_is_tile_major(bitmap) ? bitmap_layout::by_tile : bitmap_layout::by_word;
}

inline const std::uint8_t* bitmap_raw_data(const bitmap_gram_view& bitmap) noexcept
{
    return bitmap.raw_base;
}

inline std::size_t bitmap_bytes(const bitmap_gram_view& bitmap) noexcept
{
    return bitmap.raw_size;
}

inline std::size_t bitmap_data_size(const bitmap_gram_view& bitmap) noexcept
{
    return static_cast<std::size_t>(bitmap.data_size);
}

inline std::size_t bitmap_page_size(const bitmap_gram_view& bitmap) noexcept
{
    return bitmap.page_shift ? (std::size_t{ 1 } << bitmap.page_shift) : 0;
}

inline std::size_t bitmap_num_pages(const bitmap_gram_view& bitmap) noexcept
{
    return static_cast<std::size_t>(bitmap.num_pages);
}

inline bool bitmap_empty(const bitmap_gram& bmp) noexcept
{
    return !bmp.data || bmp.size == 0;
}

inline void bitmap_close(bitmap_gram& bmp) noexcept
{
    bmp.data.reset();
    bmp.size = 0;
    bmp.cap = 0;
}

inline bitmap_gram bitmap_move(bitmap_gram& src) noexcept
{
    bitmap_gram dst{};
    dst.data = std::move(src.data);
    dst.size = std::exchange(src.size, 0);
    dst.cap = std::exchange(src.cap, 0);
    return dst;
}

inline bitmap_gram_view bitmap_view(const void* data, std::size_t size) noexcept
{
    bitmap_gram_view v{};
    details::bind_index_view(static_cast<const std::uint8_t*>(data), size, v);
    return v;
}

inline bitmap_gram_view bitmap_view(const bitmap_gram& bmp) noexcept
{
    return bitmap_view(bmp.data.get(), bmp.size);
}

inline bool bitmap_adopt(bitmap_gram& bmp, std::unique_ptr<std::uint8_t[]> data,
                        std::size_t size, std::size_t capacity = 0) noexcept
{
    bitmap_close(bmp);
    bitmap_gram_view check{};
    if (!data || !details::bind_index_view(data.get(), size, check))
        return false;
    bmp.data = std::move(data);
    bmp.size = size;
    bmp.cap = (capacity >= size) ? capacity : size;
    return true;
}

inline bool bitmap_reserve(bitmap_gram& bmp, std::size_t bytes)
{
    if (bytes <= bmp.cap)
        return true;
    bitmap_close(bmp);
    auto buf = std::make_unique_for_overwrite<std::uint8_t[]>(bytes);
    std::memset(buf.get(), 0, bytes);
    bmp.data = std::move(buf);
    bmp.size = 0;
    bmp.cap = bytes;
    return true;
}

inline std::unique_ptr<std::uint8_t[]> bitmap_take_buffer(bitmap_gram& bmp,
                                                         std::size_t& cap_out) noexcept
{
    auto buf = std::move(bmp.data);
    cap_out = std::exchange(bmp.cap, 0);
    bmp.size = 0;
    return buf;
}

inline bool bitmap_save(const bitmap_gram& bmp, const std::filesystem::path& path)
{
    if (!bmp.data || bmp.size == 0)
        return false;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs)
        return false;

    // Stream out in 64 MiB chunks to avoid platform write() limits on multi-GiB indexes.
    constexpr std::size_t kWriteChunk = 64ULL * 1024ULL * 1024ULL;
    for (std::size_t off = 0; off < bmp.size;) {
        std::size_t n = std::min(kWriteChunk, bmp.size - off);
        ofs.write(reinterpret_cast<const char*>(bmp.data.get() + off),
                  static_cast<std::streamsize>(n));
        if (!ofs)
            return false;
        off += n;
    }
    ofs.flush();
    return static_cast<bool>(ofs);
}

inline bool bitmap_load(bitmap_gram& bmp, const std::filesystem::path& path)
{
    bitmap_close(bmp);
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs)
        return false;

    auto end_pos = ifs.tellg();
    if (end_pos < static_cast<std::streamoff>(sizeof(details::file_header)))
        return false;

    std::size_t fsize = static_cast<std::size_t>(end_pos);
    ifs.seekg(0, std::ios::beg);
    bmp.data = std::make_unique_for_overwrite<std::uint8_t[]>(fsize);
    bmp.cap = fsize;

    // Stream in 64 MiB chunks to avoid platform read() limits on multi-GiB indexes.
    constexpr std::size_t kReadChunk = 64ULL * 1024ULL * 1024ULL;
    for (std::size_t off = 0; off < fsize;) {
        std::size_t n = std::min(kReadChunk, fsize - off);
        ifs.read(reinterpret_cast<char*>(bmp.data.get() + off),
                 static_cast<std::streamsize>(n));
        if (!ifs) {
            bitmap_close(bmp);
            return false;
        }
        off += n;
    }
    bitmap_gram_view check{};
    if (!details::bind_index_view(bmp.data.get(), fsize, check)) {
        bitmap_close(bmp);
        return false;
    }
    bmp.size = fsize;
    return true;
}

#endif /* __HEX_BITMAP_UTILS_H__ */