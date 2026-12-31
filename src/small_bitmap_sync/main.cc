#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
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

    bool write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes)
    {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        return ofs && static_cast<bool>(ofs.write(
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size())));
    }

    bool matches_fresh_build(const std::filesystem::path& bitmap_path,
                             const std::vector<std::uint8_t>& target_data,
                             std::size_t page_size)
    {
        const auto ref_path = std::filesystem::temp_directory_path() / "libhit_small_bitmap_sync_ref.hit";
        const bool built = bitmap_compiler::build_to_file(
            target_data, ref_path, page_size, simd_mode::auto_select, bitmap_layout::by_word);

        bitmap_mmap synced{}, fresh{};
        const bool ok = built &&
                        mmap_open(synced, bitmap_path) &&
                        mmap_open(fresh, ref_path) &&
                        synced.size == fresh.size &&
                        std::memcmp(synced.ptr, fresh.ptr, synced.size) == 0;

        mmap_close(synced);
        mmap_close(fresh);

        std::error_code ec;
        std::filesystem::remove(ref_path, ec);
        return ok;
    }

    bool query_hit_offset(const std::filesystem::path& bitmap_path,
                          const std::vector<std::uint8_t>& target_data,
                          const std::string& pattern,
                          std::size_t& out_offset)
    {
        bitmap_mmap mm{};
        if (!mmap_open(mm, bitmap_path))
            return false;

        const bitmap_gram_view view = bitmap_view(mm.ptr, mm.size);
        const std::uint8_t* hit = search_bitmap<word_layout>(view, target_data, pattern);
        const bool found = !bitmap_empty(view) && hit != target_data.data() + target_data.size();
        if (found)
            out_offset = static_cast<std::size_t>(hit - target_data.data());

        mmap_close(mm);
        return found;
    }

    void print_step(const char* label,
                    double ms,
                    std::uintmax_t bitmap_bytes,
                    std::uintmax_t target_bytes,
                    std::size_t hit_offset)
    {
        std::cout << std::left << std::setw(22) << label
                  << " | " << std::right << std::fixed << std::setprecision(2)
                  << std::setw(7) << ms << " ms"
                  << " | bitmap " << std::setw(7) << bitmap_bytes << " B"
                  << " | target " << std::setw(7) << target_bytes << " B"
                  << " | hit 0x" << std::hex << hit_offset << std::dec << "\n";
    }
}

int main()
{
    constexpr std::size_t page_size = 4096;
    constexpr std::size_t init_size = 1ULL * 1024ULL * 1024ULL; // 1 MiB (256 pages = 4 words)

    const auto bitmap_path = std::filesystem::temp_directory_path() / "libhit_small_bitmap_sync.hit";
    const auto target_path = std::filesystem::temp_directory_path() / "libhit_small_bitmap_sync.bin";

    struct cleanup_guard
    {
        std::filesystem::path bitmap;
        std::filesystem::path target;
        ~cleanup_guard()
        {
            std::error_code ec;
            std::filesystem::remove(bitmap, ec);
            std::filesystem::remove(target, ec);
        }
    } cleanup{ bitmap_path, target_path };

    // Build deterministic target image with a 17-byte wildcard pattern crossing a 4 KiB page boundary.
    std::vector<std::uint8_t> buf(init_size);
    {
        std::mt19937_64 rng(0x5A7C2027ULL);
        for (std::size_t i = 0; i < init_size; i += sizeof(std::uint64_t)) {
            const std::uint64_t v = rng();
            std::memcpy(buf.data() + i, &v, sizeof(v));
        }
    }

    const std::array<std::uint8_t, 17> needle = {
        0x48, 0x8B, 0x11, 0x22, 0x89, 0x5C, 0x24, 0x33,
        0x57, 0xAA, 0xBB, 0xDD, 0xAC, 0xFF, 0xFF, 0xAF, 0xF1
    };
    const std::string pat_wildcard = "?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1";

    std::size_t expected_hit = 64 * page_size - 6; // crosses word 0 -> word 1 boundary
    std::memcpy(buf.data() + expected_hit, needle.data(), needle.size());

    std::size_t found_hit = 0;

    // 0. Initial full build (by_word layout enables block headers and differential sync_file).
    if (!write_file(target_path, buf)) {
        std::cerr << "Failed to write initial target file.\n";
        return 1;
    }

    auto t0 = steady_clock::now();
    const bool built = bitmap_compiler::build_to_file(
        buf, bitmap_path, page_size, simd_mode::auto_select, bitmap_layout::by_word);
    auto t1 = steady_clock::now();
    if (!built || !query_hit_offset(bitmap_path, buf, pat_wildcard, found_hit) || found_hit != expected_hit) {
        std::cerr << "Initial build or lookup failed.\n";
        return 1;
    }
    print_step("0. initial build", elapsed_ms(t0, t1), std::filesystem::file_size(bitmap_path), buf.size(), found_hit);

    // 1. Unchanged target file: hash check skips rewriting every word block.
    t0 = steady_clock::now();
    const bool sync_same = bitmap_compiler::sync_file(bitmap_path, target_path);
    t1 = steady_clock::now();
    if (!sync_same || !matches_fresh_build(bitmap_path, buf, page_size) ||
        !query_hit_offset(bitmap_path, buf, pat_wildcard, found_hit) || found_hit != expected_hit) {
        std::cerr << "Step 1 (unchanged) failed.\n";
        return 1;
    }
    print_step("1. sync unchanged", elapsed_ms(t0, t1), std::filesystem::file_size(bitmap_path), buf.size(), found_hit);

    // 2. In-place patch: wipe old pattern and write it at a new word-3 offset.
    std::memset(buf.data() + expected_hit, 0x90, needle.size());
    expected_hit = 192 * page_size + 123;
    std::memcpy(buf.data() + expected_hit, needle.data(), needle.size());
    if (!write_file(target_path, buf)) {
        std::cerr << "Failed to write patched target file.\n";
        return 1;
    }

    t0 = steady_clock::now();
    const bool sync_patch = bitmap_compiler::sync_file(bitmap_path, target_path);
    t1 = steady_clock::now();
    if (!sync_patch || !matches_fresh_build(bitmap_path, buf, page_size) ||
        !query_hit_offset(bitmap_path, buf, pat_wildcard, found_hit) || found_hit != expected_hit) {
        std::cerr << "Step 2 (in-place patch) failed.\n";
        return 1;
    }
    print_step("2. sync in-place", elapsed_ms(t0, t1), std::filesystem::file_size(bitmap_path), buf.size(), found_hit);

    // 3. Middle insert + tail append crossing into a new word block.
    const std::vector<std::uint8_t> insert_bytes(333, 0x77u);
    buf.insert(buf.begin() + static_cast<std::ptrdiff_t>(70 * page_size + 19),
               insert_bytes.begin(), insert_bytes.end());
    expected_hit += insert_bytes.size();
    buf.resize(buf.size() + 12 * page_size + 1, 0xCCu);
    if (!write_file(target_path, buf)) {
        std::cerr << "Failed to write grown target file.\n";
        return 1;
    }

    t0 = steady_clock::now();
    const bool sync_grow = bitmap_compiler::sync_file(bitmap_path, target_path);
    t1 = steady_clock::now();
    if (!sync_grow || !matches_fresh_build(bitmap_path, buf, page_size) ||
        !query_hit_offset(bitmap_path, buf, pat_wildcard, found_hit) || found_hit != expected_hit) {
        std::cerr << "Step 3 (insert + append) failed.\n";
        return 1;
    }
    print_step("3. sync insert+append", elapsed_ms(t0, t1), std::filesystem::file_size(bitmap_path), buf.size(), found_hit);

    // 4. Truncate target file and place pattern inside the remaining 2 words (bitmap file shrinks).
    buf.resize(96 * page_size + 500);
    expected_hit = 40 * page_size + 12;
    std::memcpy(buf.data() + expected_hit, needle.data(), needle.size());
    if (!write_file(target_path, buf)) {
        std::cerr << "Failed to write truncated target file.\n";
        return 1;
    }

    t0 = steady_clock::now();
    const bool sync_shrink = bitmap_compiler::sync_file(bitmap_path, target_path);
    t1 = steady_clock::now();
    if (!sync_shrink || !matches_fresh_build(bitmap_path, buf, page_size) ||
        !query_hit_offset(bitmap_path, buf, pat_wildcard, found_hit) || found_hit != expected_hit) {
        std::cerr << "Step 4 (truncate) failed.\n";
        return 1;
    }
    print_step("4. sync truncate", elapsed_ms(t0, t1), std::filesystem::file_size(bitmap_path), buf.size(), found_hit);

    std::cout << "Status: PASS (all sync_file steps match fresh build_to_file bit-for-bit)\n";
    return 0;
}
