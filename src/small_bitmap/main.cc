#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include <hex_bitmap_builder.hpp>
#include <hex_bitmap_mmap.hpp>

namespace
{
    using steady_clock = std::chrono::steady_clock;

    double elapsed_ms(steady_clock::time_point a, steady_clock::time_point b)
    {
        return std::chrono::duration<double, std::milli>(b - a).count();
    }
}

int main()
{
    constexpr std::size_t buf_size = 100ULL * 1024ULL * 1024ULL; // 100 MiB

    std::vector<std::uint8_t> buf(buf_size);
    {
        std::mt19937_64 rng(0xC0FFEEULL);
        for (std::size_t i = 0; i < buf_size; i += sizeof(std::uint64_t)) {
            const std::uint64_t v = rng();
            std::memcpy(buf.data() + i, &v, sizeof(v));
        }
    }

    // Bury a 17-byte wildcard pattern across a 4 KiB page boundary near the end
    const std::array<std::uint8_t, 17> needle = {
        0x48, 0x8B, 0x11, 0x22, 0x89, 0x5C, 0x24, 0x33,
        0x57, 0xAA, 0xBB, 0xDD, 0xAC, 0xFF, 0xFF, 0xAF, 0xF1
    };

    const std::size_t hit_pos = buf_size - 8192 - 6;
    std::memcpy(buf.data() + hit_pos, needle.data(), needle.size());

    // Also place an x64 call instruction (E8 rel32 +0x120) for as_relative{} resolution
    const std::array<std::uint8_t, 10> call_seq = {
        0xE8, 0x20, 0x01, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x0A
    };

    const std::size_t call_pos = buf_size - 4096 - 3;
    std::memcpy(buf.data() + call_pos, call_seq.data(), call_seq.size());

    const std::string pat_wildcard = "?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1";
    const std::string pat_call = "E8 ?? ?? ?? ?? 48 85 C0 74 0A";

    // 1. Build offline 4 KiB page index (single-pass radix builder)
    auto t0 = steady_clock::now();
    bitmap_gram bmp = bitmap_compiler::build(buf, 4096);
    auto t1 = steady_clock::now();
    assert(!bitmap_empty(bmp));

    // 2. Save to disk and release RAM copy before zero-copy MapViewOfFile / mmap open
    const auto bmp_path = std::filesystem::temp_directory_path() / "libhit_small_bitmap.hitidx";
    const bool saved = bitmap_save(bmp, bmp_path);
    assert(saved);
    bitmap_close(bmp);

    bitmap_mmap mm{};
    auto to0 = steady_clock::now();
    const bool opened = mmap_open(mm, bmp_path);
    const bitmap_gram_view mapped = bitmap_view(mm.ptr, mm.size);
    auto to1 = steady_clock::now();
    assert(opened && !bitmap_empty(mapped));

    // 3. Search via mapped index & compare with native search_pattern (cold + warm)
    auto tq0 = steady_clock::now();
    const std::uint8_t* hit = search_bitmap(mapped, buf, pat_wildcard);
    auto tq1 = steady_clock::now();
    assert(hit == buf.data() + hit_pos);

    auto tn0 = steady_clock::now();
    const std::uint8_t* native_hit = search_pattern(buf, pat_wildcard);
    auto tn1 = steady_clock::now();
    assert(native_hit == hit);

    constexpr int warm_iters = 1000;
    volatile std::uintptr_t sink = 0;

    for (int i = 0; i < 64; ++i)
        sink = reinterpret_cast<std::uintptr_t>(search_bitmap(mapped, buf, pat_wildcard));

    auto twq0 = steady_clock::now();
    for (int i = 0; i < warm_iters; ++i)
        sink = reinterpret_cast<std::uintptr_t>(search_bitmap(mapped, buf, pat_wildcard));
    auto twq1 = steady_clock::now();

    for (int i = 0; i < 64; ++i)
        sink = reinterpret_cast<std::uintptr_t>(search_pattern(buf, pat_wildcard));

    auto twn0 = steady_clock::now();
    for (int i = 0; i < warm_iters; ++i)
        sink = reinterpret_cast<std::uintptr_t>(search_pattern(buf, pat_wildcard));
    auto twn1 = steady_clock::now();

    // 4. Resolve relative call target directly with as_relative{}
    const std::uint8_t* call_target = search_bitmap(mapped, buf, pat_call, as_relative{});
    assert(call_target == buf.data() + call_pos + 5 + 0x120);

    std::cout << std::fixed
        << "Buffer size    : " << (buf_size / (1024 * 1024)) << " MiB ("
        << bitmap_num_pages(mapped) << " x " << (bitmap_page_size(mapped) / 1024) << " KiB pages)\n"
        << "Index size     : " << std::setprecision(2)
        << (mapped.raw_size / (1024.0 * 1024.0)) << " MiB\n"
        << "Build time     : " << std::setprecision(2) << elapsed_ms(t0, t1) << " ms\n"
        << "mmap open time : " << std::setprecision(3) << elapsed_ms(to0, to1) << " ms\n"
        << "Indexed (cold) : " << std::setprecision(4) << elapsed_ms(tq0, tq1) << " ms\n"
        << "Native  (cold) : " << std::setprecision(4) << elapsed_ms(tn0, tn1) << " ms\n"
        << "Indexed (warm) : " << std::setprecision(4) << (elapsed_ms(twq0, twq1) / warm_iters) << " ms (avg of " << warm_iters << ")\n"
        << "Native  (warm) : " << std::setprecision(4) << (elapsed_ms(twn0, twn1) / warm_iters) << " ms (avg of " << warm_iters << ")\n"
        << "Hit offset     : 0x" << std::hex << (hit - buf.data()) << std::dec << "\n"
        << "Call target RVA: 0x" << std::hex << (call_target - buf.data()) << std::dec << "\n";

    mmap_close(mm);

    std::error_code ec;
    std::filesystem::remove(bmp_path, ec);

    return 0;
}
