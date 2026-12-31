# libhit vs libhat vs yara/ac vs std::search 性能对比报表（x86 & x64）

基于本地 Google Benchmark（`../third-party/benchmark` v1.10.0），在 **x64** 与 **x86 (Win32)** 双架构、**4 MiB ～ 1024 MiB** 全 8 档数据规模下对比：

- **`libhit`**（`../include/hex_match.hpp`）
- **`bitmap`**（`../include/hex_bitmap.hpp` + `../include/hex_bitmap_builder.hpp`，2-gram 预建位图索引：`tile_layout` / `word_layout`）
- **`libhat`**（[BasedInc/libhat](https://github.com/BasedInc/libhat) `v0.11.1`）
- **`yara/ac`**（[VirusTotal/yara](https://github.com/VirusTotal/yara) `v4.6.0` **纯核心算法层**：仅 `ahocorasick.c` / `atoms.c` / `arena.c` / `bitmask.c` / `mem.c` / `stack.c` / `stream.c` 共 7 个核心文件，不含规则编译器/VM/模块/回调等业务层）
- **`std::search`**（C++ 标准库）

> **阅读与高亮说明**
> - 所有吞吐量单位均为 **GiB/s**（越大越快），**倍率列**为同档位 `libhit / libhat`（SSE 表中为 `max(libhit SSE2, SSE4.1) / libhat SSE4.1`）。
> - 每一组对比中**最高吞吐量**均以 **`高亮加粗`** 标出（无额外 HTML 标签，GitHub / VS Code / 终端均清晰可读）。
> - 测试环境：MSVC 19.52（VS 2026）`Release` `/std:c++20`（x86 启用 `/LARGEADDRESSAWARE`），32 逻辑核，**L3 36 MiB**；固定随机种子 `0xC0FFEE`，目标埋在缓冲区末尾（最坏全扫描），`--benchmark_min_time=0.2s`；`libhit/auto` 与 `libhat/auto` 均自动选中 `AVX2`。
> - 特征码：通配符 `?? 8B ?? ?? 89 5C 24 ?? 57 AA BB DD ?? FF FF ?? F1`；精确字节 `48 8B 11 22 89 5C 24 33 57 AA BB DD AC FF FF AF F1`（均 17 字节）。

---

## 一、三库直接对比（默认 `auto` 模式，单位：GiB/s）

### 1.1 x64 · 通配符模式（`wildcard`）

| 大&#8288;小 | `libhit`<br>(1T) | `libhat`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit`<br>(4T) | `libhat`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`59.23`** | 52.36 | 1.43 | 1.13× | **`226.36`** | 193.10 | 5.36 | 1.17× |
| 8&nbsp;MiB | **`58.31`** | 50.09 | 1.44 | 1.16× | **`227.10`** | 184.07 | 5.50 | 1.23× |
| 16&nbsp;MiB | **`56.97`** | 46.95 | 1.40 | 1.21× | **`222.12`** | 178.63 | 5.34 | 1.24× |
| 32&nbsp;MiB | **`44.04`** | 21.61 | 1.41 | 2.04× | **`121.20`** | 71.42 | 5.15 | 1.70× |
| 64&nbsp;MiB | **`27.62`** | 18.32 | 1.38 | 1.51× | **`69.64`** | 54.03 | 4.81 | 1.29× |
| 128&nbsp;MiB | **`24.34`** | 17.63 | 1.37 | 1.38× | **`63.53`** | 56.56 | 5.35 | 1.12× |
| 512&nbsp;MiB | **`23.27`** | 17.14 | 1.39 | 1.36× | **`65.06`** | 53.12 | 5.30 | 1.22× |
| 1024&nbsp;MiB | **`22.62`** | 16.82 | 1.37 | 1.34× | **`66.32`** | 50.37 | 5.24 | 1.32× |

### 1.2 x86（Win32）· 通配符模式（`wildcard`）

| 大&#8288;小 | `libhit`<br>(1T) | `libhat`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit`<br>(4T) | `libhat`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`54.41`** | 48.37 | 1.24 | 1.13× | **`209.24`** | 166.78 | 4.81 | 1.25× |
| 8&nbsp;MiB | **`55.20`** | 47.56 | 1.25 | 1.16× | **`213.85`** | 168.66 | 4.77 | 1.27× |
| 16&nbsp;MiB | **`54.68`** | 44.82 | 1.23 | 1.22× | **`208.59`** | 164.76 | 4.81 | 1.27× |
| 32&nbsp;MiB | **`44.83`** | 21.05 | 1.25 | 2.13× | **`117.17`** | 59.57 | 4.66 | 1.97× |
| 64&nbsp;MiB | **`26.84`** | 16.76 | 1.23 | 1.60× | **`64.33`** | 49.32 | 4.63 | 1.30× |
| 128&nbsp;MiB | **`23.61`** | 16.55 | 1.19 | 1.43× | **`70.38`** | 53.36 | 4.68 | 1.32× |
| 512&nbsp;MiB | **`22.22`** | 16.56 | 1.18 | 1.34× | **`72.38`** | 57.69 | 4.62 | 1.25× |
| 1024&nbsp;MiB | **`21.94`** | 16.38 | 1.21 | 1.34× | **`71.23`** | 54.08 | 4.63 | 1.32× |

### 1.3 x64 · 精确字节模式（`exact`，`std::search` 走默认 `==` 向量化路径）

| 大&#8288;小 | `libhit`<br>(1T) | `libhat`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit`<br>(4T) | `libhat`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`60.35`** | 47.95 | 12.09 | 1.26× | **`232.09`** | 196.67 | 46.58 | 1.18× |
| 8&nbsp;MiB | **`60.17`** | 47.99 | 12.15 | 1.25× | **`234.87`** | 190.80 | 46.60 | 1.23× |
| 16&nbsp;MiB | **`59.64`** | 46.74 | 11.73 | 1.28× | **`230.41`** | 183.48 | 46.52 | 1.26× |
| 32&nbsp;MiB | **`45.36`** | 22.39 | 10.46 | 2.03× | **`123.67`** | 77.79 | 40.56 | 1.59× |
| 64&nbsp;MiB | **`27.41`** | 19.43 | 9.96 | 1.41× | **`68.37`** | 52.92 | 37.51 | 1.29× |
| 128&nbsp;MiB | **`23.96`** | 16.57 | 9.70 | 1.45× | **`69.23`** | 51.24 | 36.45 | 1.35× |
| 512&nbsp;MiB | **`23.01`** | 16.35 | 9.66 | 1.41× | **`64.20`** | 48.47 | 37.74 | 1.32× |
| 1024&nbsp;MiB | **`23.36`** | 16.40 | 9.91 | 1.42× | **`63.67`** | 54.38 | 37.42 | 1.17× |

### 1.4 x86（Win32）· 精确字节模式（`exact`，`std::search` 走默认 `==` 向量化路径）

| 大&#8288;小 | `libhit`<br>(1T) | `libhat`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit`<br>(4T) | `libhat`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`53.50`** | 46.71 | 12.58 | 1.15× | **`213.54`** | 169.66 | 47.35 | 1.26× |
| 8&nbsp;MiB | **`53.37`** | 46.28 | 12.63 | 1.15× | **`207.55`** | 166.04 | 49.14 | 1.25× |
| 16&nbsp;MiB | **`54.07`** | 44.34 | 12.38 | 1.22× | **`207.79`** | 161.99 | 48.21 | 1.28× |
| 32&nbsp;MiB | **`43.06`** | 22.95 | 10.40 | 1.88× | **`117.41`** | 72.69 | 41.24 | 1.62× |
| 64&nbsp;MiB | **`26.11`** | 18.82 | 10.40 | 1.39× | **`70.94`** | 53.25 | 36.85 | 1.33× |
| 128&nbsp;MiB | **`23.21`** | 17.65 | 10.14 | 1.31× | **`69.05`** | 51.88 | 36.41 | 1.33× |
| 512&nbsp;MiB | **`22.17`** | 15.98 | 10.20 | 1.39× | **`65.22`** | 53.97 | 38.74 | 1.21× |
| 1024&nbsp;MiB | **`22.01`** | 14.20 | 10.01 | 1.55× | **`70.30`** | 44.29 | 38.43 | 1.59× |

**结论速览**
- **全部 32 档 × 2 线程 = 64 项头对头对比中，`libhit` 64 战全胜**。
- **对比 `libhat`**：L3 热区（4–16M）快 **1.13×–1.28×**；32M（L3 边缘）差距拉大到 **1.59×–2.13×**；64–1024M 主存区单线程稳定领先 **1.34×–1.51×**，4 线程接近内存墙仍领先 **1.12×–1.35×**。
- **对比 `std::search`**：通配符模式快 **12×–44×**；精确字节模式（即使 MSVC STL 启用 SIMD）仍快 **1.7×–5.1×**。

---

## 二、分指令集直接对比（通配符模式，单位：GiB/s）

与第一节保持完全一致的排版：**每行一个数据规模，同指令集并排对比（1T & 4T），谁最高就高亮谁**。

### 2.1 AVX2 · x64（`libhit · AVX2` vs `libhat · AVX2` vs `std::search`）

| 大&#8288;小 | `libhit AVX2`<br>(1T) | `libhat AVX2`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit AVX2`<br>(4T) | `libhat AVX2`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`59.14`** | 52.93 | 1.43 | 1.12× | **`227.48`** | 193.12 | 5.36 | 1.18× |
| 8&nbsp;MiB | **`58.24`** | 50.92 | 1.44 | 1.14× | **`224.09`** | 188.01 | 5.50 | 1.19× |
| 16&nbsp;MiB | **`56.65`** | 47.36 | 1.40 | 1.20× | **`221.68`** | 178.27 | 5.34 | 1.24× |
| 32&nbsp;MiB | **`45.17`** | 22.13 | 1.41 | 2.04× | **`117.24`** | 74.19 | 5.15 | 1.58× |
| 64&nbsp;MiB | **`27.82`** | 18.95 | 1.38 | 1.47× | **`63.97`** | 55.27 | 4.81 | 1.16× |
| 128&nbsp;MiB | **`24.38`** | 17.41 | 1.37 | 1.40× | **`68.18`** | 57.02 | 5.35 | 1.20× |
| 512&nbsp;MiB | **`23.13`** | 15.47 | 1.39 | 1.49× | **`67.97`** | 45.58 | 5.30 | 1.49× |
| 1024&nbsp;MiB | **`23.06`** | 14.35 | 1.37 | 1.61× | **`62.86`** | 56.91 | 5.24 | 1.10× |

### 2.2 AVX2 · x86（Win32）（`libhit · AVX2` vs `libhat · AVX2` vs `std::search`）

| 大&#8288;小 | `libhit AVX2`<br>(1T) | `libhat AVX2`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit AVX2`<br>(4T) | `libhat AVX2`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`55.48`** | 44.98 | 1.24 | 1.23× | **`209.86`** | 161.42 | 4.81 | 1.30× |
| 8&nbsp;MiB | **`54.69`** | 40.28 | 1.25 | 1.36× | **`206.03`** | 159.03 | 4.77 | 1.30× |
| 16&nbsp;MiB | **`53.63`** | 40.55 | 1.23 | 1.32× | **`205.66`** | 155.47 | 4.81 | 1.32× |
| 32&nbsp;MiB | **`42.99`** | 21.68 | 1.25 | 1.98× | **`119.28`** | 69.55 | 4.66 | 1.71× |
| 64&nbsp;MiB | **`26.44`** | 18.33 | 1.23 | 1.44× | **`68.21`** | 53.01 | 4.63 | 1.29× |
| 128&nbsp;MiB | **`23.53`** | 17.01 | 1.19 | 1.38× | **`70.27`** | 48.62 | 4.68 | 1.45× |
| 512&nbsp;MiB | **`22.36`** | 15.23 | 1.18 | 1.47× | **`69.33`** | 60.67 | 4.62 | 1.14× |
| 1024&nbsp;MiB | **`21.96`** | 17.10 | 1.21 | 1.28× | **`62.52`** | 56.96 | 4.63 | 1.10× |

### 2.3 SSE · x64（`libhit · SSE2` vs `libhit · SSE4.1` vs `libhat · SSE4.1`）

| 大&#8288;小 | `libhit SSE2`<br>(1T) | `libhit SSE4.1`<br>(1T) | `libhat SSE4.1`<br>(1T) | 1T<br>倍&#8288;率 | `libhit SSE2`<br>(4T) | `libhit SSE4.1`<br>(4T) | `libhat SSE4.1`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`52.69`** | 50.73 | 27.08 | 1.95× | **`200.31`** | 195.85 | 100.68 | 1.99× |
| 8&nbsp;MiB | **`52.72`** | 51.64 | 26.58 | 1.98× | **`201.86`** | 195.90 | 96.83 | 2.08× |
| 16&nbsp;MiB | **`51.90`** | 51.03 | 22.50 | 2.31× | 186.58 | **`197.52`** | 92.22 | 2.14× |
| 32&nbsp;MiB | **`42.99`** | 40.68 | 14.78 | 2.91× | **`116.26`** | 113.26 | 56.79 | 2.05× |
| 64&nbsp;MiB | **`26.39`** | 25.52 | 12.00 | 2.20× | **`69.91`** | 66.31 | 39.76 | 1.76× |
| 128&nbsp;MiB | **`22.48`** | 22.39 | 13.73 | 1.64× | **`70.79`** | 69.36 | 46.51 | 1.52× |
| 512&nbsp;MiB | **`21.31`** | 20.81 | 12.80 | 1.66× | **`69.94`** | 69.33 | 43.62 | 1.60× |
| 1024&nbsp;MiB | **`21.36`** | 21.35 | 12.26 | 1.74× | 68.93 | **`70.56`** | 42.22 | 1.67× |

### 2.4 SSE · x86（Win32）（`libhit · SSE2` vs `libhit · SSE4.1` vs `libhat · SSE4.1`）

| 大&#8288;小 | `libhit SSE2`<br>(1T) | `libhit SSE4.1`<br>(1T) | `libhat SSE4.1`<br>(1T) | 1T<br>倍&#8288;率 | `libhit SSE2`<br>(4T) | `libhit SSE4.1`<br>(4T) | `libhat SSE4.1`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`51.47`** | 49.74 | 23.49 | 2.19× | **`189.52`** | 188.71 | 83.10 | 2.28× |
| 8&nbsp;MiB | 49.09 | **`50.96`** | 22.90 | 2.22× | **`186.51`** | 184.89 | 83.73 | 2.23× |
| 16&nbsp;MiB | 48.26 | **`50.61`** | 22.71 | 2.23× | 179.69 | **`182.63`** | 79.91 | 2.29× |
| 32&nbsp;MiB | 39.40 | **`40.05`** | 12.67 | 3.16× | **`121.31`** | 119.12 | 49.14 | 2.47× |
| 64&nbsp;MiB | **`25.58`** | 25.55 | 13.98 | 1.83× | 70.61 | **`70.76`** | 42.75 | 1.66× |
| 128&nbsp;MiB | 22.30 | **`22.64`** | 12.23 | 1.85× | **`67.33`** | 66.58 | 42.17 | 1.60× |
| 512&nbsp;MiB | **`21.46`** | 20.97 | 12.22 | 1.76× | **`68.53`** | 65.94 | 41.35 | 1.66× |
| 1024&nbsp;MiB | 21.38 | **`21.41`** | 12.66 | 1.69× | 67.59 | **`68.12`** | 40.74 | 1.67× |

### 2.5 标量 · x64（`libhit · Scalar` vs `libhat · Single` vs `std::search`）

| 大&#8288;小 | `libhit Scalar`<br>(1T) | `libhat Single`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit Scalar`<br>(4T) | `libhat Single`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`19.33`** | 17.77 | 1.43 | 1.09× | **`73.29`** | 68.57 | 5.36 | 1.07× |
| 8&nbsp;MiB | **`19.61`** | 17.24 | 1.44 | 1.14× | **`74.92`** | 65.34 | 5.50 | 1.15× |
| 16&nbsp;MiB | **`19.38`** | 15.88 | 1.40 | 1.22× | **`74.60`** | 63.85 | 5.34 | 1.17× |
| 32&nbsp;MiB | **`18.65`** | 11.84 | 1.41 | 1.58× | **`69.01`** | 44.57 | 5.15 | 1.55× |
| 64&nbsp;MiB | **`17.44`** | 10.49 | 1.38 | 1.66× | **`58.78`** | 38.01 | 4.81 | 1.55× |
| 128&nbsp;MiB | **`16.64`** | 10.41 | 1.37 | 1.60× | **`58.99`** | 38.34 | 5.35 | 1.54× |
| 512&nbsp;MiB | **`16.34`** | 10.02 | 1.39 | 1.63× | **`57.79`** | 37.88 | 5.30 | 1.53× |
| 1024&nbsp;MiB | **`16.23`** | 10.05 | 1.37 | 1.62× | **`57.37`** | 37.31 | 5.24 | 1.54× |

### 2.6 标量 · x86（Win32）（`libhit · Scalar` vs `libhat · Single` vs `std::search`）

| 大&#8288;小 | `libhit Scalar`<br>(1T) | `libhat Single`<br>(1T) | `std::search`<br>(1T) | 1T<br>倍&#8288;率 | `libhit Scalar`<br>(4T) | `libhat Single`<br>(4T) | `std::search`<br>(4T) | 4T<br>倍&#8288;率 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 8.96 | **`14.77`** | 1.24 | 0.61× | 33.31 | **`55.77`** | 4.81 | 0.60× |
| 8&nbsp;MiB | 8.59 | **`13.96`** | 1.25 | 0.62× | 32.79 | **`53.74`** | 4.77 | 0.61× |
| 16&nbsp;MiB | 8.45 | **`13.43`** | 1.23 | 0.63× | 32.72 | **`52.76`** | 4.81 | 0.62× |
| 32&nbsp;MiB | 8.63 | **`10.63`** | 1.25 | 0.81× | 32.57 | **`39.33`** | 4.66 | 0.83× |
| 64&nbsp;MiB | 9.00 | **`9.75`** | 1.23 | 0.92× | 33.07 | **`35.78`** | 4.63 | 0.92× |
| 128&nbsp;MiB | 8.91 | **`9.57`** | 1.19 | 0.93× | 32.83 | **`35.20`** | 4.68 | 0.93× |
| 512&nbsp;MiB | 8.97 | **`9.49`** | 1.18 | 0.94× | 32.36 | **`35.27`** | 4.62 | 0.92× |
| 1024&nbsp;MiB | 8.94 | **`9.45`** | 1.21 | 0.95× | 32.62 | **`35.50`** | 4.63 | 0.92× |

**指令集对比说明**
- **AVX2**：x64 与 x86 全档位均为 `libhit AVX2` 胜出，单线程领先 `libhat AVX2` **1.12×–2.04×**，4 线程领先 **1.10×–1.71×**。
- **SSE**：`libhit SSE2 / SSE4.1` 在 x64 与 x86 全档位均大幅领先 `libhat SSE4.1`（**1.52×–3.16×**）。
- **标量**：x64 下 `libhit Scalar`（64 位 SWAR 8 字节并算）全面领先 `libhat Single`（**1.07×–1.66×**）；x86 下因 32 位 SWAR 字宽减半为 4 字节，而 `libhat Single` 内部调用 `std::find(std::execution::unseq, ...)` 会被 MSVC 自动向量化，因此 x86 标量档位 `libhat Single` 更高（表中已如实高亮）。

---

## 三、x86 vs x64 同实现对比（通配符模式，单位：GiB/s）

> 每对 `(x86, x64)` 列中，**较高的一方高亮**。

### 3.1 单线程（1T）

| 大&#8288;小 | `libhit`<br>x86 | `libhit`<br>x64 | `libhat`<br>x86 | `libhat`<br>x64 | `libhit/scalar`<br>x86 | `libhit/scalar`<br>x64 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 54.41 | **`59.23`** | 48.37 | **`52.36`** | 8.96 | **`19.33`** |
| 8&nbsp;MiB | 55.20 | **`58.31`** | 47.56 | **`50.09`** | 8.59 | **`19.61`** |
| 16&nbsp;MiB | 54.68 | **`56.97`** | 44.82 | **`46.95`** | 8.45 | **`19.38`** |
| 32&nbsp;MiB | **`44.83`** | 44.04 | 21.05 | **`21.61`** | 8.63 | **`18.65`** |
| 64&nbsp;MiB | 26.84 | **`27.62`** | 16.76 | **`18.32`** | 9.00 | **`17.44`** |
| 128&nbsp;MiB | 23.61 | **`24.34`** | 16.55 | **`17.63`** | 8.91 | **`16.64`** |
| 512&nbsp;MiB | 22.22 | **`23.27`** | 16.56 | **`17.14`** | 8.97 | **`16.34`** |
| 1024&nbsp;MiB | 21.94 | **`22.62`** | 16.38 | **`16.82`** | 8.94 | **`16.23`** |

### 3.2 4 线程（4T）

| 大&#8288;小 | `libhit`<br>x86 | `libhit`<br>x64 | `libhat`<br>x86 | `libhat`<br>x64 | `libhit/scalar`<br>x86 | `libhit/scalar`<br>x64 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 209.24 | **`226.36`** | 166.78 | **`193.10`** | 33.31 | **`73.29`** |
| 8&nbsp;MiB | 213.85 | **`227.10`** | 168.66 | **`184.07`** | 32.79 | **`74.92`** |
| 16&nbsp;MiB | 208.59 | **`222.12`** | 164.76 | **`178.63`** | 32.72 | **`74.60`** |
| 32&nbsp;MiB | 117.17 | **`121.20`** | 59.57 | **`71.42`** | 32.57 | **`69.01`** |
| 64&nbsp;MiB | 64.33 | **`69.64`** | 49.32 | **`54.03`** | 33.07 | **`58.78`** |
| 128&nbsp;MiB | **`70.38`** | 63.53 | 53.36 | **`56.56`** | 32.83 | **`58.99`** |
| 512&nbsp;MiB | **`72.38`** | 65.06 | **`57.69`** | 53.12 | 32.36 | **`57.79`** |
| 1024&nbsp;MiB | **`71.23`** | 66.32 | **`54.08`** | 50.37 | 32.62 | **`57.37`** |

- **`libhit/scalar`**：x64 比 x86 快 **~2×**（64 位 SWAR 字宽 8 字节 vs 32 位 4 字节）。
- **SIMD（AVX2）**：4–16M L3 热区 x64 更快（寄存器数量翻倍）；64–1024M 4 线程进入主存带宽受限区后，x86 与 x64 基本齐平（均在 ~65–72 GiB/s 物理内存墙附近）。

---

## 四、完整原始数据

<details>
<summary>展开查看 x64 完整原始数据（Time / CPU / Iterations / 吞吐量 / file_size）</summary>

#### x64 · 通配符模式（wildcard）

**4 MiB（`file_size=4Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.066&nbsp;ms | 0.063&nbsp;ms | 4185 | **`59.23`** |
| `libhit/auto` | 4T | 0.069&nbsp;ms | 0.063&nbsp;ms | 3940 | 226.36 |
| `libhit/scalar` | 1T | 0.202&nbsp;ms | 0.202&nbsp;ms | 1394 | 19.33 |
| `libhit/scalar` | 4T | 0.213&nbsp;ms | 0.234&nbsp;ms | 1336 | 73.29 |
| `libhit/sse2` | 1T | 0.074&nbsp;ms | 0.076&nbsp;ms | 3692 | 52.69 |
| `libhit/sse2` | 4T | 0.078&nbsp;ms | 0.086&nbsp;ms | 3616 | 200.31 |
| `libhit/sse41` | 1T | 0.077&nbsp;ms | 0.077&nbsp;ms | 3642 | 50.73 |
| `libhit/sse41` | 4T | 0.080&nbsp;ms | 0.074&nbsp;ms | 3360 | 195.85 |
| `libhit/avx2` | 1T | 0.066&nbsp;ms | 0.064&nbsp;ms | 4165 | 59.14 |
| `libhit/avx2` | 4T | 0.069&nbsp;ms | 0.061&nbsp;ms | 4068 | **`227.48`** |
| `libhat/auto` | 1T | 0.075&nbsp;ms | 0.077&nbsp;ms | 3666 | 52.36 |
| `libhat/auto` | 4T | 0.081&nbsp;ms | 0.077&nbsp;ms | 3464 | 193.10 |
| `libhat/single` | 1T | 0.220&nbsp;ms | 0.220&nbsp;ms | 1280 | 17.77 |
| `libhat/single` | 4T | 0.228&nbsp;ms | 0.205&nbsp;ms | 1220 | 68.57 |
| `libhat/sse` | 1T | 0.144&nbsp;ms | 0.137&nbsp;ms | 1936 | 27.08 |
| `libhat/sse` | 4T | 0.155&nbsp;ms | 0.141&nbsp;ms | 1772 | 100.68 |
| `libhat/avx2` | 1T | 0.074&nbsp;ms | 0.072&nbsp;ms | 3709 | 52.93 |
| `libhat/avx2` | 4T | 0.081&nbsp;ms | 0.074&nbsp;ms | 3400 | 193.12 |
| `std::search` | 1T | 2.74&nbsp;ms | 2.30&nbsp;ms | 102 | 1.43 |
| `std::search` | 4T | 2.91&nbsp;ms | 3.26&nbsp;ms | 96 | 5.36 |

**8 MiB（`file_size=8Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.134&nbsp;ms | 0.134&nbsp;ms | 2097 | **`58.31`** |
| `libhit/auto` | 4T | 0.138&nbsp;ms | 0.158&nbsp;ms | 1980 | **`227.10`** |
| `libhit/scalar` | 1T | 0.398&nbsp;ms | 0.403&nbsp;ms | 698 | 19.61 |
| `libhit/scalar` | 4T | 0.417&nbsp;ms | 0.460&nbsp;ms | 680 | 74.92 |
| `libhit/sse2` | 1T | 0.148&nbsp;ms | 0.148&nbsp;ms | 1899 | 52.72 |
| `libhit/sse2` | 4T | 0.155&nbsp;ms | 0.136&nbsp;ms | 1844 | 201.86 |
| `libhit/sse41` | 1T | 0.151&nbsp;ms | 0.154&nbsp;ms | 1828 | 51.64 |
| `libhit/sse41` | 4T | 0.160&nbsp;ms | 0.174&nbsp;ms | 1796 | 195.90 |
| `libhit/avx2` | 1T | 0.134&nbsp;ms | 0.133&nbsp;ms | 2112 | 58.24 |
| `libhit/avx2` | 4T | 0.139&nbsp;ms | 0.153&nbsp;ms | 1936 | 224.09 |
| `libhat/auto` | 1T | 0.156&nbsp;ms | 0.163&nbsp;ms | 1824 | 50.09 |
| `libhat/auto` | 4T | 0.170&nbsp;ms | 0.181&nbsp;ms | 1640 | 184.07 |
| `libhat/single` | 1T | 0.453&nbsp;ms | 0.463&nbsp;ms | 607 | 17.24 |
| `libhat/single` | 4T | 0.478&nbsp;ms | 0.498&nbsp;ms | 596 | 65.34 |
| `libhat/sse` | 1T | 0.294&nbsp;ms | 0.291&nbsp;ms | 914 | 26.58 |
| `libhat/sse` | 4T | 0.323&nbsp;ms | 0.352&nbsp;ms | 888 | 96.83 |
| `libhat/avx2` | 1T | 0.153&nbsp;ms | 0.152&nbsp;ms | 1856 | 50.92 |
| `libhat/avx2` | 4T | 0.166&nbsp;ms | 0.151&nbsp;ms | 1656 | 188.01 |
| `std::search` | 1T | 5.44&nbsp;ms | 5.51&nbsp;ms | 51 | 1.44 |
| `std::search` | 4T | 5.68&nbsp;ms | 5.21&nbsp;ms | 48 | 5.50 |

**16 MiB（`file_size=16Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.274&nbsp;ms | 0.271&nbsp;ms | 1036 | **`56.97`** |
| `libhit/auto` | 4T | 0.281&nbsp;ms | 0.299&nbsp;ms | 992 | **`222.12`** |
| `libhit/scalar` | 1T | 0.806&nbsp;ms | 0.746&nbsp;ms | 335 | 19.38 |
| `libhit/scalar` | 4T | 0.838&nbsp;ms | 0.919&nbsp;ms | 340 | 74.60 |
| `libhit/sse2` | 1T | 0.301&nbsp;ms | 0.305&nbsp;ms | 922 | 51.90 |
| `libhit/sse2` | 4T | 0.335&nbsp;ms | 0.340&nbsp;ms | 920 | 186.58 |
| `libhit/sse41` | 1T | 0.306&nbsp;ms | 0.298&nbsp;ms | 944 | 51.03 |
| `libhit/sse41` | 4T | 0.316&nbsp;ms | 0.349&nbsp;ms | 896 | 197.52 |
| `libhit/avx2` | 1T | 0.276&nbsp;ms | 0.261&nbsp;ms | 1016 | 56.65 |
| `libhit/avx2` | 4T | 0.282&nbsp;ms | 0.310&nbsp;ms | 1008 | 221.68 |
| `libhat/auto` | 1T | 0.333&nbsp;ms | 0.318&nbsp;ms | 738 | 46.95 |
| `libhat/auto` | 4T | 0.350&nbsp;ms | 0.399&nbsp;ms | 784 | 178.63 |
| `libhat/single` | 1T | 0.984&nbsp;ms | 0.977&nbsp;ms | 288 | 15.88 |
| `libhat/single` | 4T | 0.979&nbsp;ms | 1.09&nbsp;ms | 272 | 63.85 |
| `libhat/sse` | 1T | 0.694&nbsp;ms | 0.696&nbsp;ms | 404 | 22.50 |
| `libhat/sse` | 4T | 0.678&nbsp;ms | 0.573&nbsp;ms | 436 | 92.22 |
| `libhat/avx2` | 1T | 0.330&nbsp;ms | 0.335&nbsp;ms | 840 | 47.36 |
| `libhat/avx2` | 4T | 0.351&nbsp;ms | 0.296&nbsp;ms | 792 | 178.27 |
| `std::search` | 1T | 11.2&nbsp;ms | 10.6&nbsp;ms | 25 | 1.40 |
| `std::search` | 4T | 11.7&nbsp;ms | 10.4&nbsp;ms | 24 | 5.34 |

**32 MiB（`file_size=32Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.710&nbsp;ms | 0.696&nbsp;ms | 404 | 44.04 |
| `libhit/auto` | 4T | 1.03&nbsp;ms | 1.12&nbsp;ms | 264 | **`121.20`** |
| `libhit/scalar` | 1T | 1.68&nbsp;ms | 1.58&nbsp;ms | 168 | 18.65 |
| `libhit/scalar` | 4T | 1.81&nbsp;ms | 1.56&nbsp;ms | 160 | 69.01 |
| `libhit/sse2` | 1T | 0.727&nbsp;ms | 0.716&nbsp;ms | 371 | 42.99 |
| `libhit/sse2` | 4T | 1.08&nbsp;ms | 1.20&nbsp;ms | 260 | 116.26 |
| `libhit/sse41` | 1T | 0.768&nbsp;ms | 0.760&nbsp;ms | 370 | 40.68 |
| `libhit/sse41` | 4T | 1.10&nbsp;ms | 0.961&nbsp;ms | 244 | 113.26 |
| `libhit/avx2` | 1T | 0.692&nbsp;ms | 0.679&nbsp;ms | 414 | **`45.17`** |
| `libhit/avx2` | 4T | 1.07&nbsp;ms | 1.07&nbsp;ms | 292 | 117.24 |
| `libhat/auto` | 1T | 1.45&nbsp;ms | 1.45&nbsp;ms | 216 | 21.61 |
| `libhat/auto` | 4T | 1.75&nbsp;ms | 1.82&nbsp;ms | 172 | 71.42 |
| `libhat/single` | 1T | 2.64&nbsp;ms | 2.60&nbsp;ms | 102 | 11.84 |
| `libhat/single` | 4T | 2.80&nbsp;ms | 2.40&nbsp;ms | 104 | 44.57 |
| `libhat/sse` | 1T | 2.11&nbsp;ms | 2.03&nbsp;ms | 131 | 14.78 |
| `libhat/sse` | 4T | 2.20&nbsp;ms | 2.32&nbsp;ms | 128 | 56.79 |
| `libhat/avx2` | 1T | 1.41&nbsp;ms | 1.41&nbsp;ms | 199 | 22.13 |
| `libhat/avx2` | 4T | 1.68&nbsp;ms | 1.74&nbsp;ms | 180 | 74.19 |
| `std::search` | 1T | 22.1&nbsp;ms | 22.8&nbsp;ms | 13 | 1.41 |
| `std::search` | 4T | 24.3&nbsp;ms | 26.0&nbsp;ms | 12 | 5.15 |

**64 MiB（`file_size=64Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 2.26&nbsp;ms | 2.25&nbsp;ms | 125 | 27.62 |
| `libhit/auto` | 4T | 3.59&nbsp;ms | 3.29&nbsp;ms | 76 | 69.64 |
| `libhit/scalar` | 1T | 3.58&nbsp;ms | 3.50&nbsp;ms | 76 | 17.44 |
| `libhit/scalar` | 4T | 4.25&nbsp;ms | 3.91&nbsp;ms | 64 | 58.78 |
| `libhit/sse2` | 1T | 2.37&nbsp;ms | 2.37&nbsp;ms | 112 | 26.39 |
| `libhit/sse2` | 4T | 3.58&nbsp;ms | 3.47&nbsp;ms | 72 | **`69.91`** |
| `libhit/sse41` | 1T | 2.45&nbsp;ms | 2.52&nbsp;ms | 118 | 25.52 |
| `libhit/sse41` | 4T | 3.77&nbsp;ms | 3.47&nbsp;ms | 72 | 66.31 |
| `libhit/avx2` | 1T | 2.25&nbsp;ms | 2.27&nbsp;ms | 124 | **`27.82`** |
| `libhit/avx2` | 4T | 3.91&nbsp;ms | 3.29&nbsp;ms | 76 | 63.97 |
| `libhat/auto` | 1T | 3.41&nbsp;ms | 3.47&nbsp;ms | 81 | 18.32 |
| `libhat/auto` | 4T | 4.63&nbsp;ms | 4.64&nbsp;ms | 64 | 54.03 |
| `libhat/single` | 1T | 5.96&nbsp;ms | 6.18&nbsp;ms | 43 | 10.49 |
| `libhat/single` | 4T | 6.58&nbsp;ms | 6.04&nbsp;ms | 44 | 38.01 |
| `libhat/sse` | 1T | 5.21&nbsp;ms | 4.83&nbsp;ms | 68 | 12.00 |
| `libhat/sse` | 4T | 6.29&nbsp;ms | 5.86&nbsp;ms | 40 | 39.76 |
| `libhat/avx2` | 1T | 3.30&nbsp;ms | 3.23&nbsp;ms | 87 | 18.95 |
| `libhat/avx2` | 4T | 4.52&nbsp;ms | 4.69&nbsp;ms | 60 | 55.27 |
| `std::search` | 1T | 45.4&nbsp;ms | 41.7&nbsp;ms | 6 | 1.38 |
| `std::search` | 4T | 51.9&nbsp;ms | 54.7&nbsp;ms | 4 | 4.81 |

**128 MiB（`file_size=128Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 5.14&nbsp;ms | 4.92&nbsp;ms | 54 | 24.34 |
| `libhit/auto` | 4T | 7.87&nbsp;ms | 7.81&nbsp;ms | 32 | 63.53 |
| `libhit/scalar` | 1T | 7.51&nbsp;ms | 7.81&nbsp;ms | 36 | 16.64 |
| `libhit/scalar` | 4T | 8.48&nbsp;ms | 8.68&nbsp;ms | 36 | 58.99 |
| `libhit/sse2` | 1T | 5.56&nbsp;ms | 5.51&nbsp;ms | 51 | 22.48 |
| `libhit/sse2` | 4T | 7.06&nbsp;ms | 6.94&nbsp;ms | 36 | **`70.79`** |
| `libhit/sse41` | 1T | 5.58&nbsp;ms | 5.51&nbsp;ms | 51 | 22.39 |
| `libhit/sse41` | 4T | 7.21&nbsp;ms | 6.94&nbsp;ms | 36 | 69.36 |
| `libhit/avx2` | 1T | 5.13&nbsp;ms | 5.21&nbsp;ms | 54 | **`24.38`** |
| `libhit/avx2` | 4T | 7.33&nbsp;ms | 6.51&nbsp;ms | 36 | 68.18 |
| `libhat/auto` | 1T | 7.09&nbsp;ms | 7.03&nbsp;ms | 40 | 17.63 |
| `libhat/auto` | 4T | 8.84&nbsp;ms | 8.93&nbsp;ms | 28 | 56.56 |
| `libhat/single` | 1T | 12.0&nbsp;ms | 12.2&nbsp;ms | 23 | 10.41 |
| `libhat/single` | 4T | 13.0&nbsp;ms | 12.5&nbsp;ms | 20 | 38.34 |
| `libhat/sse` | 1T | 9.11&nbsp;ms | 8.93&nbsp;ms | 28 | 13.73 |
| `libhat/sse` | 4T | 10.8&nbsp;ms | 11.2&nbsp;ms | 28 | 46.51 |
| `libhat/avx2` | 1T | 7.18&nbsp;ms | 7.40&nbsp;ms | 38 | 17.41 |
| `libhat/avx2` | 4T | 8.77&nbsp;ms | 9.11&nbsp;ms | 36 | 57.02 |
| `std::search` | 1T | 91.3&nbsp;ms | 88.5&nbsp;ms | 3 | 1.37 |
| `std::search` | 4T | 93.5&nbsp;ms | 97.7&nbsp;ms | 4 | 5.35 |

**512 MiB（`file_size=512Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 21.5&nbsp;ms | 19.9&nbsp;ms | 11 | **`23.27`** |
| `libhit/auto` | 4T | 30.7&nbsp;ms | 31.2&nbsp;ms | 8 | 65.06 |
| `libhit/scalar` | 1T | 30.6&nbsp;ms | 31.2&nbsp;ms | 9 | 16.34 |
| `libhit/scalar` | 4T | 34.6&nbsp;ms | 31.2&nbsp;ms | 8 | 57.79 |
| `libhit/sse2` | 1T | 23.5&nbsp;ms | 24.7&nbsp;ms | 12 | 21.31 |
| `libhit/sse2` | 4T | 28.6&nbsp;ms | 31.2&nbsp;ms | 8 | **`69.94`** |
| `libhit/sse41` | 1T | 24.0&nbsp;ms | 23.4&nbsp;ms | 12 | 20.81 |
| `libhit/sse41` | 4T | 28.8&nbsp;ms | 25.4&nbsp;ms | 8 | 69.33 |
| `libhit/avx2` | 1T | 21.6&nbsp;ms | 21.6&nbsp;ms | 13 | 23.13 |
| `libhit/avx2` | 4T | 29.4&nbsp;ms | 31.2&nbsp;ms | 8 | 67.97 |
| `libhat/auto` | 1T | 29.2&nbsp;ms | 28.1&nbsp;ms | 10 | 17.14 |
| `libhat/auto` | 4T | 37.7&nbsp;ms | 31.2&nbsp;ms | 8 | 53.12 |
| `libhat/single` | 1T | 49.9&nbsp;ms | 49.5&nbsp;ms | 6 | 10.02 |
| `libhat/single` | 4T | 52.8&nbsp;ms | 46.9&nbsp;ms | 4 | 37.88 |
| `libhat/sse` | 1T | 39.1&nbsp;ms | 39.1&nbsp;ms | 8 | 12.80 |
| `libhat/sse` | 4T | 45.9&nbsp;ms | 46.9&nbsp;ms | 8 | 43.62 |
| `libhat/avx2` | 1T | 32.3&nbsp;ms | 32.8&nbsp;ms | 10 | 15.47 |
| `libhat/avx2` | 4T | 43.9&nbsp;ms | 44.9&nbsp;ms | 8 | 45.58 |
| `std::search` | 1T | 359&nbsp;ms | 359&nbsp;ms | 1 | 1.39 |
| `std::search` | 4T | 378&nbsp;ms | 371&nbsp;ms | 4 | 5.30 |

**1024 MiB（`file_size=1Gi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 44.2&nbsp;ms | 44.6&nbsp;ms | 7 | 22.62 |
| `libhit/auto` | 4T | 60.3&nbsp;ms | 62.5&nbsp;ms | 4 | 66.32 |
| `libhit/scalar` | 1T | 61.6&nbsp;ms | 62.5&nbsp;ms | 5 | 16.23 |
| `libhit/scalar` | 4T | 69.7&nbsp;ms | 78.1&nbsp;ms | 4 | 57.37 |
| `libhit/sse2` | 1T | 46.8&nbsp;ms | 46.9&nbsp;ms | 6 | 21.36 |
| `libhit/sse2` | 4T | 58.0&nbsp;ms | 46.9&nbsp;ms | 4 | 68.93 |
| `libhit/sse41` | 1T | 46.8&nbsp;ms | 46.9&nbsp;ms | 6 | 21.35 |
| `libhit/sse41` | 4T | 56.7&nbsp;ms | 62.5&nbsp;ms | 4 | **`70.56`** |
| `libhit/avx2` | 1T | 43.4&nbsp;ms | 44.6&nbsp;ms | 7 | **`23.06`** |
| `libhit/avx2` | 4T | 63.6&nbsp;ms | 54.7&nbsp;ms | 4 | 62.86 |
| `libhat/auto` | 1T | 59.4&nbsp;ms | 56.2&nbsp;ms | 5 | 16.82 |
| `libhat/auto` | 4T | 79.4&nbsp;ms | 74.2&nbsp;ms | 4 | 50.37 |
| `libhat/single` | 1T | 99.5&nbsp;ms | 88.5&nbsp;ms | 3 | 10.05 |
| `libhat/single` | 4T | 107&nbsp;ms | 109&nbsp;ms | 4 | 37.31 |
| `libhat/sse` | 1T | 81.5&nbsp;ms | 78.1&nbsp;ms | 4 | 12.26 |
| `libhat/sse` | 4T | 94.7&nbsp;ms | 97.7&nbsp;ms | 4 | 42.22 |
| `libhat/avx2` | 1T | 69.7&nbsp;ms | 65.6&nbsp;ms | 5 | 14.35 |
| `libhat/avx2` | 4T | 70.3&nbsp;ms | 62.5&nbsp;ms | 4 | 56.91 |
| `std::search` | 1T | 730&nbsp;ms | 734&nbsp;ms | 1 | 1.37 |
| `std::search` | 4T | 763&nbsp;ms | 754&nbsp;ms | 4 | 5.24 |

#### x64 · 精确字节模式（exact）

**4 MiB（`file_size=4Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.065&nbsp;ms | 0.064&nbsp;ms | 4383 | 60.35 |
| `libhit/auto` | 4T | 0.067&nbsp;ms | 0.063&nbsp;ms | 3996 | 232.09 |
| `libhit/scalar` | 1T | 0.206&nbsp;ms | 0.216&nbsp;ms | 1375 | 18.98 |
| `libhit/scalar` | 4T | 0.211&nbsp;ms | 0.235&nbsp;ms | 1328 | 73.92 |
| `libhit/avx2` | 1T | 0.065&nbsp;ms | 0.064&nbsp;ms | 4362 | **`60.42`** |
| `libhit/avx2` | 4T | 0.067&nbsp;ms | 0.066&nbsp;ms | 3796 | **`234.84`** |
| `libhat/auto` | 1T | 0.081&nbsp;ms | 0.083&nbsp;ms | 3205 | 47.95 |
| `libhat/auto` | 4T | 0.079&nbsp;ms | 0.072&nbsp;ms | 3488 | 196.67 |
| `std::search` | 1T | 0.323&nbsp;ms | 0.328&nbsp;ms | 858 | 12.09 |
| `std::search` | 4T | 0.335&nbsp;ms | 0.302&nbsp;ms | 828 | 46.58 |

**8 MiB（`file_size=8Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.130&nbsp;ms | 0.132&nbsp;ms | 2130 | 60.17 |
| `libhit/auto` | 4T | 0.133&nbsp;ms | 0.150&nbsp;ms | 2088 | **`234.87`** |
| `libhit/scalar` | 1T | 0.408&nbsp;ms | 0.406&nbsp;ms | 692 | 19.15 |
| `libhit/scalar` | 4T | 0.428&nbsp;ms | 0.465&nbsp;ms | 672 | 73.03 |
| `libhit/avx2` | 1T | 0.129&nbsp;ms | 0.129&nbsp;ms | 2172 | **`60.39`** |
| `libhit/avx2` | 4T | 0.134&nbsp;ms | 0.115&nbsp;ms | 2044 | 233.73 |
| `libhat/auto` | 1T | 0.163&nbsp;ms | 0.162&nbsp;ms | 1739 | 47.99 |
| `libhat/auto` | 4T | 0.164&nbsp;ms | 0.145&nbsp;ms | 1728 | 190.80 |
| `std::search` | 1T | 0.643&nbsp;ms | 0.608&nbsp;ms | 437 | 12.15 |
| `std::search` | 4T | 0.671&nbsp;ms | 0.631&nbsp;ms | 396 | 46.60 |

**16 MiB（`file_size=16Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.262&nbsp;ms | 0.260&nbsp;ms | 1021 | **`59.64`** |
| `libhit/auto` | 4T | 0.271&nbsp;ms | 0.305&nbsp;ms | 1024 | **`230.41`** |
| `libhit/scalar` | 1T | 0.811&nbsp;ms | 0.793&nbsp;ms | 335 | 19.26 |
| `libhit/scalar` | 4T | 0.856&nbsp;ms | 0.953&nbsp;ms | 328 | 73.01 |
| `libhit/avx2` | 1T | 0.263&nbsp;ms | 0.255&nbsp;ms | 1102 | 59.41 |
| `libhit/avx2` | 4T | 0.272&nbsp;ms | 0.246&nbsp;ms | 1016 | 229.99 |
| `libhat/auto` | 1T | 0.334&nbsp;ms | 0.334&nbsp;ms | 796 | 46.74 |
| `libhat/auto` | 4T | 0.341&nbsp;ms | 0.309&nbsp;ms | 808 | 183.48 |
| `std::search` | 1T | 1.33&nbsp;ms | 1.30&nbsp;ms | 216 | 11.73 |
| `std::search` | 4T | 1.34&nbsp;ms | 1.25&nbsp;ms | 200 | 46.52 |

**32 MiB（`file_size=32Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.689&nbsp;ms | 0.696&nbsp;ms | 404 | 45.36 |
| `libhit/auto` | 4T | 1.01&nbsp;ms | 0.992&nbsp;ms | 252 | **`123.67`** |
| `libhit/scalar` | 1T | 1.68&nbsp;ms | 1.69&nbsp;ms | 166 | 18.59 |
| `libhit/scalar` | 4T | 1.81&nbsp;ms | 1.56&nbsp;ms | 160 | 69.05 |
| `libhit/avx2` | 1T | 0.676&nbsp;ms | 0.659&nbsp;ms | 427 | **`46.21`** |
| `libhit/avx2` | 4T | 1.02&nbsp;ms | 0.933&nbsp;ms | 268 | 122.92 |
| `libhat/auto` | 1T | 1.40&nbsp;ms | 1.37&nbsp;ms | 217 | 22.39 |
| `libhat/auto` | 4T | 1.61&nbsp;ms | 1.53&nbsp;ms | 184 | 77.79 |
| `std::search` | 1T | 2.99&nbsp;ms | 2.63&nbsp;ms | 95 | 10.46 |
| `std::search` | 4T | 3.08&nbsp;ms | 2.84&nbsp;ms | 88 | 40.56 |

**64 MiB（`file_size=64Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 2.28&nbsp;ms | 2.23&nbsp;ms | 119 | 27.41 |
| `libhit/auto` | 4T | 3.66&nbsp;ms | 3.29&nbsp;ms | 76 | **`68.37`** |
| `libhit/scalar` | 1T | 3.59&nbsp;ms | 3.45&nbsp;ms | 77 | 17.42 |
| `libhit/scalar` | 4T | 4.21&nbsp;ms | 4.88&nbsp;ms | 64 | 59.36 |
| `libhit/avx2` | 1T | 2.23&nbsp;ms | 2.28&nbsp;ms | 130 | **`27.98`** |
| `libhit/avx2` | 4T | 3.71&nbsp;ms | 4.11&nbsp;ms | 76 | 67.33 |
| `libhat/auto` | 1T | 3.22&nbsp;ms | 3.16&nbsp;ms | 79 | 19.43 |
| `libhat/auto` | 4T | 4.72&nbsp;ms | 5.21&nbsp;ms | 60 | 52.92 |
| `std::search` | 1T | 6.28&nbsp;ms | 5.90&nbsp;ms | 45 | 9.96 |
| `std::search` | 4T | 6.66&nbsp;ms | 7.10&nbsp;ms | 44 | 37.51 |

**128 MiB（`file_size=128Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 5.22&nbsp;ms | 4.99&nbsp;ms | 47 | 23.96 |
| `libhit/auto` | 4T | 7.22&nbsp;ms | 6.94&nbsp;ms | 36 | **`69.23`** |
| `libhit/scalar` | 1T | 7.64&nbsp;ms | 8.02&nbsp;ms | 37 | 16.35 |
| `libhit/scalar` | 4T | 8.34&nbsp;ms | 7.81&nbsp;ms | 32 | 59.96 |
| `libhit/avx2` | 1T | 5.13&nbsp;ms | 5.11&nbsp;ms | 55 | **`24.38`** |
| `libhit/avx2` | 4T | 8.08&nbsp;ms | 7.81&nbsp;ms | 40 | 61.89 |
| `libhat/auto` | 1T | 7.54&nbsp;ms | 7.59&nbsp;ms | 35 | 16.57 |
| `libhat/auto` | 4T | 9.76&nbsp;ms | 8.93&nbsp;ms | 28 | 51.24 |
| `std::search` | 1T | 12.9&nbsp;ms | 12.9&nbsp;ms | 23 | 9.70 |
| `std::search` | 4T | 13.7&nbsp;ms | 12.5&nbsp;ms | 20 | 36.45 |

**512 MiB（`file_size=512Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 21.7&nbsp;ms | 19.5&nbsp;ms | 12 | 23.01 |
| `libhit/auto` | 4T | 31.2&nbsp;ms | 29.3&nbsp;ms | 8 | **`64.20`** |
| `libhit/scalar` | 1T | 31.3&nbsp;ms | 31.2&nbsp;ms | 9 | 15.98 |
| `libhit/scalar` | 4T | 34.5&nbsp;ms | 39.1&nbsp;ms | 8 | 58.00 |
| `libhit/avx2` | 1T | 21.4&nbsp;ms | 19.9&nbsp;ms | 11 | **`23.32`** |
| `libhit/avx2` | 4T | 32.9&nbsp;ms | 31.2&nbsp;ms | 12 | 60.72 |
| `libhat/auto` | 1T | 30.6&nbsp;ms | 29.7&nbsp;ms | 10 | 16.35 |
| `libhat/auto` | 4T | 41.3&nbsp;ms | 43.0&nbsp;ms | 8 | 48.47 |
| `std::search` | 1T | 51.8&nbsp;ms | 49.5&nbsp;ms | 6 | 9.66 |
| `std::search` | 4T | 53.0&nbsp;ms | 46.9&nbsp;ms | 4 | 37.74 |

**1024 MiB（`file_size=1Gi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 42.8&nbsp;ms | 41.7&nbsp;ms | 6 | **`23.36`** |
| `libhit/auto` | 4T | 62.8&nbsp;ms | 62.5&nbsp;ms | 4 | 63.67 |
| `libhit/scalar` | 1T | 63.6&nbsp;ms | 62.5&nbsp;ms | 4 | 15.71 |
| `libhit/scalar` | 4T | 72.0&nbsp;ms | 74.2&nbsp;ms | 4 | 55.54 |
| `libhit/avx2` | 1T | 44.0&nbsp;ms | 44.6&nbsp;ms | 7 | 22.73 |
| `libhit/avx2` | 4T | 60.2&nbsp;ms | 62.5&nbsp;ms | 4 | **`66.47`** |
| `libhat/auto` | 1T | 61.0&nbsp;ms | 58.6&nbsp;ms | 4 | 16.40 |
| `libhat/auto` | 4T | 73.6&nbsp;ms | 74.2&nbsp;ms | 4 | 54.38 |
| `std::search` | 1T | 101&nbsp;ms | 99.0&nbsp;ms | 3 | 9.91 |
| `std::search` | 4T | 107&nbsp;ms | 105&nbsp;ms | 4 | 37.42 |

</details>

<details>
<summary>展开查看 x86 完整原始数据（Time / CPU / Iterations / 吞吐量 / file_size）</summary>

#### x86 · 通配符模式（wildcard）

**4 MiB（`file_size=4Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.072&nbsp;ms | 0.071&nbsp;ms | 3946 | 54.41 |
| `libhit/auto` | 4T | 0.075&nbsp;ms | 0.066&nbsp;ms | 3760 | 209.24 |
| `libhit/scalar` | 1T | 0.436&nbsp;ms | 0.410&nbsp;ms | 648 | 8.96 |
| `libhit/scalar` | 4T | 0.469&nbsp;ms | 0.411&nbsp;ms | 608 | 33.31 |
| `libhit/sse2` | 1T | 0.076&nbsp;ms | 0.076&nbsp;ms | 3692 | 51.47 |
| `libhit/sse2` | 4T | 0.082&nbsp;ms | 0.071&nbsp;ms | 3524 | 189.52 |
| `libhit/sse41` | 1T | 0.079&nbsp;ms | 0.081&nbsp;ms | 3667 | 49.74 |
| `libhit/sse41` | 4T | 0.083&nbsp;ms | 0.072&nbsp;ms | 3452 | 188.71 |
| `libhit/avx2` | 1T | 0.070&nbsp;ms | 0.071&nbsp;ms | 3754 | **`55.48`** |
| `libhit/avx2` | 4T | 0.074&nbsp;ms | 0.082&nbsp;ms | 3828 | **`209.86`** |
| `libhat/auto` | 1T | 0.081&nbsp;ms | 0.084&nbsp;ms | 3181 | 48.37 |
| `libhat/auto` | 4T | 0.094&nbsp;ms | 0.084&nbsp;ms | 2988 | 166.78 |
| `libhat/single` | 1T | 0.264&nbsp;ms | 0.261&nbsp;ms | 1018 | 14.77 |
| `libhat/single` | 4T | 0.280&nbsp;ms | 0.290&nbsp;ms | 1024 | 55.77 |
| `libhat/sse` | 1T | 0.166&nbsp;ms | 0.173&nbsp;ms | 1715 | 23.49 |
| `libhat/sse` | 4T | 0.188&nbsp;ms | 0.196&nbsp;ms | 1516 | 83.10 |
| `libhat/avx2` | 1T | 0.087&nbsp;ms | 0.084&nbsp;ms | 3177 | 44.98 |
| `libhat/avx2` | 4T | 0.097&nbsp;ms | 0.087&nbsp;ms | 2872 | 161.42 |
| `std::search` | 1T | 3.16&nbsp;ms | 3.02&nbsp;ms | 93 | 1.24 |
| `std::search` | 4T | 3.25&nbsp;ms | 3.55&nbsp;ms | 88 | 4.81 |

**8 MiB（`file_size=8Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.142&nbsp;ms | 0.141&nbsp;ms | 1993 | **`55.20`** |
| `libhit/auto` | 4T | 0.146&nbsp;ms | 0.160&nbsp;ms | 1856 | **`213.85`** |
| `libhit/scalar` | 1T | 0.909&nbsp;ms | 0.893&nbsp;ms | 315 | 8.59 |
| `libhit/scalar` | 4T | 0.953&nbsp;ms | 1.03&nbsp;ms | 304 | 32.79 |
| `libhit/sse2` | 1T | 0.159&nbsp;ms | 0.158&nbsp;ms | 1685 | 49.09 |
| `libhit/sse2` | 4T | 0.168&nbsp;ms | 0.144&nbsp;ms | 1736 | 186.51 |
| `libhit/sse41` | 1T | 0.153&nbsp;ms | 0.154&nbsp;ms | 1830 | 50.96 |
| `libhit/sse41` | 4T | 0.169&nbsp;ms | 0.176&nbsp;ms | 1772 | 184.89 |
| `libhit/avx2` | 1T | 0.143&nbsp;ms | 0.135&nbsp;ms | 1970 | 54.69 |
| `libhit/avx2` | 4T | 0.152&nbsp;ms | 0.156&nbsp;ms | 1900 | 206.03 |
| `libhat/auto` | 1T | 0.164&nbsp;ms | 0.161&nbsp;ms | 1549 | 47.56 |
| `libhat/auto` | 4T | 0.185&nbsp;ms | 0.186&nbsp;ms | 1516 | 168.66 |
| `libhat/single` | 1T | 0.560&nbsp;ms | 0.569&nbsp;ms | 494 | 13.96 |
| `libhat/single` | 4T | 0.581&nbsp;ms | 0.488&nbsp;ms | 480 | 53.74 |
| `libhat/sse` | 1T | 0.341&nbsp;ms | 0.325&nbsp;ms | 818 | 22.90 |
| `libhat/sse` | 4T | 0.373&nbsp;ms | 0.383&nbsp;ms | 776 | 83.73 |
| `libhat/avx2` | 1T | 0.194&nbsp;ms | 0.179&nbsp;ms | 1395 | 40.28 |
| `libhat/avx2` | 4T | 0.196&nbsp;ms | 0.170&nbsp;ms | 1468 | 159.03 |
| `std::search` | 1T | 6.25&nbsp;ms | 6.32&nbsp;ms | 47 | 1.25 |
| `std::search` | 4T | 6.55&nbsp;ms | 7.10&nbsp;ms | 44 | 4.77 |

**16 MiB（`file_size=16Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.286&nbsp;ms | 0.287&nbsp;ms | 981 | **`54.68`** |
| `libhit/auto` | 4T | 0.300&nbsp;ms | 0.330&nbsp;ms | 948 | **`208.59`** |
| `libhit/scalar` | 1T | 1.85&nbsp;ms | 1.92&nbsp;ms | 155 | 8.45 |
| `libhit/scalar` | 4T | 1.91&nbsp;ms | 1.60&nbsp;ms | 156 | 32.72 |
| `libhit/sse2` | 1T | 0.324&nbsp;ms | 0.298&nbsp;ms | 892 | 48.26 |
| `libhit/sse2` | 4T | 0.348&nbsp;ms | 0.316&nbsp;ms | 840 | 179.69 |
| `libhit/sse41` | 1T | 0.309&nbsp;ms | 0.276&nbsp;ms | 906 | 50.61 |
| `libhit/sse41` | 4T | 0.342&nbsp;ms | 0.376&nbsp;ms | 832 | 182.63 |
| `libhit/avx2` | 1T | 0.291&nbsp;ms | 0.299&nbsp;ms | 940 | 53.63 |
| `libhit/avx2` | 4T | 0.304&nbsp;ms | 0.300&nbsp;ms | 936 | 205.66 |
| `libhat/auto` | 1T | 0.349&nbsp;ms | 0.349&nbsp;ms | 806 | 44.82 |
| `libhat/auto` | 4T | 0.379&nbsp;ms | 0.420&nbsp;ms | 744 | 164.76 |
| `libhat/single` | 1T | 1.16&nbsp;ms | 1.17&nbsp;ms | 241 | 13.43 |
| `libhat/single` | 4T | 1.18&nbsp;ms | 1.30&nbsp;ms | 240 | 52.76 |
| `libhat/sse` | 1T | 0.688&nbsp;ms | 0.691&nbsp;ms | 407 | 22.71 |
| `libhat/sse` | 4T | 0.782&nbsp;ms | 0.702&nbsp;ms | 356 | 79.91 |
| `libhat/avx2` | 1T | 0.385&nbsp;ms | 0.382&nbsp;ms | 654 | 40.55 |
| `libhat/avx2` | 4T | 0.402&nbsp;ms | 0.412&nbsp;ms | 720 | 155.47 |
| `std::search` | 1T | 12.7&nbsp;ms | 12.8&nbsp;ms | 22 | 1.23 |
| `std::search` | 4T | 13.0&nbsp;ms | 12.5&nbsp;ms | 20 | 4.81 |

**32 MiB（`file_size=32Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.697&nbsp;ms | 0.703&nbsp;ms | 422 | **`44.83`** |
| `libhit/auto` | 4T | 1.07&nbsp;ms | 1.01&nbsp;ms | 248 | 117.17 |
| `libhit/scalar` | 1T | 3.62&nbsp;ms | 3.54&nbsp;ms | 75 | 8.63 |
| `libhit/scalar` | 4T | 3.84&nbsp;ms | 3.26&nbsp;ms | 72 | 32.57 |
| `libhit/sse2` | 1T | 0.793&nbsp;ms | 0.765&nbsp;ms | 347 | 39.40 |
| `libhit/sse2` | 4T | 1.03&nbsp;ms | 1.10&nbsp;ms | 284 | **`121.31`** |
| `libhit/sse41` | 1T | 0.780&nbsp;ms | 0.786&nbsp;ms | 358 | 40.05 |
| `libhit/sse41` | 4T | 1.05&nbsp;ms | 1.14&nbsp;ms | 260 | 119.12 |
| `libhit/avx2` | 1T | 0.727&nbsp;ms | 0.727&nbsp;ms | 387 | 42.99 |
| `libhit/avx2` | 4T | 1.05&nbsp;ms | 0.977&nbsp;ms | 256 | 119.28 |
| `libhat/auto` | 1T | 1.48&nbsp;ms | 1.52&nbsp;ms | 206 | 21.05 |
| `libhat/auto` | 4T | 2.10&nbsp;ms | 1.89&nbsp;ms | 124 | 59.57 |
| `libhat/single` | 1T | 2.94&nbsp;ms | 2.80&nbsp;ms | 95 | 10.63 |
| `libhat/single` | 4T | 3.18&nbsp;ms | 2.84&nbsp;ms | 88 | 39.33 |
| `libhat/sse` | 1T | 2.47&nbsp;ms | 2.33&nbsp;ms | 114 | 12.67 |
| `libhat/sse` | 4T | 2.54&nbsp;ms | 2.13&nbsp;ms | 88 | 49.14 |
| `libhat/avx2` | 1T | 1.44&nbsp;ms | 1.42&nbsp;ms | 198 | 21.68 |
| `libhat/avx2` | 4T | 1.80&nbsp;ms | 1.91&nbsp;ms | 164 | 69.55 |
| `std::search` | 1T | 24.9&nbsp;ms | 24.1&nbsp;ms | 11 | 1.25 |
| `std::search` | 4T | 26.8&nbsp;ms | 26.0&nbsp;ms | 12 | 4.66 |

**64 MiB（`file_size=64Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 2.33&nbsp;ms | 2.29&nbsp;ms | 123 | **`26.84`** |
| `libhit/auto` | 4T | 3.89&nbsp;ms | 3.08&nbsp;ms | 76 | 64.33 |
| `libhit/scalar` | 1T | 6.94&nbsp;ms | 6.81&nbsp;ms | 39 | 9.00 |
| `libhit/scalar` | 4T | 7.56&nbsp;ms | 6.94&nbsp;ms | 36 | 33.07 |
| `libhit/sse2` | 1T | 2.44&nbsp;ms | 2.29&nbsp;ms | 109 | 25.58 |
| `libhit/sse2` | 4T | 3.54&nbsp;ms | 3.29&nbsp;ms | 76 | 70.61 |
| `libhit/sse41` | 1T | 2.45&nbsp;ms | 2.37&nbsp;ms | 112 | 25.55 |
| `libhit/sse41` | 4T | 3.53&nbsp;ms | 3.47&nbsp;ms | 72 | **`70.76`** |
| `libhit/avx2` | 1T | 2.36&nbsp;ms | 2.35&nbsp;ms | 113 | 26.44 |
| `libhit/avx2` | 4T | 3.67&nbsp;ms | 3.91&nbsp;ms | 80 | 68.21 |
| `libhat/auto` | 1T | 3.73&nbsp;ms | 3.64&nbsp;ms | 73 | 16.76 |
| `libhat/auto` | 4T | 5.07&nbsp;ms | 5.58&nbsp;ms | 56 | 49.32 |
| `libhat/single` | 1T | 6.41&nbsp;ms | 6.39&nbsp;ms | 44 | 9.75 |
| `libhat/single` | 4T | 6.99&nbsp;ms | 6.25&nbsp;ms | 40 | 35.78 |
| `libhat/sse` | 1T | 4.47&nbsp;ms | 4.46&nbsp;ms | 63 | 13.98 |
| `libhat/sse` | 4T | 5.85&nbsp;ms | 6.01&nbsp;ms | 52 | 42.75 |
| `libhat/avx2` | 1T | 3.41&nbsp;ms | 3.12&nbsp;ms | 80 | 18.33 |
| `libhat/avx2` | 4T | 4.72&nbsp;ms | 4.17&nbsp;ms | 60 | 53.01 |
| `std::search` | 1T | 50.7&nbsp;ms | 46.9&nbsp;ms | 5 | 1.23 |
| `std::search` | 4T | 54.0&nbsp;ms | 43.0&nbsp;ms | 4 | 4.63 |

**128 MiB（`file_size=128Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 5.29&nbsp;ms | 5.41&nbsp;ms | 52 | **`23.61`** |
| `libhit/auto` | 4T | 7.10&nbsp;ms | 6.94&nbsp;ms | 36 | **`70.38`** |
| `libhit/scalar` | 1T | 14.0&nbsp;ms | 14.0&nbsp;ms | 19 | 8.91 |
| `libhit/scalar` | 4T | 15.2&nbsp;ms | 15.6&nbsp;ms | 20 | 32.83 |
| `libhit/sse2` | 1T | 5.60&nbsp;ms | 5.62&nbsp;ms | 50 | 22.30 |
| `libhit/sse2` | 4T | 7.43&nbsp;ms | 8.25&nbsp;ms | 36 | 67.33 |
| `libhit/sse41` | 1T | 5.52&nbsp;ms | 5.51&nbsp;ms | 51 | 22.64 |
| `libhit/sse41` | 4T | 7.51&nbsp;ms | 7.81&nbsp;ms | 40 | 66.58 |
| `libhit/avx2` | 1T | 5.31&nbsp;ms | 5.31&nbsp;ms | 53 | 23.53 |
| `libhit/avx2` | 4T | 7.12&nbsp;ms | 6.94&nbsp;ms | 36 | 70.27 |
| `libhat/auto` | 1T | 7.55&nbsp;ms | 7.35&nbsp;ms | 34 | 16.55 |
| `libhat/auto` | 4T | 9.37&nbsp;ms | 9.49&nbsp;ms | 28 | 53.36 |
| `libhat/single` | 1T | 13.1&nbsp;ms | 12.6&nbsp;ms | 21 | 9.57 |
| `libhat/single` | 4T | 14.2&nbsp;ms | 15.6&nbsp;ms | 20 | 35.20 |
| `libhat/sse` | 1T | 10.2&nbsp;ms | 9.90&nbsp;ms | 30 | 12.23 |
| `libhat/sse` | 4T | 11.9&nbsp;ms | 11.7&nbsp;ms | 20 | 42.17 |
| `libhat/avx2` | 1T | 7.35&nbsp;ms | 7.21&nbsp;ms | 39 | 17.01 |
| `libhat/avx2` | 4T | 10.3&nbsp;ms | 10.6&nbsp;ms | 28 | 48.62 |
| `std::search` | 1T | 105&nbsp;ms | 109&nbsp;ms | 3 | 1.19 |
| `std::search` | 4T | 107&nbsp;ms | 93.8&nbsp;ms | 4 | 4.68 |

**512 MiB（`file_size=512Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 22.5&nbsp;ms | 20.4&nbsp;ms | 13 | 22.22 |
| `libhit/auto` | 4T | 27.6&nbsp;ms | 23.4&nbsp;ms | 8 | **`72.38`** |
| `libhit/scalar` | 1T | 55.8&nbsp;ms | 53.1&nbsp;ms | 5 | 8.97 |
| `libhit/scalar` | 4T | 61.8&nbsp;ms | 54.7&nbsp;ms | 4 | 32.36 |
| `libhit/sse2` | 1T | 23.3&nbsp;ms | 23.4&nbsp;ms | 12 | 21.46 |
| `libhit/sse2` | 4T | 29.2&nbsp;ms | 29.3&nbsp;ms | 8 | 68.53 |
| `libhit/sse41` | 1T | 23.8&nbsp;ms | 23.4&nbsp;ms | 12 | 20.97 |
| `libhit/sse41` | 4T | 30.3&nbsp;ms | 31.2&nbsp;ms | 8 | 65.94 |
| `libhit/avx2` | 1T | 22.4&nbsp;ms | 21.6&nbsp;ms | 13 | **`22.36`** |
| `libhit/avx2` | 4T | 28.8&nbsp;ms | 27.3&nbsp;ms | 8 | 69.33 |
| `libhat/auto` | 1T | 30.2&nbsp;ms | 31.2&nbsp;ms | 9 | 16.56 |
| `libhat/auto` | 4T | 34.7&nbsp;ms | 37.1&nbsp;ms | 8 | 57.69 |
| `libhat/single` | 1T | 52.7&nbsp;ms | 53.1&nbsp;ms | 5 | 9.49 |
| `libhat/single` | 4T | 56.7&nbsp;ms | 46.9&nbsp;ms | 4 | 35.27 |
| `libhat/sse` | 1T | 40.9&nbsp;ms | 40.2&nbsp;ms | 7 | 12.22 |
| `libhat/sse` | 4T | 48.4&nbsp;ms | 46.9&nbsp;ms | 8 | 41.35 |
| `libhat/avx2` | 1T | 32.8&nbsp;ms | 33.0&nbsp;ms | 9 | 15.23 |
| `libhat/avx2` | 4T | 33.0&nbsp;ms | 31.2&nbsp;ms | 8 | 60.67 |
| `std::search` | 1T | 422&nbsp;ms | 422&nbsp;ms | 1 | 1.18 |
| `std::search` | 4T | 433&nbsp;ms | 438&nbsp;ms | 4 | 4.62 |

**1024 MiB（`file_size=1Gi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 45.6&nbsp;ms | 46.9&nbsp;ms | 6 | 21.94 |
| `libhit/auto` | 4T | 56.2&nbsp;ms | 62.5&nbsp;ms | 4 | **`71.23`** |
| `libhit/scalar` | 1T | 112&nbsp;ms | 115&nbsp;ms | 3 | 8.94 |
| `libhit/scalar` | 4T | 123&nbsp;ms | 125&nbsp;ms | 4 | 32.62 |
| `libhit/sse2` | 1T | 46.8&nbsp;ms | 46.9&nbsp;ms | 6 | 21.38 |
| `libhit/sse2` | 4T | 59.2&nbsp;ms | 62.5&nbsp;ms | 4 | 67.59 |
| `libhit/sse41` | 1T | 46.7&nbsp;ms | 46.9&nbsp;ms | 6 | 21.41 |
| `libhit/sse41` | 4T | 58.7&nbsp;ms | 62.5&nbsp;ms | 4 | 68.12 |
| `libhit/avx2` | 1T | 45.5&nbsp;ms | 46.9&nbsp;ms | 6 | **`21.96`** |
| `libhit/avx2` | 4T | 64.0&nbsp;ms | 62.5&nbsp;ms | 4 | 62.52 |
| `libhat/auto` | 1T | 61.0&nbsp;ms | 59.4&nbsp;ms | 5 | 16.38 |
| `libhat/auto` | 4T | 74.0&nbsp;ms | 78.1&nbsp;ms | 4 | 54.08 |
| `libhat/single` | 1T | 106&nbsp;ms | 104&nbsp;ms | 3 | 9.45 |
| `libhat/single` | 4T | 113&nbsp;ms | 125&nbsp;ms | 4 | 35.50 |
| `libhat/sse` | 1T | 79.0&nbsp;ms | 74.2&nbsp;ms | 4 | 12.66 |
| `libhat/sse` | 4T | 98.2&nbsp;ms | 89.8&nbsp;ms | 4 | 40.74 |
| `libhat/avx2` | 1T | 58.5&nbsp;ms | 58.6&nbsp;ms | 4 | 17.10 |
| `libhat/avx2` | 4T | 70.2&nbsp;ms | 78.1&nbsp;ms | 4 | 56.96 |
| `std::search` | 1T | 830&nbsp;ms | 797&nbsp;ms | 1 | 1.21 |
| `std::search` | 4T | 863&nbsp;ms | 859&nbsp;ms | 4 | 4.63 |

#### x86 · 精确字节模式（exact）

**4 MiB（`file_size=4Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.073&nbsp;ms | 0.075&nbsp;ms | 3939 | 53.50 |
| `libhit/auto` | 4T | 0.073&nbsp;ms | 0.067&nbsp;ms | 3752 | **`213.54`** |
| `libhit/scalar` | 1T | 0.465&nbsp;ms | 0.457&nbsp;ms | 615 | 8.39 |
| `libhit/scalar` | 4T | 0.474&nbsp;ms | 0.539&nbsp;ms | 580 | 33.00 |
| `libhit/avx2` | 1T | 0.071&nbsp;ms | 0.072&nbsp;ms | 3914 | **`55.00`** |
| `libhit/avx2` | 4T | 0.074&nbsp;ms | 0.074&nbsp;ms | 3812 | 211.77 |
| `libhat/auto` | 1T | 0.084&nbsp;ms | 0.081&nbsp;ms | 3469 | 46.71 |
| `libhat/auto` | 4T | 0.092&nbsp;ms | 0.103&nbsp;ms | 3028 | 169.66 |
| `std::search` | 1T | 0.311&nbsp;ms | 0.305&nbsp;ms | 922 | 12.58 |
| `std::search` | 4T | 0.330&nbsp;ms | 0.362&nbsp;ms | 864 | 47.35 |

**8 MiB（`file_size=8Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.146&nbsp;ms | 0.134&nbsp;ms | 1988 | 53.37 |
| `libhit/auto` | 4T | 0.151&nbsp;ms | 0.131&nbsp;ms | 1904 | 207.55 |
| `libhit/scalar` | 1T | 0.942&nbsp;ms | 0.845&nbsp;ms | 296 | 8.29 |
| `libhit/scalar` | 4T | 0.948&nbsp;ms | 1.04&nbsp;ms | 300 | 32.96 |
| `libhit/avx2` | 1T | 0.143&nbsp;ms | 0.144&nbsp;ms | 1954 | **`54.64`** |
| `libhit/avx2` | 4T | 0.148&nbsp;ms | 0.139&nbsp;ms | 1912 | **`211.26`** |
| `libhat/auto` | 1T | 0.169&nbsp;ms | 0.171&nbsp;ms | 1643 | 46.28 |
| `libhat/auto` | 4T | 0.188&nbsp;ms | 0.164&nbsp;ms | 1520 | 166.04 |
| `std::search` | 1T | 0.618&nbsp;ms | 0.604&nbsp;ms | 440 | 12.63 |
| `std::search` | 4T | 0.636&nbsp;ms | 0.573&nbsp;ms | 436 | 49.14 |

**16 MiB（`file_size=16Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.289&nbsp;ms | 0.246&nbsp;ms | 953 | 54.07 |
| `libhit/auto` | 4T | 0.301&nbsp;ms | 0.265&nbsp;ms | 944 | 207.79 |
| `libhit/scalar` | 1T | 1.83&nbsp;ms | 1.84&nbsp;ms | 161 | 8.56 |
| `libhit/scalar` | 4T | 1.91&nbsp;ms | 1.64&nbsp;ms | 152 | 32.72 |
| `libhit/avx2` | 1T | 0.288&nbsp;ms | 0.290&nbsp;ms | 917 | **`54.26`** |
| `libhit/avx2` | 4T | 0.298&nbsp;ms | 0.326&nbsp;ms | 960 | **`209.98`** |
| `libhat/auto` | 1T | 0.352&nbsp;ms | 0.363&nbsp;ms | 775 | 44.34 |
| `libhat/auto` | 4T | 0.386&nbsp;ms | 0.349&nbsp;ms | 716 | 161.99 |
| `std::search` | 1T | 1.26&nbsp;ms | 1.20&nbsp;ms | 222 | 12.38 |
| `std::search` | 4T | 1.30&nbsp;ms | 1.16&nbsp;ms | 216 | 48.21 |

**32 MiB（`file_size=32Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 0.726&nbsp;ms | 0.690&nbsp;ms | 385 | **`43.06`** |
| `libhit/auto` | 4T | 1.06&nbsp;ms | 1.01&nbsp;ms | 248 | **`117.41`** |
| `libhit/scalar` | 1T | 3.53&nbsp;ms | 3.62&nbsp;ms | 82 | 8.85 |
| `libhit/scalar` | 4T | 3.81&nbsp;ms | 4.11&nbsp;ms | 76 | 32.85 |
| `libhit/avx2` | 1T | 0.741&nbsp;ms | 0.695&nbsp;ms | 382 | 42.17 |
| `libhit/avx2` | 4T | 1.07&nbsp;ms | 1.15&nbsp;ms | 272 | 116.49 |
| `libhat/auto` | 1T | 1.36&nbsp;ms | 1.38&nbsp;ms | 215 | 22.95 |
| `libhat/auto` | 4T | 1.72&nbsp;ms | 1.91&nbsp;ms | 164 | 72.69 |
| `std::search` | 1T | 3.00&nbsp;ms | 2.91&nbsp;ms | 86 | 10.40 |
| `std::search` | 4T | 3.03&nbsp;ms | 2.72&nbsp;ms | 92 | 41.24 |

**64 MiB（`file_size=64Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 2.39&nbsp;ms | 2.33&nbsp;ms | 114 | 26.11 |
| `libhit/auto` | 4T | 3.52&nbsp;ms | 3.12&nbsp;ms | 80 | 70.94 |
| `libhit/scalar` | 1T | 6.95&nbsp;ms | 6.81&nbsp;ms | 39 | 8.99 |
| `libhit/scalar` | 4T | 7.59&nbsp;ms | 8.68&nbsp;ms | 36 | 32.93 |
| `libhit/avx2` | 1T | 2.37&nbsp;ms | 2.47&nbsp;ms | 114 | **`26.41`** |
| `libhit/avx2` | 4T | 3.51&nbsp;ms | 3.47&nbsp;ms | 72 | **`71.32`** |
| `libhat/auto` | 1T | 3.32&nbsp;ms | 3.20&nbsp;ms | 83 | 18.82 |
| `libhat/auto` | 4T | 4.69&nbsp;ms | 4.81&nbsp;ms | 52 | 53.25 |
| `std::search` | 1T | 6.01&nbsp;ms | 5.98&nbsp;ms | 47 | 10.40 |
| `std::search` | 4T | 6.78&nbsp;ms | 7.10&nbsp;ms | 44 | 36.85 |

**128 MiB（`file_size=128Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 5.39&nbsp;ms | 5.31&nbsp;ms | 53 | **`23.21`** |
| `libhit/auto` | 4T | 7.24&nbsp;ms | 6.25&nbsp;ms | 40 | **`69.05`** |
| `libhit/scalar` | 1T | 14.5&nbsp;ms | 14.8&nbsp;ms | 19 | 8.60 |
| `libhit/scalar` | 4T | 15.3&nbsp;ms | 15.6&nbsp;ms | 16 | 32.60 |
| `libhit/avx2` | 1T | 5.50&nbsp;ms | 5.31&nbsp;ms | 53 | 22.72 |
| `libhit/avx2` | 4T | 8.36&nbsp;ms | 7.81&nbsp;ms | 40 | 59.78 |
| `libhat/auto` | 1T | 7.08&nbsp;ms | 6.86&nbsp;ms | 41 | 17.65 |
| `libhat/auto` | 4T | 9.64&nbsp;ms | 9.55&nbsp;ms | 36 | 51.88 |
| `std::search` | 1T | 12.3&nbsp;ms | 12.2&nbsp;ms | 23 | 10.14 |
| `std::search` | 4T | 13.7&nbsp;ms | 13.0&nbsp;ms | 24 | 36.41 |

**512 MiB（`file_size=512Mi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 22.5&nbsp;ms | 20.4&nbsp;ms | 13 | **`22.17`** |
| `libhit/auto` | 4T | 30.7&nbsp;ms | 31.2&nbsp;ms | 8 | **`65.22`** |
| `libhit/scalar` | 1T | 59.6&nbsp;ms | 56.2&nbsp;ms | 5 | 8.39 |
| `libhit/scalar` | 4T | 62.4&nbsp;ms | 62.5&nbsp;ms | 4 | 32.06 |
| `libhit/avx2` | 1T | 22.6&nbsp;ms | 21.6&nbsp;ms | 13 | 22.15 |
| `libhit/avx2` | 4T | 32.9&nbsp;ms | 35.2&nbsp;ms | 8 | 60.75 |
| `libhat/auto` | 1T | 31.3&nbsp;ms | 29.7&nbsp;ms | 10 | 15.98 |
| `libhat/auto` | 4T | 37.1&nbsp;ms | 35.2&nbsp;ms | 8 | 53.97 |
| `std::search` | 1T | 49.0&nbsp;ms | 50.0&nbsp;ms | 5 | 10.20 |
| `std::search` | 4T | 51.6&nbsp;ms | 46.9&nbsp;ms | 4 | 38.74 |

**1024 MiB（`file_size=1Gi`）**

| 实&#8288;现 | 线&#8288;程 | Time | CPU | Iterations | 吞&#8288;吐&#8288;量&nbsp;(GiB/s) |
| --- | :---: | ---: | ---: | ---: | ---: |
| `libhit/auto` | 1T | 45.4&nbsp;ms | 44.3&nbsp;ms | 6 | 22.01 |
| `libhit/auto` | 4T | 56.9&nbsp;ms | 62.5&nbsp;ms | 4 | **`70.30`** |
| `libhit/scalar` | 1T | 117&nbsp;ms | 117&nbsp;ms | 2 | 8.52 |
| `libhit/scalar` | 4T | 125&nbsp;ms | 121&nbsp;ms | 4 | 31.91 |
| `libhit/avx2` | 1T | 45.3&nbsp;ms | 46.9&nbsp;ms | 6 | **`22.09`** |
| `libhit/avx2` | 4T | 59.4&nbsp;ms | 62.5&nbsp;ms | 4 | 67.33 |
| `libhat/auto` | 1T | 70.4&nbsp;ms | 70.3&nbsp;ms | 4 | 14.20 |
| `libhat/auto` | 4T | 90.3&nbsp;ms | 89.8&nbsp;ms | 4 | 44.29 |
| `std::search` | 1T | 99.9&nbsp;ms | 99.0&nbsp;ms | 3 | 10.01 |
| `std::search` | 4T | 104&nbsp;ms | 109&nbsp;ms | 4 | 38.43 |

</details>

---

## 五、2-gram 位图索引（`hex_bitmap.hpp`）x64 实测（2026-12-31）

基于最新 `benchmark/main.cc`（默认参数，Release x64，32 逻辑核 / L3 36 MiB，目标埋在末尾最坏位置，**单位为自动缩放的 IEC `GiB/s` / `TiB/s`**），将预建位图索引（`bitmap/tile`、`bitmap/word`）与无索引全量扫描（`libhit/auto`、`libhat/auto`、`std_search`）同台对比（索引构建在计时循环外完成，仅测查询阶段）。

### 5.1 通配符模式（`wildcard`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `std_search`<br>(1T) | `bitmap/word`<br>(1T) | `bitmap/tile`<br>(1T) | `bitmap/tile`<br>vs&nbsp;`word` | `bitmap/tile`<br>(4T) | `bitmap/word`<br>(4T) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 55.36&nbsp;GiB/s | 49.93&nbsp;GiB/s | 1.51&nbsp;GiB/s | 4.18&nbsp;TiB/s | **`4.37 TiB/s`** | 1.05× | 22.40&nbsp;TiB/s | **`26.15 TiB/s`** |
| 8&nbsp;MiB | 56.19&nbsp;GiB/s | 46.86&nbsp;GiB/s | 1.50&nbsp;GiB/s | 11.54&nbsp;TiB/s | **`13.24 TiB/s`** | 1.15× | **`48.43 TiB/s`** | 34.88&nbsp;TiB/s |
| 16&nbsp;MiB | 53.91&nbsp;GiB/s | 43.42&nbsp;GiB/s | 1.42&nbsp;GiB/s | **`18.67 TiB/s`** | 14.70&nbsp;TiB/s | 0.79× | **`84.71 TiB/s`** | 70.45&nbsp;TiB/s |
| 32&nbsp;MiB | 37.90&nbsp;GiB/s | 21.50&nbsp;GiB/s | 1.41&nbsp;GiB/s | **`30.67 TiB/s`** | 25.23&nbsp;TiB/s | 0.82× | **`133.90 TiB/s`** | 116.71&nbsp;TiB/s |
| 64&nbsp;MiB | 23.08&nbsp;GiB/s | 18.87&nbsp;GiB/s | 1.40&nbsp;GiB/s | 18.56&nbsp;TiB/s | **`50.46 TiB/s`** | **2.72×** | **`186.50 TiB/s`** | 61.64&nbsp;TiB/s |
| 128&nbsp;MiB | 21.48&nbsp;GiB/s | 17.35&nbsp;GiB/s | 1.42&nbsp;GiB/s | 11.66&nbsp;TiB/s | **`61.52 TiB/s`** | **5.28×** | **`235.00 TiB/s`** | 39.70&nbsp;TiB/s |
| 512&nbsp;MiB | 17.75&nbsp;GiB/s | 16.51&nbsp;GiB/s | 1.39&nbsp;GiB/s | 8.11&nbsp;TiB/s | **`59.96 TiB/s`** | **7.39×** | **`241.39 TiB/s`** | 33.28&nbsp;TiB/s |
| 1024&nbsp;MiB | 22.94&nbsp;GiB/s | 16.69&nbsp;GiB/s | 1.41&nbsp;GiB/s | 7.67&nbsp;TiB/s | **`46.36 TiB/s`** | **6.05×** | **`186.17 TiB/s`** | 31.00&nbsp;TiB/s |

### 5.2 精确字节模式（`exact`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `std_search`<br>(1T) | `bitmap/word`<br>(1T) | `bitmap/tile`<br>(1T) | `bitmap/tile`<br>vs&nbsp;`word` | `bitmap/tile`<br>(4T) | `bitmap/word`<br>(4T) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 58.99&nbsp;GiB/s | 51.10&nbsp;GiB/s | 12.28&nbsp;GiB/s | **`5.60 TiB/s`** | 5.42&nbsp;TiB/s | 0.97× | **`19.48 TiB/s`** | 19.37&nbsp;TiB/s |
| 8&nbsp;MiB | 58.61&nbsp;GiB/s | 48.42&nbsp;GiB/s | 12.06&nbsp;GiB/s | 9.46&nbsp;TiB/s | **`10.27 TiB/s`** | 1.09× | **`33.44 TiB/s`** | 32.00&nbsp;TiB/s |
| 16&nbsp;MiB | 58.54&nbsp;GiB/s | 43.35&nbsp;GiB/s | 11.75&nbsp;GiB/s | 16.34&nbsp;TiB/s | **`18.67 TiB/s`** | 1.14× | **`65.62 TiB/s`** | 53.52&nbsp;TiB/s |
| 32&nbsp;MiB | 36.15&nbsp;GiB/s | 21.79&nbsp;GiB/s | 10.39&nbsp;GiB/s | 26.04&nbsp;TiB/s | **`30.40 TiB/s`** | 1.17× | **`111.16 TiB/s`** | 85.94&nbsp;TiB/s |
| 64&nbsp;MiB | 25.31&nbsp;GiB/s | 18.82&nbsp;GiB/s | 10.26&nbsp;GiB/s | 18.17&nbsp;TiB/s | **`44.93 TiB/s`** | **2.47×** | **`162.28 TiB/s`** | 59.33&nbsp;TiB/s |
| 128&nbsp;MiB | 23.89&nbsp;GiB/s | 17.08&nbsp;GiB/s | 9.38&nbsp;GiB/s | 10.91&nbsp;TiB/s | **`57.22 TiB/s`** | **5.24×** | **`218.37 TiB/s`** | 36.42&nbsp;TiB/s |
| 512&nbsp;MiB | 23.81&nbsp;GiB/s | 16.47&nbsp;GiB/s | 9.97&nbsp;GiB/s | 7.66&nbsp;TiB/s | **`64.31 TiB/s`** | **8.40×** | **`243.92 TiB/s`** | 31.17&nbsp;TiB/s |
| 1024&nbsp;MiB | 22.98&nbsp;GiB/s | 16.45&nbsp;GiB/s | 9.78&nbsp;GiB/s | 6.93&nbsp;TiB/s | **`49.36 TiB/s`** | **7.12×** | **`192.61 TiB/s`** | 28.82&nbsp;TiB/s |

**核心结论**
- **相对无索引扫描**：在 1024 MiB（1 GiB）最坏末尾命中下，`bitmap/tile`（1T）耗时仅 **0.020–0.021 ms**，等效吞吐量达 **46–49 TiB/s**（相对 `libhit/auto` 约 **2,070×–2,200×**，相对 `std_search` 超 **33,000×**）；4T 峰值在 512 MiB 达 **241–244 TiB/s**。
- **`tile_layout` vs `word_layout`**：在 ≤ 32 MiB（索引较小、缓存命中高）时两者接近；一旦 ≥ 64 MiB，`word_layout` 因跨 word 512 KiB 大步长跳跃导致缓存/TLB 失效吞吐骤降，而 **`tile_layout` 因同 key 最多 64 个 word 连续存放，保持 5.2×–8.4× 的显著领先**。

<details>
<summary>展开查看本次（2026-12-31）x64 汇总表与 bitmap 原始延迟数据</summary>

```text
===============================================================================================================================
Summary [wildcard] Throughput   (* = fastest per thread/size)
-------------------------------------------------------------------------------------------------------------------------------
Implementation   Thr |           4M           8M          16M          32M          64M         128M         512M        1024M
-------------------------------------------------------------------------------------------------------------------------------
libhit/auto       1T |  55.36GiB/s   56.19GiB/s   53.91GiB/s   37.90GiB/s   23.08GiB/s   21.48GiB/s   17.75GiB/s   22.94GiB/s 
libhit/scalar     1T |  18.03GiB/s   18.54GiB/s   18.24GiB/s   17.58GiB/s   15.95GiB/s   15.41GiB/s   15.45GiB/s   15.73GiB/s 
libhit/sse2       1T |  51.39GiB/s   51.05GiB/s   49.99GiB/s   34.81GiB/s   23.66GiB/s   22.29GiB/s   21.58GiB/s   21.43GiB/s 
libhit/sse41      1T |  50.18GiB/s   49.27GiB/s   48.62GiB/s   36.33GiB/s   23.87GiB/s   21.92GiB/s   21.53GiB/s   21.41GiB/s 
libhit/avx2       1T |  55.77GiB/s   54.53GiB/s   53.52GiB/s   39.17GiB/s   25.84GiB/s   23.86GiB/s   23.39GiB/s   22.96GiB/s 
libhat/auto       1T |  49.93GiB/s   46.86GiB/s   43.42GiB/s   21.50GiB/s   18.87GiB/s   17.35GiB/s   16.51GiB/s   16.69GiB/s 
libhat/single     1T |  16.19GiB/s   15.77GiB/s   14.80GiB/s   11.30GiB/s   10.59GiB/s   10.47GiB/s   10.30GiB/s   10.42GiB/s 
libhat/sse        1T |  27.07GiB/s   26.49GiB/s   23.95GiB/s   15.71GiB/s   15.03GiB/s   14.71GiB/s   13.95GiB/s   14.85GiB/s 
libhat/avx2       1T |  51.31GiB/s   50.73GiB/s   43.82GiB/s   22.04GiB/s   19.49GiB/s   17.42GiB/s   17.68GiB/s   18.15GiB/s 
std_search        1T |   1.51GiB/s    1.50GiB/s    1.42GiB/s    1.41GiB/s    1.40GiB/s    1.42GiB/s    1.39GiB/s    1.41GiB/s 
bitmap/tile       1T |   4.37TiB/s*  13.24TiB/s*  14.70TiB/s   25.23TiB/s   50.46TiB/s*  61.52TiB/s*  59.96TiB/s*  46.36TiB/s*
bitmap/word       1T |   4.18TiB/s   11.54TiB/s   18.67TiB/s*  30.67TiB/s*  18.56TiB/s   11.66TiB/s    8.11TiB/s    7.67TiB/s 
-------------------------------------------------------------------------------------------------------------------------------
libhit/auto       4T | 210.31GiB/s  218.13GiB/s  203.60GiB/s   96.86GiB/s   70.08GiB/s   70.58GiB/s   34.17GiB/s   67.52GiB/s 
libhit/scalar     4T |  71.45GiB/s   72.10GiB/s   71.05GiB/s   63.37GiB/s   56.61GiB/s   56.99GiB/s   57.27GiB/s   50.91GiB/s 
libhit/sse2       4T | 197.81GiB/s  199.87GiB/s  197.17GiB/s   99.75GiB/s   67.74GiB/s   70.45GiB/s   64.62GiB/s   64.16GiB/s 
libhit/sse41      4T | 189.97GiB/s  190.07GiB/s  189.70GiB/s   99.00GiB/s   68.86GiB/s   70.12GiB/s   67.54GiB/s   64.95GiB/s 
libhit/avx2       4T | 216.22GiB/s  219.12GiB/s  214.62GiB/s  101.98GiB/s   69.01GiB/s   65.77GiB/s   63.68GiB/s   65.12GiB/s 
libhat/auto       4T | 192.11GiB/s  179.68GiB/s  170.98GiB/s   72.55GiB/s   58.19GiB/s   60.32GiB/s   57.54GiB/s   59.01GiB/s 
libhat/single     4T |  62.42GiB/s   62.16GiB/s   58.38GiB/s   41.79GiB/s   38.96GiB/s   39.31GiB/s   38.59GiB/s   39.26GiB/s 
libhat/sse        4T | 101.67GiB/s  100.73GiB/s   96.40GiB/s   55.41GiB/s   48.69GiB/s   49.00GiB/s   49.20GiB/s   49.68GiB/s 
libhat/avx2       4T | 187.97GiB/s  181.86GiB/s  165.34GiB/s   72.85GiB/s   60.07GiB/s   58.57GiB/s   58.25GiB/s   58.66GiB/s 
std_search        4T |   5.67GiB/s    5.76GiB/s    5.68GiB/s    5.53GiB/s    5.61GiB/s    5.41GiB/s    5.56GiB/s    5.56GiB/s 
bitmap/tile       4T |  22.40TiB/s   48.43TiB/s*  84.71TiB/s* 133.90TiB/s* 186.50TiB/s* 235.00TiB/s* 241.39TiB/s* 186.17TiB/s*
bitmap/word       4T |  26.15TiB/s*  34.88TiB/s   70.45TiB/s  116.71TiB/s   61.64TiB/s   39.70TiB/s   33.28TiB/s   31.00TiB/s 
===============================================================================================================================

===============================================================================================================================
Summary [exact] Throughput   (* = fastest per thread/size)
-------------------------------------------------------------------------------------------------------------------------------
Implementation   Thr |           4M           8M          16M          32M          64M         128M         512M        1024M
-------------------------------------------------------------------------------------------------------------------------------
libhit/auto       1T |  58.99GiB/s   58.61GiB/s   58.54GiB/s   36.15GiB/s   25.31GiB/s   23.89GiB/s   23.81GiB/s   22.98GiB/s 
libhit/scalar     1T |  18.54GiB/s   18.77GiB/s   18.53GiB/s   17.30GiB/s   16.47GiB/s   16.01GiB/s   15.75GiB/s   15.86GiB/s 
libhit/avx2       1T |  57.82GiB/s   58.55GiB/s   58.79GiB/s   43.65GiB/s   28.17GiB/s   25.34GiB/s   24.25GiB/s   24.35GiB/s 
libhat/auto       1T |  51.10GiB/s   48.42GiB/s   43.35GiB/s   21.79GiB/s   18.82GiB/s   17.08GiB/s   16.47GiB/s   16.45GiB/s 
std_search        1T |  12.28GiB/s   12.06GiB/s   11.75GiB/s   10.39GiB/s   10.26GiB/s    9.38GiB/s    9.97GiB/s    9.78GiB/s 
bitmap/tile       1T |   5.42TiB/s   10.27TiB/s*  18.67TiB/s*  30.40TiB/s*  44.93TiB/s*  57.22TiB/s*  64.31TiB/s*  49.36TiB/s*
bitmap/word       1T |   5.60TiB/s*   9.46TiB/s   16.34TiB/s   26.04TiB/s   18.17TiB/s   10.91TiB/s    7.66TiB/s    6.93TiB/s 
-------------------------------------------------------------------------------------------------------------------------------
libhit/auto       4T | 227.04GiB/s  215.04GiB/s  217.62GiB/s   94.21GiB/s   60.85GiB/s   67.53GiB/s   68.89GiB/s   63.09GiB/s 
libhit/scalar     4T |  72.05GiB/s   71.47GiB/s   70.84GiB/s   64.30GiB/s   57.53GiB/s   56.36GiB/s   57.71GiB/s   57.24GiB/s 
libhit/avx2       4T | 228.54GiB/s  227.70GiB/s  224.65GiB/s  114.37GiB/s   71.90GiB/s   71.42GiB/s   72.38GiB/s   69.39GiB/s 
libhat/auto       4T | 196.40GiB/s  188.12GiB/s  176.05GiB/s   77.09GiB/s   61.63GiB/s   61.70GiB/s   53.02GiB/s   59.84GiB/s 
std_search        4T |  47.95GiB/s   47.97GiB/s   47.40GiB/s   40.88GiB/s   39.78GiB/s   34.63GiB/s   38.17GiB/s   38.13GiB/s 
bitmap/tile       4T |  19.48TiB/s*  33.44TiB/s*  65.62TiB/s* 111.16TiB/s* 162.28TiB/s* 218.37TiB/s* 243.92TiB/s* 192.61TiB/s*
bitmap/word       4T |  19.37TiB/s   32.00TiB/s   53.52TiB/s   85.94TiB/s   59.33TiB/s   36.42TiB/s   31.17TiB/s   28.82TiB/s 
===============================================================================================================================

=============================================================================================================================
Speedup Summary (higher = libhit faster)
-----------------------------------------------------------------------------------------------------------------------------
Comparison                             Thr |        4M        8M       16M       32M       64M      128M      512M     1024M
-----------------------------------------------------------------------------------------------------------------------------
wildcard: libhit/auto vs libhat/auto    1T |     1.11x     1.20x     1.24x     1.76x     1.22x     1.24x     1.07x     1.37x
wildcard: libhit/auto vs libhat/auto    4T |     1.09x     1.21x     1.19x     1.34x     1.20x     1.17x     0.59x     1.14x
wildcard: libhit/auto vs std_search     1T |    36.73x    37.55x    37.93x    26.93x    16.46x    15.11x    12.73x    16.29x
wildcard: libhit/auto vs std_search     4T |    37.06x    37.87x    35.85x    17.53x    12.50x    13.04x     6.14x    12.15x
exact:    libhit/auto vs libhat/auto    1T |     1.15x     1.21x     1.35x     1.66x     1.35x     1.40x     1.45x     1.40x
exact:    libhit/auto vs libhat/auto    4T |     1.16x     1.14x     1.24x     1.22x     0.99x     1.09x     1.30x     1.05x
exact:    libhit/auto vs std_search     1T |     4.81x     4.86x     4.98x     3.48x     2.47x     2.55x     2.39x     2.35x
exact:    libhit/auto vs std_search     4T |     4.73x     4.48x     4.59x     2.30x     1.53x     1.95x     1.80x     1.65x
=============================================================================================================================
```

**bitmap 原始延迟（1T / 4T，4 MiB ～ 1024 MiB）**

```text
wildcard/bitmap/tile/MiB:4/real_time/threads:1           0.001 ms        0.001 ms       777535      4.36754TiB/s        4Mi
wildcard/bitmap/tile/MiB:4/real_time/threads:4           0.001 ms        0.001 ms      1237520      22.3973TiB/s        4Mi
wildcard/bitmap/tile/MiB:8/real_time/threads:1           0.001 ms        0.001 ms      1234069      13.2428TiB/s        8Mi
wildcard/bitmap/tile/MiB:8/real_time/threads:4           0.001 ms        0.001 ms      1091852      48.4332TiB/s        8Mi
wildcard/bitmap/tile/MiB:16/real_time/threads:1          0.001 ms        0.001 ms       687681      14.6987TiB/s       16Mi
wildcard/bitmap/tile/MiB:16/real_time/threads:4          0.001 ms        0.001 ms       945388      84.7129TiB/s       16Mi
wildcard/bitmap/tile/MiB:32/real_time/threads:1          0.001 ms        0.001 ms       578387      25.2254TiB/s       32Mi
wildcard/bitmap/tile/MiB:32/real_time/threads:4          0.001 ms        0.001 ms       770824      133.902TiB/s       32Mi
wildcard/bitmap/tile/MiB:64/real_time/threads:1          0.001 ms        0.001 ms       579490      50.4641TiB/s       64Mi
wildcard/bitmap/tile/MiB:64/real_time/threads:4          0.001 ms        0.001 ms       547776      186.498TiB/s       64Mi
wildcard/bitmap/tile/MiB:128/real_time/threads:1         0.002 ms        0.002 ms       354755      61.5199TiB/s      128Mi
wildcard/bitmap/tile/MiB:128/real_time/threads:4         0.002 ms        0.002 ms       335256      235.002TiB/s      128Mi
wildcard/bitmap/tile/MiB:512/real_time/threads:1         0.008 ms        0.008 ms        86536      59.9562TiB/s      512Mi
wildcard/bitmap/tile/MiB:512/real_time/threads:4         0.008 ms        0.008 ms        85540       241.39TiB/s      512Mi
wildcard/bitmap/tile/MiB:1024/real_time/threads:1        0.021 ms        0.021 ms        34161       46.357TiB/s        1Gi
wildcard/bitmap/tile/MiB:1024/real_time/threads:4        0.021 ms        0.020 ms        32472      186.174TiB/s        1Gi
wildcard/bitmap/word/MiB:4/real_time/threads:1           0.001 ms        0.001 ms       787521       4.1761TiB/s        4Mi
wildcard/bitmap/word/MiB:4/real_time/threads:4           0.001 ms        0.001 ms      1215148      26.1498TiB/s        4Mi
wildcard/bitmap/word/MiB:8/real_time/threads:1           0.001 ms        0.001 ms      1089162      11.5433TiB/s        8Mi
wildcard/bitmap/word/MiB:8/real_time/threads:4           0.001 ms        0.001 ms       860324      34.8805TiB/s        8Mi
wildcard/bitmap/word/MiB:16/real_time/threads:1          0.001 ms        0.001 ms       836770      18.6742TiB/s       16Mi
wildcard/bitmap/word/MiB:16/real_time/threads:4          0.001 ms        0.001 ms       689944      70.4455TiB/s       16Mi
wildcard/bitmap/word/MiB:32/real_time/threads:1          0.001 ms        0.001 ms       722589      30.6737TiB/s       32Mi
wildcard/bitmap/word/MiB:32/real_time/threads:4          0.001 ms        0.001 ms       663220      116.712TiB/s       32Mi
wildcard/bitmap/word/MiB:64/real_time/threads:1          0.003 ms        0.003 ms       214154      18.5648TiB/s       64Mi
wildcard/bitmap/word/MiB:64/real_time/threads:4          0.004 ms        0.004 ms       176760       61.639TiB/s       64Mi
wildcard/bitmap/word/MiB:128/real_time/threads:1         0.010 ms        0.010 ms        66658      11.6559TiB/s      128Mi
wildcard/bitmap/word/MiB:128/real_time/threads:4         0.012 ms        0.012 ms        55016      39.7027TiB/s      128Mi
wildcard/bitmap/word/MiB:512/real_time/threads:1         0.060 ms        0.059 ms        11656      8.11388TiB/s      512Mi
wildcard/bitmap/word/MiB:512/real_time/threads:4         0.059 ms        0.061 ms        11988      33.2833TiB/s      512Mi
wildcard/bitmap/word/MiB:1024/real_time/threads:1        0.127 ms        0.128 ms         5619      7.66572TiB/s        1Gi
wildcard/bitmap/word/MiB:1024/real_time/threads:4        0.126 ms        0.129 ms         5344      31.0025TiB/s        1Gi
exact/bitmap/tile/MiB:4/real_time/threads:1              0.001 ms        0.001 ms       975536      5.41933TiB/s        4Mi
exact/bitmap/tile/MiB:4/real_time/threads:4              0.001 ms        0.001 ms       902244      19.4763TiB/s        4Mi
exact/bitmap/tile/MiB:8/real_time/threads:1              0.001 ms        0.001 ms       890300      10.2703TiB/s        8Mi
exact/bitmap/tile/MiB:8/real_time/threads:4              0.001 ms        0.001 ms       751892      33.4387TiB/s        8Mi
exact/bitmap/tile/MiB:16/real_time/threads:1             0.001 ms        0.001 ms       820625      18.6691TiB/s       16Mi
exact/bitmap/tile/MiB:16/real_time/threads:4             0.001 ms        0.001 ms       688540      65.6178TiB/s       16Mi
exact/bitmap/tile/MiB:32/real_time/threads:1             0.001 ms        0.001 ms       698821      30.4024TiB/s       32Mi
exact/bitmap/tile/MiB:32/real_time/threads:4             0.001 ms        0.001 ms       637688      111.155TiB/s       32Mi
exact/bitmap/tile/MiB:64/real_time/threads:1             0.001 ms        0.001 ms       517184      44.9298TiB/s       64Mi
exact/bitmap/tile/MiB:64/real_time/threads:4             0.002 ms        0.001 ms       481140      162.277TiB/s       64Mi
exact/bitmap/tile/MiB:128/real_time/threads:1            0.002 ms        0.002 ms       331117      57.2158TiB/s      128Mi
exact/bitmap/tile/MiB:128/real_time/threads:4            0.002 ms        0.002 ms       322224       218.37TiB/s      128Mi
exact/bitmap/tile/MiB:512/real_time/threads:1            0.008 ms        0.007 ms        92837      64.3132TiB/s      512Mi
exact/bitmap/tile/MiB:512/real_time/threads:4            0.008 ms        0.008 ms        87804      243.923TiB/s      512Mi
exact/bitmap/tile/MiB:1024/real_time/threads:1           0.020 ms        0.019 ms        35291       49.358TiB/s        1Gi
exact/bitmap/tile/MiB:1024/real_time/threads:4           0.020 ms        0.019 ms        33624      192.613TiB/s        1Gi
exact/bitmap/word/MiB:4/real_time/threads:1              0.001 ms        0.001 ms      1036349      5.59763TiB/s        4Mi
exact/bitmap/word/MiB:4/real_time/threads:4              0.001 ms        0.001 ms       916728      19.3712TiB/s        4Mi
exact/bitmap/word/MiB:8/real_time/threads:1              0.001 ms        0.001 ms       869254      9.46059TiB/s        8Mi
exact/bitmap/word/MiB:8/real_time/threads:4              0.001 ms        0.001 ms       739884       32.003TiB/s        8Mi
exact/bitmap/word/MiB:16/real_time/threads:1             0.001 ms        0.001 ms       738956      16.3381TiB/s       16Mi
exact/bitmap/word/MiB:16/real_time/threads:4             0.001 ms        0.001 ms       632196      53.5226TiB/s       16Mi
exact/bitmap/word/MiB:32/real_time/threads:1             0.001 ms        0.001 ms       586437      26.0372TiB/s       32Mi
exact/bitmap/word/MiB:32/real_time/threads:4             0.001 ms        0.001 ms       552712       85.943TiB/s       32Mi
exact/bitmap/word/MiB:64/real_time/threads:1             0.003 ms        0.003 ms       204095      18.1694TiB/s       64Mi
exact/bitmap/word/MiB:64/real_time/threads:4             0.004 ms        0.004 ms       170732      59.3326TiB/s       64Mi
exact/bitmap/word/MiB:128/real_time/threads:1            0.011 ms        0.011 ms        57781      10.9092TiB/s      128Mi
exact/bitmap/word/MiB:128/real_time/threads:4            0.013 ms        0.014 ms        52696      36.4242TiB/s      128Mi
exact/bitmap/word/MiB:512/real_time/threads:1            0.064 ms        0.060 ms        10865      7.65817TiB/s      512Mi
exact/bitmap/word/MiB:512/real_time/threads:4            0.063 ms        0.061 ms        11244      31.1668TiB/s      512Mi
exact/bitmap/word/MiB:1024/real_time/threads:1           0.141 ms        0.136 ms         4951      6.93293TiB/s        1Gi
exact/bitmap/word/MiB:1024/real_time/threads:4           0.136 ms        0.136 ms         5060      28.8206TiB/s        1Gi
```

</details>

---

## 六、YARA 核心算法（`yara/ac`）x64 & x86 实测对比（2026-12-31）

仅链接 `third-party/yara` 的 **7 个纯核心 `.c` 文件**（`ahocorasick.c`、`arena.c`、`atoms.c`、`bitmask.c`、`mem.c`、`stack.c`、`stream.c`，不含 `compiler.c`、`rules.c`、`exec.c`、`scanner.c`、`libyara.c` 及任何业务模块）：使用 `yr_atoms_extract_from_string` + `yr_atoms_heuristic_quality` 提取最高质量 atom，经 `yr_ac_automaton_create` / `yr_ac_add_string` / `yr_ac_compile` 构建真实 `YR_AC_TRANSITION` 状态转移表，并在计时循环内直接执行原版 Aho-Corasick 转移循环 + 内联校验（无回调/超时/匹配链表开销）。

> 注：测试参数为 `Release` / `--benchmark_min_time=0.1s` / 32 逻辑核 / L3 36 MiB / `libhit/auto = avx2`；`bitmap` 在 32 位 x86（WOW64）下 1024 MiB 索引超过最大连续可用 VA 块（~2042 MiB），因此 x86 组仅运行无索引实现。

### 6.1 x64 · 通配符模式（`wildcard`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `yara/ac`<br>(1T) | 1T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `libhit/auto`<br>(4T) | `libhat/auto`<br>(4T) | `yara/ac`<br>(4T) | 4T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `bitmap/tile`<br>(1T&nbsp;/&nbsp;4T) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 55.93&nbsp;GiB/s | 49.39&nbsp;GiB/s | 1.67&nbsp;GiB/s | **33.50×** | 194.99&nbsp;GiB/s | 189.12&nbsp;GiB/s | 6.29&nbsp;GiB/s | **31.00×** | **`6.51 / 26.00 TiB/s`** |
| 8&nbsp;MiB | 54.69&nbsp;GiB/s | 49.49&nbsp;GiB/s | 1.63&nbsp;GiB/s | **33.58×** | 212.50&nbsp;GiB/s | 182.24&nbsp;GiB/s | 6.46&nbsp;GiB/s | **32.88×** | **`12.62 / 46.88 TiB/s`** |
| 16&nbsp;MiB | 53.80&nbsp;GiB/s | 37.68&nbsp;GiB/s | 1.65&nbsp;GiB/s | **32.60×** | 212.19&nbsp;GiB/s | 132.09&nbsp;GiB/s | 6.36&nbsp;GiB/s | **33.34×** | **`22.15 / 71.72 TiB/s`** |
| 32&nbsp;MiB | 37.11&nbsp;GiB/s | 19.67&nbsp;GiB/s | 1.64&nbsp;GiB/s | **22.68×** | 94.67&nbsp;GiB/s | 59.36&nbsp;GiB/s | 6.40&nbsp;GiB/s | **14.80×** | **`34.73 / 131.38 TiB/s`** |
| 64&nbsp;MiB | 23.31&nbsp;GiB/s | 17.10&nbsp;GiB/s | 1.67&nbsp;GiB/s | **13.99×** | 65.18&nbsp;GiB/s | 52.93&nbsp;GiB/s | 5.86&nbsp;GiB/s | **11.12×** | **`47.68 / 183.41 TiB/s`** |
| 128&nbsp;MiB | 21.80&nbsp;GiB/s | 16.30&nbsp;GiB/s | 1.64&nbsp;GiB/s | **13.26×** | 61.43&nbsp;GiB/s | 53.61&nbsp;GiB/s | 6.21&nbsp;GiB/s | **9.89×** | **`58.90 / 219.45 TiB/s`** |
| 512&nbsp;MiB | 21.49&nbsp;GiB/s | 16.23&nbsp;GiB/s | 1.67&nbsp;GiB/s | **12.88×** | 59.75&nbsp;GiB/s | 50.37&nbsp;GiB/s | 6.14&nbsp;GiB/s | **9.73×** | **`54.46 / 215.24 TiB/s`** |
| 1024&nbsp;MiB | 22.14&nbsp;GiB/s | 16.39&nbsp;GiB/s | 1.64&nbsp;GiB/s | **13.48×** | 64.16&nbsp;GiB/s | 53.96&nbsp;GiB/s | 6.05&nbsp;GiB/s | **10.60×** | **`46.77 / 162.90 TiB/s`** |

### 6.2 x64 · 精确字节模式（`exact`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `yara/ac`<br>(1T) | 1T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `libhit/auto`<br>(4T) | `libhat/auto`<br>(4T) | `yara/ac`<br>(4T) | 4T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `bitmap/tile`<br>(1T&nbsp;/&nbsp;4T) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | 56.24&nbsp;GiB/s | 50.33&nbsp;GiB/s | 1.40&nbsp;GiB/s | **40.19×** | 207.22&nbsp;GiB/s | 171.94&nbsp;GiB/s | 5.11&nbsp;GiB/s | **40.59×** | **`4.38 / 14.70 TiB/s`** |
| 8&nbsp;MiB | 56.00&nbsp;GiB/s | 49.39&nbsp;GiB/s | 1.36&nbsp;GiB/s | **41.15×** | 211.86&nbsp;GiB/s | 189.19&nbsp;GiB/s | 4.34&nbsp;GiB/s | **48.79×** | **`8.15 / 30.76 TiB/s`** |
| 16&nbsp;MiB | 51.41&nbsp;GiB/s | 36.93&nbsp;GiB/s | 0.90&nbsp;GiB/s | **56.88×** | 209.73&nbsp;GiB/s | 131.79&nbsp;GiB/s | 3.39&nbsp;GiB/s | **61.79×** | **`16.56 / 55.74 TiB/s`** |
| 32&nbsp;MiB | 23.77&nbsp;GiB/s | 17.98&nbsp;GiB/s | 1.24&nbsp;GiB/s | **19.16×** | 70.12&nbsp;GiB/s | 59.12&nbsp;GiB/s | 4.07&nbsp;GiB/s | **17.23×** | **`28.14 / 89.05 TiB/s`** |
| 64&nbsp;MiB | 18.13&nbsp;GiB/s | 16.01&nbsp;GiB/s | 0.83&nbsp;GiB/s | **21.93×** | 60.39&nbsp;GiB/s | 52.73&nbsp;GiB/s | 3.71&nbsp;GiB/s | **16.28×** | **`30.69 / 116.14 TiB/s`** |
| 128&nbsp;MiB | 18.17&nbsp;GiB/s | 14.53&nbsp;GiB/s | 1.17&nbsp;GiB/s | **15.47×** | 59.51&nbsp;GiB/s | 52.39&nbsp;GiB/s | 4.12&nbsp;GiB/s | **14.46×** | **`40.08 / 169.12 TiB/s`** |
| 512&nbsp;MiB | 17.93&nbsp;GiB/s | 11.52&nbsp;GiB/s | 1.32&nbsp;GiB/s | **13.63×** | 57.87&nbsp;GiB/s | 52.03&nbsp;GiB/s | 3.75&nbsp;GiB/s | **15.45×** | **`54.27 / 215.40 TiB/s`** |
| 1024&nbsp;MiB | 19.90&nbsp;GiB/s | 15.51&nbsp;GiB/s | 0.98&nbsp;GiB/s | **20.40×** | 56.48&nbsp;GiB/s | 54.50&nbsp;GiB/s | 4.15&nbsp;GiB/s | **13.61×** | **`38.08 / 158.17 TiB/s`** |

### 6.3 x86（Win32）· 通配符模式（`wildcard`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `std_search`<br>(1T) | `yara/ac`<br>(1T) | 1T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `libhit/auto`<br>(4T) | `libhat/auto`<br>(4T) | `std_search`<br>(4T) | `yara/ac`<br>(4T) | 4T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`50.51`** | 43.33 | 1.22 | 0.97 | **51.99×** | **`194.73`** | 155.42 | 4.17 | 3.70 | **52.70×** |
| 8&nbsp;MiB | **`51.95`** | 42.13 | 1.15 | 0.88 | **59.31×** | **`198.70`** | 141.97 | 4.44 | 3.57 | **55.62×** |
| 16&nbsp;MiB | **`49.02`** | 22.96 | 1.04 | 0.83 | **59.34×** | **`193.75`** | 60.87 | 4.33 | 3.18 | **60.99×** |
| 32&nbsp;MiB | **`34.25`** | 15.75 | 1.14 | 1.02 | **33.52×** | **`82.47`** | 49.97 | 4.63 | 3.65 | **22.57×** |
| 64&nbsp;MiB | **`22.38`** | 13.09 | 1.17 | 0.84 | **26.52×** | **`61.71`** | 48.58 | 4.29 | 3.08 | **20.07×** |
| 128&nbsp;MiB | **`20.46`** | 14.29 | 1.19 | 0.81 | **25.38×** | **`63.17`** | 48.28 | 3.24 | 3.44 | **18.37×** |
| 512&nbsp;MiB | **`20.33`** | 14.16 | 1.10 | 1.01 | **20.03×** | **`64.02`** | 47.75 | 3.38 | 3.24 | **19.74×** |
| 1024&nbsp;MiB | **`20.44`** | 13.84 | 1.05 | 0.92 | **22.18×** | **`62.03`** | 47.52 | 3.50 | 2.99 | **20.77×** |

### 6.4 x86（Win32）· 精确字节模式（`exact`）

| 大&#8288;小 | `libhit/auto`<br>(1T) | `libhat/auto`<br>(1T) | `std_search`<br>(1T) | `yara/ac`<br>(1T) | 1T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) | `libhit/auto`<br>(4T) | `libhat/auto`<br>(4T) | `std_search`<br>(4T) | `yara/ac`<br>(4T) | 4T&nbsp;倍&#8288;率<br>(`libhit`/`yara`) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4&nbsp;MiB | **`50.50`** | 44.25 | 7.96 | 1.16 | **43.59×** | **`170.13`** | 168.07 | 36.24 | 4.33 | **39.29×** |
| 8&nbsp;MiB | **`42.53`** | 41.90 | 11.02 | 1.13 | **37.79×** | **`175.97`** | 167.52 | 44.56 | 3.31 | **53.14×** |
| 16&nbsp;MiB | **`47.20`** | 32.69 | 10.90 | 1.09 | **43.13×** | **`195.38`** | 124.90 | 41.93 | 3.53 | **55.32×** |
| 32&nbsp;MiB | **`30.12`** | 16.57 | 9.94 | 1.14 | **26.39×** | **`78.10`** | 63.04 | 32.92 | 3.88 | **20.11×** |
| 64&nbsp;MiB | 12.87 | **`15.80`** | 9.84 | 1.14 | **11.30×** | 50.04 | **`51.73`** | 36.91 | 4.37 | **11.46×** |
| 128&nbsp;MiB | **`20.21`** | 14.92 | 9.60 | 1.10 | **18.29×** | **`62.56`** | 55.49 | 36.11 | 4.06 | **15.40×** |
| 512&nbsp;MiB | **`20.61`** | 16.04 | 9.66 | 1.14 | **18.11×** | **`64.08`** | 53.45 | 37.09 | 4.34 | **14.78×** |
| 1024&nbsp;MiB | **`20.44`** | 10.69 | 9.50 | 1.14 | **17.96×** | **`64.56`** | 39.93 | 36.49 | 4.39 | **14.70×** |

**核心结论**
- **单特征码吞吐**：
  - **x64**：`yara/ac` 纯自动机核心受逐字节状态转移依赖链限制，1T 稳定在 **~1.64 GiB/s（wildcard）/ ~0.83–1.40 GiB/s（exact）**（去掉业务层后已比完整 `yr_scanner_scan_mem` 的 ~1.23 GiB/s 快约 33%）。`libhit/auto`（AVX2）在 L3 内（4–16 MiB）快 **32.6×–56.9×**，在 DRAM 区（64–1024 MiB）快 **12.9×–21.9×**。
  - **x86**：`yara/ac` 1T 约 **0.81–1.16 GiB/s**，`libhit/auto`（AVX2）在 L3 内快 **37.8×–59.3×**（4T 最高 **61.0×**），在 DRAM 区快 **17.9×–26.5×**。
  - **预建 2-gram 位图索引（`bitmap/tile`）**：x64 上 4–1024 MiB 等效吞吐量达 **4.38–58.90 TiB/s（1T）/ 14.70–219.45 TiB/s（4T）**，相对 `yara/ac` 快 **数千至数万倍**。
- **适用边界说明**：YARA Aho-Corasick 自动机的优势在于**多规则并发扫描**（同时扫描成百上千条特征码时吞吐几乎不随规则数线性下降）；单特征码扫描场景下则远不及 SIMD 方案 `libhit` 与预建位图索引。

<details>
<summary>展开查看本次（2026-12-31）x64 & x86 完整汇总输出</summary>

```text
=== x64 Summary [wildcard] Throughput ===
libhit/auto       1T |  55.93GiB/s   54.69GiB/s   53.80GiB/s   37.11GiB/s   23.31GiB/s   21.80GiB/s   21.49GiB/s   22.14GiB/s
libhat/auto       1T |  49.39GiB/s   49.49GiB/s   37.68GiB/s   19.67GiB/s   17.10GiB/s   16.30GiB/s   16.23GiB/s   16.39GiB/s
yara/ac           1T |   1.67GiB/s    1.63GiB/s    1.65GiB/s    1.64GiB/s    1.67GiB/s    1.64GiB/s    1.67GiB/s    1.64GiB/s
bitmap/tile       1T |   6.51TiB/s*  12.62TiB/s*  22.15TiB/s*  34.73TiB/s*  47.68TiB/s*  58.90TiB/s*  54.46TiB/s*  46.77TiB/s*
bitmap/word       1T |   5.48TiB/s   11.67TiB/s   16.64TiB/s   28.37TiB/s   16.25TiB/s   11.67TiB/s    6.90TiB/s    6.33TiB/s
libhit/auto       4T | 194.99GiB/s  212.50GiB/s  212.19GiB/s   94.67GiB/s   65.18GiB/s   61.43GiB/s   59.75GiB/s   64.16GiB/s
libhat/auto       4T | 189.12GiB/s  182.24GiB/s  132.09GiB/s   59.36GiB/s   52.93GiB/s   53.61GiB/s   50.37GiB/s   53.96GiB/s
yara/ac           4T |   6.29GiB/s    6.46GiB/s    6.36GiB/s    6.40GiB/s    5.86GiB/s    6.21GiB/s    6.14GiB/s    6.05GiB/s
bitmap/tile       4T |  26.00TiB/s*  46.88TiB/s*  71.72TiB/s* 131.38TiB/s* 183.41TiB/s* 219.45TiB/s* 215.24TiB/s* 162.90TiB/s*
bitmap/word       4T |  20.90TiB/s   37.88TiB/s   64.55TiB/s   98.76TiB/s   57.64TiB/s   42.55TiB/s   24.07TiB/s   25.75TiB/s

=== x64 Summary [exact] Throughput ===
libhit/auto       1T |  56.24GiB/s   56.00GiB/s   51.41GiB/s   23.77GiB/s   18.13GiB/s   18.17GiB/s   17.93GiB/s   19.90GiB/s
libhat/auto       1T |  50.33GiB/s   49.39GiB/s   36.93GiB/s   17.98GiB/s   16.01GiB/s   14.53GiB/s   11.52GiB/s   15.51GiB/s
yara/ac           1T |   1.40GiB/s    1.36GiB/s    0.90GiB/s    1.24GiB/s    0.83GiB/s    1.17GiB/s    1.32GiB/s    0.98GiB/s
bitmap/tile       1T |   4.38TiB/s    8.15TiB/s   16.56TiB/s*  28.14TiB/s*  30.69TiB/s*  40.08TiB/s*  54.27TiB/s*  38.08TiB/s*
bitmap/word       1T |   5.14TiB/s*   8.81TiB/s*  11.95TiB/s   18.52TiB/s   15.88TiB/s   10.90TiB/s    5.72TiB/s    5.21TiB/s
libhit/auto       4T | 207.22GiB/s  211.86GiB/s  209.73GiB/s   70.12GiB/s   60.39GiB/s   59.51GiB/s   57.87GiB/s   56.48GiB/s
libhat/auto       4T | 171.94GiB/s  189.19GiB/s  131.79GiB/s   59.12GiB/s   52.73GiB/s   52.39GiB/s   52.03GiB/s   54.50GiB/s
yara/ac           4T |   5.11GiB/s    4.34GiB/s    3.39GiB/s    4.07GiB/s    3.71GiB/s    4.12GiB/s    3.75GiB/s    4.15GiB/s
bitmap/tile       4T |  14.70TiB/s   30.76TiB/s*  55.74TiB/s*  89.05TiB/s* 116.14TiB/s* 169.12TiB/s* 215.40TiB/s* 158.17TiB/s*
bitmap/word       4T |  18.22TiB/s*  30.39TiB/s   45.65TiB/s   73.63TiB/s   73.31TiB/s   36.28TiB/s   23.45TiB/s   21.70TiB/s

=== x86 Summary [wildcard] Throughput ===
libhit/auto       1T |  50.51GiB/s*  51.95GiB/s*  49.02GiB/s*  34.25GiB/s*  22.38GiB/s*  20.46GiB/s*  20.33GiB/s*  20.44GiB/s*
libhat/auto       1T |  43.33GiB/s   42.13GiB/s   22.96GiB/s   15.75GiB/s   13.09GiB/s   14.29GiB/s   14.16GiB/s   13.84GiB/s
std_search        1T |   1.22GiB/s    1.15GiB/s    1.04GiB/s    1.14GiB/s    1.17GiB/s    1.19GiB/s    1.10GiB/s    1.05GiB/s
yara/ac           1T |   0.97GiB/s    0.88GiB/s    0.83GiB/s    1.02GiB/s    0.84GiB/s    0.81GiB/s    1.01GiB/s    0.92GiB/s
libhit/auto       4T | 194.73GiB/s* 198.70GiB/s* 193.75GiB/s*  82.47GiB/s*  61.71GiB/s*  63.17GiB/s*  64.02GiB/s*  62.03GiB/s*
libhat/auto       4T | 155.42GiB/s  141.97GiB/s   60.87GiB/s   49.97GiB/s   48.58GiB/s   48.28GiB/s   47.75GiB/s   47.52GiB/s
std_search        4T |   4.17GiB/s    4.44GiB/s    4.33GiB/s    4.63GiB/s    4.29GiB/s    3.24GiB/s    3.38GiB/s    3.50GiB/s
yara/ac           4T |   3.70GiB/s    3.57GiB/s    3.18GiB/s    3.65GiB/s    3.08GiB/s    3.44GiB/s    3.24GiB/s    2.99GiB/s

=== x86 Summary [exact] Throughput ===
libhit/auto       1T |  50.50GiB/s*  42.53GiB/s*  47.20GiB/s*  30.12GiB/s*  12.87GiB/s   20.21GiB/s*  20.61GiB/s*  20.44GiB/s*
libhat/auto       1T |  44.25GiB/s   41.90GiB/s   32.69GiB/s   16.57GiB/s   15.80GiB/s*  14.92GiB/s   16.04GiB/s   10.69GiB/s
std_search        1T |   7.96GiB/s   11.02GiB/s   10.90GiB/s    9.94GiB/s    9.84GiB/s    9.60GiB/s    9.66GiB/s    9.50GiB/s
yara/ac           1T |   1.16GiB/s    1.13GiB/s    1.09GiB/s    1.14GiB/s    1.14GiB/s    1.10GiB/s    1.14GiB/s    1.14GiB/s
libhit/auto       4T | 170.13GiB/s* 175.97GiB/s* 195.38GiB/s*  78.10GiB/s*  50.04GiB/s   62.56GiB/s*  64.08GiB/s*  64.56GiB/s*
libhat/auto       4T | 168.07GiB/s  167.52GiB/s  124.90GiB/s   63.04GiB/s   51.73GiB/s*  55.49GiB/s   53.45GiB/s   39.93GiB/s
std_search        4T |  36.24GiB/s   44.56GiB/s   41.93GiB/s   32.92GiB/s   36.91GiB/s   36.11GiB/s   37.09GiB/s   36.49GiB/s
yara/ac           4T |   4.33GiB/s    3.31GiB/s    3.53GiB/s    3.88GiB/s    4.37GiB/s    4.06GiB/s    4.34GiB/s    4.39GiB/s
```

</details>

---

## 七、构建与运行

### 方式一：通过仓库根 CMake 可选启用（默认关闭）

根 [CMakeLists.txt](../CMakeLists.txt) 提供 `LIBHIT_BUILD_BENCHMARK` 选项（默认 `OFF`）：

```sh
# 与示例/测试一起构建（x64）
cmake -S . -B build-x64 -A x64 -DLIBHIT_BUILD_BENCHMARK=ON
cmake --build build-x64 --config Release --target libhit_compare_benchmark -j
build-x64\benchmark\Release\libhit_compare_benchmark.exe

# 仅构建对比 benchmark
cmake -S . -B build-bench -A x64 -DLIBHIT_BUILD_TESTS=OFF -DLIBHIT_BUILD_BENCHMARK=ON
cmake --build build-bench --config Release -j
```

### 方式二：独立构建 `benchmark/`

```sh
# Windows x64
cmake -S benchmark -B benchmark/build -A x64
cmake --build benchmark/build --config Release -j
benchmark\build\Release\libhit_compare_benchmark.exe

# Windows x86 (Win32，自动启用 /LARGEADDRESSAWARE 以支持 1024 MiB)
cmake -S benchmark -B benchmark/build-x86 -A Win32
cmake --build benchmark/build-x86 --config Release -j
benchmark\build-x86\Release\libhit_compare_benchmark.exe

# Linux / MinGW
cmake -S benchmark -B benchmark/build -DCMAKE_BUILD_TYPE=Release
cmake --build benchmark/build -j
./benchmark/build/libhit_compare_benchmark
```

### 常用参数

```sh
# 仅测通配符或精确模式
libhit_compare_benchmark.exe --benchmark_filter=wildcard
libhit_compare_benchmark.exe --benchmark_filter=exact

# 仅测指定大小（如 64 MiB 和 1024 MiB）
libhit_compare_benchmark.exe --benchmark_filter="MiB:(64|1024)/"

# 在支持 AVX-512F + AVX-512BW 的 CPU 上启用 AVX-512 用例
cmake -S benchmark -B benchmark/build -A x64 -DLIBHIT_BENCHMARK_AVX512=ON

# 离线构建指定本地 libhat / yara 目录，或关闭 yara 核心对比
cmake -S benchmark -B benchmark/build -A x64 -DLIBHAT_SOURCE_DIR=<path> -DLIBYARA_SOURCE_DIR=<path>
cmake -S benchmark -B benchmark/build -A x64 -DLIBHIT_BENCHMARK_YARA=OFF
```
