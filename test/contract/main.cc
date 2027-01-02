#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>
#include <hex_bitmap_file.hpp>
#include <hex_bitmap_mmap.hpp>
#include <hex_match.hpp>

namespace
{
    const char* mode_name(simd_mode m) noexcept
    {
        switch (m) {
            case simd_mode::auto_select: return "auto_select";
            case simd_mode::scalar:      return "scalar";
            case simd_mode::sse2:        return "sse2";
            case simd_mode::sse41:       return "sse41";
            case simd_mode::avx2:        return "avx2";
            case simd_mode::avx512:      return "avx512";
            case simd_mode::neon:        return "neon";
        }
        return "unknown";
    }

    // Build a deterministic 768-byte test buffer (with >= 256B readable tail for SIMD)
    // containing known instruction sequences, strings, and constants.
    struct ContractTest : public ::testing::Test
    {
        static constexpr std::size_t kScanSize = 512;
        static constexpr std::size_t kPadSize = 256; // safe for SSE/AVX2/AVX-512 over-read
        std::array<std::uint8_t, kScanSize + kPadSize> mem{};

        // Known offsets inside [0, kScanSize)
        static constexpr std::size_t kCallOff1   = 0x20;  // E8 rel32 -> 0x120
        static constexpr std::size_t kCallTarget = 0x120;
        static constexpr std::size_t kCallOff2   = 0x80;  // E8 rel32 -> 0x120 (duplicate pattern)
        static constexpr std::size_t kJccOff     = 0xC0;  // 0F 84 rel32 -> 0x120
        static constexpr std::size_t kShortJmp   = 0xE0;  // EB FE (self-loop)
        static constexpr std::size_t kMovImm64   = 0x100; // 48 B8 <u64>
        static constexpr std::size_t kTargetData = 0x120; // u32 = 0xDEADBEEF
        static constexpr std::size_t kRipMov     = 0x140; // 8B 05 rel32 -> kRipValue
        static constexpr std::size_t kRipValue   = 0x160; // u32 = 0x12345678
        static constexpr std::size_t kStrOff     = 0x180; // "libhit_api_ok\0tail"
        static constexpr std::size_t kNearEnd    = 0x1E0; // 48 89 5C 24 08 (near end of scan range)
        static constexpr std::size_t kNibbleOff  = 0x1C0; // 5A ?9 test bytes

        static constexpr std::uint64_t kImm64Val = 0x1122334455667788ULL;
        static constexpr std::uint32_t kRipVal   = 0x12345678u;
        static constexpr const char*   kPatCall  = "E8 ?? ?? ?? ?? 48 85 C0";
        static constexpr const char*   kPatMiss  = "CA FE BA BE DE AD BE EF";

        void SetUp() override
        {
            mem.fill(0x90); // NOP padding

            // Call #1: E8 rel32 -> kCallTarget
            write_u8(kCallOff1, 0xE8);
            write_i32(kCallOff1 + 1, static_cast<std::int32_t>(kCallTarget - (kCallOff1 + 5)));
            write_u8(kCallOff1 + 5, 0x48);
            write_u8(kCallOff1 + 6, 0x85);
            write_u8(kCallOff1 + 7, 0xC0);

            // Call #2 (same surrounding bytes E8 ?? ?? ?? ?? 48 85 C0)
            write_u8(kCallOff2, 0xE8);
            write_i32(kCallOff2 + 1, static_cast<std::int32_t>(kCallTarget - (kCallOff2 + 5)));
            write_u8(kCallOff2 + 5, 0x48);
            write_u8(kCallOff2 + 6, 0x85);
            write_u8(kCallOff2 + 7, 0xC0);

            // Conditional jump: 0F 84 rel32 -> kCallTarget (6-byte instruction, disp at +2)
            write_u8(kJccOff, 0x0F);
            write_u8(kJccOff + 1, 0x84);
            write_i32(kJccOff + 2, static_cast<std::int32_t>(kCallTarget - (kJccOff + 6)));

            // Short jump: EB FE (self-loop, disp = -2 at +1, instr_size = 2)
            write_u8(kShortJmp, 0xEB);
            write_u8(kShortJmp + 1, 0xFE);

            // 64-bit immediate: 48 B8 <kImm64Val>
            write_u8(kMovImm64, 0x48);
            write_u8(kMovImm64 + 1, 0xB8);
            std::memcpy(mem.data() + kMovImm64 + 2, &kImm64Val, sizeof(kImm64Val));

            // Target data block
            std::uint32_t d32 = 0xDEADBEEFu;
            std::memcpy(mem.data() + kTargetData, &d32, sizeof(d32));

            // RIP-relative mov eax, [rip + disp32]
            write_u8(kRipMov, 0x8B);
            write_u8(kRipMov + 1, 0x05);
            write_i32(kRipMov + 2, static_cast<std::int32_t>(kRipValue - (kRipMov + 6)));
            std::memcpy(mem.data() + kRipValue, &kRipVal, sizeof(kRipVal));

            // Null-terminated C string
            const char msg[] = "libhit_api_ok\0tail";
            std::memcpy(mem.data() + kStrOff, msg, sizeof(msg));

            // Nibble wildcard sequence
            const std::uint8_t nib[] = { 0x5A, 0x39, 0xA5, 0x0F };
            std::memcpy(mem.data() + kNibbleOff, nib, sizeof(nib));

            // Near-end prologue
            const std::uint8_t pro[] = { 0x48, 0x89, 0x5C, 0x24, 0x08 };
            std::memcpy(mem.data() + kNearEnd, pro, sizeof(pro));
        }

        std::uint8_t* begin() noexcept { return mem.data(); }
        std::uint8_t* end() noexcept { return mem.data() + kScanSize; }
        const std::uint8_t* cbegin() const noexcept { return mem.data(); }
        const std::uint8_t* cend() const noexcept { return mem.data() + kScanSize; }

    private:
        void write_u8(std::size_t off, std::uint8_t v) noexcept { mem[off] = v; }
        void write_i32(std::size_t off, std::int32_t v) noexcept { std::memcpy(mem.data() + off, &v, sizeof(v)); }
    };

    struct StopOnNth
    {
        std::size_t target;
        bool operator()(const std::uint8_t*, std::size_t nth) const noexcept { return nth == target; }
    };

    struct Collector
    {
        std::vector<const std::uint8_t*> hits;
        bool on_hit_1(const std::uint8_t* p) { hits.push_back(p); return false; }
        bool on_hit_2(const std::uint8_t* p, std::size_t nth) { hits.push_back(p); return nth == 2; }
    };

    struct PacketHeader
    {
        std::uint8_t op;
        std::uint8_t reg;
        std::uint32_t low;
    };
}

// 1. Pattern Parsing (parser_pattern)
TEST(PatternParsingTest, MixedWhitespaceAndWildcards)
{
    std::vector<std::uint16_t> words;
    ASSERT_FALSE(parser_pattern("48\t8B\n??  5? ?9 ? F", words));
    ASSERT_EQ(words.size(), 7u);
    EXPECT_EQ(words[0], 0xFF48);
    EXPECT_EQ(words[2], 0x0000);
    EXPECT_EQ(words[3], 0xF050);
    EXPECT_EQ(words[4], 0x0F09);
    EXPECT_EQ(words[5], 0x0000);
    EXPECT_EQ(words[6], 0xFF0F);
}

TEST(PatternParsingTest, RejectsInvalidPatterns)
{
    std::vector<std::uint16_t> bad;
    EXPECT_TRUE(parser_pattern("", bad));
    EXPECT_TRUE(parser_pattern("48 ZZ", bad));
    EXPECT_TRUE(parser_pattern("48 123", bad));
}

// 2. Legacy 8/9/10-arg search_pattern
TEST_F(ContractTest, LegacySearchOverloads)
{
    void* addr = nullptr;
    EXPECT_FALSE(search_pattern(begin(), end(), kPatCall, 1, 0, 0, match_address, addr));
    EXPECT_EQ(addr, begin() + kCallOff1);

    std::uintptr_t target = 0;
    EXPECT_FALSE(search_pattern(begin(), end(), kPatCall, 1, 0, 0, match_imm, target,
                                details::filter_default{}, simd_mode::sse2));
    EXPECT_EQ(target, reinterpret_cast<std::uintptr_t>(begin() + kCallTarget));

    std::uint8_t c1 = 0;
    std::uint16_t c2 = 0;
    std::uint32_t c4 = 0;
    std::uint64_t c8 = 0;
    EXPECT_FALSE(search_pattern(begin(), end(), "48 B8 ?? ??", 1, 0, 1, match_constant, c1));
    EXPECT_EQ(c1, 0x48);
    EXPECT_FALSE(search_pattern(begin(), end(), "48 B8 ?? ??", 1, 0, 2, match_constant, c2));
    EXPECT_EQ(c2, 0xB848);
    EXPECT_FALSE(search_pattern(begin(), end(), "48 B8 ?? ??", 1, 2, 4, match_constant, c4));
    EXPECT_EQ(c4, static_cast<std::uint32_t>(kImm64Val));
    EXPECT_FALSE(search_pattern(begin(), end(), "48 B8 ?? ??", 1, 2, 8, match_constant, c8));
    EXPECT_EQ(c8, kImm64Val);

    void* miss = nullptr;
    EXPECT_TRUE(search_pattern(begin(), end(), kPatMiss, 1, 0, 0, match_address, miss));
}

// 3. Pre-parsed Patterns & All Available ISAs
TEST_F(ContractTest, PreParsedPatternsAndAvailableIsas)
{
    std::vector<std::uint16_t> pre;
    ASSERT_FALSE(parser_pattern("48 89 5C 24 08", pre));
    std::span<const std::uint16_t> pre_span(pre);

    void* p_scalar = nullptr;
    EXPECT_FALSE(search_pattern(begin(), end(), pre, 1, 0, 0,
                                match_address, p_scalar, details::filter_default{}, simd_mode::scalar));
    EXPECT_EQ(p_scalar, begin() + kNearEnd);

    void* p_sse2 = nullptr;
    EXPECT_FALSE(search_pattern(begin(), end(), pre_span, 1, 0, 0,
                                match_address, p_sse2, nullptr, simd_mode::sse2));
    EXPECT_EQ(p_sse2, p_scalar);

    auto verify_mode = [&](simd_mode m) {
        auto* hit = search_pattern(begin(), end(), kPatCall, 2, m);
        EXPECT_EQ(hit, begin() + kCallOff2) << "mode=" << mode_name(m);
    };

    verify_mode(simd_mode::auto_select);
    verify_mode(simd_mode::scalar);
#if HEXMATCH_HAS_SSE2
    verify_mode(simd_mode::sse2);
#endif
    if (details::cpu_ok<details::sse41>()) verify_mode(simd_mode::sse41);
    if (details::cpu_ok<details::avx2>())  verify_mode(simd_mode::avx2);
#if HEXMATCH_HAS_AVX512
    if (details::cpu_ok<details::avx512>()) verify_mode(simd_mode::avx512);
#endif
#if HEXMATCH_HAS_NEON
    if (details::cpu_ok<details::neon>()) verify_mode(simd_mode::neon);
#endif
}

// 4. STL Pointer-Pair Overloads (Type & const Preservation)
TEST_F(ContractTest, PointerPairTypeAndConstPreservation)
{
    auto p_mut = search_pattern(begin(), end(), kPatCall);
    static_assert(std::is_same_v<decltype(p_mut), std::uint8_t*>);
    EXPECT_EQ(p_mut, begin() + kCallOff1);

    auto p_const = search_pattern(cbegin(), cend(), kPatCall);
    static_assert(std::is_same_v<decltype(p_const), const std::uint8_t*>);
    EXPECT_EQ(p_const, begin() + kCallOff1);

    auto* cchar_b = reinterpret_cast<const char*>(cbegin());
    auto* cchar_e = reinterpret_cast<const char*>(cend());
    auto p_char = search_pattern(cchar_b, cchar_e, kPatCall);
    static_assert(std::is_same_v<decltype(p_char), const char*>);
    EXPECT_EQ(p_char, cchar_b + kCallOff1);

    auto ib = reinterpret_cast<std::uintptr_t>(begin());
    auto ie = reinterpret_cast<std::uintptr_t>(end());
    auto p_int = search_pattern(ib, ie, kPatCall);
    static_assert(std::is_same_v<decltype(p_int), std::uintptr_t>);
    EXPECT_EQ(p_int, ib + kCallOff1);

    EXPECT_EQ(search_pattern(cbegin(), cend(), kPatMiss), cend());
    EXPECT_EQ(search_pattern(cbegin(), cend(), kPatCall, 2, simd_mode::sse2), cbegin() + kCallOff2);
}

// 5. Adaptive Callbacks & Options (Any Order)
TEST_F(ContractTest, AdaptiveCallbacksAndOptions)
{
    std::size_t count = 0;
    auto h_all = search_pattern(begin(), end(), kPatCall, [&](const std::uint8_t*) {
        ++count;
        return false;
    });
    EXPECT_EQ(h_all, end());
    EXPECT_EQ(count, 2u);

    auto h_2arg = search_pattern(begin(), end(), kPatCall, [](const std::uint8_t*, std::size_t nth) {
        return nth == 2;
    });
    EXPECT_EQ(h_2arg, begin() + kCallOff2);

    auto h_oc = search_pattern(begin(), end(), kPatCall,
                               0, simd_mode::sse2,
                               [](const std::uint8_t*, std::size_t nth) { return nth == 2; });
    EXPECT_EQ(h_oc, begin() + kCallOff2);

    auto h_co = search_pattern(begin(), end(), kPatCall,
                               [](const std::uint8_t*, std::size_t nth) { return nth == 2; },
                               0, simd_mode::sse2);
    EXPECT_EQ(h_co, begin() + kCallOff2);

    static auto fn1 = +[](const std::uint8_t* p) -> bool { return p[0] == 0xE8; };
    static auto fn2 = +[](const std::uint8_t*, std::size_t nth) -> bool { return nth == 2; };
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, fn1), begin() + kCallOff1);
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, fn2), begin() + kCallOff2);

    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, StopOnNth{ 2 }), begin() + kCallOff2);

    std::function<bool(const std::uint8_t*, std::size_t)> stdfn =
        [](const std::uint8_t*, std::size_t nth) { return nth == 2; };
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, stdfn), begin() + kCallOff2);

    Collector col;
    auto h_b1 = search_pattern(begin(), end(), kPatCall,
                               std::bind(&Collector::on_hit_1, &col, std::placeholders::_1));
    EXPECT_EQ(h_b1, end());
    EXPECT_EQ(col.hits.size(), 2u);

    col.hits.clear();
    auto h_b2 = search_pattern(begin(), end(), kPatCall,
                               std::bind(&Collector::on_hit_2, &col, std::placeholders::_1, std::placeholders::_2));
    EXPECT_EQ(h_b2, begin() + kCallOff2);
    EXPECT_EQ(col.hits.size(), 2u);

    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, [](const std::uint8_t*, std::size_t nth) -> int {
                  return nth == 2 ? 1 : 0;
              }),
              begin() + kCallOff2);

    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, nullptr),
              begin() + kCallOff2);

    bool (*null_fn1)(const std::uint8_t*) = nullptr;
    bool (*null_fn2)(const std::uint8_t*, std::size_t) = nullptr;
    bool (*null_off1)(std::ptrdiff_t) = nullptr;
    bool (*null_off2)(std::ptrdiff_t, std::size_t) = nullptr;
    std::function<bool(const std::uint8_t*, std::size_t)> empty_stdfn;
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, null_fn1), begin() + kCallOff2);
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, null_fn2), begin() + kCallOff2);
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, null_off1), begin() + kCallOff2);
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, null_off2), begin() + kCallOff2);
    EXPECT_EQ(search_pattern(begin(), end(), kPatCall, 2, simd_mode::auto_select, empty_stdfn), begin() + kCallOff2);
}

// 6. Contiguous STL Containers
TEST_F(ContractTest, ContiguousStlContainers)
{
    std::vector<std::uint8_t> vec(mem.begin(), mem.end());
    const auto& cvec = vec;
    auto hv = search_pattern(vec, kPatCall);
    auto hcv = search_pattern(cvec, kPatCall, 2, simd_mode::sse2);
    static_assert(std::is_same_v<decltype(hv), std::uint8_t*>);
    static_assert(std::is_same_v<decltype(hcv), std::uint8_t*>);
    EXPECT_EQ(hv, vec.data() + kCallOff1);
    EXPECT_EQ(hcv, vec.data() + kCallOff2);

    std::span<const std::uint8_t> sp(mem);
    EXPECT_EQ(search_pattern(sp, kPatCall), sp.data() + kCallOff1);
    EXPECT_EQ(search_pattern(mem, kPatCall), mem.data() + kCallOff1);

    std::vector<std::uint32_t> vec32((mem.size() + 3) / 4, 0);
    std::memcpy(vec32.data(), mem.data(), mem.size());
    EXPECT_EQ(search_pattern(vec32, kPatCall), reinterpret_cast<std::uint8_t*>(vec32.data()) + kCallOff1);

    EXPECT_EQ(search_pattern(mem, "5? ?9 A5 0F", 1, simd_mode::scalar), mem.data() + kNibbleOff);

    std::string str_buf(reinterpret_cast<const char*>(mem.data()), mem.size());
    std::string_view sv_buf(str_buf);
    EXPECT_EQ(search_pattern(str_buf, "6C 69 62 68 69 74"),
              reinterpret_cast<const std::uint8_t*>(str_buf.data()) + kStrOff);
    EXPECT_EQ(search_pattern(sv_buf, "6C 69 62 68 69 74"),
              reinterpret_cast<const std::uint8_t*>(sv_buf.data()) + kStrOff);
}

// 7. Result Specs (resolve_result & search_pattern(..., spec))
TEST_F(ContractTest, ResultSpecs)
{
    auto* a_pos = search_pattern(begin(), end(), kPatCall, as_address{ 1 });
    auto* a_neg = search_pattern(begin(), end(), "48 85 C0", as_address{ -5 });
    auto a_int = resolve_result<std::uintptr_t>(begin() + kCallOff1, as_address{ 1 });
    static_assert(std::is_same_v<decltype(a_int), std::uintptr_t>);
    EXPECT_EQ(a_pos, begin() + kCallOff1 + 1);
    EXPECT_EQ(a_neg, begin() + kCallOff1);
    EXPECT_EQ(a_int, reinterpret_cast<std::uintptr_t>(a_pos));

    auto* r_call = search_pattern(begin(), end(), kPatCall, as_relative{});
    auto* r_jcc = search_pattern(begin(), end(), "0F 84 ?? ?? ?? ??",
                                 as_relative<>{ .disp_offset = 2, .instr_size = 6 });
    auto* r_eb = search_pattern(begin(), end(), "EB FE",
                                as_relative<std::int8_t>{ .disp_offset = 1, .instr_size = 2 });
    EXPECT_EQ(r_call, begin() + kCallTarget);
    EXPECT_EQ(r_jcc, begin() + kCallTarget);
    EXPECT_EQ(r_eb, begin() + kShortJmp);

    auto v64 = search_pattern(begin(), end(), "48 B8 ?? ??", as_value<std::uint64_t>{ 2 });
    auto pkt = search_pattern(begin(), end(), "48 B8 ?? ??", as_value<PacketHeader>{ 0 });
    EXPECT_EQ(v64, kImm64Val);
    EXPECT_EQ(pkt.op, 0x48);
    EXPECT_EQ(pkt.reg, 0xB8);

    auto rva = search_pattern(begin(), end(), kPatCall, as_offset{ .base = begin() });
    EXPECT_EQ(rva, static_cast<std::ptrdiff_t>(kCallOff1));

    auto bytes = search_pattern(begin(), end(), "48 89 5C 24 08", as_bytes{ .offset = 0, .length = 5 });
    ASSERT_EQ(bytes.size(), 5u);
    EXPECT_EQ(bytes[0], 0x48);
    EXPECT_EQ(bytes[4], 0x08);

    auto s_full = search_pattern(begin(), end(), "6C 69 62 68 69 74", as_string{});
    auto s_lim = search_pattern(begin(), end(), "6C 69 62 68 69 74", as_string{ .max_len = 6 });
    EXPECT_EQ(s_full, "libhit_api_ok");
    EXPECT_EQ(s_lim, "libhit");

    auto rv = search_pattern(begin(), end(), "8B 05 ?? ?? ?? ??",
                             as_relative_value<std::uint32_t>{ .disp_offset = 2, .instr_size = 6 });
    EXPECT_EQ(rv, kRipVal);

    EXPECT_EQ(search_pattern(begin(), end(), kPatMiss, as_relative{}), nullptr);
    EXPECT_EQ(search_pattern(begin(), end(), kPatMiss, as_value<std::uint32_t>{}), 0u);
    EXPECT_TRUE(search_pattern(begin(), end(), kPatMiss, as_bytes{ 0, 4 }).empty());
    EXPECT_TRUE(search_pattern(begin(), end(), kPatMiss, as_string{}).empty());
}

// 8. Boundary & Negative Cases
TEST_F(ContractTest, BoundaryAndNegativeCases)
{
    EXPECT_EQ(search_pattern(begin(), begin(), kPatCall), begin());
    EXPECT_EQ(search_pattern(end(), begin(), kPatCall), begin());
    EXPECT_EQ(search_pattern(begin(), begin() + 2, kPatCall), begin() + 2);
    EXPECT_EQ(search_pattern(begin(), end(), "?? 5? ?9 ??"), end());
    EXPECT_EQ(search_pattern(begin(), end(), "48 GG 89"), end());
    EXPECT_EQ(search_pattern(begin(), end(), ""), end());
}

namespace
{
    bool g_build_index = false;

    bool env_flag_enabled(const char* name)
    {
#ifdef _WIN32
        char* val = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&val, &len, name) != 0 || !val)
            return true;
        bool enabled = (val[0] == '1');
        std::free(val);
        return enabled;
#else
        const char* val = std::getenv(name);
        return val && val[0] == '1';
#endif
    }

    std::filesystem::path test_data_dir()
    {
        return std::filesystem::path(__FILE__).parent_path().parent_path() / "data";
    }

    std::vector<simd_mode> available_modes()
    {
        std::vector<simd_mode> modes;
        modes.push_back(simd_mode::auto_select);
        modes.push_back(simd_mode::scalar);
#if HEXMATCH_HAS_SSE2
        modes.push_back(simd_mode::sse2);
#endif
        if (details::cpu_ok<details::sse41>())
            modes.push_back(simd_mode::sse41);
        if (details::cpu_ok<details::avx2>())
            modes.push_back(simd_mode::avx2);
#if HEXMATCH_HAS_AVX512
        if (details::cpu_ok<details::avx512>())
            modes.push_back(simd_mode::avx512);
#endif
#if HEXMATCH_HAS_NEON
        if (details::cpu_ok<details::neon>())
            modes.push_back(simd_mode::neon);
#endif
        return modes;
    }

    void run_large_asm_contract(const char* filename,
                                bool expect_no_zeros,
                                const std::vector<const char*>& patterns)
    {
        constexpr std::size_t kExpectedSize = 64ULL * 1024ULL * 1024ULL;
        std::filesystem::path data_path = test_data_dir() / filename;
        std::filesystem::path hit_path = data_path;
        hit_path.replace_extension(".hit");

        std::cout << "[DATA ] loading " << data_path.string() << "\n";

        bitmap_mmap data_map{};
        if (!mmap_open(data_map, data_path)) {
            GTEST_SKIP() << "missing test data file: " << data_path.string();
        }

        // RAII close on exit.
        struct mmap_guard {
            bitmap_mmap& m;
            ~mmap_guard() { mmap_close(m); }
        } data_guard{ data_map };

        ASSERT_EQ(data_map.size, kExpectedSize) << "unexpected size for " << filename;

        std::uint8_t* data_begin = data_map.ptr;
        std::uint8_t* data_end = data_map.ptr + data_map.size;

        // Verify zero-byte distribution matches the file contract.
        std::size_t zero_count = 0;
        for (std::size_t i = 0; i < data_map.size; ++i) {
            if (data_begin[i] == 0)
                ++zero_count;
        }
        double zero_pct = 100.0 * static_cast<double>(zero_count) / static_cast<double>(data_map.size);
        std::cout << "[DATA ] size=" << data_map.size << " B, zeros=" << zero_count
                  << " (" << zero_pct << "%)\n";

        if (expect_no_zeros) {
            EXPECT_EQ(zero_count, 0u) << filename << " must not contain 0x00 bytes";
        } else {
            EXPECT_GT(zero_pct, 50.0) << filename << " should contain heavy 0x00 density";
        }

        // Cross-check search_pattern across all available ISAs against scalar baseline.
        std::vector<simd_mode> modes = available_modes();
        std::vector<std::uint8_t*> baseline_hits;
        std::vector<std::uint8_t*> baseline_hits_2;

        for (const char* pat : patterns) {
            std::uint8_t* ref1 = search_pattern(data_begin, data_end, pat, 1, simd_mode::scalar);
            std::uint8_t* ref2 = search_pattern(data_begin, data_end, pat, 2, simd_mode::scalar);
            baseline_hits.push_back(ref1);
            baseline_hits_2.push_back(ref2);

            for (simd_mode m : modes) {
                EXPECT_EQ(search_pattern(data_begin, data_end, pat, 1, m), ref1)
                    << "file=" << filename << " pat=\"" << pat << "\" index=1 mode=" << mode_name(m);
                EXPECT_EQ(search_pattern(data_begin, data_end, pat, 2, m), ref2)
                    << "file=" << filename << " pat=\"" << pat << "\" index=2 mode=" << mode_name(m);
            }
        }

        // Verify guaranteed miss across all ISAs.
        const char* miss_pat = "DE AD BE EF CA FE BA BE 13 37 42 24";
        for (simd_mode m : modes) {
            EXPECT_EQ(search_pattern(data_begin, data_end, miss_pat, 1, m), data_end)
                << "file=" << filename << " miss mode=" << mode_name(m);
        }

        // By default we do NOT build the bitmap index array.
        // Pass --build-index or set LIBHIT_BUILD_INDEX=1 to build synchronously.
        if (g_build_index) {
            std::cout << "[BUILD] synchronously building index " << hit_path.string()
                      << " (page_size=4096) ...\n" << std::flush;
            auto t0 = std::chrono::steady_clock::now();
            bool ok = bitmap_file::build_to_file(data_begin, data_map.size, hit_path, 4096);
            auto t1 = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            ASSERT_TRUE(ok) << "bitmap_file::build_to_file failed for " << hit_path.string();
            std::cout << "[BUILD] completed " << hit_path.string()
                      << " in " << ms << " ms\n";
        } else if (!std::filesystem::exists(hit_path)) {
            std::cout << "[INFO ] index build disabled by default (skipping "
                      << hit_path.filename().string()
                      << "); pass --build-index or set LIBHIT_BUILD_INDEX=1 to build synchronously.\n";
            return;
        }

        // If the index exists (just built or pre-existing), validate search_bitmap matches search_pattern.
        bitmap_mmap hit_map{};
        ASSERT_TRUE(mmap_open(hit_map, hit_path)) << "failed to mmap index: " << hit_path.string();
        mmap_guard hit_guard{ hit_map };

        bitmap_gram_view view = bitmap_view(hit_map.ptr, hit_map.size);
        ASSERT_FALSE(bitmap_empty(view)) << "invalid bitmap index: " << hit_path.string();

        for (std::size_t i = 0; i < patterns.size(); ++i) {
            for (simd_mode m : modes) {
                EXPECT_EQ(search_bitmap(view, data_begin, data_end, patterns[i], 1, m), baseline_hits[i])
                    << "bitmap file=" << filename << " pat=\"" << patterns[i] << "\" index=1 mode=" << mode_name(m);
                EXPECT_EQ(search_bitmap(view, data_begin, data_end, patterns[i], 2, m), baseline_hits_2[i])
                    << "bitmap file=" << filename << " pat=\"" << patterns[i] << "\" index=2 mode=" << mode_name(m);
            }
        }
        for (simd_mode m : modes) {
            EXPECT_EQ(search_bitmap(view, data_begin, data_end, miss_pat, 1, m), data_end)
                << "bitmap file=" << filename << " miss mode=" << mode_name(m);
        }
    }
}

// 9. 64 MiB Random Assembly Data Tests
TEST(LargeAsmDataTest, RandomAsmNoZero64M)
{
    run_large_asm_contract(
        "random_asm_no_zero_64m.bin",
        true,
        {
            "55 48 89 E5",
            "48 89 5C 24 08",
            "48 83 EC ??",
            "E8 ?? ?? ?? ??",
            "4C 8D 44 24 ??",
            "5? 48 8? E5",
        });
}

TEST(LargeAsmDataTest, RandomAsmManyZeros64M)
{
    run_large_asm_contract(
        "random_asm_many_zeros_64m.bin",
        false,
        {
            "48 8B 05 ?? ?? 00 00",
            "48 8D 0D ?? ?? 00 00",
            "E8 ?? ?? 00 00",
            "0F 1F 44 00 00",
            "49 8B 4D 00",
            "C7 45 ?? 00 00 00 00",
            "00 00 00 00 48 89 5C 24 08",
        });
}

// 10. FOA / RVA / RIP Resolution Tests
namespace
{
    std::vector<std::uint8_t> make_synthetic_pe32_plus(std::size_t pattern_foa)
    {
        std::vector<std::uint8_t> pe(0xE00, 0x00);
        auto write_u16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(pe.data() + off, &v, sizeof(v)); };
        auto write_u32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(pe.data() + off, &v, sizeof(v)); };

        // DOS header
        write_u16(0x00, 0x5A4D);     // "MZ"
        write_u32(0x3C, 0x80);       // e_lfanew

        // NT headers prefix (PE\0\0 + COFF header)
        write_u32(0x80, 0x00004550); // "PE\0\0"
        write_u16(0x86, 2);          // number_of_sections
        write_u16(0x94, 0xF0);       // size_of_optional_header

        // Optional header (PE32+)
        write_u16(0x98, 0x020B);     // PE32+ magic
        write_u32(0xD4, 0x400);      // size_of_headers

        // Section 0: .text (raw [0x400, 0x800), virtual [0x1000, 0x1200))
        std::memcpy(pe.data() + 0x188, ".text", 5);
        write_u32(0x188 + 0x08, 0x200);
        write_u32(0x188 + 0x0C, 0x1000);
        write_u32(0x188 + 0x10, 0x400);
        write_u32(0x188 + 0x14, 0x400);

        // Section 1: .rdata (raw [0xA00, 0xC00), virtual [0x2000, 0x2180)), gap at [0x800, 0xA00)
        std::memcpy(pe.data() + 0x1B0, ".rdata", 6);
        write_u32(0x1B0 + 0x08, 0x180);
        write_u32(0x1B0 + 0x0C, 0x2000);
        write_u32(0x1B0 + 0x10, 0x200);
        write_u32(0x1B0 + 0x14, 0xA00);

        // Plant a known signature inside .text (overlay stays at [0xC00, 0xE00)).
        const std::uint8_t sig[] = { 0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44, 0xC3 };
        std::memcpy(pe.data() + pattern_foa, sig, sizeof(sig));
        return pe;
    }
}

TEST(FoaRipTest, BlockHeadersBinarySearchBoundaries)
{
    std::uint32_t rva = 0xDEADBEEFu;
    EXPECT_FALSE(details::block_headers_foa_to_rva(nullptr, 0, 0, rva));
    EXPECT_EQ(rva, 0xDEADBEEFu);

    details::block_header table[4]{};
    // Block 0: [0x100, 0x300) -> RVA [0x1000, 0x1200)
    table[0].data_offset = 0x100;
    table[0].rva_offset = 0x1000;
    table[0].data_size = 0x200;
    // Block 1: zero-sized entry at 0x400
    table[1].data_offset = 0x400;
    table[1].rva_offset = 0x2000;
    table[1].data_size = 0;
    // Block 2: [0x500, 0x600) -> RVA [0x3000, 0x3100)
    table[2].data_offset = 0x500;
    table[2].rva_offset = 0x3000;
    table[2].data_size = 0x100;
    // Block 3: near uint32_t::max() to test RVA overflow rejection
    table[3].data_offset = 0x800;
    table[3].rva_offset = 0xFFFFFFF0ULL;
    table[3].data_size = 0x20;

    for (details::block_header& bh : table)
        details::decode_endian(bh);

    // Before first block
    rva = 0x1111u;
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0xFF, rva));
    EXPECT_EQ(rva, 0x1111u);

    // Block 0 boundaries
    EXPECT_TRUE(details::block_headers_foa_to_rva(table, 4, 0x100, rva));
    EXPECT_EQ(rva, 0x1000u);
    EXPECT_TRUE(details::block_headers_foa_to_rva(table, 4, 0x2FF, rva));
    EXPECT_EQ(rva, 0x11FFu);

    // Gap and zero-sized block
    rva = 0x2222u;
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0x300, rva));
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0x400, rva));
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0x4FF, rva));
    EXPECT_EQ(rva, 0x2222u);

    // Block 2 boundaries
    EXPECT_TRUE(details::block_headers_foa_to_rva(table, 4, 0x500, rva));
    EXPECT_EQ(rva, 0x3000u);
    EXPECT_TRUE(details::block_headers_foa_to_rva(table, 4, 0x5FF, rva));
    EXPECT_EQ(rva, 0x30FFu);

    // Block 3: valid fit vs 32-bit RVA overflow
    EXPECT_TRUE(details::block_headers_foa_to_rva(table, 4, 0x80F, rva));
    EXPECT_EQ(rva, 0xFFFFFFFFu);
    rva = 0x3333u;
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0x810, rva));
    EXPECT_EQ(rva, 0x3333u);

    // Past end of table
    EXPECT_FALSE(details::block_headers_foa_to_rva(table, 4, 0x900, rva));
    EXPECT_EQ(rva, 0x3333u);
}

TEST(FoaRipTest, PeRawAndFileLessResolution)
{
    constexpr std::size_t kSigFoa = 0x450;
    constexpr std::uint32_t kSigRva = 0x1050u;
    constexpr std::uint64_t kRuntimeBase = 0x180000000ULL;

    std::vector<std::uint8_t> pe = make_synthetic_pe32_plus(kSigFoa);
    bitmap_gram idx = build_bitmap(pe, 1024);
    ASSERT_FALSE(bitmap_empty(idx));

    bitmap_gram_view view = bitmap_view(idx);
    ASSERT_FALSE(bitmap_empty(view));
    ASSERT_NE(view.block_headers, nullptr);
    EXPECT_EQ(view.block_headers_count, 3u); // header + .text + .rdata

    // Search via bitmap and resolve FOA -> RVA -> VA both with and without the raw PE buffer.
    std::uint8_t* hit = search_bitmap(view, pe, "48 8B 05 11 22 33 44 C3");
    ASSERT_EQ(hit, pe.data() + kSigFoa);
    std::uint64_t foa = static_cast<std::uint64_t>(hit - pe.data());
    EXPECT_EQ(foa, kSigFoa);

    std::uint32_t pe_rva = 0;
    EXPECT_TRUE(pe_foa_to_rva(pe.data(), pe.size(), foa, pe_rva));
    EXPECT_EQ(pe_rva, kSigRva);

    std::uint32_t rva_ptr = 0, rva_rng = 0, rva_foa = 0, rva_nofile = 0;
    EXPECT_TRUE(bitmap_locate_rip_rva(view, pe.data(), pe.size(), hit, rva_ptr));
    EXPECT_TRUE(bitmap_locate_rip_rva(view, pe, hit, rva_rng));
    EXPECT_TRUE(bitmap_foa_to_rva(view, foa, rva_foa));
    EXPECT_TRUE(bitmap_locate_rip_rva(view, foa, rva_nofile));
    EXPECT_EQ(rva_ptr, kSigRva);
    EXPECT_EQ(rva_rng, kSigRva);
    EXPECT_EQ(rva_foa, kSigRva);
    EXPECT_EQ(rva_nofile, kSigRva);

    std::uint64_t va_ptr = 0, va_rng = 0, va_nofile = 0;
    EXPECT_TRUE(bitmap_locate_rip_va(view, pe.data(), pe.size(), hit, kRuntimeBase, va_ptr));
    EXPECT_TRUE(bitmap_locate_rip_va(view, pe, hit, kRuntimeBase, va_rng));
    EXPECT_TRUE(bitmap_locate_rip_va(view, foa, kRuntimeBase, va_nofile));
    EXPECT_EQ(va_ptr, kRuntimeBase + kSigRva);
    EXPECT_EQ(va_rng, kRuntimeBase + kSigRva);
    EXPECT_EQ(va_nofile, kRuntimeBase + kSigRva);

    // Header 1:1 mapping, .rdata mapping, and unmapped regions (padding / gap / overlay).
    std::uint32_t out_rva = 0x7777u;
    EXPECT_TRUE(bitmap_foa_to_rva(view, 0x0, out_rva));
    EXPECT_EQ(out_rva, 0x0u);
    EXPECT_TRUE(bitmap_foa_to_rva(view, 0xA20, out_rva));
    EXPECT_EQ(out_rva, 0x2020u);

    out_rva = 0x8888u;
    EXPECT_FALSE(bitmap_foa_to_rva(view, 0x600, out_rva)); // past .text virtual_size
    EXPECT_FALSE(bitmap_foa_to_rva(view, 0x850, out_rva)); // inter-section gap
    EXPECT_FALSE(bitmap_foa_to_rva(view, 0xC10, out_rva)); // trailing overlay
    EXPECT_FALSE(bitmap_locate_rip_rva(view, pe.data(), pe.size(), pe.data() - 1, out_rva));
    EXPECT_EQ(out_rva, 0x8888u);

    // 64-bit VA overflow rejection leaves output unchanged.
    std::uint64_t out_va = 0x9999ULL;
    std::uint64_t near_max = std::numeric_limits<std::uint64_t>::max() - 0x100ULL;
    EXPECT_FALSE(bitmap_locate_rip_va(view, pe.data(), pe.size(), hit, near_max, out_va));
    EXPECT_FALSE(bitmap_locate_rip_va(view, foa, near_max, out_va));
    EXPECT_EQ(out_va, 0x9999ULL);
}

TEST(FoaRipTest, NonPeAndEmptyViewRejected)
{
    std::vector<std::uint8_t> raw(4096, 0x90);
    bitmap_gram idx = build_bitmap(raw, 1024);
    ASSERT_FALSE(bitmap_empty(idx));

    bitmap_gram_view view = bitmap_view(idx);
    EXPECT_EQ(view.block_headers, nullptr);
    EXPECT_EQ(view.block_headers_count, 0u);

    std::uint32_t rva = 0x4444u;
    std::uint64_t va = 0x5555ULL;
    EXPECT_FALSE(bitmap_foa_to_rva(view, 0x10, rva));
    EXPECT_FALSE(bitmap_locate_rip_rva(view, 0x10, rva));
    EXPECT_FALSE(bitmap_locate_rip_va(view, 0x10, 0x180000000ULL, va));
    EXPECT_EQ(rva, 0x4444u);
    EXPECT_EQ(va, 0x5555ULL);

    bitmap_gram_view empty{};
    EXPECT_FALSE(bitmap_foa_to_rva(empty, 0, rva));
    EXPECT_FALSE(bitmap_locate_rip_rva(empty, 0, rva));
    EXPECT_FALSE(bitmap_locate_rip_va(empty, 0, 0x180000000ULL, va));
    EXPECT_EQ(rva, 0x4444u);
    EXPECT_EQ(va, 0x5555ULL);
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    g_build_index = env_flag_enabled("LIBHIT_BUILD_INDEX");
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--build-index") {
            g_build_index = true;
        }
    }
    return RUN_ALL_TESTS();
}
