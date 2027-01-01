#include <hex_bitmap_async.hpp>
#include <hex_bitmap_mmap.hpp>

#include <chrono>
#include <charconv>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace
{

struct options
{
    std::filesystem::path input;
    std::filesystem::path output;
    std::size_t           page_size = 4096;
    std::size_t           threads = 0;
    std::size_t           inflight = 0;
    std::size_t           align = 4096;
    bitmap_layout         layout = bitmap_layout::by_word;
    simd_mode             simd = simd_mode::auto_select;
};

class mapped_input
{
public:
    explicit mapped_input(const std::filesystem::path& path)
        : ok_(mmap_open(mm_, path))
    {}

    ~mapped_input() { mmap_close(mm_); }

    mapped_input(const mapped_input&) = delete;
    mapped_input& operator=(const mapped_input&) = delete;

    explicit operator bool() const noexcept { return ok_; }
    const std::uint8_t* data() const noexcept { return mm_.ptr; }
    std::size_t size() const noexcept { return mm_.size; }

private:
    bitmap_mmap mm_{};
    bool        ok_ = false;
};

void print_usage(const char* argv0)
{
    std::cerr
        << "Usage: " << argv0 << " <input.bin> <output.hit> [options]\n"
        << "\n"
        << "Options:\n"
        << "  --page-size <bytes>   page size (1 KiB..64 KiB power of two, default 4096)\n"
        << "  --threads <n>         worker thread count (default: hardware_concurrency)\n"
        << "  --inflight <n>        worker coroutine / block buffer count (default: threads)\n"
        << "  --layout <word|tile>  bitmap layout (default: word)\n"
        << "  --simd <mode>         auto|scalar|sse2|sse41|avx2|avx512|neon (default: auto)\n"
        << "  --align <bytes>       direct-I/O alignment (default: 4096)\n"
        << "  -h, --help            show this help\n";
}

bool parse_size(std::string_view text, std::size_t& out)
{
    if (text.empty())
        return false;

    unsigned long long value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end || value == 0 ||
        value > (std::numeric_limits<std::size_t>::max)())
        return false;

    out = static_cast<std::size_t>(value);
    return true;
}

bool parse_layout(std::string_view text, bitmap_layout& out)
{
    if (text == "word" || text == "by_word") {
        out = bitmap_layout::by_word;
        return true;
    }
    if (text == "tile" || text == "by_tile") {
        out = bitmap_layout::by_tile;
        return true;
    }
    return false;
}

bool parse_simd(std::string_view text, simd_mode& out)
{
    if (text == "auto")   { out = simd_mode::auto_select; return true; }
    if (text == "scalar") { out = simd_mode::scalar;      return true; }
    if (text == "sse2")   { out = simd_mode::sse2;        return true; }
    if (text == "sse41")  { out = simd_mode::sse41;       return true; }
    if (text == "avx2")   { out = simd_mode::avx2;        return true; }
    if (text == "avx512") { out = simd_mode::avx512;      return true; }
    if (text == "neon")   { out = simd_mode::neon;        return true; }
    return false;
}

bool parse_options(int argc, char** argv, options& opt)
{
    bool have_input = false;
    bool have_output = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);

        if (arg == "-h" || arg == "--help")
            return false;

        auto next_value = [&](std::string_view name) -> std::optional<std::string_view> {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << name << "\n";
                return std::nullopt;
            }
            return std::string_view(argv[++i]);
        };

        if (arg == "--page-size") {
            const auto v = next_value(arg);
            if (!v || !parse_size(*v, opt.page_size)) {
                std::cerr << "invalid --page-size\n";
                return false;
            }
        } else if (arg == "--threads") {
            const auto v = next_value(arg);
            if (!v || !parse_size(*v, opt.threads)) {
                std::cerr << "invalid --threads\n";
                return false;
            }
        } else if (arg == "--inflight") {
            const auto v = next_value(arg);
            if (!v || !parse_size(*v, opt.inflight)) {
                std::cerr << "invalid --inflight\n";
                return false;
            }
        } else if (arg == "--align") {
            const auto v = next_value(arg);
            if (!v || !parse_size(*v, opt.align)) {
                std::cerr << "invalid --align\n";
                return false;
            }
        } else if (arg == "--layout") {
            const auto v = next_value(arg);
            if (!v || !parse_layout(*v, opt.layout)) {
                std::cerr << "invalid --layout (expected word or tile)\n";
                return false;
            }
        } else if (arg == "--simd") {
            const auto v = next_value(arg);
            if (!v || !parse_simd(*v, opt.simd)) {
                std::cerr << "invalid --simd\n";
                return false;
            }
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "unknown option: " << arg << "\n";
            return false;
        } else if (!have_input) {
            opt.input = std::filesystem::path(std::string(arg));
            have_input = true;
        } else if (!have_output) {
            opt.output = std::filesystem::path(std::string(arg));
            have_output = true;
        } else {
            std::cerr << "unexpected argument: " << arg << "\n";
            return false;
        }
    }

    if (!have_input || !have_output) {
        std::cerr << "input and output paths are required\n";
        return false;
    }
    return true;
}

void print_report(const bitmap_async::report& rep,
                  const bitmap_async::config& cfg,
                  double elapsed_ms)
{
    if (!rep) {
        std::cerr << "status : FAIL\n"
                  << "error  : " << rep.error.message()
                  << " [" << rep.error.category().name() << "]\n";
        return;
    }

    const double sec = elapsed_ms / 1000.0;
    const double gb = static_cast<double>(rep.file_bytes) / 1e9;
    const double gib = static_cast<double>(rep.file_bytes) / (1024.0 * 1024.0 * 1024.0);
    const double bytes_per_sec = (sec > 0.0) ? static_cast<double>(rep.file_bytes) / sec : 0.0;

    std::cout << std::fixed << std::setprecision(2)
              << "mode   : " << bitmap_async::to_string(rep.mode) << "\n"
              << "layout : " << (cfg.layout == bitmap_layout::by_tile ? "by_tile" : "by_word") << "\n"
              << "page   : " << cfg.page_size << " B\n"
              << "output : " << rep.file_bytes << " B ("
              << rep.total_words << " words, "
              << rep.tasks << " tasks, "
              << rep.workers << " workers)\n"
              << "time   : " << elapsed_ms << " ms ("
              << (bytes_per_sec / 1e9) << " GB/s, "
              << (bytes_per_sec / (1024.0 * 1024.0 * 1024.0)) << " GiB/s)\n"
              << "status : OK\n";
}

} // namespace

int main(int argc, char** argv)
{
    options opt{};
    if (!parse_options(argc, argv, opt)) {
        print_usage(argv[0]);
        return 2;
    }

    mapped_input input(opt.input);
    if (!input) {
        std::cerr << "Failed to map input file: " << opt.input.string() << "\n";
        return 1;
    }

    bitmap_async::config cfg{};
    cfg.data = input.data();
    cfg.size = input.size();
    cfg.output = opt.output;
    cfg.page_size = opt.page_size;
    cfg.layout = opt.layout;
    cfg.simd = opt.simd;
    cfg.threads = opt.threads;
    cfg.inflight_tasks = opt.inflight;
    cfg.direct_align = opt.align;

    bitmap_async::report rep{};
    const auto t0 = std::chrono::steady_clock::now();
    try {
        rep = bitmap_async::build_blocking(cfg);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    const auto t1 = std::chrono::steady_clock::now();

    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();

    print_report(rep, cfg, elapsed_ms);
    return rep ? 0 : 1;
}
