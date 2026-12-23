#ifndef __E_LIBHIT_STATIC_H__
#define __E_LIBHIT_STATIC_H__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#	pragma once
#endif

#ifndef HEXMATCH_ENABLE_ALL_SIMD
#   define HEXMATCH_ENABLE_ALL_SIMD 1
#endif

#include <stdint.h>

#ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#   define NOMINMAX
#endif

#ifndef _CRT_SECURE_NO_WARNINGS
#   define _CRT_SECURE_NO_WARNINGS
#endif

#ifndef __COMPILE_LANG_VER
#   define __COMPILE_LANG_VER __GBK_LANG_VER
#endif

#include <windows.h>

#include <oaidl.h>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <vector>

#include "lang.h"
#include "lib2.h"

#ifdef __cplusplus
extern "C" {
#endif

INT WINAPI libhit_ProcessNotifyLib(INT msg, DWORD param1, DWORD param2);

void libhit_parser_pattern(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);

void libhit_search_pattern_auto(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_search_pattern(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_search_pattern_sse2(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_search_pattern_avx2(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_search_pattern_avx512(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);

void libhit_resolve_address(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_relative(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_value(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_offset(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_bytes(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_string(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);
void libhit_resolve_relative_value(PMDATA_INF ret_data, INT arg_cnt, PMDATA_INF arg_inf);

#ifdef __cplusplus
}
#endif

#endif // __E_LIBHIT_STATIC_H__