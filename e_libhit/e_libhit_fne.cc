#include "e_libhit_static.h"

#include <tchar.h>
#include <iterator>

#ifndef E_TEXT
#   define E_TEXT(text) _T(text)
#endif

#ifndef E_DATA_TYPE
#   define E_DATA_TYPE(dt)  static_cast<DATA_TYPE>(dt)
#endif

// 特征码解析：ParserPattern
static ARG_INFO s_arg_parser_pattern[] = {
    { E_TEXT("特征码"), E_TEXT("十六进制特征码文本，例如 \"48 8B ?? 5? ?9\"，支持 ??、?、5?、?9 等通配符。"), 0, 0, E_DATA_TYPE(SDT_TEXT), 0, 0 },
    { E_TEXT("缓冲区"), E_TEXT("提前分配好大小的变量字节集，用来保存解析后的特征码数据（每个元素占 2 字节）。"), 0, 0, E_DATA_TYPE(SDT_BIN), 0, 0 },
};

static ARG_INFO s_arg_search_pattern[] = {
    { E_TEXT("数据"), E_TEXT("要搜索的字节集数据。只读访问，尾部区域会自动安全处理，不会越界读。"), 0, 0, E_DATA_TYPE(SDT_BIN), 0, 0 },
    { E_TEXT("特征码"), E_TEXT("可直接传十六进制特征码文本（如 \"48 8B ?? 5? ?9\"，至少包含一个完整字节），也可传 ParserPattern 解析出来的字节集。"), 0, 0, E_DATA_TYPE(_SDT_ALL), 0, 0 },
    { E_TEXT("序号"), E_TEXT("要取第几次命中的结果（从 1 开始）；填 0 时改由回调子程序决定何时停止。默认 1。"), 0, 0, E_DATA_TYPE(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("偏移"), E_TEXT("相对命中位置的字节偏移，最终在“命中位置 + 偏移”处取值。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("读取宽度"), E_TEXT("仅当结果类型为 #HitResultConstant 时生效，指定读取多少字节，可选 1 / 2 / 4 / 8。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("结果类型"), E_TEXT("结果的解析方式：#HitResultConstant（常量值，0）、#HitResultImm（rel32 相对地址，1）、#HitResultAddress（命中地址，2）。默认 2。"), 0, 0, E_DATA_TYPE(SDT_INT), 2, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("结果变量"), E_TEXT("接收结果的整数型传址变量，命中后写入对应的地址或数值。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_RECEIVE_VAR_OR_OTHER },
    { E_TEXT("回调子程序"), E_TEXT("可选的过滤回调，原型：逻辑型 子程序(命中偏移, 第几次命中)。返回真立即停止并采用这次命中，返回假继续往后找。"), 0, 0, E_DATA_TYPE(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
    { E_TEXT("搜索模式"), E_TEXT("指定搜索指令集：#HitModeAuto（自动，0）、#HitModeScalar（标量，1）、#HitModeSse2（2）、#HitModeSse41（3）、#HitModeAvx2（4）、#HitModeAvx512（5）。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

// 搜索特征码（自动/固定指令集版本，不含“搜索模式”参数）
static ARG_INFO s_arg_search_pattern_fixed[] = {
    { E_TEXT("数据"), E_TEXT("要搜索的字节集数据。只读访问，尾部区域会自动安全处理，不会越界读。"), 0, 0, E_DATA_TYPE(SDT_BIN), 0, 0 },
    { E_TEXT("特征码"), E_TEXT("可直接传十六进制特征码文本（如 \"48 8B ?? 5? ?9\"，至少包含一个完整字节），也可传 ParserPattern 解析出来的字节集。"), 0, 0, E_DATA_TYPE(_SDT_ALL), 0, 0 },
    { E_TEXT("序号"), E_TEXT("要取第几次命中的结果（从 1 开始）；填 0 时改由回调子程序决定何时停止。默认 1。"), 0, 0, E_DATA_TYPE(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("偏移"), E_TEXT("相对命中位置的字节偏移，最终在“命中位置 + 偏移”处取值。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("读取宽度"), E_TEXT("仅当结果类型为 #HitResultConstant 时生效，指定读取多少字节，可选 1 / 2 / 4 / 8。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("结果类型"), E_TEXT("结果的解析方式：#HitResultConstant（常量值，0）、#HitResultImm（rel32 相对地址，1）、#HitResultAddress（命中地址，2）。默认 2。"), 0, 0, E_DATA_TYPE(SDT_INT), 2, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("结果变量"), E_TEXT("接收结果的整数型传址变量，命中后写入对应的地址或数值。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_RECEIVE_VAR_OR_OTHER },
    { E_TEXT("回调子程序"), E_TEXT("可选的过滤回调，原型：逻辑型 子程序(命中偏移, 第几次命中)。返回真立即停止并采用这次命中，返回假继续往后找。"), 0, 0, E_DATA_TYPE(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
};

// 结果解析：ResolveAddress
static ARG_INFO s_arg_resolve_address[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("在命中地址基础上增加的字节偏移，可正可负。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

// 结果解析：ResolveRelative
static ARG_INFO s_arg_resolve_relative[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("指令起点相对命中地址的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("位移偏移"), E_TEXT("rel32 位移在指令里的偏移字节数；E8/E9 填 1，0F 84 这类 6 字节跳转填 2。默认 1（填 <=0 时按 1 处理）。"), 0, 0, E_DATA_TYPE(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("指令长度"), E_TEXT("整条跳转或调用指令的总字节数；E8/E9 填 5，0F 84 这类跳转填 6。默认 5（填 <=0 时按 5 处理）。"), 0, 0, E_DATA_TYPE(SDT_INT), 5, AS_HAS_DEFAULT_VALUE },
};

// 结果解析：ResolveValue
static ARG_INFO s_arg_resolve_value[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("相对命中地址的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("读取宽度"), E_TEXT("要读取的字节数，只能填 1 / 2 / 4 / 8（8 字节按有符号长整数读，其余按无符号整数读）。默认 4。"), 0, 0, E_DATA_TYPE(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
};

// 结果解析：ResolveOffset
static ARG_INFO s_arg_resolve_offset[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("基址"), E_TEXT("计算偏移时减去的基准地址（比如模块基址或缓冲区首地址）。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("在命中地址上再额外加上的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

// 结果解析：ResolveBytes
static ARG_INFO s_arg_resolve_bytes[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("相对命中地址的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("缓冲区"), E_TEXT("用来接数据的字节集变量，需提前分配好长度；读取的字节数就是这个缓冲区的长度。"), 0, 0, E_DATA_TYPE(SDT_BIN), 0, 0 },
};

// 结果解析：ResolveString
static ARG_INFO s_arg_resolve_string[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("相对命中地址的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("最大长度"), E_TEXT("最多往后扫描多少字节；填 0 表示一直找到 '\\0' 结束符为止（不能为负数）。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("缓冲区"), E_TEXT("用来接文本的字节集变量，需提前分配好长度；超过缓冲区容量时会自动截断。"), 0, 0, E_DATA_TYPE(SDT_BIN), 0, 0 },
};

// 结果解析：ResolveRelativeValue
static ARG_INFO s_arg_resolve_relative_value[] = {
    { E_TEXT("命中地址"), E_TEXT("特征码命中的内存地址，不能为 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, 0 },
    { E_TEXT("偏移"), E_TEXT("指令起点相对命中地址的字节偏移。默认 0。"), 0, 0, E_DATA_TYPE(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("位移偏移"), E_TEXT("rel32 位移在指令里的偏移字节数；E8/E9 填 1。默认 1（填 <=0 时按 1 处理）。"), 0, 0, E_DATA_TYPE(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("指令长度"), E_TEXT("整条跳转或调用指令的总字节数；E8/E9 填 5。默认 5（填 <=0 时按 5 处理）。"), 0, 0, E_DATA_TYPE(SDT_INT), 5, AS_HAS_DEFAULT_VALUE },
    { E_TEXT("读取宽度"), E_TEXT("从计算出的目标地址读取多少字节，只能填 1 / 2 / 4 / 8。默认 4。"), 0, 0, E_DATA_TYPE(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
};

// =========================================================================
// 命令定义（易语言调用英文名使用大驼峰 PascalCase）
// =========================================================================

static CMD_INFO s_cmd_info[] = {
    // 类别 1：特征码搜索
    {
        E_TEXT("ParserPattern"), E_TEXT("ParserPattern"),
        E_TEXT("把十六进制特征码文本预先解析成字节集（每个元素 2 字节），方便后续反复搜索时跳过重复解析。成功返回真；特征码为空、格式有误或缓冲区不够大时返回假。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_parser_pattern)), s_arg_parser_pattern
    },
    {
        E_TEXT("SearchPatternAuto"), E_TEXT("SearchPatternAuto"),
        E_TEXT("在字节集里搜索十六进制特征码，自动挑选当前 CPU 支持的最快指令集。结果会写入“结果变量”。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_search_pattern_fixed)), s_arg_search_pattern_fixed
    },
    {
        E_TEXT("SearchPattern"), E_TEXT("SearchPattern"),
        E_TEXT("在字节集里搜索十六进制特征码，可通过“搜索模式”指定标量 / SSE2 / SSE4.1 / AVX2 / AVX-512 或自动调度。结果会写入“结果变量”。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_search_pattern)), s_arg_search_pattern
    },
    {
        E_TEXT("SearchPatternSse2"), E_TEXT("SearchPatternSse2"),
        E_TEXT("使用 SSE2 指令集在字节集里搜索十六进制特征码。结果会写入“结果变量”。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_search_pattern_fixed)), s_arg_search_pattern_fixed
    },
    {
        E_TEXT("SearchPatternAvx2"), E_TEXT("SearchPatternAvx2"),
        E_TEXT("使用 AVX2 指令集在字节集里搜索十六进制特征码。结果会写入“结果变量”。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_search_pattern_fixed)), s_arg_search_pattern_fixed
    },
    {
        E_TEXT("SearchPatternAvx512"), E_TEXT("SearchPatternAvx512"),
        E_TEXT("使用 AVX-512 指令集在字节集里搜索十六进制特征码（需 CPU 支持）。结果会写入“结果变量”。"),
        1,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_search_pattern_fixed)), s_arg_search_pattern_fixed
    },

    // 类别 2：结果解析
    {
        E_TEXT("ResolveAddress"), E_TEXT("ResolveAddress"),
        E_TEXT("返回“命中地址 + 偏移”对应的地址；发生访问异常时返回 -1。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_INT),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_address)), s_arg_resolve_address
    },
    {
        E_TEXT("ResolveRelative"), E_TEXT("ResolveRelative"),
        E_TEXT("解析 rel32 相对跳转或调用指令的目标地址（指令起点 + 指令长度 + 相对位移）；发生异常时返回 0。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_INT),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_relative)), s_arg_resolve_relative
    },
    {
        E_TEXT("ResolveValue"), E_TEXT("ResolveValue"),
        E_TEXT("从“命中地址 + 偏移”处按指定宽度（1 / 2 / 4 / 8 字节）读取整数值；宽度不对或发生异常时返回 -1。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_INT64),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_value)), s_arg_resolve_value
    },
    {
        E_TEXT("ResolveOffset"), E_TEXT("ResolveOffset"),
        E_TEXT("计算“(命中地址 + 偏移) - 基址”的字节偏移量；发生异常时返回 -1。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_INT64),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_offset)), s_arg_resolve_offset
    },
    {
        E_TEXT("ResolveBytes"), E_TEXT("ResolveBytes"),
        E_TEXT("从“命中地址 + 偏移”处按“缓冲区”长度复制字节数据到预分配的字节集变量中；成功返回真，参数无效或发生异常返回假。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_bytes)), s_arg_resolve_bytes
    },
    {
        E_TEXT("ResolveString"), E_TEXT("ResolveString"),
        E_TEXT("从“命中地址 + 偏移”处读取以 '\\0' 结尾或不超过“最大长度”的文本，按容量安全复制到“缓冲区”字节集中；成功返回真，参数无效或发生异常返回假。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_BOOL),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_string)), s_arg_resolve_string
    },
    {
        E_TEXT("ResolveRelativeValue"), E_TEXT("ResolveRelativeValue"),
        E_TEXT("先按 rel32 算出相对跳转/调用的目标地址，再从目标地址读取 1 / 2 / 4 / 8 字节整数值；宽度不对或发生异常时返回 0。"),
        2,
        _CMD_OS(__OS_WIN),
        E_DATA_TYPE(SDT_INT64),
        0,
        LVL_SIMPLE,
        0,
        0,
        static_cast<INT>(std::size(s_arg_resolve_relative_value)), s_arg_resolve_relative_value
    },
};

static PFN_EXECUTE_CMD s_run_func[] = {
    libhit_parser_pattern,
    libhit_search_pattern_auto,
    libhit_search_pattern,
    libhit_search_pattern_sse2,
    libhit_search_pattern_avx2,
    libhit_search_pattern_avx512,
    libhit_resolve_address,
    libhit_resolve_relative,
    libhit_resolve_value,
    libhit_resolve_offset,
    libhit_resolve_bytes,
    libhit_resolve_string,
    libhit_resolve_relative_value,
};

static const char* s_cmd_func_names[] = {
    "libhit_parser_pattern",
    "libhit_search_pattern_auto",
    "libhit_search_pattern",
    "libhit_search_pattern_sse2",
    "libhit_search_pattern_avx2",
    "libhit_search_pattern_avx512",
    "libhit_resolve_address",
    "libhit_resolve_relative",
    "libhit_resolve_value",
    "libhit_resolve_offset",
    "libhit_resolve_bytes",
    "libhit_resolve_string",
    "libhit_resolve_relative_value",
};

static_assert(std::size(s_cmd_info) == std::size(s_run_func), "s_cmd_info and s_run_func count mismatch");
static_assert(std::size(s_cmd_info) == std::size(s_cmd_func_names), "s_cmd_info and s_cmd_func_names count mismatch");

static LIB_CONST_INFO s_lib_const[] = {
    { E_TEXT("HitModeAuto"),       E_TEXT("HitModeAuto"),       E_TEXT("自动选择当前 CPU 支持的最快指令集（默认）"), 0, CT_NUM, NULL, 0 },
    { E_TEXT("HitModeScalar"),     E_TEXT("HitModeScalar"),     E_TEXT("纯标量 / SWAR 搜索模式"), 0, CT_NUM, NULL, 1 },
    { E_TEXT("HitModeSse2"),       E_TEXT("HitModeSse2"),       E_TEXT("SSE2（128 位向量）搜索模式"), 0, CT_NUM, NULL, 2 },
    { E_TEXT("HitModeSse41"),      E_TEXT("HitModeSse41"),      E_TEXT("SSE4.1（128 位向量）搜索模式"), 0, CT_NUM, NULL, 3 },
    { E_TEXT("HitModeAvx2"),       E_TEXT("HitModeAvx2"),       E_TEXT("AVX2（256 位向量）搜索模式"), 0, CT_NUM, NULL, 4 },
    { E_TEXT("HitModeAvx512"),     E_TEXT("HitModeAvx512"),     E_TEXT("AVX-512（512 位向量）搜索模式，需 CPU 支持"), 0, CT_NUM, NULL, 5 },
    { E_TEXT("HitResultConstant"), E_TEXT("HitResultConstant"), E_TEXT("读取命中偏移处的常量数值（配合读取宽度 1/2/4/8）"), 0, CT_NUM, NULL, 0 },
    { E_TEXT("HitResultImm"),      E_TEXT("HitResultImm"),      E_TEXT("解析 rel32 相对地址（命中位置 + 偏移 + 5 + rel32）"), 0, CT_NUM, NULL, 1 },
    { E_TEXT("HitResultAddress"),  E_TEXT("HitResultAddress"),  E_TEXT("直接返回命中地址（默认）"), 0, CT_NUM, NULL, 2 },
};

static INT WINAPI libhit_fne_process_notify_lib(INT msg, DWORD param1, DWORD /*param2*/)
{
    switch (msg) {
        case NL_SYS_NOTIFY_FUNCTION:
            return NR_OK;
        case NL_FREE_LIB_DATA:
            return NR_OK;
        case NL_GET_CMD_FUNC_NAMES:
            return static_cast<INT>(reinterpret_cast<std::uintptr_t>(s_cmd_func_names));
        case NL_GET_NOTIFY_LIB_FUNC_NAME:
            return static_cast<INT>(reinterpret_cast<std::uintptr_t>("libhit_ProcessNotifyLib"));
        case NL_GET_DEPENDENT_LIBS:
            return 0;
        default:
            return NR_ERR;
    }
}

static LIB_INFO s_lib_info = {
    /* m_dwLibFormatVer */        LIB_FORMAT_VER,
    /* m_szGuid */                E_TEXT("{7E3B9A12-4C5D-4E8F-9A01-2B3C4D5E6F70}"),
    /* m_nMajorVersion */         1,
    /* m_nMinorVersion */         0,
    /* m_nBuildNumber */          1,
    /* m_nRqSysMajorVer */        3,
    /* m_nRqSysMinorVer */        7,
    /* m_nRqSysKrnlLibMajorVer */ 3,
    /* m_nRqSysKrnlLibMinorVer */ 7,
    /* m_szName */                E_TEXT("libhit 特征码搜索支持库"),
    /* m_nLanguage */             __GBK_LANG_VER,
    /* m_szExplain */             E_TEXT("基于 libhit 的高性能十六进制特征码搜索支持库，支持整字节/半字节通配符、标量/SSE2/SSE4.1/AVX2/AVX-512 运行时调度、SIMD 尾区安全回退、SEH 异常保护、预编译特征码及结果解析。"),
    /* m_dwState */               _LIB_OS(__OS_WIN),
    /* m_szAuthor */              E_TEXT("0xddddddddd"),
    /* m_szZipCode */             E_TEXT(""),
    /* m_szAddress */             E_TEXT(""),
    /* m_szPhoto */               E_TEXT(""),
    /* m_szFax */                 E_TEXT(""),
    /* m_szEmail */               E_TEXT(""),
    /* m_szHomePage */            E_TEXT("https://github.com/0xddddddddd/libhit"),
    /* m_szOther */               E_TEXT("核心特性：\r\n高性能十六进制特征码搜索，支持 ??/?/5?/?9 整字节与半字节通配符、标量/SSE2/SSE4.1/AVX2/AVX-512 运行时自动调度及指定指令集搜索、完整结果解析接口（地址/相对地址/常量值/偏移/字节集/文本/相对常量值），参数绑定采用零拷贝零堆分配设计。\r\n安全机制：SIMD 尾区安全回退防越界读取；全部命令启用 SEH 异常保护；调用前自动校验参数边界与传址变量有效性；字节集与文本输出按目标缓冲区容量截断防越界写入；多维数组元素计数带乘法溢出检测。\r\n并发说明：本库内部不做加锁或同步处理，多线程环境下如涉及共享缓冲区、传址变量或并发读写，请由调用方自行做好线程同步与生命周期管理。"),
    /* m_nDataTypeCount */        0,
    /* m_pDataType */             NULL,
    /* m_nCategoryCount */        2,
    /* m_szzCategory */           E_TEXT("0000特征码搜索\0" "0000结果解析\0" "\0"),
    /* m_nCmdCount */             static_cast<INT>(std::size(s_cmd_info)),
    /* m_pBeginCmdInfo */         s_cmd_info,
    /* m_pCmdsFunc */             s_run_func,
    /* m_pfnRunAddInFn */         NULL,
    /* m_szzAddInFnInfo */        NULL,
    /* m_pfnNotify */             libhit_fne_process_notify_lib,
    /* m_pfnSuperTemplate */      NULL,
    /* m_szzSuperTemplateInfo */  NULL,
    /* m_nLibConstCount */        static_cast<INT>(std::size(s_lib_const)),
    /* m_pLibConst */             s_lib_const,
    /* m_szzDependFiles */        NULL,
};

extern "C" PLIB_INFO WINAPI GetNewInf()
{
    return &s_lib_info;
}