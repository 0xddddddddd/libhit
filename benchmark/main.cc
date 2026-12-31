#ifndef BENCHMARK_STATIC_DEFINE
#   define BENCHMARK_STATIC_DEFINE
#endif

#include <benchmark/benchmark.h>

#include <libhat/scanner.hpp>
#include <libhat/system.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <ostream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <hex_match.hpp>
#include <hex_bitmap_builder.hpp>

// Compile-time macro gate for AVX-512 benchmarks:
// Enabled automatically only when compiling with AVX-512F + AVX-512BW,
// or explicitly via -DLIBHIT_BENCHMARK_ENABLE_AVX512=1 (CMake: -DLIBHIT_BENCHMARK_AVX512=ON).
#ifndef LIBHIT_BENCHMARK_ENABLE_AVX512
#   if defined(__AVX512F__) && defined(__AVX512BW__)
#       define LIBHIT_BENCHMARK_ENABLE_AVX512 1
#   else
#       define LIBHIT_BENCHMARK_ENABLE_AVX512 0
#   endif
#endif

#ifdef _WIN32
#   pragma comment(lib, "shlwapi.lib")
#endif

namespace
{
    constexpr std::size_t kMiB = 1024ULL * 1024ULL;
    constexpr std::size_t kMaxBufSize = 1024ULL * kMiB; // 1024 MiB

    const std::string kWildcardPatternStr =
        "?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1";

    const std::string kExactPatternStr =
        "48 8B 11 22 89 5C 24 33 57 AA BB DD AC FF FF AF F1";

    constexpr std::array<std::uint8_t, 17> kNeedle = {
        0x48, 0x8B, 0x11, 0x22, 0x89, 0x5C, 0x24, 0x33,
        0x57, 0xAA, 0xBB, 0xDD, 0xAC, 0xFF, 0xFF, 0xAF, 0xF1
    };

    // Fixed seed so every benchmark and every size sees identical reproducible data.
    // Fill 8 bytes at a time for fast 1 GiB initialization.
    std::vector<std::uint8_t> make_buffer()
    {
        std::vector<std::uint8_t> buf(kMaxBufSize);
        std::mt19937_64 rng(0xC0FFEE);
        for (std::size_t i = 0; i < kMaxBufSize; i += sizeof(std::uint64_t)) {
            const std::uint64_t v = rng();
            std::memcpy(buf.data() + i, &v, sizeof(v));
        }
        return buf;
    }

    // Holds one shared 1024 MiB buffer and relocates the needle to
    // (buf_size - needle.size() - 128) whenever the active test size changes,
    // restoring previously overwritten bytes so larger sizes never hit early.
    struct Fixture
    {
        std::vector<std::uint8_t> buf = make_buffer();
        std::mutex mtx;
        std::size_t active_size = 0;
        std::size_t active_hit_pos = 0;
        std::array<std::uint8_t, kNeedle.size()> saved_bytes{};
        std::size_t tile_bitmap_size = 0;
        bitmap_gram tile_bitmap{};
        std::size_t word_bitmap_size = 0;
        bitmap_gram word_bitmap{};

        std::size_t prepare(std::size_t buf_size)
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (active_size != buf_size) {
                if (active_size != 0) {
                    std::copy(saved_bytes.begin(), saved_bytes.end(), buf.begin() + active_hit_pos);
                }
                active_size = buf_size;
                active_hit_pos = buf_size - kNeedle.size() - 128;
                std::copy_n(buf.begin() + active_hit_pos, kNeedle.size(), saved_bytes.begin());
                std::copy(kNeedle.begin(), kNeedle.end(), buf.begin() + active_hit_pos);
                tile_bitmap_size = 0;
                word_bitmap_size = 0;
            }
            return active_hit_pos;
        }

        bitmap_gram_view prepare_bitmap(std::size_t buf_size, bitmap_layout layout)
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (active_size != buf_size) {
                if (active_size != 0) {
                    std::copy(saved_bytes.begin(), saved_bytes.end(), buf.begin() + active_hit_pos);
                }
                active_size = buf_size;
                active_hit_pos = buf_size - kNeedle.size() - 128;
                std::copy_n(buf.begin() + active_hit_pos, kNeedle.size(), saved_bytes.begin());
                std::copy(kNeedle.begin(), kNeedle.end(), buf.begin() + active_hit_pos);
                tile_bitmap_size = 0;
                word_bitmap_size = 0;
            }

            std::size_t& cached_size = (layout == bitmap_layout::by_tile) ? tile_bitmap_size : word_bitmap_size;
            bitmap_gram& cached_bmp  = (layout == bitmap_layout::by_tile) ? tile_bitmap : word_bitmap;
            if (cached_size != buf_size) {
                bitmap_compiler::build(cached_bmp, buf.data(), buf_size, 4096, match_mode::auto_select, layout);
                cached_size = buf_size;
            }
            return bitmap_view(cached_bmp);
        }
    };

    Fixture& fixture()
    {
        static Fixture f;
        return f;
    }

    void report_stats(benchmark::State& state, std::size_t bytes)
    {
        state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                                static_cast<std::int64_t>(bytes));
        state.counters["file_size"] = benchmark::Counter(
            static_cast<double>(bytes),
            benchmark::Counter::kAvgThreads,
            benchmark::Counter::OneK::kIs1024);
    }

    void apply_compare_args(benchmark::Benchmark* b)
    {
        b->ArgName("MiB");
        for (std::int64_t mb : { 4, 8, 16, 32, 64, 128, 512, 1024 }) {
            b->Arg(mb);
        }
        b->Unit(benchmark::kMillisecond)->UseRealTime()->Threads(1)->Threads(4);
    }

    bool is_libhit_mode_supported(match_mode mode) noexcept
    {
        switch (mode) {
            case match_mode::auto_select: return true;
            case match_mode::scalar:      return true;
#if HEXMATCH_HAS_SSE2
            case match_mode::sse2:        return details::cpu_ok<details::sse2>();
#endif
#if HEXMATCH_HAS_SSE41
            case match_mode::sse41:       return details::cpu_ok<details::sse41>();
#endif
#if HEXMATCH_HAS_AVX2
            case match_mode::avx2:        return details::cpu_ok<details::avx2>();
#endif
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512:      return details::cpu_ok<details::avx512>();
#endif
#if HEXMATCH_HAS_NEON
            case match_mode::neon:        return details::cpu_ok<details::neon>();
#endif
            default:                      return false;
        }
    }

    bool is_libhat_mode_supported(hat::detail::scan_mode mode) noexcept
    {
        switch (mode) {
            case hat::detail::scan_mode::Auto:
            case hat::detail::scan_mode::Single:
                return true;
#if defined(LIBHAT_X86) || defined(LIBHAT_X86_64)
            case hat::detail::scan_mode::SSE: {
                const auto& ext = hat::get_system().extensions;
                return hat::compiled_extensions.sse41 || ext.sse41;
            }
            case hat::detail::scan_mode::AVX2: {
                const auto& ext = hat::get_system().extensions;
                return (hat::compiled_extensions.bmi || ext.bmi) &&
                       (hat::compiled_extensions.avx2 || ext.avx2);
            }
            case hat::detail::scan_mode::AVX512: {
                const auto& ext = hat::get_system().extensions;
                return (hat::compiled_extensions.bmi || ext.bmi) &&
                       (hat::compiled_extensions.avx512f || ext.avx512f) &&
                       (hat::compiled_extensions.avx512bw || ext.avx512bw);
            }
#endif
#if defined(LIBHAT_ARM) || defined(LIBHAT_AARCH64)
            case hat::detail::scan_mode::Neon: {
                const auto& ext = hat::get_system().extensions;
                return hat::compiled_extensions.neon || ext.neon;
            }
#endif
            default:
                return false;
        }
    }

    // -----------------------------
    // libhit (hex_match.hpp)
    // -----------------------------
    template <match_mode Mode, bool Exact>
    void BM_libhit(benchmark::State& state)
    {
        if (!is_libhit_mode_supported(Mode)) {
            state.SkipWithMessage("CPU does not support this libhit instruction set");
            return;
        }

        const std::size_t buf_size = static_cast<std::size_t>(state.range(0)) * kMiB;
        auto& f = fixture();
        const std::size_t hit_pos = f.prepare(buf_size);

        const std::uint8_t* begin = f.buf.data();
        const std::uint8_t* end = begin + buf_size;

        std::vector<std::uint16_t> pattern;
        const std::string& pat_str = Exact ? kExactPatternStr : kWildcardPatternStr;
        if (parser_pattern(pat_str, pattern)) {
            state.SkipWithError("libhit: pattern parse failed");
            return;
        }

        if (search_pattern(begin, end, pattern, 1, Mode) != begin + hit_pos) {
            state.SkipWithError("libhit: wrong match result");
            return;
        }

        for (auto _ : state) {
            const std::uint8_t* addr = search_pattern(begin, end, pattern, 1, Mode);
            benchmark::DoNotOptimize(addr);
        }

        report_stats(state, buf_size);
    }

    // -----------------------------
    // libhit bitmap index (hex_bitmap.hpp)
    // -----------------------------
    template <typename Layout, match_mode Mode, bool Exact>
    void BM_libhit_bitmap(benchmark::State& state)
    {
        if (!is_libhit_mode_supported(Mode)) {
            state.SkipWithMessage("CPU does not support this libhit instruction set");
            return;
        }

        const std::size_t buf_size = static_cast<std::size_t>(state.range(0)) * kMiB;
        constexpr bitmap_layout layout = std::is_same_v<Layout, tile_layout>
            ? bitmap_layout::by_tile
            : bitmap_layout::by_word;

        auto& f = fixture();
        const std::size_t hit_pos = f.prepare(buf_size);
        const bitmap_gram_view bmp = f.prepare_bitmap(buf_size, layout);
        if (bitmap_empty(bmp)) {
            state.SkipWithError("bitmap: index build failed");
            return;
        }

        const std::uint8_t* begin = f.buf.data();
        const std::uint8_t* end = begin + buf_size;

        std::vector<std::uint16_t> pattern;
        const std::string& pat_str = Exact ? kExactPatternStr : kWildcardPatternStr;
        if (parser_pattern(pat_str, pattern)) {
            state.SkipWithError("bitmap: pattern parse failed");
            return;
        }

        if (search_bitmap<Layout>(bmp, begin, end, pattern, 1, Mode) != begin + hit_pos) {
            state.SkipWithError("bitmap: wrong match result");
            return;
        }

        for (auto _ : state) {
            const std::uint8_t* addr = search_bitmap<Layout>(bmp, begin, end, pattern, 1, Mode);
            benchmark::DoNotOptimize(addr);
        }

        report_stats(state, buf_size);
    }

    // -----------------------------
    // libhat (BasedInc/libhat)
    // -----------------------------
    template <hat::detail::scan_mode Mode, bool Exact>
    void BM_libhat(benchmark::State& state)
    {
        if (!is_libhat_mode_supported(Mode)) {
            state.SkipWithMessage("CPU does not support this libhat instruction set");
            return;
        }

        const std::size_t buf_size = static_cast<std::size_t>(state.range(0)) * kMiB;
        auto& f = fixture();
        const std::size_t hit_pos = f.prepare(buf_size);

        const auto* begin = reinterpret_cast<const std::byte*>(f.buf.data());
        const auto* end = begin + buf_size;

        const std::string& pat_str = Exact ? kExactPatternStr : kWildcardPatternStr;
        const auto parsed = hat::parse_signature(pat_str);
        if (!parsed.has_value()) {
            state.SkipWithError("libhat: signature parse failed");
            return;
        }
        const hat::signature sig = parsed.value();

        if constexpr (Mode == hat::detail::scan_mode::Auto) {
            const auto check = hat::find_pattern(begin, end, sig);
            if (!check.has_result() || check.get() != begin + hit_pos) {
                state.SkipWithError("libhat: wrong match result");
                return;
            }

            for (auto _ : state) {
                auto res = hat::find_pattern(begin, end, sig);
                benchmark::DoNotOptimize(res);
            }
        } else {
            const auto ctx = hat::detail::scan_context::create<Mode>(
                sig, hat::scan_alignment::X1, hat::scan_hint::none);
            const auto check = ctx.scan(begin, end);
            if (!check.has_result() || check.get() != begin + hit_pos) {
                state.SkipWithError("libhat: wrong match result");
                return;
            }

            for (auto _ : state) {
                auto res = ctx.scan(begin, end);
                benchmark::DoNotOptimize(res);
            }
        }

        report_stats(state, buf_size);
    }

    // -----------------------------
    // std::search (wildcard mask predicate)
    // -----------------------------
    void BM_std_search_wildcard(benchmark::State& state)
    {
        const std::size_t buf_size = static_cast<std::size_t>(state.range(0)) * kMiB;
        auto& f = fixture();
        const std::size_t hit_pos = f.prepare(buf_size);

        const std::uint8_t* begin = f.buf.data();
        const std::uint8_t* end = begin + buf_size;

        std::vector<std::uint16_t> pattern;
        if (parser_pattern(kWildcardPatternStr, pattern)) {
            state.SkipWithError("std::search: pattern parse failed");
            return;
        }

        const auto pred = [](std::uint8_t mem, std::uint16_t word) noexcept {
            const std::uint8_t mask = static_cast<std::uint8_t>(word >> 8);
            const std::uint8_t val = static_cast<std::uint8_t>(word & 0xFF);
            return static_cast<std::uint8_t>(mem & mask) == val;
        };

        if (std::search(begin, end, pattern.begin(), pattern.end(), pred) != begin + hit_pos) {
            state.SkipWithError("std::search(wildcard): wrong match result");
            return;
        }

        for (auto _ : state) {
            const std::uint8_t* addr = std::search(begin, end, pattern.begin(), pattern.end(), pred);
            benchmark::DoNotOptimize(addr);
        }

        report_stats(state, buf_size);
    }

    // -----------------------------
    // std::search (exact bytes, default operator==)
    // -----------------------------
    void BM_std_search_exact(benchmark::State& state)
    {
        const std::size_t buf_size = static_cast<std::size_t>(state.range(0)) * kMiB;
        auto& f = fixture();
        const std::size_t hit_pos = f.prepare(buf_size);

        const std::uint8_t* begin = f.buf.data();
        const std::uint8_t* end = begin + buf_size;

        if (std::search(begin, end, kNeedle.begin(), kNeedle.end()) != begin + hit_pos) {
            state.SkipWithError("std::search(exact): wrong match result");
            return;
        }

        for (auto _ : state) {
            const std::uint8_t* addr = std::search(begin, end, kNeedle.begin(), kNeedle.end());
            benchmark::DoNotOptimize(addr);
        }

        report_stats(state, buf_size);
    }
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

    // Pass-through streambuf that rewrites IEC unit suffixes inline before
    // forwarding each chunk to the real stream, preserving Win32 console
    // colors (SetConsoleTextAttribute) and ANSI escape codes intact.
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

    std::string fmt_iec_rate_from_gib(double gib_s)
    {
        static constexpr const char* kUnits[] = {
            "GiB/s", "TiB/s", "PiB/s", "EiB/s", "ZiB/s", "YiB/s"
        };
        std::size_t idx = 0;
        double val = gib_s;
        while (val >= 1024.0 && idx + 1 < std::size(kUnits)) {
            val /= 1024.0;
            ++idx;
        }
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2) << val << kUnits[idx];
        return oss.str();
    }

    const char* libhit_mode_name(match_mode mode) noexcept
    {
        switch (mode) {
            case match_mode::auto_select: return "auto";
            case match_mode::scalar:      return "scalar";
            case match_mode::sse2:        return "sse2";
            case match_mode::sse41:       return "sse41";
            case match_mode::avx2:        return "avx2";
            case match_mode::avx512:      return "avx512";
            case match_mode::neon:        return "neon";
            default:                      return "unknown";
        }
    }

    // Custom ConsoleReporter:
    //  1. Uses OO_ColorTabular by default so bytes_per_second & file_size align as columns.
    //  2. Inserts group separator lines between different implementations.
    //  3. Prints a horizontal 4M-1024M throughput & speedup summary table on Finalize().
    class CompareConsoleReporter final : public benchmark::ConsoleReporter
    {
    public:
        explicit CompareConsoleReporter(OutputOptions opts = OO_ColorTabular)
            : benchmark::ConsoleReporter(opts)
        {
        }

        void ReportRuns(const std::vector<Run>& reports) override
        {
            for (const auto& run : reports) {
                if (run.skipped != benchmark::internal::NotSkipped) {
                    continue;
                }
                const bool take_sample =
                    (run.run_type == Run::RT_Iteration) ||
                    (run.run_type == Run::RT_Aggregate && run.aggregate_name == "median");
                if (!take_sample) {
                    continue;
                }

                ParsedKey key;
                if (!parse_run(run, key)) {
                    continue;
                }

                const auto it = run.counters.find("bytes_per_second");
                if (it == run.counters.end()) {
                    continue;
                }
                const double gib_s = static_cast<double>(it->second) / (1024.0 * 1024.0 * 1024.0);

                if (printed_header_ && !last_group_.empty() && key.group != last_group_) {
                    const std::size_t sep_w = std::max<std::size_t>(name_field_width_ + 70, 100);
                    GetOutputStream() << std::string(sep_w, '-') << "\n";
                }
                last_group_ = key.group;

                if (suite_set_.insert(key.suite).second) {
                    suite_order_.push_back(key.suite);
                }
                auto& impl_order = impl_orders_[key.suite];
                if (impl_sets_[key.suite].insert(key.impl).second) {
                    impl_order.push_back(key.impl);
                }
                sizes_by_suite_[key.suite].insert(key.mib);
                threads_by_suite_[key.suite].insert(key.threads);
                results_[{ key.suite, key.impl, key.threads, key.mib }] = gib_s;
            }

            std::ostream& orig_out = GetOutputStream();
            iec_streambuf sbuf(orig_out.rdbuf());
            std::ostream wrapped(&sbuf);
            SetOutputStream(&wrapped);
            benchmark::ConsoleReporter::ReportRuns(reports);
            wrapped.flush();
            SetOutputStream(&orig_out);
        }

        void Finalize() override
        {
            benchmark::ConsoleReporter::Finalize();

            if (results_.empty()) {
                return;
            }

            std::ostream& out = GetOutputStream();
            out << "\n";
            for (const auto& suite : suite_order_) {
                print_throughput_table(out, suite);
            }
            print_speedup_table(out);
            out.flush();
        }

    private:
        struct ParsedKey
        {
            std::string suite;
            std::string impl;
            std::string group;
            std::int64_t mib = 0;
            std::int64_t threads = 1;
        };

        using ResultKey = std::tuple<std::string, std::string, std::int64_t, std::int64_t>;

        static bool parse_run(const Run& run, ParsedKey& out)
        {
            const std::string name = run.benchmark_name();
            std::vector<std::string_view> parts;
            std::size_t start = 0;
            while (start <= name.size()) {
                const std::size_t pos = name.find('/', start);
                if (pos == std::string::npos) {
                    parts.emplace_back(name.data() + start, name.size() - start);
                    break;
                }
                parts.emplace_back(name.data() + start, pos - start);
                start = pos + 1;
            }

            std::size_t mib_idx = parts.size();
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (parts[i].starts_with("MiB:")) {
                    mib_idx = i;
                    break;
                }
            }
            if (mib_idx < 2 || mib_idx >= parts.size()) {
                return false;
            }

            out.suite = std::string(parts[0]);
            out.impl.clear();
            for (std::size_t i = 1; i < mib_idx; ++i) {
                if (!out.impl.empty()) {
                    out.impl += '/';
                }
                out.impl.append(parts[i]);
            }
            out.group = out.suite + "/" + out.impl;
            out.mib = std::stoll(std::string(parts[mib_idx].substr(4)));
            out.threads = run.threads;
            return true;
        }

        static std::string fmt_size_col(std::int64_t mib)
        {
            return (mib == 1024) ? "1024M" : (std::to_string(mib) + "M");
        }

        static std::string fmt_fixed(double v, int prec = 2)
        {
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(prec) << v;
            return oss.str();
        }

        void print_throughput_table(std::ostream& out, const std::string& suite) const
        {
            const auto& sizes = sizes_by_suite_.at(suite);
            const auto& threads = threads_by_suite_.at(suite);
            const auto& impls = impl_orders_.at(suite);

            constexpr int kImplW = 16;
            constexpr int kThrW = 4;
            constexpr int kColW = 13;
            const std::string title =
                "Summary [" + suite + "] Throughput   (* = fastest per thread/size)";
            const int total_w = std::max<int>(
                static_cast<int>(title.size()),
                kImplW + kThrW + static_cast<int>(sizes.size()) * kColW + 3);

            out << std::string(total_w, '=') << "\n";
            out << title << "\n";
            out << std::string(total_w, '-') << "\n";

            out << std::left << std::setw(kImplW) << "Implementation"
                << std::right << std::setw(kThrW) << "Thr" << " |";
            for (std::int64_t mib : sizes) {
                out << std::right << std::setw(kColW) << fmt_size_col(mib);
            }
            out << "\n" << std::string(total_w, '-') << "\n";

            bool first_thread_group = true;
            for (std::int64_t t : threads) {
                if (!first_thread_group) {
                    out << std::string(total_w, '-') << "\n";
                }
                first_thread_group = false;

                std::map<std::int64_t, double> best;
                for (std::int64_t mib : sizes) {
                    double mx = -1.0;
                    for (const auto& impl : impls) {
                        auto it = results_.find({ suite, impl, t, mib });
                        if (it != results_.end() && it->second > mx) {
                            mx = it->second;
                        }
                    }
                    best[mib] = mx;
                }

                for (const auto& impl : impls) {
                    bool has_any = false;
                    for (std::int64_t mib : sizes) {
                        if (results_.contains({ suite, impl, t, mib })) {
                            has_any = true;
                            break;
                        }
                    }
                    if (!has_any) {
                        continue;
                    }

                    out << std::left << std::setw(kImplW) << impl
                        << std::right << std::setw(kThrW) << (std::to_string(t) + "T") << " |";
                    for (std::int64_t mib : sizes) {
                        auto it = results_.find({ suite, impl, t, mib });
                        if (it == results_.end()) {
                            out << std::right << std::setw(kColW) << "-";
                        } else {
                            const bool is_best = (best[mib] > 0.0) &&
                                                 (std::fabs(it->second - best[mib]) < 1e-9);
                            std::string cell = fmt_iec_rate_from_gib(it->second) + (is_best ? "*" : " ");
                            out << std::right << std::setw(kColW) << cell;
                        }
                    }
                    out << "\n";
                }
            }
            out << std::string(total_w, '=') << "\n\n";
        }

        void print_speedup_table(std::ostream& out) const
        {
            struct RatioSpec
            {
                std::string label;
                std::string suite;
                std::string num;
                std::string den;
            };

            const std::vector<RatioSpec> specs = {
                { "wildcard: libhit/auto vs libhat/auto", "wildcard", "libhit/auto", "libhat/auto" },
                { "wildcard: libhit/auto vs std_search",  "wildcard", "libhit/auto", "std_search"  },
                { "exact:    libhit/auto vs libhat/auto", "exact",    "libhit/auto", "libhat/auto" },
                { "exact:    libhit/auto vs std_search",  "exact",    "libhit/auto", "std_search"  },
            };

            std::set<std::int64_t> all_sizes;
            std::vector<std::tuple<std::string, std::int64_t, std::map<std::int64_t, double>>> rows;

            for (const auto& s : specs) {
                auto ts_it = threads_by_suite_.find(s.suite);
                auto sz_it = sizes_by_suite_.find(s.suite);
                if (ts_it == threads_by_suite_.end() || sz_it == sizes_by_suite_.end()) {
                    continue;
                }
                for (std::int64_t t : ts_it->second) {
                    std::map<std::int64_t, double> ratios;
                    for (std::int64_t mib : sz_it->second) {
                        auto n_it = results_.find({ s.suite, s.num, t, mib });
                        auto d_it = results_.find({ s.suite, s.den, t, mib });
                        if (n_it != results_.end() && d_it != results_.end() && d_it->second > 0.0) {
                            ratios[mib] = n_it->second / d_it->second;
                            all_sizes.insert(mib);
                        }
                    }
                    if (!ratios.empty()) {
                        rows.emplace_back(s.label, t, std::move(ratios));
                    }
                }
            }

            if (rows.empty()) {
                return;
            }

            constexpr int kLabelW = 38;
            constexpr int kThrW = 4;
            constexpr int kColW = 10;
            const int total_w = kLabelW + kThrW + static_cast<int>(all_sizes.size()) * kColW + 3;

            out << std::string(total_w, '=') << "\n";
            out << "Speedup Summary (higher = libhit faster)\n";
            out << std::string(total_w, '-') << "\n";

            out << std::left << std::setw(kLabelW) << "Comparison"
                << std::right << std::setw(kThrW) << "Thr" << " |";
            for (std::int64_t mib : all_sizes) {
                out << std::right << std::setw(kColW) << fmt_size_col(mib);
            }
            out << "\n" << std::string(total_w, '-') << "\n";

            for (const auto& [label, t, ratios] : rows) {
                out << std::left << std::setw(kLabelW) << label
                    << std::right << std::setw(kThrW) << (std::to_string(t) + "T") << " |";
                for (std::int64_t mib : all_sizes) {
                    auto it = ratios.find(mib);
                    if (it == ratios.end()) {
                        out << std::right << std::setw(kColW) << "-";
                    } else {
                        out << std::right << std::setw(kColW) << (fmt_fixed(it->second, 2) + "x");
                    }
                }
                out << "\n";
            }
            out << std::string(total_w, '=') << "\n";
        }

        std::string last_group_;
        std::vector<std::string> suite_order_;
        std::set<std::string> suite_set_;
        std::map<std::string, std::vector<std::string>> impl_orders_;
        std::map<std::string, std::set<std::string>> impl_sets_;
        std::map<std::string, std::set<std::int64_t>> sizes_by_suite_;
        std::map<std::string, std::set<std::int64_t>> threads_by_suite_;
        std::map<ResultKey, double> results_;
    };
} // namespace

// =========================================================================
// Wildcard signature benchmarks
// =========================================================================
BENCHMARK_TEMPLATE(BM_libhit, match_mode::auto_select, false)
    ->Name("wildcard/libhit/auto")->Apply(apply_compare_args);
BENCHMARK_TEMPLATE(BM_libhit, match_mode::scalar, false)
    ->Name("wildcard/libhit/scalar")->Apply(apply_compare_args);
#if HEXMATCH_HAS_SSE2
BENCHMARK_TEMPLATE(BM_libhit, match_mode::sse2, false)
    ->Name("wildcard/libhit/sse2")->Apply(apply_compare_args);
#endif
#if HEXMATCH_HAS_SSE41
BENCHMARK_TEMPLATE(BM_libhit, match_mode::sse41, false)
    ->Name("wildcard/libhit/sse41")->Apply(apply_compare_args);
#endif
#if HEXMATCH_HAS_AVX2
BENCHMARK_TEMPLATE(BM_libhit, match_mode::avx2, false)
    ->Name("wildcard/libhit/avx2")->Apply(apply_compare_args);
#endif
#if LIBHIT_BENCHMARK_ENABLE_AVX512 && HEXMATCH_HAS_AVX512
BENCHMARK_TEMPLATE(BM_libhit, match_mode::avx512, false)
    ->Name("wildcard/libhit/avx512")->Apply(apply_compare_args);
#endif
#if HEXMATCH_HAS_NEON
BENCHMARK_TEMPLATE(BM_libhit, match_mode::neon, false)
    ->Name("wildcard/libhit/neon")->Apply(apply_compare_args);
#endif

BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::Auto, false)
    ->Name("wildcard/libhat/auto")->Apply(apply_compare_args);
BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::Single, false)
    ->Name("wildcard/libhat/single")->Apply(apply_compare_args);
#if (defined(LIBHAT_X86) || defined(LIBHAT_X86_64)) && defined(LIBHAT_FEATURE_SSE)
BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::SSE, false)
    ->Name("wildcard/libhat/sse")->Apply(apply_compare_args);
#endif
#if defined(LIBHAT_X86) || defined(LIBHAT_X86_64)
BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::AVX2, false)
    ->Name("wildcard/libhat/avx2")->Apply(apply_compare_args);
#endif
#if LIBHIT_BENCHMARK_ENABLE_AVX512 && defined(LIBHAT_X86_64) && defined(LIBHAT_FEATURE_AVX512)
BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::AVX512, false)
    ->Name("wildcard/libhat/avx512")->Apply(apply_compare_args);
#endif
#if defined(LIBHAT_ARM) || defined(LIBHAT_AARCH64)
BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::Neon, false)
    ->Name("wildcard/libhat/neon")->Apply(apply_compare_args);
#endif

BENCHMARK(BM_std_search_wildcard)
    ->Name("wildcard/std_search")->Apply(apply_compare_args);

BENCHMARK_TEMPLATE(BM_libhit_bitmap, tile_layout, match_mode::auto_select, false)
    ->Name("wildcard/bitmap/tile")->Apply(apply_compare_args);
BENCHMARK_TEMPLATE(BM_libhit_bitmap, word_layout, match_mode::auto_select, false)
    ->Name("wildcard/bitmap/word")->Apply(apply_compare_args);

// =========================================================================
// Exact bytes benchmarks (allows STL vectorized std::search fast path)
// =========================================================================
BENCHMARK_TEMPLATE(BM_libhit, match_mode::auto_select, true)
    ->Name("exact/libhit/auto")->Apply(apply_compare_args);
BENCHMARK_TEMPLATE(BM_libhit, match_mode::scalar, true)
    ->Name("exact/libhit/scalar")->Apply(apply_compare_args);
#if HEXMATCH_HAS_AVX2
BENCHMARK_TEMPLATE(BM_libhit, match_mode::avx2, true)
    ->Name("exact/libhit/avx2")->Apply(apply_compare_args);
#endif
#if LIBHIT_BENCHMARK_ENABLE_AVX512 && HEXMATCH_HAS_AVX512
BENCHMARK_TEMPLATE(BM_libhit, match_mode::avx512, true)
    ->Name("exact/libhit/avx512")->Apply(apply_compare_args);
#endif
#if HEXMATCH_HAS_NEON
BENCHMARK_TEMPLATE(BM_libhit, match_mode::neon, true)
    ->Name("exact/libhit/neon")->Apply(apply_compare_args);
#endif

BENCHMARK_TEMPLATE(BM_libhat, hat::detail::scan_mode::Auto, true)
    ->Name("exact/libhat/auto")->Apply(apply_compare_args);
BENCHMARK(BM_std_search_exact)
    ->Name("exact/std_search")->Apply(apply_compare_args);

BENCHMARK_TEMPLATE(BM_libhit_bitmap, tile_layout, match_mode::auto_select, true)
    ->Name("exact/bitmap/tile")->Apply(apply_compare_args);
BENCHMARK_TEMPLATE(BM_libhit_bitmap, word_layout, match_mode::auto_select, true)
    ->Name("exact/bitmap/word")->Apply(apply_compare_args);

int main(int argc, char** argv)
{
    bool use_custom_console = true;
    bool use_color = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg.starts_with("--benchmark_format=")) {
            const auto fmt = arg.substr(std::string_view("--benchmark_format=").size());
            if (fmt != "console") {
                use_custom_console = false;
            }
        } else if (arg == "--benchmark_color=false" ||
                   arg == "--benchmark_color=no" ||
                   arg == "--benchmark_color=0") {
            use_color = false;
        }
    }

    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
        return 1;
    }

    benchmark::AddCustomContext("libhit_auto_mode", libhit_mode_name(details::detect_best_mode()));
    benchmark::AddCustomContext("wildcard_pattern", kWildcardPatternStr);
    benchmark::AddCustomContext("exact_pattern", kExactPatternStr);

    if (use_custom_console) {
        const auto opts = use_color
            ? benchmark::ConsoleReporter::OO_ColorTabular
            : benchmark::ConsoleReporter::OO_Tabular;
        CompareConsoleReporter reporter(opts);
        benchmark::RunSpecifiedBenchmarks(&reporter);
    } else {
        benchmark::RunSpecifiedBenchmarks();
    }

    benchmark::Shutdown();
    return 0;
}
