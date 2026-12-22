# libhit

**libhit** 是一个用于在进程内存或其他字节缓冲区中搜索十六进制字节模式的 C++20 头文件库，支持整字节和半字节通配符，并提供标量、SSE2、SSE4.1、AVX2 与 AVX-512 搜索实现。

> 搜索函数接收调用者提供的有效内存区间；本库不负责读取其他进程的内存，也不负责分配或管理搜索缓冲区。
>
> **说明 / Note**：在 Debug 构建下，编译器通常不会积极内联关键路径上的辅助函数，因此吞吐量会明显低于 Release 模式；后续计划在 `std::simd` 可用后进一步改善这一情况。  
> In Debug builds, throughput is significantly lower than in Release mode because compilers generally refrain from inlining helper functions on the hot path. This is expected to improve once `std::simd` is adopted.

## 功能

- 模式支持完整字节（`57`）、单字节通配符(`?`)、单字节(`A`)、整字节通配符（`??`）和半字节通配符（`5?`、`?9`）。
- 支持查找第 N 次匹配，以及通过回调检查、收集或提前终止匹配。
- 支持返回匹配地址、读取匹配位置偏移处的值，或解析相对立即数目标地址。
- 提供标量、SSE2、SSE4.1、AVX2 与 AVX-512 实现；具体实现是否安全可用取决于 CPU 支持情况。调用显式 SIMD 版本前，应确保目标 CPU 支持相应指令集。
- Header-only：核心实现位于 `include/hex_match.hpp`，无需单独编译库。

## 模式格式

每个模式字节由两个十六进制字符组成，字节之间可使用空格：

| 模式 | 掩码 | 含义 | 示例匹配 |
| --- | --- | --- | --- |
| `57` | `0xFF` | 精确匹配完整字节 | `0x57` |
| `A` | `0xFF` | 精确匹配完整字节 | `0xA` |
| `?` | `0x00` | 高、低半字节均为通配符 | `0x00`–`0xFF` |
| `??` | `0x00` | 高、低半字节均为通配符 | `0x00`–`0xFF` |
| `5?` | `0xF0` | 高半字节为 `5`，低半字节任意 | `0x50`–`0x5F` |
| `?9` | `0x0F` | 低半字节为 `9`，高半字节任意 | `0x09`、`0x19`、…、`0xF9` |

当前实现要求模式至少包含 **2 个有效字节**作为搜索锚点（即至少两个完整的十六进制字节，如 `48 8B`）。仅有一个完整字节、空模式、格式错误的模式，或不含两个完整字节锚点的模式不会匹配。

## 快速开始

```cpp
#include <hex_match.hpp>
#include <cstdint>
#include <iostream>

int main()
{
    std::uint8_t bytes[] = {0x48, 0x8B, 0x05, 0x12, 0x34, 0x56, 0x78};
    void* result = nullptr;

    // 返回 false 表示找到，true 表示未找到或参数/模式无效。
    const bool failed = search_pattern(
        bytes,
        bytes + sizeof(bytes), // 搜索区间为 [start, end)
        "48 8B 05",
        1,                      // 第一次匹配（index 从 1 开始）
        0,                      // 相对匹配起点的偏移
        0,                      // match_address 时不使用
        match_address,
        result);

    if (!failed) {
        std::cout << "Found at: " << result << '\n';
    }
}
```

匹配通配符时，只需更改模式，例如 `"48 8B ?? 5? ?9"`。结束地址不包含在搜索范围内，且 `start` 与 `end` 必须描述有效、可读的同一缓冲区区间。

## API 概览

头文件提供通用 `search_pattern(...)` 接口和显式 SIMD 入口，如 `search_pattern_sse2(...)`、`search_pattern_sse41(...)`、`search_pattern_avx2(...)`；AVX-512 接口是否可用取决于编译器及构建配置。也可使用 `search_pattern_simd<Implementation>(...)` 选择实现。

| 参数 | 说明 |
| --- | --- |
| `start` | 搜索区间起始地址，包含在搜索范围内 |
| `end` | 搜索区间结束地址，不包含在搜索范围内；范围为 `[start, end)` |
| `keyword` | 十六进制字节模式字符串，或 API 支持的预解析模式 |
| `index` | 目标匹配序号，从 `1` 开始；回调可检查匹配并在返回 `true` 时停止搜索 |
| `offset` | 相对于匹配起始位置的字节偏移 |
| `size` | `match_constant` 读取的字节数；仅使用该模式时有意义 |
| `type` | 结果处理方式：`match_constant` 读取值、`match_address` 返回匹配地址、`match_imm` 计算相对立即数目标 |
| `address` | 接收结果的输出引用，类型需与所选结果模式兼容 |
| `filter` | 可选回调，参数为匹配地址和匹配序号；返回 `true` 停止继续搜索 |

| 返回值 | 含义 |
| --- | --- |
| `false` | 找到并处理了目标匹配 |
| `true` | 未找到匹配，或模式/参数无效 |

偏移、读取宽度和地址计算必须处于调用者可安全访问的范围内。请以 `include/hex_match.hpp` 中的函数签名与实现为准；该头文件是当前 API 的权威来源。

## 构建项目与示例

要求 CMake 3.20 或更高版本及支持 C++20 的编译器。仓库根 CMake 项目默认在 Windows Visual Studio 生成器中选择 Win32（x86）；如需其他架构，请在首次配置构建目录时显式指定，例如 `-A x64`。非 MSVC 编译器会自动添加 `-march=native`。

### Windows · Visual Studio（MSVC）

x86（默认）：

```sh
cmake -S . -B build
cmake --build build --config Release -j
ctest --test-dir build -C Release --output-on-failure
```

x64：

```sh
cmake -S . -B build-x64 -A x64
cmake --build build-x64 --config Release -j
ctest --test-dir build-x64 -C Release --output-on-failure
```

### Windows · MinGW / GCC

单配置生成器需要在**配置阶段**指定 `-DCMAKE_BUILD_TYPE=Release`：

```sh
cmake -S . -B build-gcc -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-gcc -j
ctest --test-dir build-gcc --output-on-failure
```

### Linux / WSL · GCC

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

仓库包含三个示例子项目：

- `src/small`：使用内置字节数组进行搜索。
- `src/small_file`：从 `test_data.bin` 读取数据并搜索。
- `src/small_filter`：演示使用回调收集多个匹配结果。

文件示例所需数据来自 `vsprojects/small_file/test_data.bin` 和 `vsprojects/small_filter/test_data.bin`，CMake 会在配置时复制到对应的构建目录。

## Benchmark

`test/benchmark.cc` 使用 Google Benchmark 测量不同搜索实现的性能。依赖通过 Git 子模块固定为 Google Benchmark `v1.10.0`（见 `.gitmodules`）。首次克隆仓库时初始化子模块：

```sh
git submodule update --init --recursive
```

如果本地 `third-party/benchmark` 缺失，CMake 配置也会尝试获取 v1.10.0；需要离线构建时，可预先初始化子模块，或在 CMake 中关闭 `LIBHIT_FETCH_BENCHMARK` 并提供有效的 `LIBHIT_BENCHMARK_SOURCE_DIR`。

```sh
cmake --build build --config Release --target libhit_benchmark
```

Benchmark 当前会创建 **32 MiB** 测试缓冲区，搜索命中位置靠近缓冲区末尾；首次运行会初始化该数据。下方性能数据为已完成的实测结果，来自 README 记录的测试环境；不同 CPU、编译器、构建配置及系统负载可能导致结果变化。

## 性能测试

### 测试环境

| 项目 | 配置 |
| --- | --- |
| 操作系统 | Windows 11 26H2 |
| 开发工具 | Visual Studio LTSC 18.11 |
| 处理器 | Intel Core i9-13950HX |
| 内存 | 96 GB DDR5 5200 MT/s |
| 基准框架 | Google Benchmark |
| 线程数 | 1、4 |
| 指标 | Time、CPU、Iterations、bytes_per_second |

### 吞吐量总览（GiB/s）

> - **32 MiB** 位于本机 **36 MiB L3** 缓存内（Visual Studio Release，`/GL` + `/LTCG` + `/Oi`）。
> - **64 MiB 起**超出 L3 缓存，进入主存（DDR5-5200 双通道，理论峰值约 **77.5 GiB/s**）；64–1024 MiB 测试使用 `/O2` + `/Oi` + `/GL` + `/LTCG` 并预留 64B 安全尾区。
> - 每列加粗分别为 **单线程** 与 **4 线程** 最高值。

#### x86

| 实现 | 线程 | 32 MiB (L3) | 64 MiB | 128 MiB | 512 MiB | 1024 MiB |
| --- | :---: | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 10.40 | 10.38 | 10.15 | 9.99 | 10.23 |
| Scalar | 4 | 37.84 | 36.59 | 37.24 | 36.53 | 36.37 |
| SSE2 | 1 | 41.68 | 23.16 | 21.44 | 22.51 | 21.53 |
| SSE2 | 4 | 130.68 | 64.10 | 62.64 | 68.49 | 67.24 |
| SSE4.1 | 1 | 41.39 | 23.18 | 21.41 | 22.32 | 21.48 |
| SSE4.1 | 4 | 131.80 | **69.61** | **73.60** | **69.29** | **74.59** |
| AVX2 | 1 | **46.53** | **25.33** | **24.57** | **23.74** | **23.93** |
| AVX2 | 4 | **140.39** | 65.94 | 70.77 | 66.44 | 70.64 |

#### x64

| 实现 | 线程 | 32 MiB (L3) | 64 MiB | 128 MiB | 512 MiB | 1024 MiB |
| --- | :---: | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 18.81 | 17.84 | 16.31 | 15.83 | 16.19 |
| Scalar | 4 | 62.72 | 55.93 | 53.06 | 53.23 | 57.69 |
| SSE2 | 1 | 43.20 | 25.47 | 22.29 | 22.04 | 22.23 |
| SSE2 | 4 | 133.40 | 75.34 | 68.35 | **76.01** | **71.45** |
| SSE4.1 | 1 | 42.75 | 25.37 | 23.58 | 22.14 | 22.21 |
| SSE4.1 | 4 | 130.98 | 66.24 | **73.28** | 70.48 | 67.84 |
| AVX2 | 1 | **44.52** | **26.51** | **24.31** | **22.83** | **22.78** |
| AVX2 | 4 | **134.39** | **77.17** | 72.12 | 74.60 | 64.41 |

**简要解读**
- **L3 命中（32 MiB）**：4 线程 AVX2 达 **140.39 GiB/s**（x86）/ **134.39 GiB/s**（x64），相对同配置 Scalar 分别提升 **4.0×** / **2.1×**。
- **DRAM 受限（128–1024 MiB）**：单线程稳定在 **21–25 GiB/s**，4 线程接近 DDR5-5200 物理带宽上限（最高 **77.17 GiB/s**）。
- **Scalar**：受 CPU 计算限制而非内存墙，在 32–1024 MiB 间几乎保持平稳（x86 1T ~9.0–9.5、x64 1T ~14.6–16.7 GiB/s）。

<details>
<summary>展开查看完整原始数据（Time / CPU / Iterations）</summary>

### 32 MB 数据集

#### x86（`Release\benchmark.exe`）

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 3.00 ms | 3.04 ms | 231 | 10.40 GiB/s |
| Scalar | 4 | 3.30 ms | 3.43 ms | 228 | 37.84 GiB/s |
| SSE2 | 1 | 0.750 ms | 0.733 ms | 917 | 41.68 GiB/s |
| SSE2 | 4 | 0.957 ms | 0.924 ms | 744 | 130.68 GiB/s |
| SSE4.1 | 1 | 0.755 ms | 0.764 ms | 900 | 41.39 GiB/s |
| SSE4.1 | 4 | 0.948 ms | 0.924 ms | 744 | 131.80 GiB/s |
| AVX2 | 1 | 0.672 ms | 0.671 ms | 1025 | 46.53 GiB/s |
| AVX2 | 4 | 0.890 ms | 0.901 ms | 832 | 140.39 GiB/s |

#### x64（`x64\Release\benchmark.exe`）

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 1.66 ms | 1.65 ms | 427 | 18.81 GiB/s |
| Scalar | 4 | 1.99 ms | 1.93 ms | 348 | 62.72 GiB/s |
| SSE2 | 1 | 0.723 ms | 0.695 ms | 944 | 43.20 GiB/s |
| SSE2 | 4 | 0.937 ms | 0.957 ms | 784 | 133.40 GiB/s |
| SSE4.1 | 1 | 0.731 ms | 0.741 ms | 907 | 42.75 GiB/s |
| SSE4.1 | 4 | 0.954 ms | 0.956 ms | 752 | 130.98 GiB/s |
| AVX2 | 1 | 0.702 ms | 0.699 ms | 983 | 44.52 GiB/s |
| AVX2 | 4 | 0.930 ms | 0.957 ms | 784 | 134.39 GiB/s |

### 64 MB 数据集

#### x86

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 6.65 ms | 6.55 ms | 105 | 9.40 GiB/s |
| Scalar | 4 | 7.34 ms | 7.50 ms | 100 | 34.05 GiB/s |
| SSE2 | 1 | 2.70 ms | 2.69 ms | 267 | 23.16 GiB/s |
| SSE2 | 4 | 3.90 ms | 4.10 ms | 164 | 64.10 GiB/s |
| SSE4.1 | 1 | 2.70 ms | 2.58 ms | 273 | 23.18 GiB/s |
| SSE4.1 | 4 | 3.59 ms | 3.75 ms | 200 | 69.61 GiB/s |
| AVX2 | 1 | 2.47 ms | 2.46 ms | 286 | 25.33 GiB/s |
| AVX2 | 4 | 3.79 ms | 3.91 ms | 192 | 65.94 GiB/s |

#### x64

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 3.96 ms | 3.82 ms | 176 | 15.79 GiB/s |
| Scalar | 4 | 4.63 ms | 4.41 ms | 156 | 53.95 GiB/s |
| SSE2 | 1 | 2.45 ms | 2.31 ms | 284 | 25.47 GiB/s |
| SSE2 | 4 | 3.32 ms | 3.12 ms | 220 | 75.34 GiB/s |
| SSE4.1 | 1 | 2.46 ms | 2.26 ms | 284 | 25.37 GiB/s |
| SSE4.1 | 4 | 3.77 ms | 3.76 ms | 216 | 66.24 GiB/s |
| AVX2 | 1 | 2.36 ms | 2.30 ms | 292 | 26.51 GiB/s |
| AVX2 | 4 | 3.24 ms | 3.02 ms | 228 | 77.17 GiB/s |

### 128 MB 数据集

#### x86

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 13.3 ms | 13.0 ms | 53 | 9.40 GiB/s |
| Scalar | 4 | 14.5 ms | 14.0 ms | 48 | 34.50 GiB/s |
| SSE2 | 1 | 5.83 ms | 5.92 ms | 124 | 21.44 GiB/s |
| SSE2 | 4 | 7.98 ms | 8.14 ms | 96 | 62.64 GiB/s |
| SSE4.1 | 1 | 5.84 ms | 5.91 ms | 111 | 21.41 GiB/s |
| SSE4.1 | 4 | 6.79 ms | 6.61 ms | 104 | 73.60 GiB/s |
| AVX2 | 1 | 5.09 ms | 5.00 ms | 100 | 24.57 GiB/s |
| AVX2 | 4 | 7.07 ms | 6.67 ms | 96 | 70.77 GiB/s |

#### x64

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 8.38 ms | 8.56 ms | 84 | 14.92 GiB/s |
| Scalar | 4 | 9.12 ms | 9.18 ms | 80 | 54.84 GiB/s |
| SSE2 | 1 | 5.61 ms | 5.66 ms | 127 | 22.29 GiB/s |
| SSE2 | 4 | 7.31 ms | 6.37 ms | 108 | 68.35 GiB/s |
| SSE4.1 | 1 | 5.30 ms | 5.25 ms | 113 | 23.58 GiB/s |
| SSE4.1 | 4 | 6.82 ms | 6.66 ms | 108 | 73.28 GiB/s |
| AVX2 | 1 | 5.14 ms | 4.98 ms | 138 | 24.31 GiB/s |
| AVX2 | 4 | 6.93 ms | 6.94 ms | 108 | 72.12 GiB/s |

### 512 MB 数据集

#### x86

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 53.7 ms | 51.7 ms | 13 | 9.32 GiB/s |
| Scalar | 4 | 58.9 ms | 62.5 ms | 12 | 33.94 GiB/s |
| SSE2 | 1 | 22.2 ms | 22.5 ms | 32 | 22.51 GiB/s |
| SSE2 | 4 | 29.2 ms | 28.5 ms | 28 | 68.49 GiB/s |
| SSE4.1 | 1 | 22.4 ms | 22.0 ms | 32 | 22.32 GiB/s |
| SSE4.1 | 4 | 28.9 ms | 26.2 ms | 28 | 69.29 GiB/s |
| AVX2 | 1 | 21.1 ms | 21.0 ms | 29 | 23.74 GiB/s |
| AVX2 | 4 | 30.1 ms | 28.0 ms | 24 | 66.44 GiB/s |

#### x64

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 34.2 ms | 32.0 ms | 20 | 14.62 GiB/s |
| Scalar | 4 | 36.5 ms | 36.7 ms | 20 | 54.87 GiB/s |
| SSE2 | 1 | 22.7 ms | 22.0 ms | 27 | 22.04 GiB/s |
| SSE2 | 4 | 26.3 ms | 24.0 ms | 28 | 76.01 GiB/s |
| SSE4.1 | 1 | 22.6 ms | 22.4 ms | 30 | 22.14 GiB/s |
| SSE4.1 | 4 | 28.4 ms | 28.6 ms | 24 | 70.48 GiB/s |
| AVX2 | 1 | 21.9 ms | 21.5 ms | 32 | 22.83 GiB/s |
| AVX2 | 4 | 26.8 ms | 25.4 ms | 24 | 74.60 GiB/s |

### 1024 MB 数据集

#### x86

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 111 ms | 109 ms | 6 | 9.01 GiB/s |
| Scalar | 4 | 116 ms | 117 ms | 8 | 34.51 GiB/s |
| SSE2 | 1 | 46.4 ms | 44.8 ms | 15 | 21.53 GiB/s |
| SSE2 | 4 | 59.5 ms | 61.2 ms | 12 | 67.24 GiB/s |
| SSE4.1 | 1 | 46.6 ms | 45.8 ms | 15 | 21.48 GiB/s |
| SSE4.1 | 4 | 53.6 ms | 52.1 ms | 12 | 74.59 GiB/s |
| AVX2 | 1 | 41.8 ms | 40.4 ms | 17 | 23.93 GiB/s |
| AVX2 | 4 | 56.6 ms | 53.4 ms | 12 | 70.64 GiB/s |

#### x64

| 实现 | 线程数 | Time | CPU | Iterations | 吞吐量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scalar | 1 | 68.2 ms | 64.1 ms | 10 | 14.66 GiB/s |
| Scalar | 4 | 72.7 ms | 78.1 ms | 8 | 55.02 GiB/s |
| SSE2 | 1 | 45.0 ms | 42.7 ms | 15 | 22.23 GiB/s |
| SSE2 | 4 | 56.0 ms | 53.4 ms | 12 | 71.45 GiB/s |
| SSE4.1 | 1 | 45.0 ms | 44.8 ms | 15 | 22.21 GiB/s |
| SSE4.1 | 4 | 59.0 ms | 56.0 ms | 12 | 67.84 GiB/s |
| AVX2 | 1 | 43.9 ms | 43.0 ms | 16 | 22.78 GiB/s |
| AVX2 | 4 | 62.1 ms | 62.5 ms | 12 | 64.41 GiB/s |

</details>

> 以上为已测量数据，不是跨平台性能保证。测试代码中的缓冲区大小应与对应数据集一致；运行不同数据集时请记录所用代码版本和配置。

## 目录结构

```text
include/hex_match.hpp       核心 header-only 实现
src/small/                  内置数据示例
src/small_file/             文件搜索示例
src/small_filter/           回调过滤示例
test/benchmark.cc           Google Benchmark 基准程序
test/random/random.cc       安全单元测试
third-party/benchmark/      Google Benchmark 子模块
```

## 注意事项

- 只搜索调用者有权访问且已映射为可读的内存区间；不要将无效指针或不连续内存区间传入搜索接口。
- 对 `search_pattern_sse41`、`search_pattern_avx2`、`search_pattern_avx512` 等显式 SIMD 入口，调用方应先确认目标处理器支持相应指令集；不支持时可能触发非法指令异常。通用接口的具体选择行为请参照头文件实现。
- `match_constant` 和 `match_imm` 会根据偏移读取或计算地址，调用方必须确保相关字节有效且在允许访问的范围内。
- Benchmark 是性能测试程序，不是单元测试；运行前请考虑其初始化和计算时间。
