#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string_view>

#include <hex_bitmap_mmap.hpp>
#include <hex_bitmap_utils.hpp>

int main()
{
    std::filesystem::path data_path = L"D:\\code\\libhit\\data\\target.bin";
    std::filesystem::path hit_path = L"D:\\code\\libhit\\data\\target.hit";
    std::string_view pattern =
        "24 C7 ?? 6F B4 BF ?? 9E 59 54 86";

    bitmap_mmap data_map{};
    if (!mmap_open(data_map, data_path)) {
        std::cerr << "failed to mmap data file: " << data_path.string() << "\n";
        return 1;
    }

    bitmap_mmap hit_map{};
    if (!mmap_open(hit_map, hit_path)) {
        std::cerr << "failed to mmap index file: " << hit_path.string() << "\n";
        mmap_close(data_map);
        return 1;
    }

    bitmap_gram_view view = bitmap_view(hit_map.ptr, hit_map.size);
    if (bitmap_empty(view)) {
        std::cerr << "invalid or incompatible bitmap index: " << hit_path.string() << "\n";
        mmap_close(hit_map);
        mmap_close(data_map);
        return 1;
    }

    const std::uint8_t* data_begin = data_map.ptr;
    const std::uint8_t* data_end = data_map.ptr + data_map.size;

    auto start_time = std::chrono::steady_clock::now();
    const std::uint8_t* hit = bitmap_is_word_major(view)
        ? search_bitmap<word_layout>(view, data_begin, data_end, pattern)
        : search_bitmap<tile_layout>(view, data_begin, data_end, pattern);
    auto end_time = std::chrono::steady_clock::now();

    double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    double elapsed_us = std::chrono::duration<double, std::micro>(end_time - start_time).count();

    std::cout << "layout   : " << (bitmap_is_word_major(view) ? "by_word" : "by_tile") << "\n";
    std::cout << "page     : " << bitmap_page_size(view) << " B\n";
    std::cout << "data     : " << data_map.size << " B\n";
    std::cout << "index    : " << hit_map.size << " B\n";
    std::cout << std::fixed << std::setprecision(3)
              << "query    : " << elapsed_ms << " ms (" << elapsed_us << " us)\n";

    if (hit == data_end) {
        std::cout << "result   : NOT FOUND\n";
        mmap_close(hit_map);
        mmap_close(data_map);
        return 1;
    }

    std::size_t hit_offset = static_cast<std::size_t>(hit - data_begin);
    std::cout << "result   : FOUND at 0x" << std::hex << std::uppercase << hit_offset
              << std::dec << " (" << hit_offset << ")\n";

    mmap_close(hit_map);
    mmap_close(data_map);
    return 0;
}
