#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <hex_bitmap_mmap.hpp>
#include <hex_bitmap_utils.hpp>

namespace
{
    void print_rule(char left, char fill, char mid, char right)
    {
        std::putchar(left);
        for (int i = 0; i < 15; ++i)
            std::putchar(fill);
        std::putchar(mid);
        for (int i = 0; i < 53; ++i)
            std::putchar(fill);
        std::printf("%c\n", right);
    }

    void print_row(const char* label, const std::string& value)
    {
        std::printf("| %-13s | %-51s |\n", label, value.c_str());
    }

    void print_time(const char* name, std::uint64_t ns)
    {
        std::printf("|   %-11s | %12llu | %11.3f | %9.3f | %10.6f |\n",
                    name,
                    static_cast<unsigned long long>(ns),
                    ns / 1e3,
                    ns / 1e6,
                    ns / 1e9);
    }

    std::uint64_t elapsed_ns(std::chrono::steady_clock::time_point t0,
                             std::chrono::steady_clock::time_point t1)
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }

    const std::uint8_t* run_query(const bitmap_gram_view& view,
                                  const std::uint8_t* data_begin,
                                  const std::uint8_t* data_end,
                                  const std::vector<std::uint16_t>& pattern)
    {
        return bitmap_is_word_major(view)
            ? search_bitmap<word_layout>(view, data_begin, data_end, pattern)
            : search_bitmap<tile_layout>(view, data_begin, data_end, pattern);
    }
}

int main()
{
    std::filesystem::path data_path = L"D:\\code\\libhit\\data\\chrome.dll";
    std::filesystem::path hit_path = L"D:\\code\\libhit\\data\\chrome.hit";
    std::string_view pattern =
        "48 8B ?? ?? 38 01 00 00 ?? ?? E1 E8 ?? ?? ?? ?? 31 FF E9 ?? ?? ?? ?? 49 8B 4D 00 FF 49 4C";

    std::vector<std::uint16_t> compiled_pattern;
    if (parser_pattern(pattern, compiled_pattern)) {
        std::cerr << "invalid pattern: " << pattern << "\n";
        return 1;
    }

    constexpr std::size_t warmup_iters = 16;
    constexpr std::size_t warm_iters = 1000;

    auto open_t0 = std::chrono::steady_clock::now();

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

    auto open_t1 = std::chrono::steady_clock::now();
    std::uint64_t open_ns = elapsed_ns(open_t0, open_t1);

    const std::uint8_t* data_begin = data_map.ptr;
    const std::uint8_t* data_end = data_map.ptr + data_map.size;

    // 1. Cold query (first pass right after mmap_open)
    auto cold_t0 = std::chrono::steady_clock::now();
    const std::uint8_t* cold_hit = run_query(view, data_begin, data_end, compiled_pattern);
    auto cold_t1 = std::chrono::steady_clock::now();
    std::uint64_t cold_ns = elapsed_ns(cold_t0, cold_t1);

    // 2. Warmup + hot query statistics
    volatile std::uintptr_t sink = 0;
    for (std::size_t i = 0; i < warmup_iters; ++i)
        sink = reinterpret_cast<std::uintptr_t>(run_query(view, data_begin, data_end, compiled_pattern));

    std::uint64_t warm_total_ns = 0;
    std::uint64_t warm_min_ns = (std::numeric_limits<std::uint64_t>::max)();
    std::uint64_t warm_max_ns = 0;
    std::size_t warm_pass = 0;

    for (std::size_t i = 0; i < warm_iters; ++i)
    {
        auto t0 = std::chrono::steady_clock::now();
        const std::uint8_t* hit = run_query(view, data_begin, data_end, compiled_pattern);
        auto t1 = std::chrono::steady_clock::now();

        std::uint64_t dt = elapsed_ns(t0, t1);
        warm_total_ns += dt;
        warm_min_ns = std::min(warm_min_ns, dt);
        warm_max_ns = std::max(warm_max_ns, dt);

        if (hit != data_end && hit == cold_hit)
            ++warm_pass;
        sink = reinterpret_cast<std::uintptr_t>(hit);
    }
    (void)sink;

    bool found = (cold_hit != data_end);
    std::size_t hit_offset = found ? static_cast<std::size_t>(cold_hit - data_begin) : 0;
    double data_mib = static_cast<double>(data_map.size) / (1024.0 * 1024.0);
    double index_mib = static_cast<double>(hit_map.size) / (1024.0 * 1024.0);
    std::uint64_t warm_avg_ns = warm_iters ? (warm_total_ns / warm_iters) : 0;
    std::uint64_t query_total_ns = cold_ns + warm_total_ns;
    std::uint64_t all_total_ns = open_ns + query_total_ns;
    double cold_sec = cold_ns / 1e9;
    double warm_total_mib = data_mib * static_cast<double>(warm_iters);
    double warm_total_sec = warm_total_ns / 1e9;

    std::printf("\n");
    print_rule('+', '-', '-', '+');
    std::printf("| %-67s |\n", "               libhit Bitmap File Find Summary");
    print_rule('+', '-', '+', '+');
    print_row("Layout", bitmap_is_word_major(view) ? "by_word" : "by_tile");
    print_row("Page Size", std::format("{} B", bitmap_page_size(view)));
    print_row("Data Size", std::format("{} B ({:.2f} MiB)", data_map.size, data_mib));
    print_row("Index Size", std::format("{} B ({:.2f} MiB)", hit_map.size, index_mib));
    print_row("Pattern", std::string(pattern));
    print_row("Result", found
        ? std::format("FOUND at 0x{:X} ({})", hit_offset, hit_offset)
        : std::string("NOT FOUND"));
    print_row("Warm Iters", std::format("{} (pass: {}/{})", warm_iters, warm_pass, warm_iters));

    print_rule('+', '-', '+', '+');
    std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Cold Query", "ns", "us", "ms", "s");
    print_time("cold", cold_ns);

    print_rule('+', '-', '+', '+');
    std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Warm Query", "ns", "us", "ms", "s");
    print_time("total", warm_total_ns);
    print_time("avg", warm_avg_ns);
    print_time("min", warm_min_ns == (std::numeric_limits<std::uint64_t>::max)() ? 0 : warm_min_ns);
    print_time("max", warm_max_ns);

    print_rule('+', '-', '+', '+');
    std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Total Query", "ns", "us", "ms", "s");
    print_time("mmap open", open_ns);
    print_time("query total", query_total_ns);
    print_time("total", all_total_ns);

    print_rule('+', '-', '+', '+');
    print_row("Throughput", std::format("cold: {:.2f} MiB in {:.3f} s ({:.2f} MiB/s)",
                                        data_mib, cold_sec,
                                        cold_sec > 0.0 ? data_mib / cold_sec : 0.0));
    print_row("", std::format("warm: {:.2f} MiB in {:.3f} s ({:.2f} MiB/s)",
                              warm_total_mib, warm_total_sec,
                              warm_total_sec > 0.0 ? warm_total_mib / warm_total_sec : 0.0));

    bool ok = found && (warm_pass == warm_iters);
    print_rule('+', '-', '+', '+');
    print_row("Status", ok ? "PASS" : "FAIL");
    print_rule('+', '-', '+', '+');

    mmap_close(hit_map);
    mmap_close(data_map);
    return ok ? 0 : 1;
}
