#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>

#include <hex_bitmap_builder_async.hpp>

int main()
{
    std::filesystem::path input_path = L"D:\\code\\libhit\\data\\target.bin";
    std::filesystem::path output_path = L"D:\\code\\libhit\\data\\target.hit";

    constexpr std::size_t page_size = 4096;
    constexpr std::size_t run_threads = 8;
    constexpr std::size_t queue_depth = 4;
    constexpr auto        target_layout = bitmap_layout::by_word;

    std::uint64_t output_bytes = 0;

    auto start_time = std::chrono::steady_clock::now();
    bool failed = bitmap_compiler_async::build_file(input_path,
                                                    output_path,
                                                    page_size,
                                                    simd_mode::auto_select,
                                                    target_layout,
                                                    run_threads,
                                                    queue_depth,
                                                    [&] (std::uint64_t completed_bytes, std::uint64_t total_bytes)
    {
        output_bytes = total_bytes;
        double percent = total_bytes > 0
            ? (100.0 * static_cast<double>(completed_bytes) / static_cast<double>(total_bytes))
            : 100.0;
        std::cout << "\rprogress : " << std::fixed << std::setprecision(1) << percent << "%" << std::flush;
    });

    auto end_time = std::chrono::steady_clock::now();

    std::cout << "\n";
    if (failed) {
        std::cerr << "build_file failed\n";
        return 1;
    }

    if (output_bytes == 0) {
        std::error_code fs_error;
        output_bytes = std::filesystem::file_size(output_path, fs_error);
    }

    double total_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    double total_gb = static_cast<double>(output_bytes) / 1e9;
    double total_gib = static_cast<double>(output_bytes) / (1024.0 * 1024.0 * 1024.0);

    std::cout << std::fixed << std::setprecision(2)
        << "total    : " << total_ms << " ms (" << (total_gb / (total_ms / 1000.0)) << " GB/s, "
        << (total_gib / (total_ms / 1000.0)) << " GiB/s)\n";

    return 0;
}