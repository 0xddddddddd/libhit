#include <hex_bitmap_mt.hpp>
#include <hex_bitmap_mmap.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace
{
    int g_failures = 0;

    void check(bool cond, const char* name)
    {
        if (cond) {
            std::cout << "  [PASS] " << name << "\n";
        } else {
            std::cerr << "  [FAIL] " << name << "\n";
            ++g_failures;
        }
    }

    template <typename L = tile_layout, typename Range, typename Pat>
    const std::uint8_t* find_nth(const bitmap_gram_view& view,
                                 const Range& range,
                                 const Pat& pat,
                                 std::size_t nth,
                                 simd_mode mode = simd_mode::auto_select)
    {
        std::size_t seen = 0;
        const std::uint8_t* out = range.data() + range.size();
        search_bitmap<L>(view, range, pat, [&](const std::uint8_t* p) {
            if (++seen == nth) {
                out = p;
                return true;
            }
            return false;
        }, 0, mode);
        return out;
    }
} // namespace

int main()
{
    std::cout << "=== libhit hex_bitmap.hpp Contract & Functionality Test ===\n";

    // Build a 1 MiB random test buffer (256 x 4 KiB pages = 4 x 64-page words)
    constexpr std::size_t buf_size = 1024ULL * 1024ULL;
    std::vector<std::uint8_t> buf(buf_size);
    {
        std::mt19937_64 rng(0x12345678ULL);
        for (std::size_t i = 0; i < buf_size; i += sizeof(std::uint64_t)) {
            const std::uint64_t v = rng();
            std::memcpy(buf.data() + i, &v, sizeof(v));
        }
    }

    // 1. Place a 17-byte wildcard needle across:
    //    - 4 KiB / 8 KiB page boundary (pos_cross_1)
    //    - 64-page word boundary: page 63 -> page 64 at 256 KiB (pos_cross_2)
    //    - last 4 KiB page boundary near end (pos_tail)
    const std::array<std::uint8_t, 17> needle = {
        0x48, 0x8B, 0x11, 0x22, 0x89, 0x5C, 0x24, 0x33,
        0x57, 0xAA, 0xBB, 0xDD, 0xAC, 0xFF, 0xFF, 0xAF, 0xF1
    };
    const std::size_t pos_cross_1 = 8192 - 6;            // crosses page 1 -> 2
    const std::size_t pos_cross_2 = 256 * 1024 - 9;      // crosses word 0 (page 63) -> word 1 (page 64)
    const std::size_t pos_tail    = buf_size - 4096 - 5; // near end, crosses last 4 KiB boundary
    std::memcpy(buf.data() + pos_cross_1, needle.data(), needle.size());
    std::memcpy(buf.data() + pos_cross_2, needle.data(), needle.size());
    std::memcpy(buf.data() + pos_tail,    needle.data(), needle.size());

    // 2. Place two asymmetric cross-word needles at word 1 -> word 2 and word 2 -> word 3
    const std::size_t pos_word_after  = 512 * 1024 - 2;
    const std::array<std::uint8_t, 4> seq_word_after = { 0xD1, 0xE2, 0x48, 0x8B };
    std::memcpy(buf.data() + pos_word_after, seq_word_after.data(), seq_word_after.size());

    const std::size_t pos_word_before = 768 * 1024 - 2;
    const std::array<std::uint8_t, 4> seq_word_before = { 0x48, 0x8B, 0xF3, 0xC4 };
    std::memcpy(buf.data() + pos_word_before, seq_word_before.data(), seq_word_before.size());

    // 3. Place a call instruction for as_* result spec tests (crosses page boundary)
    const std::size_t pos_call = 4096 * 30 - 3;
    const std::array<std::uint8_t, 11> call_seq = {
        0xE8, 0x20, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x05, 0xDE
    };
    std::memcpy(buf.data() + pos_call, call_seq.data(), call_seq.size());
    const std::uint32_t expected_imm = 0x00000020u;

    // 4. Place a 0-2-gram pattern (every exact byte separated by wildcard)
    const std::size_t pos_sparse = 4096 * 50 + 17;
    const std::array<std::uint8_t, 9> sparse_seq = {
        0x48, 0x12, 0x8B, 0x34, 0x57, 0x56, 0xC3, 0x78, 0x90
    };
    std::memcpy(buf.data() + pos_sparse, sparse_seq.data(), sparse_seq.size());

    // 5. Place a nibble-wildcard pattern crossing a page boundary
    const std::size_t pos_nibble = 4096 * 80 - 2;
    const std::array<std::uint8_t, 6> nibble_seq = { 0x5A, 0xC9, 0x89, 0x5C, 0x24, 0x77 };
    std::memcpy(buf.data() + pos_nibble, nibble_seq.data(), nibble_seq.size());

    const std::string pat_wildcard = "?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1";

    // --- Test 1: Invalid build parameters ---
    {
        bitmap_gram bad{};
        check(!bitmap_compiler::build(bad, nullptr, 1024, 4096), "reject nullptr data");
        check(!bitmap_compiler::build(bad, buf.data(), 1, 4096), "reject size < 2");
        check(!bitmap_compiler::build(bad, buf.data(), buf.size(), 500), "reject non-power-of-two page_size");
        check(!bitmap_compiler::build(bad, buf.data(), buf.size(), 512), "reject page_size < 1024");
        check(bitmap_empty(bad), "failed build leaves index empty");
    }

    // --- Test 2: Build 4 KiB Tile-Major index & search ---
    bitmap_gram idx{};
    check(bitmap_compiler::build(idx, buf, 4096), "build 4 KiB tile-major index");
    const bitmap_gram_view idx_view = bitmap_view(idx);
    check(!bitmap_empty(idx) && !bitmap_empty(idx_view) &&
          bitmap_is_dense(idx_view) && bitmap_is_tile_major(idx_view),
          "in-memory owned tile-major state");
    check(bitmap_data_size(idx_view) == buf_size && bitmap_page_size(idx_view) == 4096 && bitmap_num_pages(idx_view) == 256,
          "index metadata exact");

    {
        const auto* h1 = find_nth(idx_view, buf, pat_wildcard, 1);
        check(h1 == buf.data() + pos_cross_1, "index=1 hits cross-page match 1");

        const auto* h2 = find_nth(idx_view, buf, pat_wildcard, 2);
        check(h2 == buf.data() + pos_cross_2, "index=2 hits cross-64-page-word match 2 (no duplicate)");

        const auto* h3 = find_nth(idx_view, buf, pat_wildcard, 3);
        check(h3 == buf.data() + pos_tail, "index=3 hits cross-page tail match 3");

        const auto* h4 = find_nth(idx_view, buf, pat_wildcard, 4);
        check(h4 == buf.data() + buf.size(), "index=4 misses cleanly (returns end)");

        check(search_bitmap(idx_view, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              search_bitmap(idx_view, buf, pat_wildcard, 3) == buf.data() + pos_tail &&
              search_bitmap(idx_view, buf, pat_wildcard, 4) == buf.data() + buf.size(),
              "direct index=2/3/4 without filter counts accurately across disjoint spans");

        check(search_bitmap(idx_view, buf, "D1 E2 48 8B") == buf.data() + pos_word_after,
              "cross-64-page-word dir_after carry hits exact offset");
        check(search_bitmap(idx_view, buf, "48 8B F3 C4") == buf.data() + pos_word_before,
              "cross-64-page-word dir_before carry hits exact offset");
    }

    // --- Test 2b: Cross-tile boundary (page 4095 -> page 4096, 5 MiB @ 1 KiB pages = 80 words = 2 tiles) ---
    {
        constexpr std::size_t tile_buf_size = 5ULL * 1024ULL * 1024ULL;
        std::vector<std::uint8_t> tbuf(tile_buf_size, 0x90u);
        const std::size_t tile_boundary = 4096ULL * 1024ULL;
        const std::array<std::uint8_t, 4> seq_after  = { 0xA1, 0xB2, 0x90, 0x90 };
        const std::array<std::uint8_t, 4> seq_before = { 0x90, 0x90, 0xC3, 0xD4 };
        std::memcpy(tbuf.data() + tile_boundary - 2, seq_after.data(), seq_after.size());
        std::vector<std::uint8_t> tbuf2(tile_buf_size, 0x90u);
        std::memcpy(tbuf2.data() + tile_boundary - 2, seq_before.data(), seq_before.size());

        bitmap_gram tidx1 = bitmap_compiler::build(tbuf, 1024);
        bitmap_gram tidx2 = bitmap_compiler::build(tbuf2, 1024);
        check(!bitmap_empty(tidx1) && search_bitmap(bitmap_view(tidx1), tbuf, "A1 B2 90 90") == tbuf.data() + tile_boundary - 2,
              "cross-tile (word 63 -> word 64) dir_after carry hits exact offset");
        check(!bitmap_empty(tidx2) && search_bitmap(bitmap_view(tidx2), tbuf2, "90 90 C3 D4") == tbuf2.data() + tile_boundary - 2,
              "cross-tile (word 63 -> word 64) dir_before carry hits exact offset");
    }

    // --- Test 3: Filter callback enumeration matches native search_pattern 1:1 ---
    {
        std::vector<const std::uint8_t*> idx_hits;
        search_bitmap(idx_view, buf, pat_wildcard, [&](const std::uint8_t* p, std::size_t) {
            idx_hits.push_back(p);
            return false;
        });

        std::vector<const std::uint8_t*> native_hits;
        search_pattern(buf, pat_wildcard, [&](const std::uint8_t* p, std::size_t) {
            native_hits.push_back(p);
            return false;
        });

        check(idx_hits == native_hits && idx_hits.size() == 3,
              "filter enumeration matches native search_pattern 1:1");
    }

    // --- Test 4: Result specs (as_relative, as_value, as_offset) ---
    {
        const std::string pat_call = "E8 ?? ?? ?? ?? 48 85 C0 74 05 DE";
        const auto* target = search_bitmap(idx_view, buf, pat_call, as_relative{});
        check(target == buf.data() + pos_call + 5 + 0x20, "as_relative resolves exact target");

        const auto disp = search_bitmap(idx_view, buf, pat_call, as_value<std::uint32_t>{ 1 });
        check(disp == expected_imm, "as_value<uint32_t> reads exact displacement");

        const auto rva = search_bitmap(idx_view, buf, pat_call, as_offset{ buf.data(), 0 });
        check(rva == static_cast<std::ptrdiff_t>(pos_call), "as_offset computes exact RVA");
    }

    // --- Test 5: Nibble wildcard pattern across page boundary ---
    {
        const auto* hit = search_bitmap(idx_view, buf, "5? ?9 89 5C 24 ??");
        check(hit == buf.data() + pos_nibble, "nibble wildcard hits across page boundary");
    }

    // --- Test 6: 0-2-gram fallback path ---
    {
        const auto* hit = search_bitmap(idx_view, buf, "48 ?? 8B ?? 57 ?? C3 ?? 90");
        check(hit == buf.data() + pos_sparse, "0-2-gram fallback hits exact offset");
    }

    // --- Test 7: Save -> decoupled bitmap_mmap + bitmap_view() -> ASLR relocated buffer ---
    const std::filesystem::path tmp_path =
        std::filesystem::temp_directory_path() / "libhit_hex_index_test.hit";
    {
        check(bitmap_save(idx, tmp_path), "bitmap_save() to disk");

        bitmap_mmap mm{};
        check(mmap_open(mm, tmp_path), "decoupled bitmap_mmap::mmap_open()");
        const bitmap_gram_view mapped = bitmap_view(mm.ptr, mm.size);
        check(!mmap_empty(mm) && !bitmap_empty(mapped) && mapped.raw_size == bitmap_bytes(idx_view),
              "mapped view active and size matches");

        std::vector<std::uint8_t> relocated = buf;
        const auto* h1 = find_nth(mapped, relocated, pat_wildcard, 1);
        const auto* h3 = find_nth(mapped, relocated, pat_wildcard, 3);
        check(h1 == relocated.data() + pos_cross_1 && h3 == relocated.data() + pos_tail,
              "mmap index works on ASLR-relocated buffer");

        // Concurrent lock-free search across 4 threads on the same mapped view
        std::atomic<int> thread_ok{ 0 };
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&]() {
                bool ok = true;
                for (int iter = 0; iter < 20; ++iter) {
                    ok &= (find_nth(mapped, relocated, pat_wildcard, 1) == relocated.data() + pos_cross_1);
                    ok &= (find_nth(mapped, relocated, pat_wildcard, 2) == relocated.data() + pos_cross_2);
                    ok &= (find_nth(mapped, relocated, pat_wildcard, 3) == relocated.data() + pos_tail);
                }
                if (ok) ++thread_ok;
            });
        }
        for (auto& w : workers) w.join();
        check(thread_ok.load() == 4, "4-thread concurrent search on shared mmap view");

        mmap_close(mm);
        check(mmap_empty(mm), "mmap_close() releases mapped view");

        bitmap_gram loaded{};
        check(bitmap_load(loaded, tmp_path), "bitmap_load() reads index into RAM");
        check(!bitmap_empty(loaded) && find_nth(bitmap_view(loaded), relocated, pat_wildcard, 2) == relocated.data() + pos_cross_2,
              "bitmap_load() RAM index searches accurately");
    }

    // --- Test 8: 8 KiB page size & bitmap_move ---
    {
        bitmap_gram idx8 = build_bitmap(buf, 8192);
        check(!bitmap_empty(idx8), "build 8 KiB page index");
        bitmap_gram moved = bitmap_move(idx8);
        check(bitmap_empty(idx8) && !bitmap_empty(moved), "bitmap_move() transfers ownership");
        check(find_nth(bitmap_view(moved), buf, pat_wildcard, 1) == buf.data() + pos_cross_1 &&
              find_nth(bitmap_view(moved), buf, pat_wildcard, 3) == buf.data() + pos_tail,
              "moved 8 KiB index finds cross-8KiB boundary hits");
    }

    // --- Test 9: Corrupt / missing file & size mismatch fallback ---
    {
        bitmap_mmap bad{};
        check(!mmap_open(bad, tmp_path.string() + ".nonexistent"), "mmap_open() rejects missing file");

        const auto* hit = search_bitmap(idx_view, buf.data(), buf.data() + pos_cross_1 + 64, pat_wildcard);
        check(hit == buf.data() + pos_cross_1,
              "range size mismatch safely falls back to native scan");
    }

    // --- Test 10: Zero-copy build_into(), zero-object bitmap_view(), bitmap_adopt(), reuse, build_to_file() ---
    {
        const std::size_t req_bytes = static_cast<std::size_t>(
            bitmap_compiler::required_bytes(buf.size(), 4096));
        std::vector<std::uint8_t> caller_arena(req_bytes);
        bitmap_gram_view zc_view{};
        check(bitmap_compiler::build_into(zc_view, buf, caller_arena.data(), caller_arena.size(), 4096) &&
              bitmap_bytes(zc_view) == bitmap_bytes(idx_view) &&
              std::memcmp(bitmap_raw_data(zc_view), bitmap_raw_data(idx_view), bitmap_bytes(idx_view)) == 0 &&
              find_nth(zc_view, buf, pat_wildcard, 1) == buf.data() + pos_cross_1 &&
              find_nth(zc_view, buf, pat_wildcard, 3) == buf.data() + pos_tail,
              "radix_builder::build_into() zero-copy into caller buffer matches bit-for-bit");

        // Zero-object search directly via POD `bitmap_gram_view`
        const bitmap_gram_view raw_view = bitmap_view(caller_arena.data(), caller_arena.size());
        check(!bitmap_empty(raw_view) && bitmap_is_tile_major(raw_view) &&
              find_nth(raw_view, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              search_bitmap(raw_view, buf, "E8 ?? ?? ?? ?? 48 85 C0 74 05 DE", as_relative{}) == buf.data() + pos_call + 5 + 0x20,
              "zero-object search_bitmap(bitmap_gram_view, ...) searches raw memory directly");

        auto raw_buf = bitmap_compiler::build_buffer(buf, 4096);
        const bitmap_gram_view viewer = bitmap_view(raw_buf.data.get(), raw_buf.size);
        check(!bitmap_empty(viewer) &&
              find_nth(viewer, buf, pat_wildcard, 1) == buf.data() + pos_cross_1,
              "bitmap_view() attaches and searches accurately");

        bitmap_gram adopted{};
        check(bitmap_adopt(adopted, std::move(raw_buf.data), raw_buf.size, raw_buf.capacity) &&
              !bitmap_empty(adopted) &&
              find_nth(bitmap_view(adopted), buf, pat_wildcard, 3) == buf.data() + pos_tail,
              "bitmap_adopt() transfers ownership and searches accurately");

        check(bitmap_compiler::build(adopted, buf, 4096) &&
              find_nth(bitmap_view(adopted), buf, pat_wildcard, 2) == buf.data() + pos_cross_2,
              "radix_builder::build(existing_idx) reuses owned buffer accurately");

        const auto rad_path = std::filesystem::temp_directory_path() / "libhit_hex_index_radix.hit";
        check(bitmap_file::build_to_file(buf, rad_path, 4096),
              "radix_builder::build_to_file() succeeds");
        bitmap_mmap rad_mm{};
        check(mmap_open(rad_mm, rad_path) &&
              rad_mm.size == bitmap_bytes(idx_view) &&
              std::memcmp(rad_mm.ptr, bitmap_raw_data(idx_view), bitmap_bytes(idx_view)) == 0,
              "mmap_open() maps build_to_file() output bit-for-bit identical to memory build");
        const bitmap_gram_view rad_mapped = bitmap_view(rad_mm.ptr, rad_mm.size);
        check(!bitmap_empty(rad_mapped) &&
              find_nth(rad_mapped, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              search_bitmap(rad_mapped, buf, "E8 ?? ?? ?? ?? 48 85 C0 74 05 DE", as_relative{}) == buf.data() + pos_call + 5 + 0x20,
              "radix_builder::build_to_file() output is mmap-searchable and exact");
        mmap_close(rad_mm);
        std::error_code ec3;
        std::filesystem::remove(rad_path, ec3);
    }

    // --- Test 11: Endian traits & all SIMD backends bit-for-bit parity ---
    {
        using le_traits = details::endian_traits<std::endian::little>;
        using be_traits = details::endian_traits<std::endian::big>;
        constexpr std::uint64_t v_le = 0xF0DEBC9A78563412ULL;
        constexpr std::uint64_t v_be = 0x123456789ABCDEF0ULL;
        check(le_traits::key_at(v_le, 0) == 0x3412u && le_traits::key_at(v_le, 1) == 0x5634u &&
              le_traits::key_at(v_le, 6) == 0xF0DEu && le_traits::key_tail(v_le, 0x11u) == 0x11F0u &&
              be_traits::key_at(v_be, 0) == 0x1234u && be_traits::key_at(v_be, 1) == 0x3456u &&
              be_traits::key_at(v_be, 6) == 0xDEF0u && be_traits::key_tail(v_be, 0x11u) == 0xF011u &&
              le_traits::pair(0x12u, 0x34u) == 0x3412u &&
              be_traits::pair(0x12u, 0x34u) == 0x1234u,
              "endian_traits extract exact little/big endian 2-gram keys");

        const auto rad_scalar = bitmap_compiler::build(buf, 4096, simd_mode::scalar);
        const bitmap_gram_view rad_scalar_view = bitmap_view(rad_scalar);
        check(!bitmap_empty(rad_scalar_view) &&
              bitmap_bytes(rad_scalar_view) == bitmap_bytes(idx_view) &&
              std::memcmp(bitmap_raw_data(rad_scalar_view), bitmap_raw_data(idx_view), bitmap_bytes(idx_view)) == 0,
              "radix_builder scalar matches auto_select bit-for-bit");

        auto check_mode = [&](simd_mode m, const char* build_label, const char* search_label) {
            const auto built = bitmap_compiler::build(buf, 4096, m);
            const bitmap_gram_view built_view = bitmap_view(built);
            check(!bitmap_empty(built_view) &&
                  bitmap_bytes(built_view) == bitmap_bytes(rad_scalar_view) &&
                  std::memcmp(bitmap_raw_data(built_view), bitmap_raw_data(rad_scalar_view), bitmap_bytes(rad_scalar_view)) == 0,
                  build_label);
            check(find_nth(idx_view, buf, pat_wildcard, 1, m) == buf.data() + pos_cross_1 &&
                  find_nth(idx_view, buf, pat_wildcard, 2, m) == buf.data() + pos_cross_2 &&
                  find_nth(idx_view, buf, pat_wildcard, 3, m) == buf.data() + pos_tail &&
                  find_nth(idx_view, buf, pat_wildcard, 4, m) == buf.data() + buf.size(),
                  search_label);
        };

        check(find_nth(idx_view, buf, pat_wildcard, 1, simd_mode::scalar) == buf.data() + pos_cross_1 &&
              find_nth(idx_view, buf, pat_wildcard, 2, simd_mode::scalar) == buf.data() + pos_cross_2 &&
              find_nth(idx_view, buf, pat_wildcard, 3, simd_mode::scalar) == buf.data() + pos_tail,
              "search_bitmap(scalar) matches exact hits");

#if HEXMATCH_HAS_SSE2
        if (details::cpu_ok<details::sse2>())
            check_mode(simd_mode::sse2, "radix_builder sse2 matches scalar bit-for-bit", "search_bitmap(sse2) matches exact hits");
#endif
#if HEXMATCH_HAS_SSE41
        if (details::cpu_ok<details::sse41>())
            check(find_nth(idx_view, buf, pat_wildcard, 1, simd_mode::sse41) == buf.data() + pos_cross_1 &&
                  find_nth(idx_view, buf, pat_wildcard, 3, simd_mode::sse41) == buf.data() + pos_tail,
                  "search_bitmap(sse41) matches exact hits");
#endif
#if HEXMATCH_HAS_AVX2
        if (details::cpu_ok<details::avx2>())
            check_mode(simd_mode::avx2, "radix_builder avx2 matches scalar bit-for-bit", "search_bitmap(avx2) matches exact hits");
#endif
#if HEXMATCH_HAS_AVX512
        if (details::cpu_ok<details::avx512>())
            check_mode(simd_mode::avx512, "radix_builder avx512 matches scalar bit-for-bit", "search_bitmap(avx512) matches exact hits");
#endif
#if HEXMATCH_HAS_NEON
        if (details::cpu_ok<details::neon>())
            check_mode(simd_mode::neon, "radix_builder neon matches scalar bit-for-bit", "search_bitmap(neon) matches exact hits");
#endif
    }

    // --- Test 12: Switchable layout engine (word_layout vs tile_layout) ---
    {
        bitmap_gram wm = bitmap_compiler::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram_view wm_view = bitmap_view(wm);
        check(!bitmap_empty(wm_view) && bitmap_is_word_major(wm_view) && !bitmap_is_tile_major(wm_view) &&
              bitmap_layout_of(wm_view) == bitmap_layout::by_word &&
              (wm_view.flags & details::flag_block_header) != 0u &&
              bitmap_bytes(wm_view) == bitmap_compiler::required_bytes(buf.size(), 4096, bitmap_layout::by_word) &&
              bitmap_bytes(wm_view) == bitmap_bytes(idx_view) + wm_view.total_words * details::word_header_bytes,
              "layout engine switches to word_layout cleanly with per-word metadata headers");

        const auto* h_tm = search_bitmap(idx_view, buf, pat_wildcard, 1);
        const auto* h_wm = search_bitmap<word_layout>(wm_view, buf, pat_wildcard, 1);
        check(h_tm == buf.data() + pos_cross_1 && h_wm == h_tm &&
              find_nth<word_layout>(wm_view, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              find_nth<word_layout>(wm_view, buf, pat_wildcard, 3) == buf.data() + pos_tail &&
              search_bitmap<word_layout>(wm_view, buf, "D1 E2 48 8B") == buf.data() + pos_word_after &&
              search_bitmap<word_layout>(wm_view, buf, "48 8B F3 C4") == buf.data() + pos_word_before,
              "word_layout and tile_layout queries match 1:1 (including cross-word carries)");

        const auto wm_scalar = bitmap_compiler::build(buf, 4096, simd_mode::scalar, bitmap_layout::by_word);
        const bitmap_gram_view wm_scalar_view = bitmap_view(wm_scalar);
        check(!bitmap_empty(wm_scalar_view) &&
              bitmap_bytes(wm_scalar_view) == bitmap_bytes(wm_view) &&
              std::memcmp(bitmap_raw_data(wm_scalar_view), bitmap_raw_data(wm_view), bitmap_bytes(wm_view)) == 0,
              "word_layout scalar matches auto_select bit-for-bit");

        const auto wm_path = std::filesystem::temp_directory_path() / "libhit_hex_index_wm.hit";
        check(bitmap_file::build_to_file(buf, wm_path, 4096, simd_mode::auto_select, bitmap_layout::by_word),
              "word_layout build_to_file() succeeds");
        bitmap_mmap wm_mm{};
        check(mmap_open(wm_mm, wm_path) &&
              wm_mm.size == bitmap_bytes(wm_view) &&
              std::memcmp(wm_mm.ptr, bitmap_raw_data(wm_view), bitmap_bytes(wm_view)) == 0,
              "mmap_open() maps word_layout file bit-for-bit identical to memory build");

        // Verify exact cardinality table parity: tile_layout == word_layout == direct bitmap popcount
        bool counts_ok = (idx_view.counts != nullptr && wm_view.counts != nullptr);
        if (counts_ok) {
            counts_ok = (std::memcmp(idx_view.counts, wm_view.counts, details::counts_bytes) == 0);
            for (std::size_t k = 0; k < details::buckets && counts_ok; ++k) {
                std::size_t manual = 0;
                for (std::size_t w = 0; w < wm_view.total_words; ++w)
                    manual += static_cast<std::size_t>(std::popcount(
                        details::layout_traits<word_layout>::read_word(wm_view, static_cast<std::uint16_t>(k), w)));
                counts_ok = (idx_view.counts[k] == manual);
            }
        }
        check(counts_ok, "cardinality table exact across all 65536 keys (tile_layout == word_layout == popcount)");

        // Verify per-word metadata headers (data_offset, data_size, page_count, cross-boundary hash)
        bool hdrs_ok = (wm_view.total_words == 4);
        std::uint64_t saved_word0_hash = 0;
        for (std::size_t w = 0; w < wm_view.total_words && hdrs_ok; ++w) {
            details::word_block_header bh{};
            std::memcpy(&bh, wm_view.words + w * details::word_stride_u64, sizeof(bh));
            const std::size_t expect_off = w * 64 * 4096;
            const std::size_t expect_sz = std::min<std::size_t>(64 * 4096, buf.size() - expect_off);
            hdrs_ok = (bh.data_offset == expect_off &&
                       bh.data_size == expect_sz &&
                       bh.page_count == 64 &&
                       bh.hash != 0);
            if (w == 0)
                saved_word0_hash = bh.hash;
        }
        // Flipping byte 0 of word 1 must invalidate word 0's hash (cross-page boundary coverage)
        std::vector<std::uint8_t> mod_buf = buf;
        mod_buf[64 * 4096] ^= 0xFFu;
        const bitmap_gram wm_mod = bitmap_compiler::build(mod_buf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram_view wm_mod_view = bitmap_view(wm_mod);
        details::word_block_header mod_bh0{};
        std::memcpy(&mod_bh0, wm_mod_view.words, sizeof(mod_bh0));
        check(hdrs_ok && mod_bh0.hash != saved_word0_hash,
              "per-word metadata headers valid and hash covers +1 cross-word boundary byte");

        // Verify backward compatibility with legacy headerless word_layout buffer
        std::vector<std::uint8_t> legacy_buf(bitmap_bytes(idx_view));
        std::memcpy(legacy_buf.data(), bitmap_raw_data(wm_view), HEXBITMAP_HEADER_AND_COUNTS);
        details::file_header legacy_hdr{};
        std::memcpy(&legacy_hdr, legacy_buf.data(), sizeof(legacy_hdr));
        legacy_hdr.flags &= ~details::flag_block_header;
        legacy_hdr.payload_bytes = wm_view.total_words * details::word_payload_bytes;
        std::memcpy(legacy_buf.data(), &legacy_hdr, sizeof(legacy_hdr));
        for (std::size_t w = 0; w < wm_view.total_words; ++w) {
            std::memcpy(legacy_buf.data() + legacy_hdr.payload_offset + w * details::word_payload_bytes,
                        wm_view.words + w * details::word_stride_u64 + details::word_hdr_u64,
                        details::word_payload_bytes);
        }
        const bitmap_gram_view legacy_view = bitmap_view(legacy_buf.data(), legacy_buf.size());
        check(!bitmap_empty(legacy_view) &&
              (legacy_view.flags & details::flag_block_header) == 0u &&
              search_bitmap<word_layout>(legacy_view, buf, pat_wildcard, 1) == buf.data() + pos_cross_1 &&
              find_nth<word_layout>(legacy_view, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              find_nth<word_layout>(legacy_view, buf, pat_wildcard, 3) == buf.data() + pos_tail,
              "legacy headerless word_layout remains backward-compatible");

        // Verify O(1) instant-miss fast-path when a 2-gram has cardinality 0
        std::vector<std::uint8_t> uniform_buf(16384, 0xAAu);
        bitmap_gram uniform_idx = bitmap_compiler::build(uniform_buf, 4096);
        const bitmap_gram_view uniform_view = bitmap_view(uniform_idx);
        const auto* miss_hit = search_bitmap(uniform_view, uniform_buf, "AA AA 12 34");
        check(miss_hit == uniform_buf.data() + uniform_buf.size() &&
              uniform_view.counts[details::endian_traits<std::endian::native>::pair(0x12u, 0x34u)] == 0u,
              "O(1) cardinality=0 fast-miss returns end cleanly");
        const bitmap_gram_view wm_mapped = bitmap_view(wm_mm.ptr, wm_mm.size);
        check(!bitmap_empty(wm_mapped) && bitmap_is_word_major(wm_mapped) &&
              bitmap_layout_of(wm_mapped) == bitmap_layout::by_word &&
              find_nth<word_layout>(wm_mapped, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              search_bitmap<word_layout>(wm_mapped, buf, "E8 ?? ?? ?? ?? 48 85 C0 74 05 DE", as_relative{}) == buf.data() + pos_call + 5 + 0x20,
              "bitmap_view() auto-detects word_layout layout from mapped file header");
        mmap_close(wm_mm);
        std::error_code ec4;
        std::filesystem::remove(wm_path, ec4);

        bitmap_gram switcher = bitmap_compiler::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_tile);
        check(bitmap_layout_of(bitmap_view(switcher)) == bitmap_layout::by_tile &&
              bitmap_compiler::build(switcher, buf, 4096, simd_mode::auto_select, bitmap_layout::by_word) &&
              bitmap_layout_of(bitmap_view(switcher)) == bitmap_layout::by_word &&
              find_nth<word_layout>(bitmap_view(switcher), buf, pat_wildcard, 3) == buf.data() + pos_tail &&
              bitmap_compiler::build(switcher, buf, 4096, simd_mode::auto_select, bitmap_layout::by_tile) &&
              bitmap_layout_of(bitmap_view(switcher)) == bitmap_layout::by_tile &&
              find_nth(bitmap_view(switcher), buf, pat_wildcard, 3) == buf.data() + pos_tail,
              "reuse build switches seamlessly between tile_layout and word_layout");
    }

    // --- Test 13: Pattern length limit (<= 512 bytes) & cross-page/word boundary ---
    {
        // 13a. Exactly 512 bytes (max allowed) crossing a 64-page word boundary on 1 KiB pages
        constexpr std::size_t max_pat_len = 512;
        std::vector<std::uint8_t> big_buf(256 * 1024, 0x55u); // 256 x 1 KiB pages (4 x 64-page words)
        std::vector<std::uint16_t> max_pat(max_pat_len, 0x0000u); // all wildcards
        const auto put_gram = [&](std::vector<std::uint16_t>& pat, std::size_t off, std::uint8_t b0, std::uint8_t b1) {
            pat[off]     = static_cast<std::uint16_t>(MAKEWORD(b0, 0xFF));
            pat[off + 1] = static_cast<std::uint16_t>(MAKEWORD(b1, 0xFF));
        };
        put_gram(max_pat, 0, 0xDE, 0xAD);
        put_gram(max_pat, 250, 0xBE, 0xEF);
        put_gram(max_pat, 510, 0xCA, 0xFE);

        const std::size_t mp_hit1 = 1024 * 63 + 900; // spans pages 63 -> 64 (crosses 64-page word boundary)
        const std::size_t mp_hit2 = 1024 * 120 + 17; // isolated later hit
        for (std::size_t h : { mp_hit1, mp_hit2 }) {
            big_buf[h + 0] = 0xDE;   big_buf[h + 1] = 0xAD;
            big_buf[h + 250] = 0xBE; big_buf[h + 251] = 0xEF;
            big_buf[h + 510] = 0xCA; big_buf[h + 511] = 0xFE;
        }
        // False-positive anchor without matching tail 2-gram
        big_buf[1024 * 20 + 100] = 0xDE;
        big_buf[1024 * 20 + 101] = 0xAD;

        const bitmap_gram big_tm = bitmap_compiler::build(big_buf, 1024, simd_mode::auto_select, bitmap_layout::by_tile);
        const bitmap_gram big_wm = bitmap_compiler::build(big_buf, 1024, simd_mode::auto_select, bitmap_layout::by_word);

        std::vector<const std::uint8_t*> mp_tm, mp_wm, mp_ref;
        search_bitmap(bitmap_view(big_tm), big_buf, max_pat, [&](const std::uint8_t* p) { mp_tm.push_back(p); return false; });
        search_bitmap<word_layout>(bitmap_view(big_wm), big_buf, max_pat, [&](const std::uint8_t* p) { mp_wm.push_back(p); return false; });
        search_pattern(big_buf, max_pat, [&](const std::uint8_t* p) { mp_ref.push_back(p); return false; });
        check(mp_ref.size() == 2 && mp_ref[0] == big_buf.data() + mp_hit1 && mp_ref[1] == big_buf.data() + mp_hit2 &&
              mp_tm == mp_ref && mp_wm == mp_ref,
              "512-byte max pattern across word boundary matches search_pattern 1:1 on both layouts");

        // 13b. 513 bytes exceeds max_pattern_bytes and must fail (return end / true)
        std::vector<std::uint16_t> over_pat(max_pat_len + 1, 0x0000u);
        put_gram(over_pat, 0, 0xDE, 0xAD);
        put_gram(over_pat, 511, 0xCA, 0xFE);
        big_buf[1024 * 150 + 511] = 0xCA;
        big_buf[1024 * 150 + 512] = 0xFE;
        big_buf[1024 * 150 + 0] = 0xDE;
        big_buf[1024 * 150 + 1] = 0xAD;
        const bitmap_gram over_tm = bitmap_compiler::build(big_buf, 1024, simd_mode::auto_select, bitmap_layout::by_tile);
        const bitmap_gram over_wm = bitmap_compiler::build(big_buf, 1024, simd_mode::auto_select, bitmap_layout::by_word);
        const std::uint8_t* over_out = nullptr;
        check(search_bitmap(bitmap_view(over_tm), big_buf, over_pat) == big_buf.data() + big_buf.size() &&
              search_bitmap<word_layout>(bitmap_view(over_wm), big_buf, over_pat) == big_buf.data() + big_buf.size() &&
              search_bitmap(bitmap_view(over_tm), big_buf.data(), big_buf.data() + big_buf.size(),
                           over_pat, 1, 0, 0, match_address, over_out),
              "513-byte pattern rejected cleanly on both layouts and bool overload");
    }

    // --- Test 14: 1:1 hex_match.hpp pipeline & 8-overload parity contracts ---
    {
        const std::string pat_call = "E8 ?? ?? ?? ?? 48 85 C0 74 05 DE";
        const bitmap_gram wm = bitmap_compiler::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram_view wm_view = bitmap_view(wm);

        // 14a. Classic bool-returning overloads (pointer range & container range)
        const std::uint8_t* addr_ptr = nullptr;
        std::size_t seen_bool = 0;
        check(!search_bitmap(idx_view, buf.data(), buf.data() + buf.size(), pat_wildcard, 0, 0, 0, match_address, addr_ptr,
                            [&](const std::uint8_t*) { return ++seen_bool == 2; }) &&
              addr_ptr == buf.data() + pos_cross_2,
              "classic bool pointer-range overload (match_address, external 2nd hit)");

        std::uintptr_t addr_off = 0;
        std::size_t seen_wm = 0;
        check(!search_bitmap<word_layout>(wm_view, buf, pat_wildcard, 0, 4, 0, match_address, addr_off,
                                        [&](const std::uint8_t*) { return ++seen_wm == 3; }) &&
              addr_off == reinterpret_cast<std::uintptr_t>(buf.data() + pos_tail + 4),
              "classic bool container overload on word_layout (match_address + offset)");

        const std::uint8_t* imm_target = nullptr;
        check(!search_bitmap(idx_view, buf, pat_call, 1, 0, 0, match_imm, imm_target) &&
              imm_target == buf.data() + pos_call + 5 + 0x20,
              "classic bool container overload (match_imm)");

        std::uint32_t c32 = 0;
        check(!search_bitmap(idx_view, buf.data(), buf.data() + buf.size(), pat_call, 1, 1, 4, match_constant, c32) &&
              c32 == expected_imm,
              "classic bool view overload (match_constant, size=4)");

        std::uint32_t bad_const = 0;
        check(search_bitmap(idx_view, buf, pat_call, 1, 1, 3, match_constant, bad_const),
              "classic bool overload rejects invalid match_constant size=3");

        check(search_bitmap(idx_view, buf, pat_wildcard, 4, 0, 0, match_address, addr_ptr),
              "classic bool overload returns true on miss (index=4)");

        // 14b. Pre-parsed vector<uint16_t> & span<const uint16_t> keywords
        std::vector<std::uint16_t> parsed;
        check(!parser_pattern(pat_wildcard, parsed), "parser_pattern pre-parses wildcard signature");
        std::span<const std::uint16_t> parsed_span{ parsed };
        check(find_nth(idx_view, buf, parsed, 2) == buf.data() + pos_cross_2 &&
              find_nth<word_layout>(wm_view, buf, parsed_span, 3) == buf.data() + pos_tail,
              "pre-parsed vector & span keywords match across tile_layout and word_layout");

        // 14c. < 2 exact-byte anchor rejection parity with search_pattern
        check(search_bitmap(idx_view, buf, "?? ??") == buf.data() + buf.size() &&
              search_bitmap(idx_view, buf, "48 ?? ??") == buf.data() + buf.size() &&
              search_bitmap(idx_view, buf, "5? ?9 ??") == buf.data() + buf.size() &&
              search_bitmap(idx_view, buf, "48 ?? ??", 1, 0, 0, match_address, addr_ptr),
              "< 2 exact-byte anchors rejected identically to search_pattern");

        // 14d. Empty index fallback across all 3 overload families
        bitmap_gram_view empty_view{};
        const std::uint8_t* empty_addr = nullptr;
        check(!search_bitmap(empty_view, buf, pat_wildcard, 1, 0, 0, match_address, empty_addr) &&
              empty_addr == buf.data() + pos_cross_1 &&
              search_bitmap(empty_view, buf, pat_wildcard, 2) == buf.data() + pos_cross_2 &&
              search_bitmap(empty_view, buf, pat_call, as_relative{}) == buf.data() + pos_call + 5 + 0x20,
              "empty index falls back cleanly across bool, pointer, and result-spec overloads");

        // 14e. Invalid / unsupported simd_mode guard across tile_layout, word_layout, and 0-2-gram fallback
        const auto bad_mode = static_cast<simd_mode>(99);
        check(search_bitmap(idx_view, buf, pat_wildcard, 1, bad_mode) == buf.data() + buf.size() &&
              search_bitmap<word_layout>(wm_view, buf, pat_wildcard, 1, bad_mode) == buf.data() + buf.size() &&
              search_bitmap(idx_view, buf, "48 ?? 8B ?? 57 ?? C3 ?? 90", 1, bad_mode) == buf.data() + buf.size(),
              "invalid simd_mode guarded uniformly across tile_layout, word_layout, and 0-2-gram fallback");
    }

    // --- Test 15: Outer-loop cursor resumption on false-positive pages & cross-word run coalescing ---
    {
        constexpr std::size_t cur_buf_size = 512ULL * 1024ULL; // 128 x 4 KiB pages (2 x 64-page words)
        std::vector<std::uint8_t> cbuf(cur_buf_size, 0x00u);

        // Target signature: "DE AD ?? BE EF ?? CA FE"
        // Page 2 (word 0): scatter all three 2-grams ("DE AD", "BE EF", "CA FE") far apart -> false-positive page!
        cbuf[2 * 4096 + 32]  = 0xDEu; cbuf[2 * 4096 + 33]  = 0xADu;
        cbuf[2 * 4096 + 512] = 0xBEu; cbuf[2 * 4096 + 513] = 0xEFu;
        cbuf[2 * 4096 + 900] = 0xCAu; cbuf[2 * 4096 + 901] = 0xFEu;

        // Page 63 -> Page 64 (crosses 64-page word 0 -> word 1) AND Page 64 -> Page 65 (adjacent run):
        // Place 3 true matches across consecutive pages 63, 64, 65 + another false-positive on page 64
        const std::array<std::uint8_t, 8> true_seq = { 0xDE, 0xAD, 0x11, 0xBE, 0xEF, 0x22, 0xCA, 0xFE };
        const std::size_t hit_a = 63 * 4096 + 4092; // crosses page 63 -> page 64 (word 0 -> word 1)
        const std::size_t hit_b = 64 * 4096 + 200;  // inside page 64
        const std::size_t hit_c = 65 * 4096 - 3;    // crosses page 64 -> page 65
        const std::size_t hit_d = 110 * 4096 + 77;  // isolated later page in word 1
        std::memcpy(cbuf.data() + hit_a, true_seq.data(), true_seq.size());
        std::memcpy(cbuf.data() + hit_b, true_seq.data(), true_seq.size());
        std::memcpy(cbuf.data() + hit_c, true_seq.data(), true_seq.size());
        std::memcpy(cbuf.data() + hit_d, true_seq.data(), true_seq.size());

        const std::string pat_cur = "DE AD ?? BE EF ?? CA FE";
        const bitmap_gram c_tm = bitmap_compiler::build(cbuf, 4096, simd_mode::auto_select, bitmap_layout::by_tile);
        const bitmap_gram c_wm = bitmap_compiler::build(cbuf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram_view c_tm_view = bitmap_view(c_tm);
        const bitmap_gram_view c_wm_view = bitmap_view(c_wm);

        check(search_bitmap(c_tm_view, cbuf, pat_cur, 1) == cbuf.data() + hit_a &&
              search_bitmap<word_layout>(c_wm_view, cbuf, pat_cur, 1) == cbuf.data() + hit_a,
              "cursor skips false-positive page 2 and hits cross-word match 1");

        check(find_nth(c_tm_view, cbuf, pat_cur, 2) == cbuf.data() + hit_b &&
              find_nth<word_layout>(c_wm_view, cbuf, pat_cur, 2) == cbuf.data() + hit_b &&
              find_nth(c_tm_view, cbuf, pat_cur, 3) == cbuf.data() + hit_c &&
              find_nth<word_layout>(c_wm_view, cbuf, pat_cur, 3) == cbuf.data() + hit_c &&
              find_nth(c_tm_view, cbuf, pat_cur, 4) == cbuf.data() + hit_d &&
              find_nth<word_layout>(c_wm_view, cbuf, pat_cur, 4) == cbuf.data() + hit_d &&
              find_nth(c_tm_view, cbuf, pat_cur, 5) == cbuf.data() + cbuf.size() &&
              find_nth<word_layout>(c_wm_view, cbuf, pat_cur, 5) == cbuf.data() + cbuf.size(),
              "cross-word contiguous page-run coalescing preserves exact match order 1..4");

        std::vector<const std::uint8_t*> tm_all, wm_all, ref_all;
        search_bitmap(c_tm_view, cbuf, pat_cur, [&](const std::uint8_t* p) { tm_all.push_back(p); return false; });
        search_bitmap<word_layout>(c_wm_view, cbuf, pat_cur, [&](const std::uint8_t* p) { wm_all.push_back(p); return false; });
        search_pattern(cbuf, pat_cur, [&](const std::uint8_t* p) { ref_all.push_back(p); return false; });
        check(tm_all == ref_all && wm_all == ref_all && ref_all.size() == 4,
              "filter enumeration across false-positive & coalesced cross-word runs matches search_pattern 1:1");
    }

    // --- Test 16: Differential sync (memory sync + file sync_to_file) via shared run_word_blocks ---
    {
        const auto files_match_fresh = [&](const std::filesystem::path& synced_path,
                                           const std::vector<std::uint8_t>& cur_data) -> bool {
            const auto ref_path = std::filesystem::temp_directory_path() / "libhit_sync_ref.hit";
            const bool built = bitmap_file::build_to_file(
                cur_data, ref_path, 4096, simd_mode::auto_select, bitmap_layout::by_word);
            bitmap_mmap a{}, b{};
            const bool ok = built && mmap_open(a, synced_path) && mmap_open(b, ref_path) &&
                            a.size == b.size && std::memcmp(a.ptr, b.ptr, a.size) == 0;
            mmap_close(a);
            mmap_close(b);
            std::error_code rm_ec;
            std::filesystem::remove(ref_path, rm_ec);
            return ok;
        };

        // 16a. Memory sync(): unchanged, in-place + cross-word boundary, and guard checks
        std::vector<std::uint8_t> sbuf = buf;
        bitmap_gram mem_wm = bitmap_compiler::build(sbuf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram mem_tm = bitmap_compiler::build(sbuf, 4096, simd_mode::auto_select, bitmap_layout::by_tile);
        check(bitmap_compiler::sync(mem_wm, sbuf), "memory sync() succeeds on unchanged buffer");

        // Flip byte 0 of word 1 (must also update word 0's cross-page 2-gram) and patch word 3
        sbuf[64 * 4096] ^= 0xFFu;
        sbuf[192 * 4096 + 123] = 0xAAu;
        sbuf[192 * 4096 + 124] = 0xBBu;
        const bitmap_gram mem_ref = bitmap_compiler::build(sbuf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        check(bitmap_compiler::sync(mem_wm, sbuf) &&
              mem_wm.size == mem_ref.size &&
              std::memcmp(mem_wm.data.get(), mem_ref.data.get(), mem_ref.size) == 0,
              "memory sync() matches fresh build bit-for-bit across cross-word edit");

        // Reject by_tile and size mismatch cleanly
        std::vector<std::uint8_t> sbuf_grown = sbuf;
        sbuf_grown.resize(sbuf_grown.size() + 16, 0x33u);
        bitmap_gram tm_copy = bitmap_compiler::build(sbuf, 4096, simd_mode::auto_select, bitmap_layout::by_tile);
        check(!bitmap_compiler::sync(tm_copy, sbuf) &&
              !bitmap_compiler::sync(mem_wm, sbuf_grown),
              "memory sync() rejects by_tile and size-changed buffers");
        (void)mem_tm;

        // 16b. Disk sync_to_file(): unchanged, in-place, tail append (same & new word), middle insert, truncate
        const auto sync_path = std::filesystem::temp_directory_path() / "libhit_sync_test.hit";
        std::vector<std::uint8_t> fbuf = buf;
        check(bitmap_file::build_to_file(fbuf, sync_path, 4096, simd_mode::auto_select, bitmap_layout::by_word),
              "sync_to_file() initial build_to_file succeeds");

        // Unchanged
        check(bitmap_file::sync_to_file(fbuf, sync_path) && files_match_fresh(sync_path, fbuf),
              "sync_to_file() unchanged matches fresh build bit-for-bit");

        // In-place + cross-word boundary edit
        fbuf[64 * 4096] ^= 0x5Au;
        fbuf[128 * 4096 + 4095] = 0xDEu;
        fbuf[129 * 4096 + 0] = 0xADu;
        check(bitmap_file::sync_to_file(fbuf, sync_path) && files_match_fresh(sync_path, fbuf),
              "sync_to_file() in-place & cross-word edit matches fresh build bit-for-bit");

        // Tail append crossing into a new word (256 pages -> 270 pages = 5 words)
        const std::size_t old_len = fbuf.size();
        fbuf.resize(old_len + 14 * 4096 + 77, 0xCCu);
        fbuf[old_len - 1] = 0xBEu;
        fbuf[old_len] = 0xEFu;
        check(bitmap_file::sync_to_file(fbuf, sync_path) && files_match_fresh(sync_path, fbuf),
              "sync_to_file() cross-word tail append matches fresh build bit-for-bit");

        // Middle insert (non-page-aligned shift!)
        const std::vector<std::uint8_t> ins(333, 0x77u);
        fbuf.insert(fbuf.begin() + (70 * 4096 + 19), ins.begin(), ins.end());
        check(bitmap_file::sync_to_file(fbuf, sync_path) && files_match_fresh(sync_path, fbuf),
              "sync_to_file() middle insert matches fresh build bit-for-bit");

        // Truncate down to 1.5 words (96 pages -> 2 words)
        fbuf.resize(96 * 4096 + 500);
        check(bitmap_file::sync_to_file(fbuf, sync_path) && files_match_fresh(sync_path, fbuf),
              "sync_to_file() truncate (with file shrink) matches fresh build bit-for-bit");

        std::error_code sync_ec;
        std::filesystem::remove(sync_path, sync_ec);

        // 16c. sync_file(bitmap_path, target_path): streaming single-word source read (no mmap / full load)
        const auto data_path = std::filesystem::temp_directory_path() / "libhit_sync_data.bin";
        const auto write_data_file = [&](const std::vector<std::uint8_t>& bytes) -> bool {
            std::ofstream ofs(data_path, std::ios::binary | std::ios::trunc);
            return ofs && static_cast<bool>(ofs.write(
                reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size())));
        };

        std::vector<std::uint8_t> df = buf;
        check(write_data_file(df) &&
              bitmap_file::build_to_file(df, sync_path, 4096, simd_mode::auto_select, bitmap_layout::by_word),
              "sync_file() initial setup succeeds");

        // Unchanged
        check(bitmap_file::sync_file(sync_path, data_path) && files_match_fresh(sync_path, df),
              "sync_file() unchanged matches fresh build bit-for-bit");

        // Cross-word edit + tail append
        df[64 * 4096] ^= 0x3Cu;
        const std::size_t df_old = df.size();
        df.resize(df_old + 10 * 4096 + 1, 0x99u); // also exercises +1 tail page edge
        df[df_old - 1] = 0x12u;
        df[df_old] = 0x34u;
        check(write_data_file(df) &&
              bitmap_file::sync_file(sync_path, data_path) &&
              files_match_fresh(sync_path, df),
              "sync_file() cross-word edit & tail append matches fresh build bit-for-bit");

        // Truncate + missing / tiny target_path guards
        df.resize(65 * 4096 + 17);
        check(write_data_file(df) &&
              bitmap_file::sync_file(sync_path, data_path) &&
              files_match_fresh(sync_path, df),
              "sync_file() truncate matches fresh build bit-for-bit");

        const auto missing_path = std::filesystem::temp_directory_path() / "libhit_sync_missing.bin";
        std::filesystem::remove(missing_path, sync_ec);
        check(!bitmap_file::sync_file(sync_path, missing_path),
              "sync_file() rejects missing target_path");

        check(write_data_file(std::vector<std::uint8_t>{ 0x42u }) &&
              !bitmap_file::sync_file(sync_path, data_path),
              "sync_file() rejects < 2 byte target_path");

        std::filesystem::remove(sync_path, sync_ec);
        std::filesystem::remove(data_path, sync_ec);
    }

    // --- Test 17: Multi-threaded build (memory + lock-free per-thread fstream file writes) ---
    {
        const auto mt_matches_mem = [](const bitmap_gram& a, const bitmap_gram& b) -> bool {
            return !bitmap_empty(a) && !bitmap_empty(b) &&
                   a.size == b.size &&
                   std::memcmp(a.data.get(), b.data.get(), a.size) == 0;
        };

        // 17a. by_word (4 words on 1 MiB / 4 KiB pages) across threads=0/1/2/4
        const bitmap_gram ref_word = bitmap_compiler::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word);
        const bitmap_gram mt_w0 = bitmap_compiler_mt::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word, 0);
        const bitmap_gram mt_w1 = bitmap_compiler_mt::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word, 1);
        const bitmap_gram mt_w2 = bitmap_compiler_mt::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word, 2);
        const bitmap_gram mt_w4 = bitmap_compiler_mt::build(buf, 4096, simd_mode::auto_select, bitmap_layout::by_word, 4);
        check(mt_matches_mem(mt_w0, ref_word) &&
              mt_matches_mem(mt_w1, ref_word) &&
              mt_matches_mem(mt_w2, ref_word) &&
              mt_matches_mem(mt_w4, ref_word),
              "bitmap_compiler_mt::build(by_word) matches single-thread bit-for-bit (threads=0/1/2/4)");

        // 17b. Lock-free multi-fstream build_to_file(by_word)
        const auto mt_word_path = std::filesystem::temp_directory_path() / "libhit_mt_word.hit";
        bitmap_mmap mt_mm{};
        const bool mt_wfile_ok =
            bitmap_compiler_mt::build_to_file(buf, mt_word_path, 4096, simd_mode::auto_select, bitmap_layout::by_word, 4) &&
            mmap_open(mt_mm, mt_word_path) &&
            mt_mm.size == ref_word.size &&
            std::memcmp(mt_mm.ptr, ref_word.data.get(), ref_word.size) == 0;
        mmap_close(mt_mm);
        check(mt_wfile_ok, "bitmap_compiler_mt::build_to_file(by_word) lock-free writes match bit-for-bit");

        // 17c. Multi-tile by_tile (5 MiB / 1 KiB pages = 5120 pages = 80 words = 2 tiles)
        std::vector<std::uint8_t> big(5ULL * 1024ULL * 1024ULL);
        std::mt19937_64 big_rng(0x17C0FFEEULL);
        for (std::size_t i = 0; i < big.size(); i += sizeof(std::uint64_t)) {
            const std::uint64_t v = big_rng();
            std::memcpy(big.data() + i, &v, sizeof(v));
        }
        const bitmap_gram ref_tile = bitmap_compiler::build(big, 1024, simd_mode::auto_select, bitmap_layout::by_tile);
        const bitmap_gram mt_t2 = bitmap_compiler_mt::build(big, 1024, simd_mode::auto_select, bitmap_layout::by_tile, 2);
        check(mt_matches_mem(mt_t2, ref_tile),
              "bitmap_compiler_mt::build(by_tile) multi-tile matches single-thread bit-for-bit");

        const auto mt_tile_path = std::filesystem::temp_directory_path() / "libhit_mt_tile.hit";
        const bool mt_tfile_ok =
            bitmap_compiler_mt::build_to_file(big, mt_tile_path, 1024, simd_mode::auto_select, bitmap_layout::by_tile, 2) &&
            mmap_open(mt_mm, mt_tile_path) &&
            mt_mm.size == ref_tile.size &&
            std::memcmp(mt_mm.ptr, ref_tile.data.get(), ref_tile.size) == 0;
        mmap_close(mt_mm);
        check(mt_tfile_ok, "bitmap_compiler_mt::build_to_file(by_tile) multi-tile lock-free writes match bit-for-bit");

        // 17d. Asio coroutine disk-to-disk build_file_to_file (by_word & by_tile, Unicode path)
        const auto mt_src_path = std::filesystem::temp_directory_path() / u8"libhit_mt_src_\u7d22\u5f15.bin";
        const auto mt_f2f_word = std::filesystem::temp_directory_path() / u8"libhit_mt_f2f_word_\u7d22\u5f15.hit";
        const auto mt_f2f_tile = std::filesystem::temp_directory_path() / u8"libhit_mt_f2f_tile_\u7d22\u5f15.hit";
        {
            std::ofstream src_ofs(mt_src_path, std::ios::binary | std::ios::trunc);
            check(src_ofs && static_cast<bool>(src_ofs.write(
                      reinterpret_cast<const char*>(big.data()),
                      static_cast<std::streamsize>(big.size()))),
                  "bitmap_compiler_mt test source file written");
        }
        const bitmap_gram ref_big_word = bitmap_compiler::build(big, 1024, simd_mode::auto_select, bitmap_layout::by_word);
        const bool f2f_w_ok =
            bitmap_compiler_mt::build_file_to_file(mt_src_path, mt_f2f_word, 1024, simd_mode::auto_select, bitmap_layout::by_word, 4) &&
            mmap_open(mt_mm, mt_f2f_word) &&
            mt_mm.size == ref_big_word.size &&
            std::memcmp(mt_mm.ptr, ref_big_word.data.get(), ref_big_word.size) == 0;
        mmap_close(mt_mm);
        const bool f2f_t_ok =
            bitmap_compiler_mt::build_file_to_file(mt_src_path, mt_f2f_tile, 1024, simd_mode::auto_select, bitmap_layout::by_tile, 4) &&
            mmap_open(mt_mm, mt_f2f_tile) &&
            mt_mm.size == ref_tile.size &&
            std::memcmp(mt_mm.ptr, ref_tile.data.get(), ref_tile.size) == 0;
        mmap_close(mt_mm);
        check(f2f_w_ok && f2f_t_ok,
              "bitmap_compiler_mt::build_file_to_file(by_word & by_tile, Unicode path) matches bit-for-bit");

        std::error_code mt_ec;
        std::filesystem::remove(mt_word_path, mt_ec);
        std::filesystem::remove(mt_tile_path, mt_ec);
        std::filesystem::remove(mt_src_path, mt_ec);
        std::filesystem::remove(mt_f2f_word, mt_ec);
        std::filesystem::remove(mt_f2f_tile, mt_ec);
    }

    std::error_code ec;
    std::filesystem::remove(tmp_path, ec);

    std::cout << "\nResult: " << (g_failures == 0 ? "ALL PASSED" : "FAILED")
              << " (failures=" << g_failures << ")\n";
    return g_failures == 0 ? 0 : 1;
}
