#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <hex_bitmap_mmap.hpp>
#include <hex_bitmap_utils.hpp>

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   include <windows.h>
#endif

namespace
{
    std::string format_hex(const std::uint8_t* ptr, std::size_t len)
    {
        std::string out;
        out.reserve(len * 3);
        char buf[4]{};
        for (std::size_t i = 0; i < len; ++i) {
            std::snprintf(buf, sizeof(buf), i ? " %02X" : "%02X", ptr[i]);
            out += buf;
        }
        return out;
    }

    bool pattern_matches_at(const std::uint8_t* ptr, const std::vector<std::uint16_t>& pat)
    {
        for (std::size_t i = 0; i < pat.size(); ++i) {
            std::uint16_t w = pat[i];
            std::uint8_t mask = static_cast<std::uint8_t>(w >> 8);
            std::uint8_t val = static_cast<std::uint8_t>(w & 0xFFu);
            if ((ptr[i] & mask) != (val & mask))
                return false;
        }
        return true;
    }

    std::uint8_t* run_query(const bitmap_gram_view& view,
                            std::uint8_t* data_begin,
                            std::uint8_t* data_end,
                            const std::vector<std::uint16_t>& pattern)
    {
        return search_bitmap(view, data_begin, data_end, pattern);
    }
}

int main()
{
    std::filesystem::path data_path = L"D:\\code\\libhit\\data\\chrome.dll";
    std::filesystem::path hit_path = L"D:\\code\\libhit\\data\\chrome.hit";
    std::string_view pattern =
        "48 8B ?? ?? 38 01 00 00 ?? ?? E1 E8 ?? ?? ?? ?? 31 FF E9 ?? ?? ?? ?? 49 8B 4D 00 FF 49 4C";

    std::vector<std::uint16_t> compiled_pattern;
    if (parser_pattern(pattern, compiled_pattern)) {
        std::cerr << "invalid pattern: " << pattern << "\n";
        return 1;
    }

    bitmap_mmap data_map{};
    if (!mmap_open(data_map, data_path)) {
        std::cerr << "failed to mmap data file: " << data_path.string() << "\n";
        return 1;
    }

    bitmap_mmap hit_map{};
    if (!mmap_open(hit_map, hit_path)) {
        std::cerr << "failed to mmap index file: " << hit_path.string() << "\n";
        mmap_close(data_map);
        return 1;
    }

    bitmap_gram_view view = bitmap_view(hit_map.ptr, hit_map.size);
    if (bitmap_empty(view)) {
        std::cerr << "invalid or incompatible bitmap index: " << hit_path.string() << "\n";
        mmap_close(hit_map);
        mmap_close(data_map);
        return 1;
    }

    std::uint8_t* data_begin = data_map.ptr;
    std::uint8_t* data_end = data_map.ptr + data_map.size;
    std::uint8_t* hit = run_query(view, data_begin, data_end, compiled_pattern);

    if (hit == data_end) {
        std::cerr << "pattern not found in " << data_path.string() << "\n";
        mmap_close(hit_map);
        mmap_close(data_map);
        return 1;
    }

    std::uint64_t foa = static_cast<std::uint64_t>(hit - data_begin);
    std::uint32_t rva = 0;
    if (!bitmap_locate_rip_rva(view, data_begin, data_map.size, hit, rva)) {
        std::cerr << "bitmap_locate_rip_rva failed for FOA 0x" << std::hex << foa << std::dec << "\n";
        mmap_close(hit_map);
        mmap_close(data_map);
        return 1;
    }

    // Read directly from disk buffer at FOA to verify bytes.
    std::size_t pat_len = compiled_pattern.size();
    bool foa_bounds_ok = (foa + pat_len <= data_map.size);
    bool foa_pattern_ok = foa_bounds_ok && pattern_matches_at(data_begin + foa, compiled_pattern);

    std::printf("Layout   : by_tile\n");
    std::printf("Data     : %s (%zu B)\n", data_path.string().c_str(), data_map.size);
    std::printf("Index    : %s (%zu B)\n", hit_path.string().c_str(), hit_map.size);
    std::printf("Pattern  : %.*s\n", static_cast<int>(pattern.size()), pattern.data());
    std::printf("FOA      : 0x%llX (%llu)\n",
                static_cast<unsigned long long>(foa),
                static_cast<unsigned long long>(foa));
    std::printf("RVA      : 0x%X (%u)\n", rva, rva);
    if (foa_bounds_ok)
        std::printf("FOA Bytes: %s\n", format_hex(data_begin + foa, pat_len).c_str());

    bool ok = foa_pattern_ok;

#ifdef _WIN32
    // Map chrome.dll as an OS image (sections aligned at VirtualAddress, no DllMain/imports)
    // and verify the bytes at runtime_base + RVA match the raw file bytes at FOA.
    HMODULE mod = LoadLibraryExW(data_path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!mod) {
        std::cerr << "LoadLibraryExW(LOAD_LIBRARY_AS_IMAGE_RESOURCE) failed: " << GetLastError() << "\n";
        ok = false;
    } else {
        std::uintptr_t img_base_addr = details::address_cast<std::uintptr_t>(mod) & ~static_cast<std::uintptr_t>(3);
        const std::uint8_t* img_base = details::address_cast<const std::uint8_t*>(img_base_addr);

        std::uint64_t va = 0;
        bool va_ok = bitmap_locate_rip_va(view, data_begin, data_map.size, hit, img_base_addr, va);
        const std::uint8_t* va_ptr = details::address_cast<const std::uint8_t*>(va);

        // File-less calls using the embedded block_header[] table (no data_begin required).
        std::uint32_t nofile_foa_rva = 0;
        bool nofile_foa_rva_ok = bitmap_foa_to_rva(view, foa, nofile_foa_rva);
        std::uint32_t nofile_rip_rva = 0;
        bool nofile_rip_rva_ok = bitmap_locate_rip_rva(view, foa, nofile_rip_rva);
        std::uint64_t nofile_rip_va = 0;
        bool nofile_rip_va_ok = bitmap_locate_rip_va(view, foa, img_base_addr, nofile_rip_va);
        bool nofile_match = nofile_foa_rva_ok && nofile_rip_rva_ok && nofile_rip_va_ok &&
                            nofile_foa_rva == rva && nofile_rip_rva == rva && nofile_rip_va == va;

        bool bytes_equal = va_ok && foa_bounds_ok && (std::memcmp(data_begin + foa, va_ptr, pat_len) == 0);
        bool va_pattern_ok = va_ok && pattern_matches_at(va_ptr, compiled_pattern);

        std::printf("ImgBase  : 0x%llX\n", static_cast<unsigned long long>(img_base_addr));
        std::printf("VA       : 0x%llX\n", static_cast<unsigned long long>(va));
        if (va_ok)
            std::printf("VA  Bytes: %s\n", format_hex(va_ptr, pat_len).c_str());
        std::printf("FOA == VA: %s\n", bytes_equal ? "MATCH" : "MISMATCH");
        std::printf("NoFile   : %s (foa_rva=0x%X, rip_rva=0x%X, rip_va=0x%llX)\n",
                    nofile_match ? "MATCH" : "MISMATCH",
                    nofile_foa_rva,
                    nofile_rip_rva,
                    static_cast<unsigned long long>(nofile_rip_va));

        ok = ok && va_ok && bytes_equal && va_pattern_ok && nofile_match;
        (void)img_base;
        getchar();
        FreeLibrary(mod);
    }
#else
    std::uint64_t sample_base = 0x180000000ULL;
    std::uint64_t va = 0;
    bool va_ok = bitmap_locate_rip_va(view, data_begin, data_map.size, hit, sample_base, va);

    // File-less calls using the embedded block_header[] table (no data_begin required).
    std::uint32_t nofile_foa_rva = 0;
    bool nofile_foa_rva_ok = bitmap_foa_to_rva(view, foa, nofile_foa_rva);
    std::uint32_t nofile_rip_rva = 0;
    bool nofile_rip_rva_ok = bitmap_locate_rip_rva(view, foa, nofile_rip_rva);
    std::uint64_t nofile_rip_va = 0;
    bool nofile_rip_va_ok = bitmap_locate_rip_va(view, foa, sample_base, nofile_rip_va);
    bool nofile_match = nofile_foa_rva_ok && nofile_rip_rva_ok && nofile_rip_va_ok &&
                        nofile_foa_rva == rva && nofile_rip_rva == rva && nofile_rip_va == va;

    std::printf("VA (base 0x%llX): 0x%llX\n",
                static_cast<unsigned long long>(sample_base),
                static_cast<unsigned long long>(va));
    std::printf("NoFile   : %s (foa_rva=0x%X, rip_rva=0x%X, rip_va=0x%llX)\n",
                nofile_match ? "MATCH" : "MISMATCH",
                nofile_foa_rva,
                nofile_rip_rva,
                static_cast<unsigned long long>(nofile_rip_va));
    ok = ok && va_ok && nofile_match;
#endif

    std::printf("Status   : %s\n", ok ? "PASS" : "FAIL");

    mmap_close(hit_map);
    mmap_close(data_map);
    
    return ok ? 0 : 1;
}
