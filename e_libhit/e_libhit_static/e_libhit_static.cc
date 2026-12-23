#include "e_libhit_static.h"
#include "e_libhit_arg_bind.hpp"

#include <string>
#include <hex_match.hpp>

namespace libhit
{
    typedef BOOL(*e_filter_fn)(ptrdiff_t pos, size_t nth);

    struct search_context
    {
        e_bind::e_bin data;
        e_bind::mdata_inf keyword;
        std::int32_t index;
        std::int32_t offset;
        std::int32_t size;
        match_type type;
        std::int32_t& refaddr;
        libhit::e_filter_fn filter = nullptr;
        match_mode mode = match_mode::auto_select;
    };

    template <typename F>
    static bool with_keyword(const e_bind::mdata_inf& keyword, F&& func)
    {
        switch (keyword.m_dtDataType & ~DT_IS_VAR) {
            case SDT_TEXT:
            {
                const char* s = e_bind::is_var_arg(keyword)
                    ? (keyword.m_ppText ? *keyword.m_ppText : nullptr)
                    : keyword.m_pText;
                if (s) return func(std::string_view(s));
                break;
            }
            case SDT_BIN:
                if (const auto* hdr = e_bind::get_bin_header(keyword); hdr && !hdr->empty()) {
                    return func(std::span<const std::uint16_t>(reinterpret_cast<const std::uint16_t*>(hdr->data()),
                                                               static_cast<std::size_t>(hdr->size) / sizeof(std::uint16_t)));
                }
                break;
            default: break;
        }
        return true; // Failure matches search_pattern return convention.
    }
}

INT WINAPI libhit_ProcessNotifyLib(INT msg, DWORD /*param1*/, DWORD /*param2*/)
{
    switch (msg) {
        case NL_SYS_NOTIFY_FUNCTION:
        case NL_FREE_LIB_DATA:
            return NR_OK;
        default:
            return NR_ERR;
    }
}

void libhit_parser_pattern(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct parser_pattern_args
    {
        std::string_view text;
        e_bind::e_bin buffer;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<parser_pattern_args>(arg_inf, arg_cnt)) {
        return;
    }

    parser_pattern_args args = e_bind::parse<parser_pattern_args>(arg_inf, arg_cnt);

    if (args.text.empty() || args.buffer.empty()) {
        return;
    }

    std::vector<std::uint16_t> buffer;
    if (parser_pattern(args.text, buffer) || buffer.empty()) {
        return;
    }

    const std::size_t bytes_needed = buffer.size() * sizeof(std::uint16_t);
    if (bytes_needed > static_cast<std::size_t>(args.buffer.size)) {
        return;
    }

    std::memcpy(args.buffer.data, buffer.data(), bytes_needed);
    ret_data->m_bool = TRUE;
}

void libhit_search_pattern_sse2(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<libhit::search_context>(arg_inf, arg_cnt)) {
        return;
    }

    libhit::search_context args = e_bind::parse<libhit::search_context>(arg_inf, arg_cnt);

    if (args.data.empty()) {
        return;
    }

    __try
    {
        ret_data->m_bool = static_cast<BOOL>(!libhit::with_keyword(args.keyword, [&] (const auto& kw)
        {
            return search_pattern(args.data.begin(),
                                  args.data.end(),
                                  kw,
                                  args.index,
                                  args.offset,
                                  args.size,
                                  args.type,
                                  args.refaddr,
                                  args.filter,
                                  match_mode::sse2);
        }));

        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_search_pattern_avx2(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<libhit::search_context>(arg_inf, arg_cnt)) {
        return;
    }

    libhit::search_context args = e_bind::parse<libhit::search_context>(arg_inf, arg_cnt);

    if (args.data.empty()) {
        return;
    }

    __try
    {
        ret_data->m_bool = static_cast<BOOL>(!libhit::with_keyword(args.keyword, [&] (const auto& kw)
        {
            return search_pattern(args.data.begin(),
                                  args.data.end(),
                                  kw,
                                  args.index,
                                  args.offset,
                                  args.size,
                                  args.type,
                                  args.refaddr,
                                  args.filter,
                                  match_mode::avx2);
        }));

        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_search_pattern_avx512(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<libhit::search_context>(arg_inf, arg_cnt)) {
        return;
    }

    libhit::search_context args = e_bind::parse<libhit::search_context>(arg_inf, arg_cnt);

    if (args.data.empty()) {
        return;
    }

    __try
    {
        ret_data->m_bool = static_cast<BOOL>(!libhit::with_keyword(args.keyword, [&] (const auto& kw)
        {
            return search_pattern(args.data.begin(),
                                  args.data.end(),
                                  kw,
                                  args.index,
                                  args.offset,
                                  args.size,
                                  args.type,
                                  args.refaddr,
                                  args.filter,
                                  match_mode::avx512);
        }));

        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_search_pattern_auto(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<libhit::search_context>(arg_inf, arg_cnt)) {
        return;
    }

    libhit::search_context args = e_bind::parse<libhit::search_context>(arg_inf, arg_cnt);

    if (args.data.empty()) {
        return;
    }

    __try
    {
        ret_data->m_bool = static_cast<BOOL>(!libhit::with_keyword(args.keyword, [&] (const auto& kw)
        {
            return search_pattern(args.data.begin(),
                                  args.data.end(),
                                  kw,
                                  args.index,
                                  args.offset,
                                  args.size,
                                  args.type,
                                  args.refaddr,
                                  args.filter);
        }));

        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_search_pattern(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<libhit::search_context>(arg_inf, arg_cnt)) {
        return;
    }

    libhit::search_context args = e_bind::parse<libhit::search_context>(arg_inf, arg_cnt);

    if (args.data.empty()) {
        return;
    }

    __try
    {
        ret_data->m_bool = static_cast<BOOL>(!libhit::with_keyword(args.keyword, [&] (const auto& kw)
        {
            return search_pattern(args.data.begin(),
                                  args.data.end(),
                                  kw,
                                  args.index,
                                  args.offset,
                                  args.size,
                                  args.type,
                                  args.refaddr,
                                  args.filter,
                                  args.mode);
        }));

        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_resolve_address(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_address
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_address>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_address args = e_bind::parse<resolve_address>(arg_inf, arg_cnt);

    if (!args.pos) {
        return;
    }

    __try
    {
        ret_data->m_int = resolve_result<std::int32_t>(args.pos, as_address{ .offset = args.offset });
        return;
    }
    __except (1)
    {

    }

    ret_data->m_int = -1;
}

void libhit_resolve_relative(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_relative_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
        std::int32_t disp_offset;
        std::int32_t instr_size;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_relative_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_relative_args args = e_bind::parse<resolve_relative_args>(arg_inf, arg_cnt);

    if (!args.pos) {
        return;
    }

    __try
    {
        ret_data->m_int = resolve_result<std::int32_t>(args.pos, as_relative<std::int32_t>
        {
            .offset = args.offset,
                .disp_offset = args.disp_offset > 0 ? static_cast<std::size_t>(args.disp_offset) : 1,
                .instr_size = args.instr_size > 0 ? static_cast<std::size_t>(args.instr_size) : 5
        });
        return;
    }
    __except (1)
    {

    }

    ret_data->m_int = 0;
}

void libhit_resolve_value(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_value_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
        std::int32_t size;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_value_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_value_args args = e_bind::parse<resolve_value_args>(arg_inf, arg_cnt);

    if (!args.pos) {
        return;
    }

    __try
    {
        switch (args.size) {
            case 1: ret_data->m_int64 = resolve_result(args.pos, as_value<std::uint8_t>{.offset = args.offset });  return;
            case 2: ret_data->m_int64 = resolve_result(args.pos, as_value<std::uint16_t>{.offset = args.offset }); return;
            case 4: ret_data->m_int64 = resolve_result(args.pos, as_value<std::uint32_t>{.offset = args.offset }); return;
            case 8: ret_data->m_int64 = resolve_result(args.pos, as_value<std::int64_t>{.offset = args.offset });  return;
            default: break;
        }
    }
    __except (1)
    {

    }

    ret_data->m_int64 = -1;
}

void libhit_resolve_offset(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_offset_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t base;
        std::ptrdiff_t offset;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_offset_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_offset_args args = e_bind::parse<resolve_offset_args>(arg_inf, arg_cnt);

    if (!args.pos) {
        return;
    }

    __try
    {
        const auto rel = resolve_result(args.pos, as_offset
                                        {
                                            .base = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(args.base)),
                                            .offset = args.offset
                                        }
        );

        ret_data->m_int64 = static_cast<INT64>(rel);
        return;
    }
    __except (1)
    {

    }

    ret_data->m_int64 = -1;
}

void libhit_resolve_bytes(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_bytes_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
        e_bind::e_bin buffer;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_bytes_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_bytes_args args = e_bind::parse<resolve_bytes_args>(arg_inf, arg_cnt);

    if (!args.pos || args.buffer.empty()) {
        return;
    }

    __try
    {
        const auto bytes = resolve_result(args.pos, as_bytes
                                          {
                                              .offset = args.offset,
                                              .length = static_cast<std::size_t>(args.buffer.size)
                                          }
        );

        if (bytes.size() > static_cast<std::size_t>(args.buffer.size)) {
            return;
        }

        std::memcpy(args.buffer.data, bytes.data(), bytes.size());
        ret_data->m_bool = TRUE;
        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_resolve_string(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_string_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
        std::int32_t max_len;
        e_bind::e_bin buffer;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_string_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_string_args args = e_bind::parse<resolve_string_args>(arg_inf, arg_cnt);

    if (!args.pos || args.max_len < 0 || args.buffer.empty()) {
        return;
    }

    __try
    {
        const auto text = resolve_result(args.pos, as_string
                                         {
                                             .offset = args.offset,
                                             .max_len = static_cast<std::size_t>(args.max_len)
                                         }
        );

        const auto cap = static_cast<std::size_t>(args.buffer.size);
        const std::size_t copy_len = text.size() < cap ? text.size() : cap;

        if (copy_len > 0) {
            std::memcpy(args.buffer.data, text.data(), copy_len);
        }

        ret_data->m_bool = TRUE;
        return;
    }
    __except (1)
    {

    }

    ret_data->m_bool = FALSE;
}

void libhit_resolve_relative_value(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf)
{
    struct resolve_relative_value_args
    {
        std::ptrdiff_t pos;
        std::ptrdiff_t offset;
        std::int32_t disp_offset;
        std::int32_t instr_size;
        std::int32_t size;
    };

    if (!ret_data || !arg_inf || arg_cnt <= 0) {
        return;
    }

    if (!e_bind::validate<resolve_relative_value_args>(arg_inf, arg_cnt)) {
        return;
    }

    resolve_relative_value_args args = e_bind::parse<resolve_relative_value_args>(arg_inf, arg_cnt);

    if (!args.pos) {
        return;
    }

    const std::size_t disp_off = args.disp_offset > 0 ? static_cast<std::size_t>(args.disp_offset) : 1;
    const std::size_t insn_sz = args.instr_size > 0 ? static_cast<std::size_t>(args.instr_size) : 5;

    __try
    {
        switch (args.size)
        {
            case 1: ret_data->m_int64 = resolve_result(args.pos, as_relative_value<std::uint8_t>{.offset = args.offset, .disp_offset = disp_off, .instr_size = insn_sz });  return;
            case 2: ret_data->m_int64 = resolve_result(args.pos, as_relative_value<std::uint16_t>{.offset = args.offset, .disp_offset = disp_off, .instr_size = insn_sz }); return;
            case 4: ret_data->m_int64 = resolve_result(args.pos, as_relative_value<std::uint32_t>{.offset = args.offset, .disp_offset = disp_off, .instr_size = insn_sz }); return;
            case 8: ret_data->m_int64 = resolve_result(args.pos, as_relative_value<std::int64_t>{.offset = args.offset, .disp_offset = disp_off, .instr_size = insn_sz });  return;
            default: break;
        }
    }
    __except (1)
    {

    }

    ret_data->m_int64 = 0;
}