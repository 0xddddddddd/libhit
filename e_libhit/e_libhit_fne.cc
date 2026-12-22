#define E_LIBHIT_BUILD_FNE 1
#include "e_libhit_static.cc"

#include <tchar.h>
#include <iterator>

#ifndef __COMPILE_FNR

#undef _WT
#define _WT(text) const_cast<LPTSTR>(_T(text))
#define E_DT(dt)  static_cast<DATA_TYPE>(dt)

static ARG_INFO s_ArgCpuOk[] = {
    { _WT("模式"), _WT("要检测的匹配模式常量（#特征码模式_*）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
};

static ARG_INFO s_ArgCompile[] = {
    { _WT("特征码"), _WT("十六进制特征码文本，支持 ?? / ? / 5? / ?9 通配符及单字符字节（如 \"48 8B ?? 5? ?9\"），至少包含一个完整字节锚点。"), 0, 0, E_DT(SDT_TEXT), 0, 0 },
};

static ARG_INFO s_ArgFreePattern[] = {
    { _WT("特征码句柄"), _WT("由“编译特征码”返回的句柄。传入 0 或已释放句柄会被安全忽略。"), 0, 0, E_DT(SDT_INT), 0, 0 },
};

static ARG_INFO s_ArgFind[] = {
    { _WT("数据"), _WT("待搜索的字节集数据（零拷贝只读访问，SIMD 尾区自动回退标量）。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("特征码"), _WT("十六进制特征码文本，如 \"48 8B ?? 5? ?9\"。"), 0, 0, E_DT(SDT_TEXT), 0, 0 },
    { _WT("序号"), _WT("从 1 开始的目标命中序号；设为 0 时配合回调子程序自行决定停止时机。默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择当前 CPU 最优指令集）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("回调子程序"), _WT("可选过滤回调，原型：逻辑型 子程序(整数型 命中偏移, 整数型 第几次命中)。返回真停止并返回该偏移，返回假继续搜索。"), 0, 0, E_DT(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
};

static ARG_INFO s_ArgFindMem[] = {
    { _WT("起始地址"), _WT("待搜索内存区间起始地址（包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("结束地址"), _WT("待搜索内存区间结束地址（不包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("特征码"), _WT("十六进制特征码文本，如 \"48 8B ?? 5? ?9\"。"), 0, 0, E_DT(SDT_TEXT), 0, 0 },
    { _WT("序号"), _WT("从 1 开始的目标命中序号；设为 0 时配合回调子程序自行决定停止时机。默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择当前 CPU 最优指令集）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("回调子程序"), _WT("可选过滤回调，原型：逻辑型 子程序(整数型 命中地址, 整数型 第几次命中)。返回真停止并返回该地址，返回假继续搜索。"), 0, 0, E_DT(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
};

static ARG_INFO s_ArgFindAll[] = {
    { _WT("数据"), _WT("待搜索的字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("特征码"), _WT("十六进制特征码文本。"), 0, 0, E_DT(SDT_TEXT), 0, 0 },
    { _WT("结果数组"), _WT("接收所有命中偏移（从 0 开始）的整数型数组变量。"), 0, 0, E_DT(SDT_INT), 0, AS_RECEIVE_VAR_ARRAY },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgFindAllMem[] = {
    { _WT("起始地址"), _WT("待搜索内存区间起始地址（包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("结束地址"), _WT("待搜索内存区间结束地址（不包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("特征码"), _WT("十六进制特征码文本。"), 0, 0, E_DT(SDT_TEXT), 0, 0 },
    { _WT("结果数组"), _WT("接收所有命中内存地址的整数型数组变量。"), 0, 0, E_DT(SDT_INT), 0, AS_RECEIVE_VAR_ARRAY },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgFindCompiled[] = {
    { _WT("数据"), _WT("待搜索的字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("特征码句柄"), _WT("由“编译特征码”返回的预编译句柄。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("序号"), _WT("从 1 开始的目标命中序号，默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("回调子程序"), _WT("可选过滤回调，原型：逻辑型 子程序(整数型 命中偏移, 整数型 第几次命中)。"), 0, 0, E_DT(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
};

static ARG_INFO s_ArgFindCompiledMem[] = {
    { _WT("起始地址"), _WT("待搜索内存区间起始地址（包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("结束地址"), _WT("待搜索内存区间结束地址（不包含）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("特征码句柄"), _WT("由“编译特征码”返回的预编译句柄。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("序号"), _WT("从 1 开始的目标命中序号，默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("模式"), _WT("匹配模式常量（#特征码模式_*），默认为 0（自动选择）。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("回调子程序"), _WT("可选过滤回调，原型：逻辑型 子程序(整数型 命中地址, 整数型 第几次命中)。"), 0, 0, E_DT(SDT_SUB_PTR), 0, AS_DEFAULT_VALUE_IS_EMPTY },
};

static ARG_INFO s_ArgResolveRelative[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("偏移"), _WT("相对命中位置的字节偏移，默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("位移偏移"), _WT("相对指令起点的位移字段偏移（如 E8/E9 为 1，0F 84 为 2），默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("指令长度"), _WT("指令总字节长度（如 E8/E9 为 5，0F 84 为 6，EB 为 2），默认为 5。"), 0, 0, E_DT(SDT_INT), 5, AS_HAS_DEFAULT_VALUE },
    { _WT("位移字节数"), _WT("位移宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("是否有符号"), _WT("位移是否按有符号数解析，默认为真。"), 0, 0, E_DT(SDT_BOOL), 1, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveInt[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("字节数"), _WT("读取宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("是否无符号"), _WT("是否按无符号整数解释，默认为假。"), 0, 0, E_DT(SDT_BOOL), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("偏移"), _WT("相对命中位置的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveFloat[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("是否双精度"), _WT("真为 8 字节双精度小数（double），假为 4 字节单精度小数（float），默认为真。"), 0, 0, E_DT(SDT_BOOL), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("偏移"), _WT("相对命中位置的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveRelativeInt[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("字节数"), _WT("目标处读取宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("是否无符号"), _WT("目标数值是否按无符号解释，默认为假。"), 0, 0, E_DT(SDT_BOOL), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("偏移"), _WT("相对命中位置的字节偏移，默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("位移偏移"), _WT("位移字段相对指令起点的偏移，默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("指令长度"), _WT("指令总长度，默认为 5。"), 0, 0, E_DT(SDT_INT), 5, AS_HAS_DEFAULT_VALUE },
    { _WT("位移字节数"), _WT("位移宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("位移有符号"), _WT("位移是否按有符号解释，默认为真。"), 0, 0, E_DT(SDT_BOOL), 1, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveBytes[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("长度"), _WT("要提取的字节数量（必须大于 0）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("偏移"), _WT("相对命中位置的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveString[] = {
    { _WT("数据"), _WT("原始字节集数据。"), 0, 0, E_DT(SDT_BIN), 0, 0 },
    { _WT("位置"), _WT("命中偏移（从 0 开始）。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("偏移"), _WT("相对命中位置的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("最大长度"), _WT("最大扫描字节数；0 表示扫描到空字符（\\0）或缓冲区末尾。默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveMemRelative[] = {
    { _WT("地址"), _WT("命中的内存地址。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("偏移"), _WT("相对命中地址的字节偏移，默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("位移偏移"), _WT("相对指令起点的位移字段偏移（如 E8/E9 为 1，0F 84 为 2），默认为 1。"), 0, 0, E_DT(SDT_INT), 1, AS_HAS_DEFAULT_VALUE },
    { _WT("指令长度"), _WT("指令总字节长度（如 E8/E9 为 5，0F 84 为 6，EB 为 2），默认为 5。"), 0, 0, E_DT(SDT_INT), 5, AS_HAS_DEFAULT_VALUE },
    { _WT("位移字节数"), _WT("位移宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("是否有符号"), _WT("位移是否按有符号数解析，默认为真。"), 0, 0, E_DT(SDT_BOOL), 1, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveMemInt[] = {
    { _WT("地址"), _WT("命中的内存地址。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("字节数"), _WT("读取宽度，可选 1 / 2 / 4 / 8，默认为 4。"), 0, 0, E_DT(SDT_INT), 4, AS_HAS_DEFAULT_VALUE },
    { _WT("是否无符号"), _WT("是否按无符号整数解释，默认为假。"), 0, 0, E_DT(SDT_BOOL), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("偏移"), _WT("相对命中地址的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static ARG_INFO s_ArgResolveMemString[] = {
    { _WT("地址"), _WT("命中的内存地址。"), 0, 0, E_DT(SDT_INT), 0, 0 },
    { _WT("偏移"), _WT("相对命中地址的字节偏移（可为负），默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
    { _WT("最大长度"), _WT("最大扫描字节数；0 表示扫描到空字符（\\0）。默认为 0。"), 0, 0, E_DT(SDT_INT), 0, AS_HAS_DEFAULT_VALUE },
};

static CMD_INFO s_CmdInfo[] = {
    // 类别 1：特征码检测
    {
        _WT("取最佳模式"), _WT("best_mode"),
        _WT("返回当前 CPU 支持的最优搜索模式常量（#特征码模式_*）。"),
        1, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0, 0, NULL
    },
    {
        _WT("模式是否支持"), _WT("cpu_ok"),
        _WT("检测当前 CPU 是否支持指定的匹配模式。"),
        1, _CMD_OS(__OS_WIN), E_DT(SDT_BOOL), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgCpuOk)), s_ArgCpuOk
    },

    // 类别 2：特征码搜索
    {
        _WT("编译特征码"), _WT("compile"),
        _WT("预解析十六进制特征码文本并返回可复用的整数句柄（失败返回 0）。使用完毕后请调用“释放特征码”。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgCompile)), s_ArgCompile
    },
    {
        _WT("释放特征码"), _WT("free_pattern"),
        _WT("释放由“编译特征码”创建的预编译句柄。"),
        2, _CMD_OS(__OS_WIN), _SDT_NULL, 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgFreePattern)), s_ArgFreePattern
    },
    {
        _WT("搜索特征码"), _WT("find"),
        _WT("在字节集中搜索十六进制特征码。返回从 0 开始的命中偏移，未找到或参数无效返回 -1。SIMD 尾区自动回退标量，保证不越界。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgFind)), s_ArgFind
    },
    {
        _WT("搜索内存特征码"), _WT("find_mem"),
        _WT("在指定内存区间 [起始地址, 结束地址) 中搜索十六进制特征码。返回命中地址，未找到、异常或参数无效返回 0。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgFindMem)), s_ArgFindMem
    },
    {
        _WT("搜索全部特征码"), _WT("find_all"),
        _WT("在字节集中搜索全部匹配位置并填入整数型数组变量。返回命中个数，参数无效或模式不支持返回 -1。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgFindAll)), s_ArgFindAll
    },
    {
        _WT("搜索全部内存特征码"), _WT("find_all_mem"),
        _WT("在内存区间 [起始地址, 结束地址) 中搜索全部匹配地址并填入整数型数组变量。返回命中个数，异常或参数无效返回 -1。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgFindAllMem)), s_ArgFindAllMem
    },
    {
        _WT("搜索预编译特征码"), _WT("find_compiled"),
        _WT("使用“编译特征码”返回的句柄在字节集中搜索。返回从 0 开始的命中偏移，未找到或句柄无效返回 -1。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgFindCompiled)), s_ArgFindCompiled
    },
    {
        _WT("搜索预编译内存特征码"), _WT("find_compiled_mem"),
        _WT("使用“编译特征码”返回的句柄在内存区间 [起始地址, 结束地址) 中搜索。返回命中地址，未找到或句柄无效返回 0。"),
        2, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgFindCompiledMem)), s_ArgFindCompiledMem
    },

    // 类别 3：结果解析
    {
        _WT("解析相对地址"), _WT("resolve_relative"),
        _WT("在字节集中解析相对跳转/调用指令的目标偏移（base + 指令长度 + 位移）。读取位移越界或参数无效返回 -1。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveRelative)), s_ArgResolveRelative
    },
    {
        _WT("解析数值"), _WT("resolve_int"),
        _WT("从字节集指定位置偏移处读取 1 / 2 / 4 / 8 字节有符号或无符号整数（返回长整数型以防溢出）。越界返回 0。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_INT64), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveInt)), s_ArgResolveInt
    },
    {
        _WT("解析小数"), _WT("resolve_float"),
        _WT("从字节集指定位置偏移处读取 float（4 字节）或 double（8 字节）小数。越界返回 0。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_DOUBLE), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveFloat)), s_ArgResolveFloat
    },
    {
        _WT("解析相对数值"), _WT("resolve_relative_int"),
        _WT("在字节集中先按相对地址规则计算目标偏移，再读取目标处的整数值（类似 x64 RIP 相对访存）。越界返回 0。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_INT64), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveRelativeInt)), s_ArgResolveRelativeInt
    },
    {
        _WT("解析字节集"), _WT("resolve_bytes"),
        _WT("从字节集指定位置偏移处提取固定长度的子字节集。越界或长度无效返回空字节集。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_BIN), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveBytes)), s_ArgResolveBytes
    },
    {
        _WT("解析文本"), _WT("resolve_string"),
        _WT("从字节集指定位置偏移处读取以 \\0 结尾或限长文本。越界或为空返回空文本。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_TEXT), 0, LVL_SIMPLE, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveString)), s_ArgResolveString
    },
    {
        _WT("解析内存相对地址"), _WT("resolve_mem_relative"),
        _WT("在内存中解析相对跳转/调用指令的目标地址（带 SEH 异常保护）。失败或地址为空返回 0。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_INT), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveMemRelative)), s_ArgResolveMemRelative
    },
    {
        _WT("解析内存数值"), _WT("resolve_mem_int"),
        _WT("从内存地址偏移处读取 1 / 2 / 4 / 8 字节整数（带 SEH 异常保护）。失败或地址为空返回 0。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_INT64), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveMemInt)), s_ArgResolveMemInt
    },
    {
        _WT("解析内存文本"), _WT("resolve_mem_string"),
        _WT("从内存地址偏移处读取以 \\0 结尾或限长文本（带 SEH 异常保护）。失败、地址为空或为空串返回空文本。"),
        3, _CMD_OS(__OS_WIN), E_DT(SDT_TEXT), 0, LVL_SECONDARY, 0, 0,
        static_cast<INT>(std::size(s_ArgResolveMemString)), s_ArgResolveMemString
    },
};

static PFN_EXECUTE_CMD s_RunFunc[] = {
    libhit_best_mode,
    libhit_cpu_ok,
    libhit_compile,
    libhit_free_pattern,
    libhit_find,
    libhit_find_mem,
    libhit_find_all,
    libhit_find_all_mem,
    libhit_find_compiled,
    libhit_find_compiled_mem,
    libhit_resolve_relative,
    libhit_resolve_int,
    libhit_resolve_float,
    libhit_resolve_relative_int,
    libhit_resolve_bytes,
    libhit_resolve_string,
    libhit_resolve_mem_relative,
    libhit_resolve_mem_int,
    libhit_resolve_mem_string,
};

static const char* s_CmdFuncNames[] = {
    "libhit_best_mode",
    "libhit_cpu_ok",
    "libhit_compile",
    "libhit_free_pattern",
    "libhit_find",
    "libhit_find_mem",
    "libhit_find_all",
    "libhit_find_all_mem",
    "libhit_find_compiled",
    "libhit_find_compiled_mem",
    "libhit_resolve_relative",
    "libhit_resolve_int",
    "libhit_resolve_float",
    "libhit_resolve_relative_int",
    "libhit_resolve_bytes",
    "libhit_resolve_string",
    "libhit_resolve_mem_relative",
    "libhit_resolve_mem_int",
    "libhit_resolve_mem_string",
};

static_assert(std::size(s_CmdInfo) == std::size(s_RunFunc), "s_CmdInfo and s_RunFunc count mismatch");
static_assert(std::size(s_CmdInfo) == std::size(s_CmdFuncNames), "s_CmdInfo and s_CmdFuncNames count mismatch");

static LIB_CONST_INFO s_LibConst[] = {
    { _WT("特征码模式_自动"),   _WT("libhit_mode_auto"),   _WT("自动选择当前 CPU 支持的最优指令集（默认）"), 0, CT_NUM, NULL, 0 },
    { _WT("特征码模式_标量"),   _WT("libhit_mode_scalar"), _WT("标量 / SWAR 搜索实现"),                     0, CT_NUM, NULL, 1 },
    { _WT("特征码模式_SSE2"),   _WT("libhit_mode_sse2"),   _WT("SSE2 128 位向量搜索实现"),                  0, CT_NUM, NULL, 2 },
    { _WT("特征码模式_SSE41"),  _WT("libhit_mode_sse41"),  _WT("SSE4.1 128 位向量搜索实现"),                0, CT_NUM, NULL, 3 },
    { _WT("特征码模式_AVX2"),   _WT("libhit_mode_avx2"),   _WT("AVX2 256 位向量搜索实现"),                  0, CT_NUM, NULL, 4 },
    { _WT("特征码模式_AVX512"), _WT("libhit_mode_avx512"), _WT("AVX-512 512 位向量搜索实现（需 CPU 支持）"), 0, CT_NUM, NULL, 5 },
};

static INT WINAPI libhit_fne_ProcessNotifyLib(INT nMsg, DWORD dwParam1, DWORD /*dwParam2*/)
{
    switch (nMsg) {
        case NL_SYS_NOTIFY_FUNCTION:
            libhit_e::set_notify_sys(reinterpret_cast<PFN_NOTIFY_SYS>(static_cast<std::uintptr_t>(dwParam1)));
            return NR_OK;
        case NL_FREE_LIB_DATA:
            return NR_OK;
        case NL_GET_CMD_FUNC_NAMES:
            return static_cast<INT>(reinterpret_cast<std::uintptr_t>(s_CmdFuncNames));
        case NL_GET_NOTIFY_LIB_FUNC_NAME:
            return static_cast<INT>(reinterpret_cast<std::uintptr_t>("libhit_ProcessNotifyLib"));
        case NL_GET_DEPENDENT_LIBS:
            return 0;
        default:
            return NR_ERR;
    }
}

static LIB_INFO s_LibInfo = {
    /* m_dwLibFormatVer */        LIB_FORMAT_VER,
    /* m_szGuid */                _WT("{7E3B9A12-4C5D-4E8F-9A01-2B3C4D5E6F70}"),
    /* m_nMajorVersion */         1,
    /* m_nMinorVersion */         0,
    /* m_nBuildNumber */          1,
    /* m_nRqSysMajorVer */        3,
    /* m_nRqSysMinorVer */        7,
    /* m_nRqSysKrnlLibMajorVer */ 3,
    /* m_nRqSysKrnlLibMinorVer */ 7,
    /* m_szName */                _WT("libhit特征码搜索支持库"),
    /* m_nLanguage */             __GBK_LANG_VER,
    /* m_szExplain */             _WT("基于 libhit (hex_match.hpp) 的高性能十六进制特征码搜索支持库，支持整字节/半字节通配符、标量/SSE2/SSE4.1/AVX2/AVX-512 运行时调度、SIMD 尾区安全回退、SEH 异常保护、预编译特征码及结果解析。"),
    /* m_dwState */               _LIB_OS(__OS_WIN),
    /* m_szAuthor */              _WT("0xddddddddd"),
    /* m_szZipCode */             _WT(""),
    /* m_szAddress */             _WT(""),
    /* m_szPhoto */               _WT(""),
    /* m_szFax */                 _WT(""),
    /* m_szEmail */               _WT(""),
    /* m_szHomePage */            _WT("https://github.com/0xddddddddd/libhit"),
    /* m_szOther */               _WT("开源项目：https://github.com/0xddddddddd/libhit"),
    /* m_nDataTypeCount */        0,
    /* m_pDataType */             NULL,
    /* m_nCategoryCount */        3,
    /* m_szzCategory */           _WT("0000特征码检测\0" "0000特征码搜索\0" "0000结果解析\0" "\0"),
    /* m_nCmdCount */             static_cast<INT>(std::size(s_CmdInfo)),
    /* m_pBeginCmdInfo */         s_CmdInfo,
    /* m_pCmdsFunc */             s_RunFunc,
    /* m_pfnRunAddInFn */         NULL,
    /* m_szzAddInFnInfo */        NULL,
    /* m_pfnNotify */             libhit_fne_ProcessNotifyLib,
    /* m_pfnSuperTemplate */      NULL,
    /* m_szzSuperTemplateInfo */  NULL,
    /* m_nLibConstCount */        static_cast<INT>(std::size(s_LibConst)),
    /* m_pLibConst */             s_LibConst,
    /* m_szzDependFiles */        NULL,
};

extern "C" PLIB_INFO WINAPI GetNewInf()
{
    return &s_LibInfo;
}

#endif // __COMPILE_FNR
