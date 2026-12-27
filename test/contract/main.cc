#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <hex_match.hpp>

namespace
{
    int g_passed = 0;
    int g_failed = 0;

    const char* mode_name(match_mode m) noexcept
    {
        switch (m) {
            case match_mode::auto_select: return "auto_select";
            case match_mode::scalar:      return "scalar";
            case match_mode::sse2:        return "sse2";
            case match_mode::sse41:       return "sse41";
            case match_mode::avx2:        return "avx2";
            case match_mode::avx512:      return "avx512";
            case match_mode::neon:        return "neon";
        }
        return "unknown";
    }

    void print_section(const char* title)
    {
        std::cout << "\n[" << title << "]\n"
                  << std::string(80, '-') << "\n";
    }

    bool check(const char* label, bool ok, const std::string& detail = {})
    {
        if (ok) {
            ++g_passed;
        } else {
            ++g_failed;
        }
        std::cout << "  " << (ok ? "[PASS]" : "[FAIL]") << "  "
                  << std::left << std::setw(48) << label << detail << "\n";
        return ok;
    }

    std::string hex_offset_str(const void* base, const void* ptr)
    {
        if (!ptr) return "nullptr";
        const auto off = static_cast<std::ptrdiff_t>(
            static_cast<const std::uint8_t*>(ptr) - static_cast<const std::uint8_t*>(base));
        std::ostringstream oss;
        oss << "offset=0x" << std::hex << off << std::dec << " (" << off << ")";
        return oss.str();
    }

    // Build a deterministic 1024-byte test buffer (with >= 256B readable tail for SIMD)
    // containing known instruction sequences, strings, and constants.
    struct TestFixture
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
        static constexpr std::size_t kTargetData = 0x120; // u32 = 0xDEADBEEF, u64 = 0x0123456789ABCDEF
        static constexpr std::size_t kRipMov     = 0x140; // 8B 05 rel32 -> kRipValue
        static constexpr std::size_t kRipValue   = 0x160; // u32 = 0x12345678
        static constexpr std::size_t kStrOff     = 0x180; // "libhit_api_ok\0tail"
        static constexpr std::size_t kNearEnd    = 0x1E0; // 48 89 5C 24 08 (near end of scan range)
        static constexpr std::size_t kNibbleOff  = 0x1C0; // 5A ?9 test bytes

        static constexpr std::uint64_t kImm64Val = 0x1122334455667788ULL;
        static constexpr std::uint32_t kRipVal   = 0x12345678u;

        TestFixture()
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
            const std::uint32_t d32 = 0xDEADBEEFu;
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

int main()
{
    TestFixture fx;
    std::uint8_t* const begin = fx.begin();
    std::uint8_t* const end = fx.end();
    const std::uint8_t* const cbegin = fx.cbegin();
    const std::uint8_t* const cend = fx.cend();

    const char* const pat_call = "E8 ?? ?? ?? ?? 48 85 C0";
    const char* const pat_miss = "CA FE BA BE DE AD BE EF";

    std::cout << "+------------------------------------------------------------------------------+\n"
              << "| libhit Interface Contract Test                                               |\n"
              << "+------------------------------------------------------------------------------+\n"
              << "  Scan range : " << TestFixture::kScanSize << " bytes (+ "
              << TestFixture::kPadSize << " bytes SIMD tail pad)\n"
              << "  Best ISA   : match_mode::" << mode_name(details::detect_best_mode()) << "\n";

    // -------------------------------------------------------------------------
    print_section("1. Pattern Parsing (parser_pattern)");
    // -------------------------------------------------------------------------
    {
        std::vector<std::uint16_t> words;
        const bool ok_parse = !parser_pattern("48\t8B\n??  5? ?9 ? F", words);
        check("parse mixed whitespace & wildcards", ok_parse && words.size() == 7,
              "tokens=" + std::to_string(words.size()));
        check("exact/mask encoding check",
              ok_parse &&
              words[0] == 0xFF48 &&
              words[2] == 0x0000 &&
              words[3] == 0xF050 &&
              words[4] == 0x0F09 &&
              words[5] == 0x0000 &&
              words[6] == 0xFF0F);

        std::vector<std::uint16_t> bad;
        check("empty pattern rejected (returns true)", parser_pattern("", bad));
        check("invalid hex token rejected", parser_pattern("48 ZZ", bad));
        check("overlong token rejected", parser_pattern("48 123", bad));
    }

    // -------------------------------------------------------------------------
    print_section("2. Legacy 8/9/10-arg search_pattern");
    // -------------------------------------------------------------------------
    {
        void* addr = nullptr;
        const bool ok_legacy_addr = !search_pattern(begin, end, pat_call, 1, 0, 0, match_address, addr);
        check("match_address (default auto_select)",
              ok_legacy_addr && addr == begin + TestFixture::kCallOff1,
              hex_offset_str(begin, addr));

        std::uintptr_t target = 0;
        check("match_imm (rel32 target, sse2)",
              !search_pattern(begin, end, pat_call, 1, 0, 0, match_imm, target,
                              details::filter_default{}, match_mode::sse2) &&
              target == reinterpret_cast<std::uintptr_t>(begin + TestFixture::kCallTarget));

        std::uint8_t c1 = 0;
        std::uint16_t c2 = 0;
        std::uint32_t c4 = 0;
        std::uint64_t c8 = 0;
        check("match_constant size=1",
              !search_pattern(begin, end, "48 B8 ?? ??", 1, 0, 1, match_constant, c1) && c1 == 0x48);
        check("match_constant size=2",
              !search_pattern(begin, end, "48 B8 ?? ??", 1, 0, 2, match_constant, c2) && c2 == 0xB848);
        check("match_constant size=4",
              !search_pattern(begin, end, "48 B8 ?? ??", 1, 2, 4, match_constant, c4) &&
              c4 == static_cast<std::uint32_t>(TestFixture::kImm64Val));
        check("match_constant size=8",
              !search_pattern(begin, end, "48 B8 ?? ??", 1, 2, 8, match_constant, c8) &&
              c8 == TestFixture::kImm64Val);

        void* miss = nullptr;
        check("legacy miss returns true",
              search_pattern(begin, end, pat_miss, 1, 0, 0, match_address, miss));
    }

    // -------------------------------------------------------------------------
    print_section("3. Pre-parsed Patterns & All Available ISAs");
    // -------------------------------------------------------------------------
    {
        std::vector<std::uint16_t> pre;
        parser_pattern("48 89 5C 24 08", pre);
        std::span<const std::uint16_t> pre_span(pre);

        void* p_scalar = nullptr;
        check("pre-parsed vector (scalar)",
              !search_pattern(begin, end, pre, 1, 0, 0,
                              match_address, p_scalar, details::filter_default{}, match_mode::scalar) &&
              p_scalar == begin + TestFixture::kNearEnd);

        void* p_sse2 = nullptr;
        check("pre-parsed std::span (sse2)",
              !search_pattern(begin, end, pre_span, 1, 0, 0,
                              match_address, p_sse2, nullptr, match_mode::sse2) &&
              p_sse2 == p_scalar);

        auto verify_mode = [&](match_mode m) {
            auto* hit = search_pattern(begin, end, pat_call, 2, m);
            return check(mode_name(m), hit == begin + TestFixture::kCallOff2, hex_offset_str(begin, hit));
        };

        verify_mode(match_mode::auto_select);
        verify_mode(match_mode::scalar);
#if HEXMATCH_HAS_SSE2
        verify_mode(match_mode::sse2);
#endif
        if (details::cpu_ok<details::sse41>()) verify_mode(match_mode::sse41);
        if (details::cpu_ok<details::avx2>())  verify_mode(match_mode::avx2);
#if HEXMATCH_HAS_AVX512
        if (details::cpu_ok<details::avx512>()) verify_mode(match_mode::avx512);
#endif
#if HEXMATCH_HAS_NEON
        if (details::cpu_ok<details::neon>()) verify_mode(match_mode::neon);
#endif
    }

    // -------------------------------------------------------------------------
    print_section("4. STL Pointer-Pair Overloads (Type & const Preservation)");
    // -------------------------------------------------------------------------
    {
        auto p_mut = search_pattern(begin, end, pat_call);
        static_assert(std::is_same_v<decltype(p_mut), std::uint8_t*>);
        check("std::uint8_t* preserved", p_mut == begin + TestFixture::kCallOff1, hex_offset_str(begin, p_mut));

        auto p_const = search_pattern(cbegin, cend, pat_call);
        static_assert(std::is_same_v<decltype(p_const), const std::uint8_t*>);
        check("const std::uint8_t* preserved", p_const == begin + TestFixture::kCallOff1);

        const auto* cchar_b = reinterpret_cast<const char*>(cbegin);
        const auto* cchar_e = reinterpret_cast<const char*>(cend);
        auto p_char = search_pattern(cchar_b, cchar_e, pat_call);
        static_assert(std::is_same_v<decltype(p_char), const char*>);
        check("const char* preserved", p_char == cchar_b + TestFixture::kCallOff1);

        const auto ib = reinterpret_cast<std::uintptr_t>(begin);
        const auto ie = reinterpret_cast<std::uintptr_t>(end);
        auto p_int = search_pattern(ib, ie, pat_call);
        static_assert(std::is_same_v<decltype(p_int), std::uintptr_t>);
        check("std::uintptr_t preserved", p_int == ib + TestFixture::kCallOff1);

        check("miss returns last (const)", search_pattern(cbegin, cend, pat_miss) == cend);

        check("explicit index & mode", search_pattern(cbegin, cend, pat_call, 2, match_mode::sse2) == cbegin + TestFixture::kCallOff2);
    }

    // -------------------------------------------------------------------------
    print_section("5. Adaptive Callbacks & Options (Any Order)");
    // -------------------------------------------------------------------------
    {
        std::size_t count = 0;
        auto h_all = search_pattern(begin, end, pat_call, [&](const std::uint8_t*) {
            ++count;
            return false;
        });
        check("1-arg lambda (collect all)", h_all == end && count == 2, "count=" + std::to_string(count));

        auto h_2arg = search_pattern(begin, end, pat_call, [](const std::uint8_t*, std::size_t nth) {
            return nth == 2;
        });
        check("2-arg lambda (stop on #2)", h_2arg == begin + TestFixture::kCallOff2);

        auto h_oc = search_pattern(begin, end, pat_call,
                                   0, match_mode::sse2,
                                   [](const std::uint8_t*, std::size_t nth) { return nth == 2; });
        check("index/mode then callback", h_oc == begin + TestFixture::kCallOff2);

        auto h_co = search_pattern(begin, end, pat_call,
                                   [](const std::uint8_t*, std::size_t nth) { return nth == 2; },
                                   0, match_mode::sse2);
        check("callback then index/mode", h_co == begin + TestFixture::kCallOff2);

        static auto fn1 = +[](const std::uint8_t* p) -> bool { return p[0] == 0xE8; };
        static auto fn2 = +[](const std::uint8_t*, std::size_t nth) -> bool { return nth == 2; };
        check("function pointer (1-arg)", search_pattern(begin, end, pat_call, fn1) == begin + TestFixture::kCallOff1);
        check("function pointer (2-arg)", search_pattern(begin, end, pat_call, fn2) == begin + TestFixture::kCallOff2);

        check("functor struct", search_pattern(begin, end, pat_call, StopOnNth{ 2 }) == begin + TestFixture::kCallOff2);

        std::function<bool(const std::uint8_t*, std::size_t)> stdfn =
            [](const std::uint8_t*, std::size_t nth) { return nth == 2; };
        check("std::function (2-arg)", search_pattern(begin, end, pat_call, stdfn) == begin + TestFixture::kCallOff2);

        Collector col;
        auto h_b1 = search_pattern(begin, end, pat_call,
                                   std::bind(&Collector::on_hit_1, &col, std::placeholders::_1));
        check("std::bind member fn (1-arg)", h_b1 == end && col.hits.size() == 2);

        col.hits.clear();
        auto h_b2 = search_pattern(begin, end, pat_call,
                                   std::bind(&Collector::on_hit_2, &col, std::placeholders::_1, std::placeholders::_2));
        check("std::bind member fn (2-arg)", h_b2 == begin + TestFixture::kCallOff2 && col.hits.size() == 2);

        check("convertible-to-bool return (int)",
              search_pattern(begin, end, pat_call, [](const std::uint8_t*, std::size_t nth) -> int {
                  return nth == 2 ? 1 : 0;
              }) == begin + TestFixture::kCallOff2);

        check("nullptr filter with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, nullptr) == begin + TestFixture::kCallOff2);

        bool (*null_fn1)(const std::uint8_t*) = nullptr;
        bool (*null_fn2)(const std::uint8_t*, std::size_t) = nullptr;
        bool (*null_off1)(std::ptrdiff_t) = nullptr;
        bool (*null_off2)(std::ptrdiff_t, std::size_t) = nullptr;
        std::function<bool(const std::uint8_t*, std::size_t)> empty_stdfn;
        check("null function pointer (ptr, 1-arg) with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, null_fn1) == begin + TestFixture::kCallOff2);
        check("null function pointer (ptr, 2-arg) with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, null_fn2) == begin + TestFixture::kCallOff2);
        check("null function pointer (off, 1-arg) with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, null_off1) == begin + TestFixture::kCallOff2);
        check("null function pointer (off, 2-arg) with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, null_off2) == begin + TestFixture::kCallOff2);
        check("empty std::function with index=2",
              search_pattern(begin, end, pat_call, 2, match_mode::auto_select, empty_stdfn) == begin + TestFixture::kCallOff2);
    }

    // -------------------------------------------------------------------------
    print_section("6. Contiguous STL Containers");
    // -------------------------------------------------------------------------
    {
        std::vector<std::uint8_t> vec(fx.mem.begin(), fx.mem.end());
        const auto& cvec = vec;
        auto hv = search_pattern(vec, pat_call);
        auto hcv = search_pattern(cvec, pat_call, 2, match_mode::sse2);
        static_assert(std::is_same_v<decltype(hv), std::uint8_t*>);
        static_assert(std::is_same_v<decltype(hcv), std::uint8_t*>);
        check("std::vector<std::uint8_t>", hv == vec.data() + TestFixture::kCallOff1);
        check("const std::vector<std::uint8_t>&", hcv == vec.data() + TestFixture::kCallOff2);

        std::span<const std::uint8_t> sp(fx.mem);
        check("std::span<const std::uint8_t>",
              search_pattern(sp, pat_call) == sp.data() + TestFixture::kCallOff1);

        check("std::array<std::uint8_t, N>",
              search_pattern(fx.mem, pat_call) == fx.mem.data() + TestFixture::kCallOff1);

        std::vector<std::uint32_t> vec32((fx.mem.size() + 3) / 4, 0);
        std::memcpy(vec32.data(), fx.mem.data(), fx.mem.size());
        check("std::vector<std::uint32_t> (multi-byte)",
              search_pattern(vec32, pat_call) == reinterpret_cast<std::uint8_t*>(vec32.data()) + TestFixture::kCallOff1);

        // Nibble wildcard pattern over container
        check("nibble wildcard '5? ?9 A5 0F'",
              search_pattern(fx.mem, "5? ?9 A5 0F", 1, match_mode::scalar) == fx.mem.data() + TestFixture::kNibbleOff);

        // std::string & std::string_view buffer
        std::string str_buf(reinterpret_cast<const char*>(fx.mem.data()), fx.mem.size());
        std::string_view sv_buf(str_buf);
        check("std::string buffer",
              search_pattern(str_buf, "6C 69 62 68 69 74") ==
              reinterpret_cast<const std::uint8_t*>(str_buf.data()) + TestFixture::kStrOff);
        check("std::string_view buffer",
              search_pattern(sv_buf, "6C 69 62 68 69 74") ==
              reinterpret_cast<const std::uint8_t*>(sv_buf.data()) + TestFixture::kStrOff);
    }

    // -------------------------------------------------------------------------
    print_section("7. Result Specs (resolve_result & search_pattern(..., spec))");
    // -------------------------------------------------------------------------
    {
        // as_address (positive & negative offset + custom return type)
        auto* a_pos = search_pattern(begin, end, pat_call, as_address{ 1 });
        auto* a_neg = search_pattern(begin, end, "48 85 C0", as_address{ -5 });
        auto a_int = resolve_result<std::uintptr_t>(begin + TestFixture::kCallOff1, as_address{ 1 });
        static_assert(std::is_same_v<decltype(a_int), std::uintptr_t>);
        check("as_address { +1 }", a_pos == begin + TestFixture::kCallOff1 + 1);
        check("as_address { -5 } (negative offset)", a_neg == begin + TestFixture::kCallOff1);
        check("resolve_result<std::uintptr_t>", a_int == reinterpret_cast<std::uintptr_t>(a_pos));

        // as_relative (int32_t default, 0F 84, int8_t short jump)
        auto* r_call = search_pattern(begin, end, pat_call, as_relative{});
        auto* r_jcc = search_pattern(begin, end, "0F 84 ?? ?? ?? ??",
                                     as_relative<>{ .disp_offset = 2, .instr_size = 6 });
        auto* r_eb = search_pattern(begin, end, "EB FE",
                                    as_relative<std::int8_t>{ .disp_offset = 1, .instr_size = 2 });
        check("as_relative<> (E8 rel32)", r_call == begin + TestFixture::kCallTarget);
        check("as_relative<> (0F 84 rel32)", r_jcc == begin + TestFixture::kCallTarget);
        check("as_relative<std::int8_t> (EB FE self-loop)", r_eb == begin + TestFixture::kShortJmp);

        // as_value (scalar & trivially copyable struct)
        auto v64 = search_pattern(begin, end, "48 B8 ?? ??", as_value<std::uint64_t>{ 2 });
        auto pkt = search_pattern(begin, end, "48 B8 ?? ??", as_value<PacketHeader>{ 0 });
        check("as_value<std::uint64_t>{2}", v64 == TestFixture::kImm64Val);
        check("as_value<PacketHeader>{0} (struct)", pkt.op == 0x48 && pkt.reg == 0xB8);

        // as_offset (RVA relative to base)
        auto rva = search_pattern(begin, end, pat_call, as_offset{ .base = begin });
        check("as_offset { .base = begin }", rva == static_cast<std::ptrdiff_t>(TestFixture::kCallOff1));

        // as_bytes
        auto bytes = search_pattern(begin, end, "48 89 5C 24 08", as_bytes{ .offset = 0, .length = 5 });
        check("as_bytes { .length = 5 }", bytes.size() == 5 && bytes[0] == 0x48 && bytes[4] == 0x08);

        // as_string (null-terminated & bounded max_len)
        auto s_full = search_pattern(begin, end, "6C 69 62 68 69 74", as_string{});
        auto s_lim = search_pattern(begin, end, "6C 69 62 68 69 74", as_string{ .max_len = 6 });
        check("as_string {} (null-terminated)", s_full == "libhit_api_ok", std::string(s_full));
        check("as_string { .max_len = 6 }", s_lim == "libhit", std::string(s_lim));

        // as_relative_value
        auto rv = search_pattern(begin, end, "8B 05 ?? ?? ?? ??",
                                 as_relative_value<std::uint32_t>{ .disp_offset = 2, .instr_size = 6 });
        check("as_relative_value<std::uint32_t>", rv == TestFixture::kRipVal);

        // Miss defaults (no std::optional)
        check("miss as_relative -> nullptr", search_pattern(begin, end, pat_miss, as_relative{}) == nullptr);
        check("miss as_value<u32> -> 0", search_pattern(begin, end, pat_miss, as_value<std::uint32_t>{}) == 0);
        check("miss as_bytes -> empty span", search_pattern(begin, end, pat_miss, as_bytes{ 0, 4 }).empty());
        check("miss as_string -> empty view", search_pattern(begin, end, pat_miss, as_string{}).empty());
    }

    // -------------------------------------------------------------------------
    print_section("8. Boundary & Negative Cases");
    // -------------------------------------------------------------------------
    {
        check("empty range (start == end)", search_pattern(begin, begin, pat_call) == begin);
        check("inverted range (start > end)", search_pattern(end, begin, pat_call) == begin);
        check("pattern longer than range", search_pattern(begin, begin + 2, pat_call) == begin + 2);
        check("no exact anchor rejected", search_pattern(begin, end, "?? 5? ?9 ??") == end);
        check("invalid pattern rejected", search_pattern(begin, end, "48 GG 89") == end);
        check("empty pattern rejected", search_pattern(begin, end, "") == end);
    }

    const std::string summary = "Summary: " + std::to_string(g_passed) + " passed, " + std::to_string(g_failed) + " failed";
    const std::size_t pad = summary.size() < 76 ? 76 - summary.size() : 0;
    std::cout << "\n+------------------------------------------------------------------------------+\n"
              << "| " << summary << std::string(pad, ' ') << " |\n"
              << "+------------------------------------------------------------------------------+\n";
    return g_failed == 0 ? 0 : 1;
}
