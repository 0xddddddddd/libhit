#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <vector>
#include <hex_match.hpp>
#include <tlhelp32.h>

static DWORD find_pid_by_name(const wchar_t* proc_name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "CreateToolhelp32Snapshot failed: %lu\n", GetLastError());
        return 0;
    }

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;

    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, proc_name) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    return pid;
}

static bool read_main_module(DWORD pid,
                             std::uintptr_t& base_addr,
                             std::vector<std::uint8_t>& buf,
                             std::size_t& read_size)
{
    constexpr std::size_t simd_padding = 64;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "CreateToolhelp32Snapshot(module) failed: %lu\n", GetLastError());
        return false;
    }

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (!Module32FirstW(snap, &me)) {
        std::fprintf(stderr, "Module32FirstW failed: %lu\n", GetLastError());
        CloseHandle(snap);
        return false;
    }
    CloseHandle(snap);

    HANDLE proc = OpenProcess(PROCESS_VM_READ, FALSE, pid);
    if (!proc) {
        std::fprintf(stderr, "OpenProcess failed: %lu\n", GetLastError());
        return false;
    }

    buf.assign(me.modBaseSize + simd_padding, 0);
    SIZE_T bytes_read = 0;
    const BOOL ok = ReadProcessMemory(proc, me.modBaseAddr, buf.data(), me.modBaseSize, &bytes_read);
    const DWORD err = ok ? 0 : GetLastError();
    CloseHandle(proc);

    if (!ok || bytes_read == 0) {
        std::fprintf(stderr, "ReadProcessMemory failed: %lu\n", err);
        buf.clear();
        read_size = 0;
        return false;
    }

    read_size = bytes_read;
    base_addr = reinterpret_cast<std::uintptr_t>(me.modBaseAddr);
    return true;
}

static void scan_buffer(std::uint8_t* buf,
                        std::size_t buf_size,
                        std::uintptr_t base_addr,
                        const std::vector<std::uint16_t>& pattern)
{
    std::vector<std::uintptr_t> matches;
    void* unused = nullptr;

    const auto start_time = std::chrono::steady_clock::now();
    search_pattern_simd<details::scalar>(buf,
                                         buf + buf_size,
                                         pattern,
                                         0,
                                         0,
                                         0,
                                         match_address,
                                         unused,
                                         [&] (const std::uint8_t* pos, std::size_t) {
        matches.push_back(base_addr + static_cast<std::size_t>(pos - buf));
        return false;
    });
    const auto end_time = std::chrono::steady_clock::now();

    const double elapsed_us =
        std::chrono::duration<double, std::micro>(end_time - start_time).count();

    for (std::uintptr_t remote_addr : matches) {
        std::printf("match: 0x%" PRIxPTR "\n", remote_addr);
    }
    std::printf("total matches: %zu\n", matches.size());
    std::printf("scan elapsed: %.3f us\n", elapsed_us);
}

int main(int argc, char* argv[])
{
    constexpr const wchar_t* target_name = L"notepad.exe";
    const char* pattern_str = (argc >= 2) ? argv[1] : "73 ?? 89 ?? ?? ?? 83";

    const DWORD pid = find_pid_by_name(target_name);
    if (pid == 0) {
        std::fprintf(stderr, "process not found: %ls\n", target_name);
        return 1;
    }

    std::vector<std::uint16_t> pattern;
    if (hexdigit_to_xdigit(pattern_str, pattern)) {
        std::fprintf(stderr, "invalid pattern: %s\n", pattern_str);
        return 1;
    }

    std::uintptr_t base_addr = 0;
    std::vector<std::uint8_t> buf;
    std::size_t read_size = 0;
    if (!read_main_module(pid, base_addr, buf, read_size)) {
        return 1;
    }

    std::printf("target: %ls (pid=%lu, base=0x%" PRIxPTR ", size=%zu)\n",
                target_name, pid, base_addr, read_size);
    scan_buffer(buf.data(), read_size, base_addr, pattern);
    return 0;
}