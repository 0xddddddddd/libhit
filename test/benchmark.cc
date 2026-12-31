#ifndef BENCHMARK_STATIC_DEFINE
#   define BENCHMARK_STATIC_DEFINE
#endif

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <hex_match.hpp>
#include <hex_bitmap_builder.hpp>

#ifdef _WIN32
#   pragma comment(lib, "shlwapi.lib")
#endif

namespace
{
    constexpr std::size_t kBufSize = 1024 * 1024 * 1024;   // 32 MiB

    // Fixed seed so every benchmark sees exactly the same data
    std::vector<std::uint8_t> make_buffer()
    {
        std::vector<std::uint8_t> buf(kBufSize);
        std::mt19937_64 rng(0xC0FFEE);
        for (auto& b : buf) b = static_cast<std::uint8_t>(rng());
        return buf;
    }

    // Bury the needle near the end so the scan has to walk the whole buffer (worst case)
    struct Fixture
    {
        std::vector<std::uint8_t> buf = make_buffer();
        std::size_t hit_pos;

        explicit Fixture(const std::vector<std::uint8_t>& needle)
        {
            hit_pos = kBufSize - needle.size() - 128;
            std::copy(needle.begin(), needle.end(), buf.begin() + hit_pos);
        }
    };

    const std::string kPatternStr = "?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1";
    const std::vector<std::uint8_t> kNeedle = {
        0x48, 0x8B, 0x11, 0x22, 0x89, 0x5C, 0x24, 0x33, 0x57, 0xAA, 0xBB, 0xDD, 0xAC, 0xFF, 0xFF, 0xAF, 0xF1
    };

    Fixture& fixture()
    {
        static Fixture f(kNeedle);
        return f;
    }
} // namespace

static bool is_mode_supported(match_mode mode) noexcept
{
    switch (mode) {
        case match_mode::auto_select: return true;
        case match_mode::scalar:      return true;
        case match_mode::sse2:   return details::cpu_ok<details::sse2>();
#if HEXMATCH_HAS_SSE41
        case match_mode::sse41:  return details::cpu_ok<details::sse41>();
#endif
#if HEXMATCH_HAS_AVX2
        case match_mode::avx2:   return details::cpu_ok<details::avx2>();
#endif
#if HEXMATCH_HAS_AVX512
        case match_mode::avx512: return details::cpu_ok<details::avx512>();
#endif
#if HEXMATCH_HAS_NEON
        case match_mode::neon:   return details::cpu_ok<details::neon>();
#endif
        default:                 return false;
    }
}

template <match_mode Mode>
static void BM_ours(benchmark::State& state)
{
    if (!is_mode_supported(Mode)) {
        state.SkipWithError("CPU does not support this instruction set");
        return;
    }

    auto& f = fixture();
    std::uint8_t* begin = f.buf.data();
    std::uint8_t* end = begin + f.buf.size();

    std::vector<std::uint16_t> pattern;
    if (parser_pattern(kPatternStr, pattern)) {
        state.SkipWithError("ours: pattern parse failed");
        return;
    }

    // Correctness check runs before the timed loop
    {
        auto* addr = search_pattern(begin, end, pattern, 1, Mode);
        if (addr != begin + f.hit_pos) {
            state.SkipWithError("ours: wrong result");
            return;
        }
    }

    for (auto _ : state) {
        auto* addr = search_pattern(begin, end, pattern, 1, Mode);
        benchmark::DoNotOptimize(addr);
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) * kBufSize);
}

BENCHMARK_TEMPLATE(BM_ours, match_mode::scalar)->Name("ours/scalar")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
BENCHMARK_TEMPLATE(BM_ours, match_mode::sse2)->Name("ours/sse2")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
#if HEXMATCH_HAS_SSE41
BENCHMARK_TEMPLATE(BM_ours, match_mode::sse41)->Name("ours/sse41")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
#endif
#if HEXMATCH_HAS_AVX2
BENCHMARK_TEMPLATE(BM_ours, match_mode::avx2)->Name("ours/avx2")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
#endif
#if HEXMATCH_HAS_NEON
BENCHMARK_TEMPLATE(BM_ours, match_mode::neon)->Name("ours/neon")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
#endif

template <typename Layout>
static bitmap_gram_view bitmap_fixture()
{
    constexpr bitmap_layout layout = std::is_same_v<Layout, tile_layout>
        ? bitmap_layout::by_tile
        : bitmap_layout::by_word;
    static bitmap_gram bmp = bitmap_compiler::build(fixture().buf, 4096, match_mode::auto_select, layout);
    return bitmap_view(bmp);
}

template <typename Layout, match_mode Mode>
static void BM_bitmap(benchmark::State& state)
{
    if (!is_mode_supported(Mode)) {
        state.SkipWithError("CPU does not support this instruction set");
        return;
    }

    auto& f = fixture();
    const bitmap_gram_view bmp = bitmap_fixture<Layout>();
    if (bitmap_empty(bmp)) {
        state.SkipWithError("bitmap: index build failed");
        return;
    }

    std::uint8_t* begin = f.buf.data();
    std::uint8_t* end = begin + f.buf.size();

    std::vector<std::uint16_t> pattern;
    if (parser_pattern(kPatternStr, pattern)) {
        state.SkipWithError("bitmap: pattern parse failed");
        return;
    }

    if (search_bitmap<Layout>(bmp, begin, end, pattern, 1, Mode) != begin + f.hit_pos) {
        state.SkipWithError("bitmap: wrong result");
        return;
    }

    for (auto _ : state) {
        auto* addr = search_bitmap<Layout>(bmp, begin, end, pattern, 1, Mode);
        benchmark::DoNotOptimize(addr);
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) * kBufSize);
}

BENCHMARK_TEMPLATE(BM_bitmap, tile_layout, match_mode::auto_select)->Name("bitmap/tile")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
BENCHMARK_TEMPLATE(BM_bitmap, word_layout, match_mode::auto_select)->Name("bitmap/word")->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);

namespace
{
    void rewrite_iec_units(std::string& text)
    {
        static constexpr std::pair<std::string_view, std::string_view> kMap[] = {
            { "Ki/s", "KiB/s" },
            { "Mi/s", "MiB/s" },
            { "Gi/s", "GiB/s" },
            { "Ti/s", "TiB/s" },
            { "Pi/s", "PiB/s" },
            { "Ei/s", "EiB/s" },
            { "Zi/s", "ZiB/s" },
            { "Yi/s", "YiB/s" },
        };
        for (const auto& [from, to] : kMap) {
            std::size_t pos = 0;
            while ((pos = text.find(from, pos)) != std::string::npos) {
                text.replace(pos, from.size(), to);
                pos += to.size();
            }
        }
    }

    class iec_streambuf final : public std::streambuf
    {
    public:
        explicit iec_streambuf(std::streambuf* target) : target_(target) {}

    protected:
        int_type overflow(int_type ch) override
        {
            if (traits_type::eq_int_type(ch, traits_type::eof()))
                return traits_type::not_eof(ch);
            return target_->sputc(static_cast<char>(ch));
        }

        std::streamsize xsputn(const char* s, std::streamsize count) override
        {
            std::string chunk(s, static_cast<std::size_t>(count));
            rewrite_iec_units(chunk);
            target_->sputn(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            return count;
        }

        int sync() override
        {
            return target_->pubsync();
        }

    private:
        std::streambuf* target_;
    };

    class iec_console_reporter final : public benchmark::ConsoleReporter
    {
    public:
        using benchmark::ConsoleReporter::ConsoleReporter;

        void ReportRuns(const std::vector<Run>& reports) override
        {
            std::ostream& orig_out = GetOutputStream();
            iec_streambuf sbuf(orig_out.rdbuf());
            std::ostream wrapped(&sbuf);
            SetOutputStream(&wrapped);
            benchmark::ConsoleReporter::ReportRuns(reports);
            wrapped.flush();
            SetOutputStream(&orig_out);
        }
    };
} // namespace

int main(int argc, char** argv)
{
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
        return 1;
    }
    iec_console_reporter reporter;
    benchmark::RunSpecifiedBenchmarks(&reporter);
    benchmark::Shutdown();
    return 0;
}