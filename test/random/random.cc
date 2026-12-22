#include <iostream>
#include <algorithm>
#include <cstdint>
#include <random>
#include <format>
#include <ranges>
#include <chrono>

#include <hex_match.hpp>

namespace
{
    static void print_rule(char left, char fill, char mid, char right)
    {
        printf("%c", left);
        for (int i = 0; i < 15; ++i) putchar(fill);
        printf("%c", mid);
        for (int i = 0; i < 53; ++i) putchar(fill);
        printf("%c\n", right);
    }

    static void print_time(const char* name, std::uint64_t ns)
    {
        printf("|   %-11s | %12llu | %11.3f | %9.3f | %10.6f |\n",
               name,
               static_cast<unsigned long long>(ns),
               ns / 1e3,
               ns / 1e6,
               ns / 1e9);
    }

    static std::mt19937& rng()
    {
        thread_local std::mt19937 gen(std::random_device{}());
        return gen;
    }

    static std::size_t random_size(std::size_t min, std::size_t max)
    {
        std::uniform_int_distribution<std::size_t> dist(min, max);
        return dist(rng());
    }

    std::vector<std::uint8_t> make_buffer(std::size_t min = 4 * 1024,
                                          std::size_t max = 1 * 1024 * 1024)
    {
        std::vector<std::uint8_t> buf(random_size(min, max));
        std::mt19937_64 rng(0xC0FFEE);
        for (auto& b : buf) b = static_cast<std::uint8_t>(rng());
        return buf;
    }

    struct hit_data
    {
        std::vector<std::uint8_t> buf;      // 随机数据
        std::vector<std::uint8_t> needle;   // 相对 buf 的特征码
        std::string pattern;                // 相对 buf 的特征码字符串
        std::size_t offset;                 // 相对 buf 的偏移点
    };

    static void to_pattern(const std::vector<std::uint8_t>& bytes,
                           std::string& pattern,
                           std::size_t wildcard_percent = 25)
    {
        static constexpr std::string_view hex_asc_upper = "0123456789ABCDEF";

        std::uniform_int_distribution<std::size_t> percent(0, 99);
        std::uniform_int_distribution<std::size_t> kind(0, 2);

        for (const auto& v : bytes) {
            char hi = hex_asc_upper[v >> 0x4];
            char lo = hex_asc_upper[v & 0x0F];

            if (percent(rng()) >= wildcard_percent) {
                pattern += hi;
                pattern += lo;
                pattern += ' ';
                continue;
            }

            switch (kind(rng())) {
                case 0:  pattern += '?'; pattern += lo;  break;
                case 1:  pattern += hi;  pattern += '?'; break;
                default: pattern += '?'; pattern += '?'; break;
            }
            pattern += ' ';
        }
    }

    bool make_hit(struct hit_data& hit,
                  std::vector<std::uint8_t>&& buffer)
    {
        if (buffer.empty())
            return false;

        const std::size_t len = random_size(std::min<std::size_t>(10, buffer.size()),
                                            std::min<std::size_t>(100, buffer.size()));

        const std::size_t offset = random_size(0, buffer.size() - len);

        hit.buf = std::move(buffer);
        hit.offset = offset;
        hit.needle.assign(hit.buf.begin() + offset,
                          hit.buf.begin() + offset + len);

        to_pattern(hit.needle, hit.pattern);

        return true;
    }
}

int main()
{
    std::vector<struct hit_data> search_data;

    for (std::size_t i = 0; i < 1000; ++i)
    {
        struct hit_data hit;
        make_hit(hit, make_buffer());
        search_data.push_back(std::move(hit));
    }

    std::size_t ok = 0, fail_search = 0, fail_offset = 0;

    std::uint64_t time_total = 0;
    std::uint64_t time_min = UINT64_MAX;
    std::uint64_t time_max = 0;
    std::uint64_t bytes_total = 0;

    for (std::size_t i = 0; i < search_data.size(); ++i)
    {
        const auto& v = search_data[i];
        void* result = nullptr;

        const auto t0 = std::chrono::steady_clock::now();

        const bool failed = search_pattern(v.buf,
                                           v.pattern,
                                           1, 0, 0, match_address, result,
                                           details::filter_default{},
                                           match_mode::sse2);

        const auto t1 = std::chrono::steady_clock::now();

        const std::uint64_t elapsed = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());

        time_total += elapsed;
        time_min = std::min(time_min, elapsed);
        time_max = std::max(time_max, elapsed);
        bytes_total += v.buf.size();

        if (failed) {
            printf("[%4zu] FAIL(search) : offset=%-6zu len=%-3zu pattern=%s\n",
                   i, v.offset, v.needle.size(), v.pattern.c_str());
            ++fail_search;
            continue;
        }

        const std::size_t got = static_cast<std::size_t>(static_cast<const std::uint8_t*>(result) - v.buf.data());

        if (got != v.offset) {
            printf("[%4zu] FAIL(offset) : got=%-6zu expect=%-6zu len=%-3zu pattern=%s\n",
                   i, got, v.offset, v.needle.size(), v.pattern.c_str());
            ++fail_offset;
            continue;
        }

        ++ok;
    }

    const std::size_t total = search_data.size();
    const std::size_t fail = fail_search + fail_offset;
    const double ok_rate = total ? ok * 100.0 / total : 0.0;
    const double fail_rate = total ? fail * 100.0 / total : 0.0;

    auto print_row = [] (const char* label, const std::string& value) {
        printf("| %-13s | %-51s |\n", label, value.c_str());
    };

    printf("\n");
    print_rule('+', '-', '-', '+');
    printf("| %-67s |\n", "                    libhit Random Test Summary");
    print_rule('+', '-', '+', '+');
    print_row("Result", std::format("Total : {:>8}", total));
    print_row("", std::format("Pass  : {:>8}  ({:>6.2f}%)", ok, ok_rate));
    print_row("", std::format("Fail  : {:>8}  ({:>6.2f}%)", fail, fail_rate));
    print_row("", std::format("  - search error : {}", fail_search));
    print_row("", std::format("  - offset error : {}", fail_offset));

    if (total) {
        print_rule('+', '-', '+', '+');
        printf("| %-13s | %12s | %11s | %9s | %10s |\n", "Timing", "ns", "us", "ms", "s");
        print_time("total", time_total);
        print_time("avg", time_total / total);
        print_time("min", time_min);
        print_time("max", time_max);

        const double mib = bytes_total / (1024.0 * 1024.0);
        const double sec = time_total / 1e9;
        print_rule('+', '-', '+', '+');
        print_row("Throughput", std::format("{:.2f} MiB in {:.3f} s ({:.2f} MiB/s)",
                                            mib, sec, sec > 0 ? mib / sec : 0.0));
    }

    print_rule('+', '-', '+', '+');
    print_row("Status", (fail == 0) ? "PASS" : "FAIL");
    print_rule('+', '-', '+', '+');

    return 0;
}