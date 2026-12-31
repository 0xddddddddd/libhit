#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <hex_bitmap_builder.hpp>

namespace
{
    constexpr std::array<std::size_t, 7> kPageSizes = {
        1024, 2048, 4096, 8192, 16384, 32768, 65536
    };

    void print_rule(char left, char fill, char mid, char right)
    {
        std::putchar(left);
        for (int i = 0; i < 15; ++i) std::putchar(fill);
        std::putchar(mid);
        for (int i = 0; i < 53; ++i) std::putchar(fill);
        std::printf("%c\n", right);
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

    std::size_t random_range(std::mt19937_64& gen, std::size_t min_val, std::size_t max_val)
    {
        std::uniform_int_distribution<std::size_t> dist(min_val, max_val);
        return dist(gen);
    }

    void fill_random_buffer(std::mt19937_64& gen, std::vector<std::uint8_t>& buf, std::size_t size)
    {
        buf.resize(size);
        std::size_t i = 0;
        for (; i + sizeof(std::uint64_t) <= size; i += sizeof(std::uint64_t)) {
            const std::uint64_t v = gen();
            std::memcpy(buf.data() + i, &v, sizeof(v));
        }
        if (i < size) {
            const std::uint64_t v = gen();
            std::memcpy(buf.data() + i, &v, size - i);
        }
    }

    std::size_t make_pattern(std::mt19937_64& gen,
                             const std::uint8_t* needle,
                             std::size_t len,
                             std::string& pattern,
                             std::size_t wildcard_percent = 25)
    {
        static constexpr std::string_view kHexUpper = "0123456789ABCDEF";
        std::uniform_int_distribution<std::size_t> percent(0, 99);
        std::uniform_int_distribution<std::size_t> kind(0, 2);

        pattern.clear();
        pattern.reserve(len * 3);

        std::size_t anchors = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const std::uint8_t v = needle[i];
            const char hi = kHexUpper[v >> 4];
            const char lo = kHexUpper[v & 0x0F];

            if (percent(gen) >= wildcard_percent) {
                pattern += hi;
                pattern += lo;
                pattern += ' ';
                ++anchors;
                continue;
            }

            switch (kind(gen)) {
                case 0:  pattern += '?'; pattern += lo;  break;
                case 1:  pattern += hi;  pattern += '?'; break;
                default: pattern += '?'; pattern += '?'; break;
            }
            pattern += ' ';
        }

        // hex_match.hpp and hex_bitmap.hpp require at least two exact-byte anchors.
        if (anchors < 2 && len >= 2) {
            pattern.clear();
            for (std::size_t i = 0; i < len; ++i) {
                const std::uint8_t v = needle[i];
                pattern += kHexUpper[v >> 4];
                pattern += kHexUpper[v & 0x0F];
                pattern += ' ';
            }
            anchors = len;
        }
        return anchors;
    }

    std::uint64_t elapsed_ns(std::chrono::steady_clock::time_point t0,
                             std::chrono::steady_clock::time_point t1)
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }

    template <typename Layout>
    bool verify_layout(std::size_t idx,
                       const char* label,
                       const bitmap_gram_view& view,
                       const std::vector<std::uint8_t>& buf,
                       const std::string& pattern,
                       std::size_t page_size,
                       std::size_t expected_off,
                       std::uint64_t& time_total,
                       std::uint64_t& time_min,
                       std::uint64_t& time_max,
                       std::size_t& fail_search,
                       std::size_t& fail_offset)
    {
        void* result = nullptr;
        const auto t0 = std::chrono::steady_clock::now();
        const bool failed = search_bitmap<Layout>(view, buf, pattern,
                                                  1, 0, 0, match_address, result,
                                                  details::filter_default{},
                                                  simd_mode::auto_select);
        const auto t1 = std::chrono::steady_clock::now();

        const std::uint64_t dt = elapsed_ns(t0, t1);
        time_total += dt;
        time_min = std::min(time_min, dt);
        time_max = std::max(time_max, dt);

        if (failed) {
            std::printf("[%4zu] FAIL(%s search) : page=%-5zu size=%-7zu expect=%-6zu pat=%s\n",
                        idx, label, page_size, buf.size(), expected_off, pattern.c_str());
            ++fail_search;
            return false;
        }

        const std::size_t got = static_cast<std::size_t>(
            static_cast<const std::uint8_t*>(result) - buf.data());
        if (got != expected_off) {
            std::printf("[%4zu] FAIL(%s offset) : page=%-5zu size=%-7zu got=%-6zu expect=%-6zu pat=%s\n",
                        idx, label, page_size, buf.size(), got, expected_off, pattern.c_str());
            ++fail_offset;
            return false;
        }
        return true;
    }
} // namespace

int main(int argc, char** argv)
{
    std::size_t total = 10000;
    if (argc >= 2) {
        const unsigned long long parsed = std::strtoull(argv[1], nullptr, 10);
        if (parsed > 0)
            total = static_cast<std::size_t>(parsed);
    }

    std::uint64_t seed = std::random_device{}();
    if (argc >= 3) {
        seed = static_cast<std::uint64_t>(std::strtoull(argv[2], nullptr, 10));
    }

    std::mt19937_64 gen(seed);

    std::vector<std::uint8_t> buf;
    std::string pattern;
    bitmap_gram tile_idx{};
    bitmap_gram word_idx{};

    std::size_t ok = 0;
    std::size_t fail_build = 0;
    std::size_t fail_ref = 0;
    std::size_t fail_tile_search = 0, fail_tile_offset = 0;
    std::size_t fail_word_search = 0, fail_word_offset = 0;

    std::uint64_t bytes_total = 0;
    std::uint64_t build_tile_ns = 0, build_word_ns = 0;
    std::uint64_t tile_total_ns = 0, tile_min_ns = UINT64_MAX, tile_max_ns = 0;
    std::uint64_t word_total_ns = 0, word_min_ns = UINT64_MAX, word_max_ns = 0;

    for (std::size_t i = 0; i < total; ++i) {
        const std::size_t page_size = kPageSizes[random_range(gen, 0, kPageSizes.size() - 1)];

        // Mix small buffers and multi-page/multi-word buffers.
        const std::size_t buf_size = (i % 10 == 0)
            ? random_range(gen, 64, 4096)
            : random_range(gen, 32 * 1024, 1024 * 1024);

        fill_random_buffer(gen, buf, buf_size);

        const std::size_t len = random_range(
            gen,
            std::min<std::size_t>(10, buf_size),
            std::min<std::size_t>(100, buf_size));

        std::size_t offset = random_range(gen, 0, buf_size - len);
        // Periodically force the needle to straddle a page boundary.
        if ((i % 4 == 0) && buf_size > page_size && len >= 2) {
            const std::size_t max_page = (buf_size - 1) / page_size;
            if (max_page >= 1) {
                const std::size_t boundary = random_range(gen, 1, max_page) * page_size;
                const std::size_t back = random_range(gen, 1, len - 1);
                if (boundary >= back && (boundary - back) + len <= buf_size)
                    offset = boundary - back;
            }
        }

        make_pattern(gen, buf.data() + offset, len, pattern);

        // Ground truth from hex_match.hpp (handles any earlier wildcard hit).
        void* ref_ptr = nullptr;
        if (search_pattern(buf, pattern, 1, 0, 0, match_address, ref_ptr,
                           details::filter_default{}, simd_mode::auto_select)) {
            std::printf("[%4zu] FAIL(ref search) : page=%-5zu size=%-7zu offset=%-6zu pat=%s\n",
                        i, page_size, buf_size, offset, pattern.c_str());
            ++fail_ref;
            continue;
        }
        const std::size_t expected_off = static_cast<std::size_t>(
            static_cast<const std::uint8_t*>(ref_ptr) - buf.data());

        // Build tile_layout and word_layout indexes (reusing buffers across runs).
        const auto bt0 = std::chrono::steady_clock::now();
        const bool tile_built = bitmap_compiler::build(
            tile_idx, buf, page_size, simd_mode::auto_select, bitmap_layout::by_tile);
        const auto bt1 = std::chrono::steady_clock::now();
        build_tile_ns += elapsed_ns(bt0, bt1);

        const auto bw0 = std::chrono::steady_clock::now();
        const bool word_built = bitmap_compiler::build(
            word_idx, buf, page_size, simd_mode::auto_select, bitmap_layout::by_word);
        const auto bw1 = std::chrono::steady_clock::now();
        build_word_ns += elapsed_ns(bw0, bw1);

        const bitmap_gram_view tile_view = bitmap_view(tile_idx);
        const bitmap_gram_view word_view = bitmap_view(word_idx);
        if (!tile_built || !word_built || bitmap_empty(tile_view) || bitmap_empty(word_view)) {
            std::printf("[%4zu] FAIL(build) : page=%-5zu size=%-7zu\n",
                        i, page_size, buf_size);
            ++fail_build;
            continue;
        }

        bytes_total += buf_size;

        const bool tile_ok = verify_layout<tile_layout>(
            i, "tile", tile_view, buf, pattern, page_size, expected_off,
            tile_total_ns, tile_min_ns, tile_max_ns,
            fail_tile_search, fail_tile_offset);

        const bool word_ok = verify_layout<word_layout>(
            i, "word", word_view, buf, pattern, page_size, expected_off,
            word_total_ns, word_min_ns, word_max_ns,
            fail_word_search, fail_word_offset);

        if (tile_ok && word_ok)
            ++ok;
    }

    const std::size_t fail = fail_ref + fail_build +
                             fail_tile_search + fail_tile_offset +
                             fail_word_search + fail_word_offset;
    const std::size_t failed_cases = total - ok;
    const double ok_rate = total ? ok * 100.0 / total : 0.0;
    const double fail_rate = total ? failed_cases * 100.0 / total : 0.0;

    auto print_row = [](const char* label, const std::string& value) {
        std::printf("| %-13s | %-51s |\n", label, value.c_str());
    };

    std::printf("\n");
    print_rule('+', '-', '-', '+');
    std::printf("| %-67s |\n", "               libhit Random Bitmap Test Summary");
    print_rule('+', '-', '+', '+');
    print_row("Seed", std::format("{}", seed));
    print_row("Result", std::format("Total : {:>8}", total));
    print_row("", std::format("Pass  : {:>8}  ({:>6.2f}%)", ok, ok_rate));
    print_row("", std::format("Fail  : {:>8}  ({:>6.2f}%)", failed_cases, fail_rate));
    print_row("", std::format("  - ref search   : {}", fail_ref));
    print_row("", std::format("  - build error  : {}", fail_build));
    print_row("", std::format("  - tile search  : {}  (offset: {})", fail_tile_search, fail_tile_offset));
    print_row("", std::format("  - word search  : {}  (offset: {})", fail_word_search, fail_word_offset));

    if (total && bytes_total > 0) {
        const double mib = bytes_total / (1024.0 * 1024.0);

        print_rule('+', '-', '+', '+');
        std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Build", "ns", "us", "ms", "s");
        print_time("tile total", build_tile_ns);
        print_time("word total", build_word_ns);

        print_rule('+', '-', '+', '+');
        std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Tile Query", "ns", "us", "ms", "s");
        print_time("total", tile_total_ns);
        print_time("avg", tile_total_ns / total);
        print_time("min", tile_min_ns == UINT64_MAX ? 0 : tile_min_ns);
        print_time("max", tile_max_ns);

        print_rule('+', '-', '+', '+');
        std::printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Word Query", "ns", "us", "ms", "s");
        print_time("total", word_total_ns);
        print_time("avg", word_total_ns / total);
        print_time("min", word_min_ns == UINT64_MAX ? 0 : word_min_ns);
        print_time("max", word_max_ns);

        const double tile_sec = tile_total_ns / 1e9;
        const double word_sec = word_total_ns / 1e9;
        print_rule('+', '-', '+', '+');
        print_row("Throughput", std::format("tile: {:.2f} MiB in {:.3f} s ({:.2f} MiB/s)",
                                            mib, tile_sec, tile_sec > 0 ? mib / tile_sec : 0.0));
        print_row("", std::format("word: {:.2f} MiB in {:.3f} s ({:.2f} MiB/s)",
                                  mib, word_sec, word_sec > 0 ? mib / word_sec : 0.0));
    }

    print_rule('+', '-', '+', '+');
    print_row("Status", (fail == 0) ? "PASS" : "FAIL");
    print_rule('+', '-', '+', '+');

    return (fail == 0) ? 0 : 1;
}
