#ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#   define NOMINMAX
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#   define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <oaidl.h>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <vector>

#ifndef __COMPILE_LANG_VER
#   define __COMPILE_LANG_VER __GBK_LANG_VER
#endif

#include "lang.h"
#include "lib2.h"
#include "hex_match.hpp"

namespace libhit_e
{
    static PFN_NOTIFY_SYS s_fnNotifySys = nullptr;

    inline void set_notify_sys(PFN_NOTIFY_SYS fn) noexcept
    {
        s_fnNotifySys = fn;
    }

    inline void* eh_malloc(std::size_t size) noexcept
    {
        if (s_fnNotifySys == nullptr || size == 0 || size > static_cast<std::size_t>(INT_MAX)) {
            return nullptr;
        }
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(
            s_fnNotifySys(NRS_MALLOC, static_cast<DWORD>(size), 0)));
    }

    inline char* eh_clone_text(const char* src, std::size_t len) noexcept
    {
        if (src == nullptr || len == 0 || len >= static_cast<std::size_t>(INT_MAX)) {
            return nullptr;
        }
        char* dst = static_cast<char*>(eh_malloc(len + 1));
        if (dst == nullptr) {
            return nullptr;
        }
        std::memcpy(dst, src, len);
        dst[len] = '\0';
        return dst;
    }

    inline LPBYTE eh_clone_bin(const std::uint8_t* data, std::size_t len) noexcept
    {
        if (data == nullptr || len == 0 || len > static_cast<std::size_t>(INT_MAX) - sizeof(INT) * 2) {
            return nullptr;
        }
        LPBYTE dst = static_cast<LPBYTE>(eh_malloc(sizeof(INT) * 2 + len));
        if (dst == nullptr) {
            return nullptr;
        }
        *reinterpret_cast<INT*>(dst) = 1;
        *reinterpret_cast<INT*>(dst + sizeof(INT)) = static_cast<INT>(len);
        std::memcpy(dst + sizeof(INT) * 2, data, len);
        return dst;
    }

    inline void eh_set_int_array(const MDATA_INF& arg, const std::vector<INT>& values) noexcept
    {
        if (arg.m_ppAryData == nullptr || s_fnNotifySys == nullptr) {
            return;
        }

        if (*arg.m_ppAryData != nullptr) {
            s_fnNotifySys(NRS_FREE_ARY, SDT_INT,
                          static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(*arg.m_ppAryData)));
            *arg.m_ppAryData = nullptr;
        }

        const std::size_t count = values.size();
        if (count > (static_cast<std::size_t>(INT_MAX) / sizeof(INT)) - 2) {
            return;
        }

        INT* out = static_cast<INT*>(eh_malloc(sizeof(INT) * (2 + count)));
        if (out == nullptr) {
            return;
        }
        out[0] = 1;
        out[1] = static_cast<INT>(count);
        if (count > 0) {
            std::memcpy(out + 2, values.data(), count * sizeof(INT));
        }
        *arg.m_ppAryData = out;
    }

    struct bin_view
    {
        const std::uint8_t* data = nullptr;
        std::size_t size = 0;
    };

    inline bin_view read_bin(const MDATA_INF& inf) noexcept
    {
        if (inf.m_dtDataType != SDT_BIN || inf.m_pBin == nullptr) {
            return {};
        }
        const INT raw_len = *reinterpret_cast<const INT*>(inf.m_pBin + sizeof(INT));
        if (raw_len <= 0) {
            return {};
        }
        return { inf.m_pBin + sizeof(INT) * 2, static_cast<std::size_t>(raw_len) };
    }

    inline std::string_view read_text(const MDATA_INF& inf) noexcept
    {
        if (inf.m_dtDataType != SDT_TEXT || inf.m_pText == nullptr) {
            return {};
        }
        return std::string_view(inf.m_pText);
    }

    inline INT opt_int(INT nArgCount, PMDATA_INF pArgInf, INT idx, INT default_val) noexcept
    {
        if (idx >= nArgCount || pArgInf[idx].m_dtDataType == _SDT_NULL) {
            return default_val;
        }
        return pArgInf[idx].m_int;
    }

    inline bool opt_bool(INT nArgCount, PMDATA_INF pArgInf, INT idx, bool default_val) noexcept
    {
        if (idx >= nArgCount || pArgInf[idx].m_dtDataType == _SDT_NULL) {
            return default_val;
        }
        return pArgInf[idx].m_bool != 0;
    }

    // 易语言 SDT_INT 内存地址按无符号 32 位转换，避免 x64 下符号扩展
    inline const std::uint8_t* addr_from_int(INT addr) noexcept
    {
        return reinterpret_cast<const std::uint8_t*>(
            static_cast<std::uintptr_t>(static_cast<std::uint32_t>(addr)));
    }

    inline INT addr_to_int(const std::uint8_t* ptr) noexcept
    {
        return static_cast<INT>(static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(ptr)));
    }

    using e_filter_fn = BOOL(WINAPI*)(INT pos, INT nth);

    inline e_filter_fn opt_filter(INT nArgCount, PMDATA_INF pArgInf, INT idx) noexcept
    {
        if (idx >= nArgCount || pArgInf[idx].m_dtDataType != SDT_SUB_PTR ||
            pArgInf[idx].m_dwSubCodeAdr == 0) {
            return nullptr;
        }
        return reinterpret_cast<e_filter_fn>(
            static_cast<std::uintptr_t>(pArgInf[idx].m_dwSubCodeAdr));
    }

    inline match_mode detect_best_mode_safe() noexcept
    {
        static volatile LONG s_cached = 0;
        LONG v = InterlockedCompareExchange(&s_cached, 0, 0);
        if (v != 0) {
            return static_cast<match_mode>(v);
        }
        match_mode best = match_mode::scalar;
#if HEXMATCH_HAS_AVX512
        if (details::cpu_ok<details::avx512>()) best = match_mode::avx512;
        else
#endif
#if HEXMATCH_HAS_AVX2
        if (details::cpu_ok<details::avx2>()) best = match_mode::avx2;
        else
#endif
#if HEXMATCH_HAS_SSE41
        if (details::cpu_ok<details::sse41>()) best = match_mode::sse41;
        else
#endif
        if (details::cpu_ok<details::sse2>()) best = match_mode::sse2;

        InterlockedExchange(&s_cached, static_cast<LONG>(best));
        return best;
    }

    inline match_mode effective_mode(match_mode mode) noexcept
    {
        return mode == match_mode::auto_select ? detect_best_mode_safe() : mode;
    }

    inline bool mode_valid(INT raw) noexcept
    {
        switch (static_cast<match_mode>(raw)) {
            case match_mode::auto_select:
            case match_mode::scalar:
            case match_mode::sse2:
                return true;
#if HEXMATCH_HAS_SSE41
            case match_mode::sse41:
                return true;
#endif
#if HEXMATCH_HAS_AVX2
            case match_mode::avx2:
                return true;
#endif
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512:
                return true;
#endif
            default:
                return false;
        }
    }

    inline bool mode_supported(match_mode mode) noexcept
    {
        switch (effective_mode(mode)) {
            case match_mode::scalar: return true;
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
            default:                 return false;
        }
    }

    // 注意：hex_match.hpp 的所有路径（含 scalar SWAR）在主循环中均按 stride 读取
    // scalar/sse2/sse41 = 64B，avx2 = 128B，avx512 = 256B
    inline std::size_t mode_tail_pad(match_mode effective) noexcept
    {
        switch (effective) {
            case match_mode::scalar:
            case match_mode::sse2:
            case match_mode::sse41:  return 64;
            case match_mode::avx2:   return 128;
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512: return 256;
#endif
            default:                 return 256;
        }
    }

    inline bool has_anchor(const std::vector<std::uint16_t>& words) noexcept
    {
        for (const std::uint16_t w : words) {
            if (details::is_anchor(w)) {
                return true;
            }
        }
        return false;
    }

    inline bool parse_and_validate(std::string_view sv, std::vector<std::uint16_t>& out) noexcept
    {
        try {
            out.clear();
            if (sv.empty() || parser_pattern(sv, out)) {
                return false;
            }
            return has_anchor(out);
        } catch (...) {
            return false;
        }
    }

    // -------------------------------------------------------------------------
    // 线程安全的预编译特征码句柄表（纯零初始化 POD + Win32 SRWLOCK，无静态构造）
    // -------------------------------------------------------------------------
    struct pattern_slot
    {
        std::uint16_t* words;
        std::size_t len;
    };

    static SRWLOCK s_pattern_lock = SRWLOCK_INIT;
    static pattern_slot* s_slots = nullptr;
    static std::size_t s_slot_count = 0;
    static std::size_t s_slot_cap = 0;

    struct srw_guard
    {
        SRWLOCK* lock;
        explicit srw_guard(SRWLOCK* l) noexcept : lock(l) { AcquireSRWLockExclusive(lock); }
        ~srw_guard() noexcept { ReleaseSRWLockExclusive(lock); }
    };

    inline INT store_pattern(const std::vector<std::uint16_t>& words) noexcept
    {
        if (words.empty()) {
            return 0;
        }
        HANDLE heap = GetProcessHeap();
        if (heap == nullptr) {
            return 0;
        }
        const std::size_t bytes = words.size() * sizeof(std::uint16_t);
        auto* copy = static_cast<std::uint16_t*>(HeapAlloc(heap, 0, bytes));
        if (copy == nullptr) {
            return 0;
        }
        std::memcpy(copy, words.data(), bytes);

        srw_guard guard(&s_pattern_lock);
        for (std::size_t i = 0; i < s_slot_count; ++i) {
            if (s_slots[i].words == nullptr) {
                s_slots[i].words = copy;
                s_slots[i].len = words.size();
                return static_cast<INT>(i + 1);
            }
        }
        if (s_slot_count >= static_cast<std::size_t>(INT_MAX)) {
            HeapFree(heap, 0, copy);
            return 0;
        }
        if (s_slot_count == s_slot_cap) {
            const std::size_t new_cap = s_slot_cap == 0 ? 16 : s_slot_cap * 2;
            const std::size_t table_bytes = new_cap * sizeof(pattern_slot);
            auto* next = static_cast<pattern_slot*>(
                s_slots ? HeapReAlloc(heap, 0, s_slots, table_bytes)
                        : HeapAlloc(heap, 0, table_bytes));
            if (next == nullptr) {
                HeapFree(heap, 0, copy);
                return 0;
            }
            s_slots = next;
            s_slot_cap = new_cap;
        }
        s_slots[s_slot_count].words = copy;
        s_slots[s_slot_count].len = words.size();
        ++s_slot_count;
        return static_cast<INT>(s_slot_count);
    }

    inline void release_pattern(INT handle) noexcept
    {
        if (handle <= 0) {
            return;
        }
        std::uint16_t* to_free = nullptr;
        {
            srw_guard guard(&s_pattern_lock);
            const std::size_t idx = static_cast<std::size_t>(handle - 1);
            if (idx < s_slot_count && s_slots[idx].words != nullptr) {
                to_free = s_slots[idx].words;
                s_slots[idx].words = nullptr;
                s_slots[idx].len = 0;
            }
        }
        if (to_free != nullptr) {
            HeapFree(GetProcessHeap(), 0, to_free);
        }
    }

    inline void release_all_patterns() noexcept
    {
        HANDLE heap = GetProcessHeap();
        srw_guard guard(&s_pattern_lock);
        if (s_slots != nullptr) {
            for (std::size_t i = 0; i < s_slot_count; ++i) {
                if (s_slots[i].words != nullptr) {
                    HeapFree(heap, 0, s_slots[i].words);
                }
            }
            HeapFree(heap, 0, s_slots);
            s_slots = nullptr;
            s_slot_count = 0;
            s_slot_cap = 0;
        }
    }

    inline bool copy_pattern(INT handle, std::vector<std::uint16_t>& out) noexcept
    {
        if (handle <= 0) {
            return false;
        }
        try {
            srw_guard guard(&s_pattern_lock);
            const std::size_t idx = static_cast<std::size_t>(handle - 1);
            if (idx >= s_slot_count || s_slots[idx].words == nullptr || s_slots[idx].len == 0) {
                return false;
            }
            out.assign(s_slots[idx].words, s_slots[idx].words + s_slots[idx].len);
            return has_anchor(out);
        } catch (...) {
            return false;
        }
    }
    // -------------------------------------------------------------------------
    // 严格不越界的标量尾区匹配（不会读取 [begin, end) 之外的任何字节）
    // -------------------------------------------------------------------------
    using match_cb_fn = bool(*)(void* ctx, const std::uint8_t* pos, std::size_t nth);

    inline const std::uint8_t* scalar_match_exact(const std::uint8_t* begin,
                                                  const std::uint8_t* end,
                                                  const std::uint16_t* words,
                                                  std::size_t pat_len,
                                                  std::size_t& total_matches,
                                                  std::size_t index,
                                                  match_cb_fn cb,
                                                  void* cb_ctx)
    {
        const std::size_t len = static_cast<std::size_t>(end - begin);
        if (pat_len == 0 || pat_len > len) {
            return end;
        }

        std::size_t anchor_off = 0;
        bool found_anchor = false;
        for (std::size_t i = 0; i < pat_len; ++i) {
            if (details::is_anchor(words[i])) {
                anchor_off = i;
                found_anchor = true;
                break;
            }
        }
        if (!found_anchor) {
            return end;
        }

        const std::uint8_t anchor_val = LOBYTE(words[anchor_off]);
        const std::uint8_t* last = end - pat_len;

        for (const std::uint8_t* cur = begin; cur <= last;) {
            const std::size_t search_len = static_cast<std::size_t>(last - cur) + 1;
            const auto* hit = static_cast<const std::uint8_t*>(
                std::memchr(cur + anchor_off, anchor_val, search_len));
            if (hit == nullptr) {
                return end;
            }

            const std::uint8_t* pos = hit - anchor_off;
            bool ok = true;
            for (std::size_t j = 0; j < pat_len; ++j) {
                const std::uint16_t w = words[j];
                if (static_cast<std::uint8_t>(pos[j] & HIBYTE(w)) != LOBYTE(w)) {
                    ok = false;
                    break;
                }
            }

            if (ok) {
                ++total_matches;
                if ((cb != nullptr && cb(cb_ctx, pos, total_matches)) ||
                    (index != 0 && total_matches == index)) {
                    return pos;
                }
            }

            cur = pos + 1;
        }

        return end;
    }

    struct forward_ctx
    {
        match_cb_fn cb;
        void* cb_ctx;
        std::size_t* total_matches;
        std::size_t index;

        bool operator()(const std::uint8_t* pos) const
        {
            ++(*total_matches);
            return (cb != nullptr && cb(cb_ctx, pos, *total_matches)) ||
                   (index != 0 && *total_matches == index);
        }
    };

    inline const std::uint8_t* search_pattern_safe(const std::uint8_t* begin,
                                                   std::size_t len,
                                                   const std::vector<std::uint16_t>& words,
                                                   std::size_t index,
                                                   match_mode mode,
                                                   match_cb_fn cb,
                                                   void* cb_ctx)
    {
        const std::uint8_t* end = begin + len;
        if (begin == nullptr || words.empty() || words.size() > len || !has_anchor(words)) {
            return end;
        }

        const match_mode effective = effective_mode(mode);
        const std::size_t pad = mode_tail_pad(effective);
        std::size_t total_matches = 0;

        if (len <= pad) {
            return scalar_match_exact(begin, end, words.data(), words.size(),
                                      total_matches, index, cb, cb_ctx);
        }

        const std::uint8_t* simd_end = end - pad;
        const std::size_t simd_len = static_cast<std::size_t>(simd_end - begin);

        if (words.size() <= simd_len) {
            forward_ctx fwd{ cb, cb_ctx, &total_matches, index };
            auto* b = const_cast<std::uint8_t*>(begin);
            auto* e = const_cast<std::uint8_t*>(simd_end);
            std::uint8_t* found = nullptr;
            bool missed = true;
            switch (effective) {
                case match_mode::scalar:
                    missed = details::scanner<details::scalar>::search_pattern(b, e, words, 0, 0, 0, match_address, found, fwd);
                    break;
                case match_mode::sse2:
                    missed = details::scanner<details::sse2>::search_pattern(b, e, words, 0, 0, 0, match_address, found, fwd);
                    break;
#if HEXMATCH_HAS_SSE41
                case match_mode::sse41:
                    missed = details::scanner<details::sse41>::search_pattern(b, e, words, 0, 0, 0, match_address, found, fwd);
                    break;
#endif
#if HEXMATCH_HAS_AVX2
                case match_mode::avx2:
                    missed = details::scanner<details::avx2>::search_pattern(b, e, words, 0, 0, 0, match_address, found, fwd);
                    break;
#endif
#if HEXMATCH_HAS_AVX512
                case match_mode::avx512:
                    missed = details::scanner<details::avx512>::search_pattern(b, e, words, 0, 0, 0, match_address, found, fwd);
                    break;
#endif
                default:
                    break;
            }
            if (!missed && found != nullptr) {
                return found;
            }
        }

        // 尾区窗口向前重叠 (pat_len - 1) 字节，确保跨 simd_end 边界的命中不丢失
        const std::size_t tail_start_off = simd_len > (words.size() - 1)
            ? simd_len - (words.size() - 1)
            : 0;
        return scalar_match_exact(begin + tail_start_off, end, words.data(), words.size(),
                                  total_matches, index, cb, cb_ctx);
    }

    inline bool search_pattern_seh(const std::uint8_t* begin,
                                   std::size_t len,
                                   const std::vector<std::uint16_t>& words,
                                   std::size_t index,
                                   match_mode mode,
                                   match_cb_fn cb,
                                   void* cb_ctx,
                                   const std::uint8_t*& out_hit) noexcept
    {
#if defined(_MSC_VER)
        __try {
            out_hit = search_pattern_safe(begin, len, words, index, mode, cb, cb_ctx);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            out_hit = begin + len;
            return false;
        }
#else
        out_hit = search_pattern_safe(begin, len, words, index, mode, cb, cb_ctx);
        return true;
#endif
    }

    struct e_cb_adapter
    {
        const std::uint8_t* base;
        bool is_mem_addr;
        e_filter_fn fn;
    };

    inline bool invoke_e_cb(void* ctx, const std::uint8_t* pos, std::size_t nth)
    {
        const auto* adapter = static_cast<const e_cb_adapter*>(ctx);
        const INT pos_val = adapter->is_mem_addr
            ? addr_to_int(pos)
            : static_cast<INT>(pos - adapter->base);
        return adapter->fn(pos_val, static_cast<INT>(nth)) != 0;
    }

    struct collect_adapter
    {
        const std::uint8_t* base;
        bool is_mem_addr;
        std::vector<INT>* out;
    };

    inline bool invoke_collect(void* ctx, const std::uint8_t* pos, std::size_t /*nth*/)
    {
        const auto* adapter = static_cast<const collect_adapter*>(ctx);
        const INT pos_val = adapter->is_mem_addr
            ? addr_to_int(pos)
            : static_cast<INT>(pos - adapter->base);
        adapter->out->push_back(pos_val);
        return false;
    }

    // -------------------------------------------------------------------------
    // 边界检查与数值读取辅助
    // -------------------------------------------------------------------------
    inline bool check_bounds(std::size_t len, INT pos, INT offset,
                             std::size_t width, std::size_t& out_idx) noexcept
    {
        const std::int64_t target = static_cast<std::int64_t>(pos) + static_cast<std::int64_t>(offset);
        if (target < 0 || static_cast<std::uint64_t>(target) + width > len) {
            return false;
        }
        out_idx = static_cast<std::size_t>(target);
        return true;
    }

    inline bool read_int_raw(const std::uint8_t* ptr, INT width, bool is_unsigned, INT64& out) noexcept
    {
        switch (width) {
            case 1:
                if (is_unsigned) { std::uint8_t v{};  std::memcpy(&v, ptr, 1); out = static_cast<INT64>(v); }
                else             { std::int8_t v{};   std::memcpy(&v, ptr, 1); out = static_cast<INT64>(v); }
                return true;
            case 2:
                if (is_unsigned) { std::uint16_t v{}; std::memcpy(&v, ptr, 2); out = static_cast<INT64>(v); }
                else             { std::int16_t v{};  std::memcpy(&v, ptr, 2); out = static_cast<INT64>(v); }
                return true;
            case 4:
                if (is_unsigned) { std::uint32_t v{}; std::memcpy(&v, ptr, 4); out = static_cast<INT64>(v); }
                else             { std::int32_t v{};  std::memcpy(&v, ptr, 4); out = static_cast<INT64>(v); }
                return true;
            case 8:
                if (is_unsigned) { std::uint64_t v{}; std::memcpy(&v, ptr, 8); out = static_cast<INT64>(v); }
                else             { std::int64_t v{};  std::memcpy(&v, ptr, 8); out = static_cast<INT64>(v); }
                return true;
            default:
                return false;
        }
    }

    inline bool read_int_seh(const std::uint8_t* ptr, INT width, bool is_unsigned, INT64& out) noexcept
    {
#if defined(_MSC_VER)
        __try {
            return read_int_raw(ptr, width, is_unsigned, out);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            out = 0;
            return false;
        }
#else
        return read_int_raw(ptr, width, is_unsigned, out);
#endif
    }

    inline bool resolve_mem_relative_seh(const std::uint8_t* base,
                                         INT offset,
                                         INT disp_offset,
                                         INT instr_size,
                                         INT disp_size,
                                         bool disp_signed,
                                         INT& out_addr) noexcept
    {
#if defined(_MSC_VER)
        __try {
            const std::uintptr_t ins = reinterpret_cast<std::uintptr_t>(base) +
                                       static_cast<std::ptrdiff_t>(offset);
            const auto* disp_ptr = reinterpret_cast<const std::uint8_t*>(
                ins + static_cast<std::ptrdiff_t>(disp_offset));
            INT64 disp = 0;
            if (!read_int_raw(disp_ptr, disp_size, !disp_signed, disp)) {
                return false;
            }
            const std::uintptr_t target = ins + static_cast<std::ptrdiff_t>(instr_size) +
                                          static_cast<std::ptrdiff_t>(disp);
            out_addr = static_cast<INT>(static_cast<std::uint32_t>(target));
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            out_addr = 0;
            return false;
        }
#else
        const std::uintptr_t ins = reinterpret_cast<std::uintptr_t>(base) +
                                   static_cast<std::ptrdiff_t>(offset);
        const auto* disp_ptr = reinterpret_cast<const std::uint8_t*>(
            ins + static_cast<std::ptrdiff_t>(disp_offset));
        INT64 disp = 0;
        if (!read_int_raw(disp_ptr, disp_size, !disp_signed, disp)) {
            return false;
        }
        const std::uintptr_t target = ins + static_cast<std::ptrdiff_t>(instr_size) +
                                      static_cast<std::ptrdiff_t>(disp);
        out_addr = static_cast<INT>(static_cast<std::uint32_t>(target));
        return true;
#endif
    }

    inline bool measure_mem_string_seh(const char* ptr, INT max_len, std::size_t& out_len) noexcept
    {
#if defined(_MSC_VER)
        __try {
            if (max_len > 0) {
                const auto* nul = static_cast<const char*>(
                    std::memchr(ptr, '\0', static_cast<std::size_t>(max_len)));
                out_len = nul ? static_cast<std::size_t>(nul - ptr) : static_cast<std::size_t>(max_len);
            } else {
                out_len = std::strlen(ptr);
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            out_len = 0;
            return false;
        }
#else
        if (max_len > 0) {
            const auto* nul = static_cast<const char*>(
                std::memchr(ptr, '\0', static_cast<std::size_t>(max_len)));
            out_len = nul ? static_cast<std::size_t>(nul - ptr) : static_cast<std::size_t>(max_len);
        } else {
            out_len = std::strlen(ptr);
        }
        return true;
#endif
    }

    inline INT clone_mem_string_seh(const char* ptr, std::size_t len, char*& out) noexcept
    {
#if defined(_MSC_VER)
        __try {
            out = eh_clone_text(ptr, len);
            return 1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            out = nullptr;
            return 0;
        }
#else
        out = eh_clone_text(ptr, len);
        return 1;
#endif
    }

    inline INT do_find(const std::uint8_t* begin,
                       std::size_t len,
                       bool is_mem_addr,
                       const std::vector<std::uint16_t>& words,
                       INT raw_index,
                       INT raw_mode,
                       e_filter_fn cb_fn) noexcept
    {
        const INT not_found = is_mem_addr ? 0 : -1;
        if (begin == nullptr || len == 0 || raw_index < 0 || !mode_valid(raw_mode)) {
            return not_found;
        }

        const match_mode mode = static_cast<match_mode>(raw_mode);
        if (!mode_supported(mode)) {
            return not_found;
        }

        const std::uint8_t* end = begin + len;
        const std::uint8_t* hit = end;
        e_cb_adapter adapter{ begin, is_mem_addr, cb_fn };

        const bool ok = search_pattern_seh(begin, len, words,
                                           static_cast<std::size_t>(raw_index),
                                           mode,
                                           cb_fn ? invoke_e_cb : nullptr,
                                           cb_fn ? &adapter : nullptr,
                                           hit);
        if (!ok || hit == end) {
            return not_found;
        }

        return is_mem_addr ? addr_to_int(hit) : static_cast<INT>(hit - begin);
    }

    inline INT do_find_all(const std::uint8_t* begin,
                           std::size_t len,
                           bool is_mem_addr,
                           const std::vector<std::uint16_t>& words,
                           const MDATA_INF& out_ary_arg,
                           INT raw_mode) noexcept
    {
        std::vector<INT> hits;
        if (begin == nullptr || len == 0 || !mode_valid(raw_mode)) {
            eh_set_int_array(out_ary_arg, hits);
            return -1;
        }

        const match_mode mode = static_cast<match_mode>(raw_mode);
        if (!mode_supported(mode)) {
            eh_set_int_array(out_ary_arg, hits);
            return -1;
        }

        collect_adapter adapter{ begin, is_mem_addr, &hits };
        const std::uint8_t* unused_hit = nullptr;
        const bool ok = search_pattern_seh(begin, len, words, 0, mode, invoke_collect, &adapter, unused_hit);
        if (!ok) {
            hits.clear();
            eh_set_int_array(out_ary_arg, hits);
            return -1;
        }

        eh_set_int_array(out_ary_arg, hits);
        return static_cast<INT>(hits.size());
    }
} // namespace libhit_e

#ifndef E_LIBHIT_BUILD_FNE
extern "C" INT WINAPI libhit_ProcessNotifyLib(INT nMsg, DWORD dwParam1, DWORD /*dwParam2*/)
{
    switch (nMsg) {
        case NL_SYS_NOTIFY_FUNCTION:
            libhit_e::set_notify_sys(reinterpret_cast<PFN_NOTIFY_SYS>(static_cast<std::uintptr_t>(dwParam1)));
            return NR_OK;
        case NL_FREE_LIB_DATA:
            libhit_e::release_all_patterns();
            return NR_OK;
        default:
            return NR_ERR;
    }
}
#endif

// 0. 取最佳模式 () -> 整数型
extern "C" void __cdecl libhit_best_mode(PMDATA_INF pRetData, INT /*nArgCount*/, PMDATA_INF /*pArgInf*/)
{
    pRetData->m_int = static_cast<INT>(libhit_e::detect_best_mode_safe());
}

// 1. 模式是否支持 (模式) -> 逻辑型
extern "C" void __cdecl libhit_cpu_ok(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    if (nArgCount < 1 || !libhit_e::mode_valid(pArgInf[0].m_int)) {
        pRetData->m_bool = FALSE;
        return;
    }
    pRetData->m_bool = libhit_e::mode_supported(static_cast<match_mode>(pArgInf[0].m_int)) ? TRUE : FALSE;
}

// 2. 编译特征码 (特征码) -> 整数型
extern "C" void __cdecl libhit_compile(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = 0;
    if (nArgCount < 1) {
        return;
    }
    std::vector<std::uint16_t> words;
    if (!libhit_e::parse_and_validate(libhit_e::read_text(pArgInf[0]), words)) {
        return;
    }
    pRetData->m_int = libhit_e::store_pattern(words);
}

// 3. 释放特征码 (特征码句柄)
extern "C" void __cdecl libhit_free_pattern(PMDATA_INF /*pRetData*/, INT nArgCount, PMDATA_INF pArgInf)
{
    if (nArgCount >= 1) {
        libhit_e::release_pattern(pArgInf[0].m_int);
    }
}

// 4. 搜索特征码 (数据, 特征码, [序号=1], [模式=0], [回调子程序]) -> 整数型
extern "C" void __cdecl libhit_find(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = -1;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    std::vector<std::uint16_t> words;
    if (!libhit_e::parse_and_validate(libhit_e::read_text(pArgInf[1]), words)) {
        return;
    }
    const INT index = libhit_e::opt_int(nArgCount, pArgInf, 2, 1);
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 3, static_cast<INT>(match_mode::auto_select));
    const auto cb = libhit_e::opt_filter(nArgCount, pArgInf, 4);
    pRetData->m_int = libhit_e::do_find(bin.data, bin.size, false, words, index, mode, cb);
}

// 5. 搜索内存特征码 (起始地址, 结束地址, 特征码, [序号=1], [模式=0], [回调子程序]) -> 整数型
extern "C" void __cdecl libhit_find_mem(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = 0;
    if (nArgCount < 3) {
        return;
    }
    const auto* start = libhit_e::addr_from_int(pArgInf[0].m_int);
    const auto* end = libhit_e::addr_from_int(pArgInf[1].m_int);
    if (start == nullptr || end <= start) {
        return;
    }
    std::vector<std::uint16_t> words;
    if (!libhit_e::parse_and_validate(libhit_e::read_text(pArgInf[2]), words)) {
        return;
    }
    const INT index = libhit_e::opt_int(nArgCount, pArgInf, 3, 1);
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 4, static_cast<INT>(match_mode::auto_select));
    const auto cb = libhit_e::opt_filter(nArgCount, pArgInf, 5);
    pRetData->m_int = libhit_e::do_find(start, static_cast<std::size_t>(end - start), true, words, index, mode, cb);
}

// 6. 搜索全部特征码 (数据, 特征码, 结果数组, [模式=0]) -> 整数型
extern "C" void __cdecl libhit_find_all(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = -1;
    if (nArgCount < 3) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    std::vector<std::uint16_t> words;
    if (!libhit_e::parse_and_validate(libhit_e::read_text(pArgInf[1]), words)) {
        std::vector<INT> empty;
        libhit_e::eh_set_int_array(pArgInf[2], empty);
        return;
    }
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 3, static_cast<INT>(match_mode::auto_select));
    pRetData->m_int = libhit_e::do_find_all(bin.data, bin.size, false, words, pArgInf[2], mode);
}

// 7. 搜索全部内存特征码 (起始地址, 结束地址, 特征码, 结果数组, [模式=0]) -> 整数型
extern "C" void __cdecl libhit_find_all_mem(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = -1;
    if (nArgCount < 4) {
        return;
    }
    const auto* start = libhit_e::addr_from_int(pArgInf[0].m_int);
    const auto* end = libhit_e::addr_from_int(pArgInf[1].m_int);
    std::vector<std::uint16_t> words;
    if (start == nullptr || end <= start ||
        !libhit_e::parse_and_validate(libhit_e::read_text(pArgInf[2]), words)) {
        std::vector<INT> empty;
        libhit_e::eh_set_int_array(pArgInf[3], empty);
        return;
    }
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 4, static_cast<INT>(match_mode::auto_select));
    pRetData->m_int = libhit_e::do_find_all(start, static_cast<std::size_t>(end - start), true, words, pArgInf[3], mode);
}

// 8. 搜索预编译特征码 (数据, 特征码句柄, [序号=1], [模式=0], [回调子程序]) -> 整数型
extern "C" void __cdecl libhit_find_compiled(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = -1;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    std::vector<std::uint16_t> words;
    if (!libhit_e::copy_pattern(pArgInf[1].m_int, words)) {
        return;
    }
    const INT index = libhit_e::opt_int(nArgCount, pArgInf, 2, 1);
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 3, static_cast<INT>(match_mode::auto_select));
    const auto cb = libhit_e::opt_filter(nArgCount, pArgInf, 4);
    pRetData->m_int = libhit_e::do_find(bin.data, bin.size, false, words, index, mode, cb);
}

// 9. 搜索预编译内存特征码 (起始地址, 结束地址, 特征码句柄, [序号=1], [模式=0], [回调子程序]) -> 整数型
extern "C" void __cdecl libhit_find_compiled_mem(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = 0;
    if (nArgCount < 3) {
        return;
    }
    const auto* start = libhit_e::addr_from_int(pArgInf[0].m_int);
    const auto* end = libhit_e::addr_from_int(pArgInf[1].m_int);
    if (start == nullptr || end <= start) {
        return;
    }
    std::vector<std::uint16_t> words;
    if (!libhit_e::copy_pattern(pArgInf[2].m_int, words)) {
        return;
    }
    const INT index = libhit_e::opt_int(nArgCount, pArgInf, 3, 1);
    const INT mode = libhit_e::opt_int(nArgCount, pArgInf, 4, static_cast<INT>(match_mode::auto_select));
    const auto cb = libhit_e::opt_filter(nArgCount, pArgInf, 5);
    pRetData->m_int = libhit_e::do_find(start, static_cast<std::size_t>(end - start), true, words, index, mode, cb);
}

// 10. 解析相对地址 (数据, 位置, [偏移=0], [位移偏移=1], [指令长度=5], [位移字节数=4], [是否有符号=真]) -> 整数型
extern "C" void __cdecl libhit_resolve_relative(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = -1;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 2, 0);
    const INT disp_offset = libhit_e::opt_int(nArgCount, pArgInf, 3, 1);
    const INT instr_size = libhit_e::opt_int(nArgCount, pArgInf, 4, 5);
    const INT disp_size = libhit_e::opt_int(nArgCount, pArgInf, 5, 4);
    const bool disp_signed = libhit_e::opt_bool(nArgCount, pArgInf, 6, true);

    if (bin.data == nullptr || disp_offset < 0 || disp_size <= 0) {
        return;
    }

    const std::int64_t total_off = static_cast<std::int64_t>(offset) + static_cast<std::int64_t>(disp_offset);
    if (total_off < std::numeric_limits<INT>::min() || total_off > std::numeric_limits<INT>::max()) {
        return;
    }

    std::size_t disp_idx = 0;
    if (!libhit_e::check_bounds(bin.size, pos, static_cast<INT>(total_off),
                                static_cast<std::size_t>(disp_size), disp_idx)) {
        return;
    }

    INT64 disp = 0;
    if (!libhit_e::read_int_raw(bin.data + disp_idx, disp_size, !disp_signed, disp)) {
        return;
    }

    const std::int64_t target = static_cast<std::int64_t>(pos) +
                                static_cast<std::int64_t>(offset) +
                                static_cast<std::int64_t>(instr_size) +
                                disp;
    pRetData->m_int = static_cast<INT>(target);
}

// 11. 解析数值 (数据, 位置, [字节数=4], [是否无符号=假], [偏移=0]) -> 长整数型
extern "C" void __cdecl libhit_resolve_int(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int64 = 0;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const INT width = libhit_e::opt_int(nArgCount, pArgInf, 2, 4);
    const bool is_unsigned = libhit_e::opt_bool(nArgCount, pArgInf, 3, false);
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 4, 0);

    if (bin.data == nullptr || (width != 1 && width != 2 && width != 4 && width != 8)) {
        return;
    }

    std::size_t idx = 0;
    if (!libhit_e::check_bounds(bin.size, pos, offset, static_cast<std::size_t>(width), idx)) {
        return;
    }

    INT64 val = 0;
    if (libhit_e::read_int_raw(bin.data + idx, width, is_unsigned, val)) {
        pRetData->m_int64 = val;
    }
}

// 12. 解析小数 (数据, 位置, [是否双精度=真], [偏移=0]) -> 双精度小数型
extern "C" void __cdecl libhit_resolve_float(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_double = 0.0;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const bool is_double = libhit_e::opt_bool(nArgCount, pArgInf, 2, true);
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 3, 0);
    const std::size_t width = is_double ? 8 : 4;

    std::size_t idx = 0;
    if (bin.data == nullptr || !libhit_e::check_bounds(bin.size, pos, offset, width, idx)) {
        return;
    }

    if (is_double) {
        double v = 0.0;
        std::memcpy(&v, bin.data + idx, sizeof(v));
        pRetData->m_double = v;
    } else {
        float v = 0.0f;
        std::memcpy(&v, bin.data + idx, sizeof(v));
        pRetData->m_double = static_cast<double>(v);
    }
}

// 13. 解析相对数值 (数据, 位置, [字节数=4], [是否无符号=假], [偏移=0], [位移偏移=1], [指令长度=5], [位移字节数=4], [位移有符号=真]) -> 长整数型
extern "C" void __cdecl libhit_resolve_relative_int(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int64 = 0;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const INT width = libhit_e::opt_int(nArgCount, pArgInf, 2, 4);
    const bool is_unsigned = libhit_e::opt_bool(nArgCount, pArgInf, 3, false);
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 4, 0);
    const INT disp_offset = libhit_e::opt_int(nArgCount, pArgInf, 5, 1);
    const INT instr_size = libhit_e::opt_int(nArgCount, pArgInf, 6, 5);
    const INT disp_size = libhit_e::opt_int(nArgCount, pArgInf, 7, 4);
    const bool disp_signed = libhit_e::opt_bool(nArgCount, pArgInf, 8, true);

    if (bin.data == nullptr || disp_offset < 0 || disp_size <= 0 ||
        (width != 1 && width != 2 && width != 4 && width != 8)) {
        return;
    }

    const std::int64_t total_off = static_cast<std::int64_t>(offset) + static_cast<std::int64_t>(disp_offset);
    if (total_off < std::numeric_limits<INT>::min() || total_off > std::numeric_limits<INT>::max()) {
        return;
    }

    std::size_t disp_idx = 0;
    if (!libhit_e::check_bounds(bin.size, pos, static_cast<INT>(total_off),
                                static_cast<std::size_t>(disp_size), disp_idx)) {
        return;
    }

    INT64 disp = 0;
    if (!libhit_e::read_int_raw(bin.data + disp_idx, disp_size, !disp_signed, disp)) {
        return;
    }

    const std::int64_t target = static_cast<std::int64_t>(pos) +
                                static_cast<std::int64_t>(offset) +
                                static_cast<std::int64_t>(instr_size) +
                                disp;
    if (target < 0 || static_cast<std::uint64_t>(target) + static_cast<std::size_t>(width) > bin.size) {
        return;
    }

    INT64 val = 0;
    if (libhit_e::read_int_raw(bin.data + static_cast<std::size_t>(target), width, is_unsigned, val)) {
        pRetData->m_int64 = val;
    }
}

// 14. 解析字节集 (数据, 位置, 长度, [偏移=0]) -> 字节集
extern "C" void __cdecl libhit_resolve_bytes(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_pBin = nullptr;
    if (nArgCount < 3) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const INT length = pArgInf[2].m_int;
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 3, 0);

    if (bin.data == nullptr || length <= 0) {
        return;
    }

    std::size_t idx = 0;
    if (!libhit_e::check_bounds(bin.size, pos, offset, static_cast<std::size_t>(length), idx)) {
        return;
    }

    pRetData->m_pBin = libhit_e::eh_clone_bin(bin.data + idx, static_cast<std::size_t>(length));
}

// 15. 解析文本 (数据, 位置, [偏移=0], [最大长度=0]) -> 文本型
extern "C" void __cdecl libhit_resolve_string(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_pText = nullptr;
    if (nArgCount < 2) {
        return;
    }
    const auto bin = libhit_e::read_bin(pArgInf[0]);
    const INT pos = pArgInf[1].m_int;
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 2, 0);
    const INT max_len = libhit_e::opt_int(nArgCount, pArgInf, 3, 0);

    if (bin.data == nullptr || max_len < 0) {
        return;
    }

    std::size_t idx = 0;
    if (!libhit_e::check_bounds(bin.size, pos, offset, 0, idx)) {
        return;
    }

    const std::size_t avail = bin.size - idx;
    const std::size_t limit = (max_len > 0 && static_cast<std::size_t>(max_len) < avail)
        ? static_cast<std::size_t>(max_len)
        : avail;
    const char* str = reinterpret_cast<const char*>(bin.data + idx);
    const auto* nul = static_cast<const char*>(std::memchr(str, '\0', limit));
    const std::size_t slen = nul ? static_cast<std::size_t>(nul - str) : limit;
    pRetData->m_pText = libhit_e::eh_clone_text(str, slen);
}

// 16. 解析内存相对地址 (地址, [偏移=0], [位移偏移=1], [指令长度=5], [位移字节数=4], [是否有符号=真]) -> 整数型
extern "C" void __cdecl libhit_resolve_mem_relative(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int = 0;
    if (nArgCount < 1) {
        return;
    }
    const auto* base = libhit_e::addr_from_int(pArgInf[0].m_int);
    if (base == nullptr) {
        return;
    }
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 1, 0);
    const INT disp_offset = libhit_e::opt_int(nArgCount, pArgInf, 2, 1);
    const INT instr_size = libhit_e::opt_int(nArgCount, pArgInf, 3, 5);
    const INT disp_size = libhit_e::opt_int(nArgCount, pArgInf, 4, 4);
    const bool disp_signed = libhit_e::opt_bool(nArgCount, pArgInf, 5, true);

    INT target = 0;
    if (libhit_e::resolve_mem_relative_seh(base, offset, disp_offset, instr_size, disp_size, disp_signed, target)) {
        pRetData->m_int = target;
    }
}

// 17. 解析内存数值 (地址, [字节数=4], [是否无符号=假], [偏移=0]) -> 长整数型
extern "C" void __cdecl libhit_resolve_mem_int(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_int64 = 0;
    if (nArgCount < 1) {
        return;
    }
    const auto* base = libhit_e::addr_from_int(pArgInf[0].m_int);
    if (base == nullptr) {
        return;
    }
    const INT width = libhit_e::opt_int(nArgCount, pArgInf, 1, 4);
    const bool is_unsigned = libhit_e::opt_bool(nArgCount, pArgInf, 2, false);
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 3, 0);

    INT64 val = 0;
    if (libhit_e::read_int_seh(base + offset, width, is_unsigned, val)) {
        pRetData->m_int64 = val;
    }
}

// 18. 解析内存文本 (地址, [偏移=0], [最大长度=0]) -> 文本型
extern "C" void __cdecl libhit_resolve_mem_string(PMDATA_INF pRetData, INT nArgCount, PMDATA_INF pArgInf)
{
    pRetData->m_pText = nullptr;
    if (nArgCount < 1) {
        return;
    }
    const auto* base = libhit_e::addr_from_int(pArgInf[0].m_int);
    if (base == nullptr) {
        return;
    }
    const INT offset = libhit_e::opt_int(nArgCount, pArgInf, 1, 0);
    const INT max_len = libhit_e::opt_int(nArgCount, pArgInf, 2, 0);
    if (max_len < 0) {
        return;
    }

    const char* ptr = reinterpret_cast<const char*>(base + offset);
    std::size_t slen = 0;
    if (!libhit_e::measure_mem_string_seh(ptr, max_len, slen) || slen == 0) {
        return;
    }
    char* text = nullptr;
    if (libhit_e::clone_mem_string_seh(ptr, slen, text)) {
        pRetData->m_pText = text;
    }
}
