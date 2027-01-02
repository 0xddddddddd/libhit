#ifndef __HEX_PE_H__
#define __HEX_PE_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

/*
 * Standalone, Cross-Platform PE32 / PE32+ FOA-to-RVA Converter
 *
 * Parses Microsoft Portable Executable (PE/COFF) headers directly from a raw
 * on-disk file buffer with zero OS SDK dependencies and zero #pragma pack.
 * All structures below match the PE/COFF specification binary layout using
 * naturally aligned fixed-width integers (no implicit padding on standard
 * 32/64-bit ABIs), with compile-time endian decoding dispatched via C++20
 * std::endian and trait specializations.
 *
 * Note on coordinate spaces:
 *   - FOA (File Offset Address): linear byte offset from the start of the
 *     raw file on disk.
 *   - RVA (Relative Virtual Address): byte offset from ImageBase once the OS
 *     loader maps the image into memory.
 *
 * This helper targets raw on-disk PE images only. For modules already mapped
 * into memory by the OS loader (e.g., HMODULE), (hit - module_base) is already
 * an RVA.
 */

#include <algorithm>
#include <bit>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <tuple>
#include <type_traits>
#include <vector>

namespace details
{
    static_assert(CHAR_BIT == 8, "PE/COFF requires 8-bit bytes");
    static_assert(sizeof(std::size_t) >= sizeof(std::uint32_t),
                  "size_t must be at least 32 bits to index PE offsets");
    static_assert(std::endian::native == std::endian::little ||
                  std::endian::native == std::endian::big,
                  "mixed-endian hosts are not supported");

    // Standard PE/COFF file signatures stored in little-endian byte order.
    inline constexpr std::uint16_t dos_magic = 0x5A4D;        // "MZ" at offset 0 of every PE file
    inline constexpr std::uint32_t pe_signature = 0x00004550; // "PE\0\0" at offset dos_header::e_lfanew
    inline constexpr std::size_t pe_section_name_size = 8; // IMAGE_SIZEOF_SHORT_NAME
    // Runtime format tags selected by optional_header_prefix::magic.
    // Note: "PE64" is an informal name; the official spec calls 64-bit PE "PE32+".
    struct pe32_tag {};      // 32-bit PE images (x86, ARM32)
    struct pe32_plus_tag {}; // 64-bit PE32+ images (x64, ARM64)

    // Compile-time host endianness tags.
    struct endian_little_tag {};
    struct endian_big_tag {};

    // PE/COFF is always encoded as little-endian on disk.
    using is_endian_pe_native = std::bool_constant<std::endian::native == std::endian::little>;
    using endian_host_tag = std::conditional_t<is_endian_pe_native::value, endian_little_tag, endian_big_tag>;

    template <typename T>
    struct pe_traits;

    template <>
    struct pe_traits<pe32_tag>
    {
        static constexpr std::uint16_t magic = 0x010B; // IMAGE_NT_OPTIONAL_HDR32_MAGIC

        // PE32 stores BaseOfData (4 bytes) followed by a 32-bit ImageBase (4 bytes).
        struct image_base_area
        {
            std::uint32_t base_of_data;        // RVA of the beginning of the data section
            std::uint32_t image_base;          // Preferred base address of the image when loaded
        };
    };

    template <>
    struct pe_traits<pe32_plus_tag>
    {
        static constexpr std::uint16_t magic = 0x020B; // IMAGE_NT_OPTIONAL_HDR64_MAGIC

        // PE32+ drops BaseOfData and widens ImageBase to 64 bits (8 bytes total,
        // keeping every subsequent field at the exact same offset as PE32).
        struct image_base_area
        {
            std::uint64_t image_base;          // Preferred base address of the image when loaded
        };
    };

    // MS-DOS header (IMAGE_DOS_HEADER, 64 bytes) located at file offset 0.
    // Only e_magic and e_lfanew are required to locate the PE NT headers; the
    // remaining legacy 16-bit DOS fields exist for backward compatibility.
    struct dos_header
    {
        std::uint16_t e_magic;           // Magic number; must be dos_magic ("MZ")
        std::uint16_t e_cblp;            // Bytes on the last page of the file
        std::uint16_t e_cp;              // Total number of 512-byte pages in the file
        std::uint16_t e_crlc;            // Number of relocation entries
        std::uint16_t e_cparhdr;         // Size of header in 16-byte paragraphs
        std::uint16_t e_minalloc;        // Minimum extra paragraphs needed
        std::uint16_t e_maxalloc;        // Maximum extra paragraphs needed
        std::uint16_t e_ss;              // Initial (relative) SS value
        std::uint16_t e_sp;              // Initial SP value
        std::uint16_t e_csum;            // Checksum of the DOS executable
        std::uint16_t e_ip;              // Initial IP value
        std::uint16_t e_cs;              // Initial (relative) CS value
        std::uint16_t e_lfarlc;          // File offset of the DOS relocation table
        std::uint16_t e_ovno;            // Overlay number (0 for the main image)
        std::uint16_t e_res[4];          // Reserved words
        std::uint16_t e_oemid;           // OEM identifier (context for e_oeminfo)
        std::uint16_t e_oeminfo;         // OEM-specific information
        std::uint16_t e_res2[10];        // Reserved words
        std::int32_t  e_lfanew;          // Signed file offset to the PE signature / NT headers

        constexpr auto fields() noexcept
        {
            return std::tie(e_magic, e_lfanew);
        }
    };

    static_assert(std::is_standard_layout_v<dos_header>&& std::is_trivially_copyable_v<dos_header>,
                  "dos_header must be standard-layout and trivially copyable");
    static_assert(sizeof(dos_header) == 64, "dos_header must be 64 bytes");
    static_assert(offsetof(dos_header, e_magic) == 0x00, "unexpected e_magic offset");
    static_assert(offsetof(dos_header, e_lfanew) == 0x3C, "unexpected e_lfanew offset");

    // COFF file header (IMAGE_FILE_HEADER, 20 bytes) immediately following the
    // 4-byte PE signature.
    struct coff_file_header
    {
        std::uint16_t machine;                        // Target CPU architecture (IMAGE_FILE_MACHINE_*, e.g., x86/x64/ARM64)
        std::uint16_t number_of_sections;             // Number of entries in the section table
        std::uint32_t time_date_stamp;                // Low 32 bits of the Unix epoch link timestamp
        std::uint32_t pointer_to_symbol_table;        // File offset of the COFF symbol table (0 for stripped images)
        std::uint32_t number_of_symbols;              // Number of entries in the COFF symbol table
        std::uint16_t size_of_optional_header;        // Byte length of the optional header following this struct
        std::uint16_t characteristics;                // Image attribute bitmask (IMAGE_FILE_*, e.g., executable/DLL)

        constexpr auto fields() noexcept
        {
            return std::tie(number_of_sections, size_of_optional_header);
        }
    };

    static_assert(std::is_standard_layout_v<coff_file_header>&& std::is_trivially_copyable_v<coff_file_header>,
                  "coff_file_header must be standard-layout and trivially copyable");
    static_assert(sizeof(coff_file_header) == 20, "coff_file_header must be 20 bytes");
    static_assert(offsetof(coff_file_header, number_of_sections) == 0x02, "unexpected number_of_sections offset");
    static_assert(offsetof(coff_file_header, size_of_optional_header) == 0x10, "unexpected size_of_optional_header offset");

    // Common prefix of IMAGE_NT_HEADERS32 / IMAGE_NT_HEADERS64 (24 bytes),
    // located at file offset dos_header::e_lfanew.
    struct nt_headers_prefix
    {
        std::uint32_t    signature;        // PE signature; must be pe_signature ("PE\0\0")
        coff_file_header file_hdr;         // COFF file header

        constexpr auto fields() noexcept
        {
            return std::tie(signature, file_hdr);
        }
    };

    static_assert(std::is_standard_layout_v<nt_headers_prefix>&& std::is_trivially_copyable_v<nt_headers_prefix>,
                  "nt_headers_prefix must be standard-layout and trivially copyable");
    static_assert(sizeof(nt_headers_prefix) == 24, "nt_headers_prefix must be 24 bytes");
    static_assert(offsetof(nt_headers_prefix, file_hdr) == sizeof(std::uint32_t),
                  "unexpected file_hdr offset in nt_headers_prefix");

    // Prefix of the PE Optional Header (IMAGE_OPTIONAL_HEADER32 / 64) up
    // through SizeOfHeaders (64 bytes). Both PE32 and PE32+ share the exact
    // same total size and field offsets across this prefix; the fields after
    // SizeOfHeaders (such as data directories) are not needed for FOA->RVA.
    template <typename T>
    struct optional_header_prefix
    {
        std::uint16_t                            magic;                             // Format tag (0x010B = PE32, 0x020B = PE32+)
        std::uint8_t                             major_linker_version;              // Linker major version number
        std::uint8_t                             minor_linker_version;              // Linker minor version number
        std::uint32_t                            size_of_code;                      // Sum of sizes of all code (.text) sections
        std::uint32_t                            size_of_initialized_data;          // Sum of sizes of all initialized data sections
        std::uint32_t                            size_of_uninitialized_data;        // Sum of sizes of all uninitialized data (.bss) sections
        std::uint32_t                            address_of_entry_point;            // Entry point RVA relative to ImageBase (0 if none)
        std::uint32_t                            base_of_code;                      // RVA of the beginning of the code section
        typename pe_traits<T>::image_base_area   base_area;                         // PE32 (BaseOfData + ImageBase) or PE32+ (64-bit ImageBase)
        std::uint32_t                            section_alignment;                 // In-memory section alignment in bytes (>= file_alignment)
        std::uint32_t                            file_alignment;                    // On-disk raw section alignment in bytes
        std::uint16_t                            major_os_version;                  // Minimum required OS major version
        std::uint16_t                            minor_os_version;                  // Minimum required OS minor version
        std::uint16_t                            major_image_version;               // User-defined image major version
        std::uint16_t                            minor_image_version;               // User-defined image minor version
        std::uint16_t                            major_subsystem_version;           // Minimum required subsystem major version
        std::uint16_t                            minor_subsystem_version;           // Minimum required subsystem minor version
        std::uint32_t                            win32_version_value;               // Reserved; must be zero
        std::uint32_t                            size_of_image;                     // Total virtual size in memory, aligned to section_alignment
        std::uint32_t                            size_of_headers;                   // Combined size of DOS stub, PE headers, and section table

        constexpr auto fields() noexcept
        {
            return std::tie(magic, size_of_headers);
        }
    };

    static_assert(pe_traits<pe32_tag>::magic != pe_traits<pe32_plus_tag>::magic,
                  "PE32 and PE32+ magic values must be distinct");
    static_assert(sizeof(pe_traits<pe32_tag>::image_base_area) ==
                  sizeof(pe_traits<pe32_plus_tag>::image_base_area),
                  "PE32 and PE32+ image_base_area must have identical size");
    static_assert(std::is_standard_layout_v<optional_header_prefix<pe32_tag>>&&
                  std::is_trivially_copyable_v<optional_header_prefix<pe32_tag>>,
                  "optional_header_prefix<pe32_tag> must be standard-layout and trivially copyable");
    static_assert(std::is_standard_layout_v<optional_header_prefix<pe32_plus_tag>>&&
                  std::is_trivially_copyable_v<optional_header_prefix<pe32_plus_tag>>,
                  "optional_header_prefix<pe32_plus_tag> must be standard-layout and trivially copyable");
    static_assert(sizeof(optional_header_prefix<pe32_tag>) == 64 &&
                  sizeof(optional_header_prefix<pe32_plus_tag>) == 64,
                  "optional_header_prefix must be 64 bytes for both PE32 and PE32+");
    static_assert(offsetof(optional_header_prefix<pe32_tag>, base_area) == 0x18 &&
                  offsetof(optional_header_prefix<pe32_plus_tag>, base_area) == 0x18,
                  "unexpected base_area offset in optional_header_prefix");
    static_assert(offsetof(optional_header_prefix<pe32_tag>, size_of_headers) == 0x3C &&
                  offsetof(optional_header_prefix<pe32_plus_tag>, size_of_headers) == 0x3C,
                  "unexpected size_of_headers offset in optional_header_prefix");

    // Section table entry (IMAGE_SECTION_HEADER, 40 bytes).
    // An array of file_header::number_of_sections entries immediately follows
    // the optional header (at opt_off + size_of_optional_header).
    struct section_header
    {
        std::uint8_t  name[pe_section_name_size];        // Null-padded UTF-8 name (not null-terminated if all 8 bytes are used)
        std::uint32_t virtual_size;                      // Actual size of the section in memory (unrounded; may be 0 in object files)
        std::uint32_t virtual_address;                   // RVA of the section's first byte when loaded into memory
        std::uint32_t size_of_raw_data;                  // On-disk data size rounded up to file_alignment (0 for .bss)
        std::uint32_t pointer_to_raw_data;               // File offset (FOA) of the section's raw data on disk (0 if unbacked)
        std::uint32_t pointer_to_relocations;            // File offset of relocation entries (0 for executable images)
        std::uint32_t pointer_to_line_numbers;           // File offset of COFF line-number entries (deprecated; usually 0)
        std::uint16_t number_of_relocations;             // Number of relocation entries for this section
        std::uint16_t number_of_line_numbers;            // Number of COFF line-number entries for this section
        std::uint32_t characteristics;                   // Section flags (IMAGE_SCN_*, e.g., code/data and R/W/X permissions)

        constexpr auto fields() noexcept
        {
            return std::tie(virtual_size, virtual_address, size_of_raw_data, pointer_to_raw_data);
        }
    };

    static_assert(std::is_standard_layout_v<section_header>&& std::is_trivially_copyable_v<section_header>,
                  "section_header must be standard-layout and trivially copyable");
    static_assert(sizeof(section_header) == 40, "section_header must be 40 bytes");
    static_assert(offsetof(section_header, virtual_size) == 0x08, "unexpected virtual_size offset");
    static_assert(offsetof(section_header, virtual_address) == 0x0C, "unexpected virtual_address offset");
    static_assert(offsetof(section_header, size_of_raw_data) == 0x10, "unexpected size_of_raw_data offset");
    static_assert(offsetof(section_header, pointer_to_raw_data) == 0x14, "unexpected pointer_to_raw_data offset");

    // Primary template: no-op on little-endian hosts and for 1-byte types.
    template <typename T, typename E = endian_host_tag>
    struct endian_decoder
    {
        static constexpr void decode(T&) noexcept {}
    };

    // Big-endian specialization for multi-byte integral values.
    template <typename T>
        requires (std::is_integral_v<T> && !std::is_same_v<T, bool> && sizeof(T) > 1)
    struct endian_decoder<T, endian_big_tag>
    {
        static constexpr void decode(T& value) noexcept
        {
            using U = std::make_unsigned_t<T>;
            U src = static_cast<U>(value);
            U dst = 0;

            for (std::size_t i = 0; i < sizeof(T); ++i)
            {
                dst = static_cast<U>((dst << CHAR_BIT) | (src & 0xFFu));
                src >>= CHAR_BIT;
            }
            value = static_cast<T>(dst);
        }
    };

    // Big-endian specialization for PE structures exposing fields().
    template <typename S>
        requires requires(S& s) { s.fields(); }
    struct endian_decoder<S, endian_big_tag>
    {
        static constexpr void decode(S& value) noexcept
        {
            std::apply([] (auto&... f) {
                (endian_decoder<std::remove_reference_t<decltype(f)>, endian_big_tag>::decode(f), ...);
            }, value.fields());
        }
    };

    // Decodes a little-endian value/structure in place for the target endianness.
    template <typename E = endian_host_tag, typename T>
    constexpr void decode_endian(T& value) noexcept
    {
        endian_decoder<T, E>::decode(value);
    }

    // Bounds-checked copy from raw file bytes into a trivially copyable object.
    // Avoids unaligned access and strict-aliasing UB; optimizes to direct loads on -O2.
    template <typename T>
    inline bool read_struct(std::uint8_t* base,
                            std::size_t size,
                            std::size_t offset,
                            T& ref_out) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (offset > size || size - offset < sizeof(T))
            return false;

        std::memcpy(&ref_out, base + offset, sizeof(T)), decode_endian(ref_out);

        return true;
    }

    // Reads SizeOfHeaders from the PE32 or PE32+ optional header prefix.
    template <typename T>
    inline bool read_headers_size(std::uint8_t* base,
                                  std::size_t size,
                                  std::size_t opt_off,
                                  std::size_t opt_size,
                                  std::uint32_t& ref_headers_size) noexcept
    {
        if (opt_size < sizeof(optional_header_prefix<T>))
            return false;

        optional_header_prefix<T> opt{};
        {
            if (!read_struct(base, size, opt_off, opt))
                return false;

            ref_headers_size = opt.size_of_headers;
        }

        return true;
    }
}

// Converts a file offset (FOA) inside a raw on-disk PE32/PE32+ buffer into a
// relative virtual address (RVA). Returns true and writes `ref_rva` on success;
// returns false if the headers are invalid/truncated or `foa` lies in an
// unmapped region (e.g., alignment padding, inter-section gap, or file overlay).
inline bool pe_foa_to_rva(std::uint8_t* base,
                          std::size_t size,
                          std::uint64_t foa,
                          std::uint32_t& ref_rva) noexcept
{
    if (!base || foa >= size)
        return false;

    details::dos_header dos{};
    if (!read_struct(base, size, 0, dos) ||
        dos.e_magic != details::dos_magic ||
        dos.e_lfanew < 0)
    {
        return false;
    }

    std::size_t pe_off = static_cast<std::size_t>(dos.e_lfanew);

    details::nt_headers_prefix nt{};
    if (!read_struct(base, size, pe_off, nt) || nt.signature != details::pe_signature)
        return false;

    std::size_t opt_off = pe_off + sizeof(details::nt_headers_prefix);
    std::size_t opt_size = nt.file_hdr.size_of_optional_header;
    if (opt_off > size || size - opt_off < opt_size || opt_size < sizeof(std::uint16_t))
        return false;

    std::uint16_t magic = 0;
    if (!details::read_struct(base, size, opt_off, magic))
        return false;

    std::uint32_t headers_size = 0;

    switch (magic)
    {
        case details::pe_traits<details::pe32_tag>::magic:
            if (!details::read_headers_size<details::pe32_tag>(base, size, opt_off, opt_size, headers_size))
                return false;
            break;
        case details::pe_traits<details::pe32_plus_tag>::magic:
            if (!details::read_headers_size<details::pe32_plus_tag>(base, size, opt_off, opt_size, headers_size))
                return false;
            break;
        default:
            return false;
    }

    // Bytes inside the PE headers map 1:1 into memory (RVA == FOA).
    if (foa < headers_size) {
        ref_rva = static_cast<std::uint32_t>(foa);
        return true;
    }

    std::size_t sec_off = opt_off + opt_size;
    std::size_t sec_count = nt.file_hdr.number_of_sections;
    if (sec_off > size || (size - sec_off) / sizeof(details::section_header) < sec_count)
        return false;

    for (std::size_t i = 0; i < sec_count; ++i)
    {
        details::section_header sec{};
        {
            if (!details::read_struct(base, size, sec_off + i * sizeof(details::section_header), sec))
                return false;

            // Skip unbacked sections (e.g., .bss) and offsets before this section.
            if (sec.size_of_raw_data == 0 || sec.pointer_to_raw_data == 0 || foa < sec.pointer_to_raw_data)
                continue;

            // Exclude file-alignment padding beyond virtual_size when present.
            std::uint64_t delta = foa - sec.pointer_to_raw_data;
            if (delta < sec.size_of_raw_data &&
                (sec.virtual_size == 0 || delta < sec.virtual_size) &&
                delta <= std::numeric_limits<std::uint32_t>::max() - sec.virtual_address)
            {
                ref_rva = sec.virtual_address + static_cast<std::uint32_t>(delta);
                return true;
            }
        }
    }

    return false;
}

// Extracts PE32/PE32+ header and section FOA->RVA intervals into `ref_out` so
// lookups can run later without keeping the original PE file mapped.
// `Entry` must expose `data_offset`, `rva_offset`, `data_size`, and `fields()`
// (e.g., `details::block_header` from hex_bitmap.hpp).
// Entries are stored in little-endian byte order for direct .hit persistence.
template <typename E>
inline bool pe_build_section_map(std::uint8_t* base,
                                 std::size_t size,
                                 std::vector<E>& ref_out)
{
    if (!base || size == 0)
        return false;

    details::dos_header dos{};
    if (!details::read_struct(base, size, 0, dos) ||
        dos.e_magic != details::dos_magic ||
        dos.e_lfanew < 0)
    {
        return false;
    }

    std::size_t pe_off = static_cast<std::size_t>(dos.e_lfanew);

    details::nt_headers_prefix nt{};
    if (!details::read_struct(base, size, pe_off, nt) ||
        nt.signature != details::pe_signature)
    {
        return false;
    }

    std::size_t opt_off = pe_off + sizeof(details::nt_headers_prefix);
    std::size_t opt_size = nt.file_hdr.size_of_optional_header;
    if (opt_off > size || size - opt_off < opt_size || opt_size < sizeof(std::uint16_t))
        return false;

    std::uint16_t magic = 0;
    if (!details::read_struct(base, size, opt_off, magic))
        return false;

    std::uint32_t headers_size = 0;
    switch (magic)
    {
        case details::pe_traits<details::pe32_tag>::magic:
            if (!details::read_headers_size<details::pe32_tag>(base, size, opt_off, opt_size, headers_size))
                return false;
            break;
        case details::pe_traits<details::pe32_plus_tag>::magic:
            if (!details::read_headers_size<details::pe32_plus_tag>(base, size, opt_off, opt_size, headers_size))
                return false;
            break;
        default:
            return false;
    }

    std::size_t sec_off = opt_off + opt_size;
    std::size_t sec_count = nt.file_hdr.number_of_sections;
    if (sec_off > size || (size - sec_off) / sizeof(details::section_header) < sec_count)
        return false;

    std::vector<E> entries;

    if (headers_size > 0) {
        E hdr_entry{};
        hdr_entry.data_offset = 0;
        hdr_entry.rva_offset = 0;
        hdr_entry.data_size = static_cast<std::uint32_t>(std::min<std::size_t>(headers_size, size));
        entries.push_back(hdr_entry);
    }

    for (std::size_t i = 0; i < sec_count; ++i)
    {
        details::section_header sec{};
        if (!details::read_struct(base, size, sec_off + i * sizeof(details::section_header), sec))
            return false;

        if (sec.size_of_raw_data == 0 || sec.pointer_to_raw_data == 0)
            continue;

        std::uint32_t mapped_len = sec.virtual_size != 0
            ? std::min(sec.size_of_raw_data, sec.virtual_size)
            : sec.size_of_raw_data;
        if (mapped_len == 0)
            continue;

        E sec_entry{};
        sec_entry.data_offset = sec.pointer_to_raw_data;
        sec_entry.rva_offset = sec.virtual_address;
        sec_entry.data_size = mapped_len;
        entries.push_back(sec_entry);
    }

    if (entries.empty())
        return false;

    std::sort(entries.begin(), entries.end(), [] (const E& a, const E& b)
    {
        return a.data_offset < b.data_offset;
    });

    for (const E& entry : entries) {
        details::decode_endian(entry);
        ref_out.push_back(entry);
    }

    return true;
}

#endif /* __HEX_PE_H__ */