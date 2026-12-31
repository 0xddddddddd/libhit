#ifndef __HEX_BITMAP_MMAP_H__
#define __HEX_BITMAP_MMAP_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
* Standalone, Class-Free Read-Only File Mapping (Win32 / POSIX)
*
* Zero dependency on hex_bitmap.hpp or hex_match.hpp. Can map any offline file
* (such as a .hitidx index or a target binary image) into read-only memory and
* compose with bitmap_view() / search_bitmap() / search_pattern().
*
* Quick start:
*
*   #include <hex_bitmap_mmap.hpp>
*   #include <hex_bitmap.hpp>
*
*   bitmap_mmap mm{};
*   if (mmap_open(mm, "module.hitidx")) {
*       bitmap_gram_view v = bitmap_view(mm.ptr, mm.size);
*       auto* hit = search_bitmap(v, buf, "?? 8B ?? ?? 89 5C 24 ??");
*       mmap_close(mm);
*   }
*/

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <span>

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   include <windows.h>
#else
#   include <fcntl.h>
#   include <sys/mman.h>
#   include <sys/stat.h>
#   include <unistd.h>
#endif

struct bitmap_mmap
{
    const std::uint8_t* ptr = nullptr;           // Base address of the read-only mapped view.
    std::size_t         size = 0;                // Mapped file size in bytes.
#ifdef _WIN32
    HANDLE              file_handle = INVALID_HANDLE_VALUE; // Win32 file handle kept open until unmap.
    HANDLE              map_handle = nullptr;    // Win32 file-mapping object handle.
#else
    int                 fd = -1;                 // POSIX file descriptor kept open until munmap.
#endif
};

inline bool mmap_empty(const bitmap_mmap& m) noexcept { return m.ptr == nullptr || m.size == 0; }

inline std::span<const std::uint8_t> mmap_bytes(const bitmap_mmap& m) noexcept
{
    return { m.ptr, m.size };
}

inline void mmap_close(bitmap_mmap& m) noexcept
{
#ifdef _WIN32
    if (m.ptr) {
        UnmapViewOfFile(m.ptr);
        m.ptr = nullptr;
    }
    if (m.map_handle) {
        CloseHandle(m.map_handle);
        m.map_handle = nullptr;
    }
    if (m.file_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(m.file_handle);
        m.file_handle = INVALID_HANDLE_VALUE;
    }
#else
    if (m.ptr && m.size > 0) {
        munmap(const_cast<std::uint8_t*>(m.ptr), m.size);
        m.ptr = nullptr;
    }
    if (m.fd >= 0) {
        close(m.fd);
        m.fd = -1;
    }
#endif
    m.size = 0;
}

inline bool mmap_open(bitmap_mmap& m, const std::filesystem::path& path) noexcept
{
    mmap_close(m);
#ifdef _WIN32
    m.file_handle = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (m.file_handle == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(m.file_handle, &li) || li.QuadPart <= 0) {
        mmap_close(m);
        return false;
    }
    if (static_cast<std::uint64_t>(li.QuadPart) > std::numeric_limits<std::size_t>::max()) {
        mmap_close(m);
        return false;
    }
    m.size = static_cast<std::size_t>(li.QuadPart);
    m.map_handle = CreateFileMappingW(m.file_handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m.map_handle) {
        mmap_close(m);
        return false;
    }
    void* view = MapViewOfFile(m.map_handle, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        mmap_close(m);
        return false;
    }
    m.ptr = static_cast<const std::uint8_t*>(view);
    return true;
#else
    m.fd = open(path.c_str(), O_RDONLY);
    if (m.fd < 0)
        return false;

    struct stat st{};
    if (fstat(m.fd, &st) != 0 || st.st_size <= 0) {
        mmap_close(m);
        return false;
    }
    m.size = static_cast<std::size_t>(st.st_size);
    void* view = mmap(nullptr, m.size, PROT_READ, MAP_PRIVATE, m.fd, 0);
    if (view == MAP_FAILED) {
        mmap_close(m);
        return false;
    }
    m.ptr = static_cast<const std::uint8_t*>(view);
    return true;
#endif
}

#endif // __HEX_BITMAP_MMAP_H__