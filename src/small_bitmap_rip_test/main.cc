#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string_view>
#include <vector>

#include <hex_bitmap_builder.hpp>
#include <hex_bitmap_utils.hpp>

namespace
{
    constexpr std::size_t kPageSize = 4096;
    constexpr std::size_t kFileSize = 64 * 1024; // 64 KiB (16 x 4 KiB pages)

    // Section layout (distinct disk vs virtual gaps to prove FOA != RVA):
    //   headers : FOA 0x0000..0x0200 -> RVA 0x0000..0x0200
    //   .text   : FOA 0x0400..0x2400 -> RVA 0x1000..0x3000
    //   .rdata  : FOA 0x2800..0x4800 -> RVA 0x5000..0x7000
    //   .bss    : no raw backing     -> RVA 0x8000..0x9000
    //   overlay : FOA 0x4800..0x10000 (unmapped)
    constexpr std::uint32_t kHeadersSize  = 0x0200;
    constexpr std::uint32_t kTextFoa      = 0x0400;
    constexpr std::uint32_t kTextSize     = 0x2000;
    constexpr std::uint32_t kTextRva      = 0x1000;
    constexpr std::uint32_t kRdataFoa     = 0x2800;
    constexpr std::uint32_t kRdataSize    = 0x2000;
    constexpr std::uint32_t kRdataRva     = 0x5000;
    constexpr std::uint32_t kBssRva       = 0x8000;
    constexpr std::uint32_t kBssVirtSize  = 0x1000;

    // Hits inside .text (crossing the 0x1000 4 KiB page boundary), .rdata, and unmapped overlay.
    constexpr std::size_t kTextHitFoa     = 0x1000 - 3; // inside .text -> RVA 0x1BFD
    constexpr std::size_t kRdataHitFoa    = 0x2920;     // inside .rdata -> RVA 0x5120
    constexpr std::size_t kOverlayHitFoa  = 0x6000;     // unmapped overlay

    constexpr std::array<std::uint8_t, 8> kTextNeedle = {
        0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44, 0xC3
    };
    constexpr std::string_view kTextPattern = "48 8B 05 ?? ?? ?? ?? C3";

    constexpr std::array<std::uint8_t, 8> kRdataNeedle = {
        0xDE, 0xAD, 0xBE, 0xEF, 0x10, 0x20, 0x30, 0x40
    };
    constexpr std::string_view kRdataPattern = "DE AD BE EF ?? 20 ?? 40";

    constexpr std::array<std::uint8_t, 8> kOverlayNeedle = {
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01, 0x02
    };
    constexpr std::string_view kOverlayPattern = "AA BB CC DD ?? FF 01 02";

    template <typename Tag>
    std::vector<std::uint8_t> build_synthetic_pe()
    {
        using namespace details::pe;

        std::vector<std::uint8_t> buf(kFileSize, 0x90);

        dos_header dos{};
        dos.e_magic = dos_magic;
        dos.e_lfanew = 0x80;
        std::memcpy(buf.data(), &dos, sizeof(dos));

        nt_headers_prefix nt{};
        nt.signature = pe_signature;
        nt.file_hdr.number_of_sections = 3;
        nt.file_hdr.size_of_optional_header = 0xF0;
        std::memcpy(buf.data() + 0x80, &nt, sizeof(nt));

        std::size_t opt_off = 0x80 + sizeof(nt);
        optional_header_prefix<Tag> opt{};
        opt.magic = pe_traits<Tag>::magic;
        opt.size_of_headers = kHeadersSize;
        opt.size_of_image = 0x9000;
        std::memcpy(buf.data() + opt_off, &opt, sizeof(opt));

        std::size_t sec_off = opt_off + 0xF0;

        section_header text{};
        std::memcpy(text.name, ".text", 5);
        text.virtual_size = kTextSize;
        text.virtual_address = kTextRva;
        text.size_of_raw_data = kTextSize;
        text.pointer_to_raw_data = kTextFoa;
        std::memcpy(buf.data() + sec_off, &text, sizeof(text));

        section_header rdata{};
        std::memcpy(rdata.name, ".rdata", 6);
        rdata.virtual_size = kRdataSize;
        rdata.virtual_address = kRdataRva;
        rdata.size_of_raw_data = kRdataSize;
        rdata.pointer_to_raw_data = kRdataFoa;
        std::memcpy(buf.data() + sec_off + sizeof(section_header), &rdata, sizeof(rdata));

        section_header bss{};
        std::memcpy(bss.name, ".bss", 4);
        bss.virtual_size = kBssVirtSize;
        bss.virtual_address = kBssRva;
        bss.size_of_raw_data = 0;
        bss.pointer_to_raw_data = 0;
        std::memcpy(buf.data() + sec_off + 2 * sizeof(section_header), &bss, sizeof(bss));

        std::memcpy(buf.data() + kTextHitFoa, kTextNeedle.data(), kTextNeedle.size());
        std::memcpy(buf.data() + kRdataHitFoa, kRdataNeedle.data(), kRdataNeedle.size());
        std::memcpy(buf.data() + kOverlayHitFoa, kOverlayNeedle.data(), kOverlayNeedle.size());

        return buf;
    }

    template <typename Tag, typename Layout>
    bool run_case(const char* pe_name,
                  const char* layout_name,
                  bitmap_layout layout,
                  std::uint64_t runtime_base)
    {
        std::vector<std::uint8_t> buf = build_synthetic_pe<Tag>();

        bitmap_gram bmp = bitmap_compiler::build(buf, kPageSize, simd_mode::auto_select, layout);
        if (bitmap_empty(bmp)) {
            std::cerr << "[" << pe_name << "/" << layout_name << "] failed to build bitmap\n";
            return false;
        }

        bitmap_gram_view view = bitmap_view(bmp);
        std::uint8_t* data_begin = buf.data();
        std::uint8_t* data_end = data_begin + buf.size();

        bool ok = true;

        // 1. .text hit (crosses 4 KiB page boundary) -> pointer & container overloads
        std::uint8_t* text_hit = search_bitmap<Layout>(view, data_begin, data_end, kTextPattern);
        std::uint32_t text_rva_ptr = 0;
        std::uint32_t text_rva_vec = 0;
        std::uint64_t text_va_ptr = 0;
        std::uint64_t text_va_vec = 0;
        std::uint32_t expected_text_rva = kTextRva + static_cast<std::uint32_t>(kTextHitFoa - kTextFoa);

        bool text_ok = (text_hit == data_begin + kTextHitFoa) &&
                       bitmap_locate_rip_rva(view, data_begin, buf.size(), text_hit, text_rva_ptr) &&
                       bitmap_locate_rip_rva(view, buf, text_hit, text_rva_vec) &&
                       bitmap_locate_rip_va(view, data_begin, buf.size(), text_hit, runtime_base, text_va_ptr) &&
                       bitmap_locate_rip_va(view, buf, text_hit, runtime_base, text_va_vec) &&
                       text_rva_ptr == expected_text_rva &&
                       text_rva_vec == expected_text_rva &&
                       text_va_ptr == runtime_base + expected_text_rva &&
                       text_va_vec == runtime_base + expected_text_rva;
        ok = ok && text_ok;

        std::printf("%-5s | %-7s | %-7s | FOA 0x%04zX | RVA 0x%04X | VA 0x%016llX | %s\n",
                    pe_name, layout_name, ".text",
                    kTextHitFoa,
                    text_rva_ptr,
                    static_cast<unsigned long long>(text_va_ptr),
                    text_ok ? "PASS" : "FAIL");

        // 2. .rdata hit
        std::uint8_t* rdata_hit = search_bitmap<Layout>(view, buf, kRdataPattern);
        std::uint32_t rdata_rva = 0;
        std::uint64_t rdata_va = 0;
        std::uint32_t expected_rdata_rva = kRdataRva + static_cast<std::uint32_t>(kRdataHitFoa - kRdataFoa);

        bool rdata_ok = (rdata_hit == data_begin + kRdataHitFoa) &&
                        bitmap_locate_rip_rva(view, buf, rdata_hit, rdata_rva) &&
                        bitmap_locate_rip_va(view, buf, rdata_hit, runtime_base, rdata_va) &&
                        rdata_rva == expected_rdata_rva &&
                        rdata_va == runtime_base + expected_rdata_rva;
        ok = ok && rdata_ok;

        std::printf("%-5s | %-7s | %-7s | FOA 0x%04zX | RVA 0x%04X | VA 0x%016llX | %s\n",
                    pe_name, layout_name, ".rdata",
                    kRdataHitFoa,
                    rdata_rva,
                    static_cast<unsigned long long>(rdata_va),
                    rdata_ok ? "PASS" : "FAIL");

        // 3. Unmapped overlay hit (must fail cleanly)
        std::uint8_t* overlay_hit = search_bitmap<Layout>(view, buf, kOverlayPattern);
        std::uint32_t overlay_rva = 0;
        std::uint64_t overlay_va = 0;

        bool overlay_ok = (overlay_hit == data_begin + kOverlayHitFoa) &&
                          !bitmap_locate_rip_rva(view, buf, overlay_hit, overlay_rva) &&
                          !bitmap_locate_rip_va(view, buf, overlay_hit, runtime_base, overlay_va);
        ok = ok && overlay_ok;

        std::printf("%-5s | %-7s | %-7s | FOA 0x%04zX | RVA   N/A  | VA        N/A        | %s\n",
                    pe_name, layout_name, "overlay",
                    kOverlayHitFoa,
                    overlay_ok ? "PASS" : "FAIL");

        bitmap_close(bmp);
        return ok;
    }
}

int main()
{
    bool ok = true;
    ok = run_case<details::pe::pe32_tag, tile_layout>(
             "PE32", "by_tile", bitmap_layout::by_tile, 0x10000000ULL) && ok;
    ok = run_case<details::pe::pe32_tag, word_layout>(
             "PE32", "by_word", bitmap_layout::by_word, 0x10000000ULL) && ok;
    ok = run_case<details::pe::pe32_plus_tag, tile_layout>(
             "PE32+", "by_tile", bitmap_layout::by_tile, 0x7FF812340000ULL) && ok;
    ok = run_case<details::pe::pe32_plus_tag, word_layout>(
             "PE32+", "by_word", bitmap_layout::by_word, 0x7FF812340000ULL) && ok;

    std::printf("\nStatus: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
