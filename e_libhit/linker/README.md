# 易语言外部链接器说明与配置教程

本目录下的 `linker.zip` 已打包好适配易语言 x86 静态编译的 **VS2019 (v142)** 和 **VS2026 (v145)** 独立链接器，解压即可使用，无需额外安装完整的 Visual Studio。

---

## 一、压缩包内容

解压 `linker.zip` 后包含以下两个目录：

| 目录 | 对应工具集 | Linker 版本 | 适用 `e_libhit` 静态库 |
| --- | --- | --- | --- |
| `linker/VS2019linker` | VS2019 (`v142` / `14.29.30133`) | `14.29.30159.0` | `e_libhit-windows-x86-v142.zip` |
| `linker/VC2026linker` | VS2026 (`v145` / `14.52.37025`) | `14.52.37029.0` | `e_libhit-windows-x86-v145.zip` |

每个目录均包含：
- `bin/`：`link.exe` 及运行所需的全部动态库与辅助工具（含 `2052/` 简体中文界面资源）
- `lib/`：Windows SDK `10.0.26100.0`（`um\x86`、`ucrt\x86`）与对应版本 MSVC `lib\x86` 静态库
- `mfc/lib/`：易语言静态编译所需的 `MFC42.LIB` 等 MFC 4.2 静态库

> 已移除体积较大的 `*.pdb` 调试符号以及 `clang` / `llvm` / `asan` 相关文件，仅保留易语言静态链接所需内容。

---

## 二、配置步骤

以下以易语言安装目录为 `D:\e` 为例（如安装在其他盘符或路径，请自行替换）。

### 1. 解压并放置链接器目录

将 `linker.zip` 中的 `VC2026linker` 和/或 `VS2019linker` 目录解压到易语言安装目录下：

```text
D:\e\VC2026linker\
  ├── bin\link.exe
  ├── lib\
  └── mfc\
D:\e\VS2019linker\
  ├── bin\link.exe
  ├── lib\
  └── mfc\
```

### 2. 修改易语言 `link.ini`

用记事本或文本编辑器打开易语言目录下的：

```text
D:\e\tools\link.ini
```

在 `[linker]` 配置段下修改（或新增）`linker` 参数，**注意等号 `=` 两侧不要有空格**：

- **使用 VS2026 链接器（推荐搭配 `v145` 版静态库）：**

```ini
linker=D:\e\VC2026linker\bin\link.exe
```

- **如需切换为 VS2019 链接器（推荐搭配 `v142` 版静态库）：**

```ini
linker=D:\e\VS2019linker\bin\link.exe
```

同时建议保留以下附加参数，避免缺少旧版 stdio 符号：

```ini
extra_args=/DYNAMICBASE "legacy_stdio_definitions.lib"
```

### 3. 测试静态编译

保存 `link.ini` 后，回到易语言 IDE 执行 **编译 → 静态编译**。  
如需查看实际调用的链接器命令行和详细输出，可临时在 `link.ini` 中取消以下两行的分号注释：

```ini
show_command_line=yes
show_warning=yes
```

---

## 三、常见问题

1. **报错 `error LNK2019: 无法解析的外部符号 ___std_search_1@16`**  
   通常是因为使用了 `v145`（VS2026）编译的静态库，但易语言仍在使用旧版链接器（如 `VC2017linker` / `VS2019linker`）。请确认：
   - 切换为 `linker=D:\e\VC2026linker\bin\link.exe`，**或**
   - 改用 `e_libhit-windows-x86-v142.zip` 中的静态库搭配 `VS2019linker`。

2. **链接器版本与静态库要一一对应**  
   低版本 `link.exe` 无法兼容高版本 MSVC 工具集生成的 `.lib`（尤其是 C++20 `std::ranges` 相关符号），建议使用同版本或更高版本的链接器。

3. **路径包含空格**  
   如果易语言目录路径中含有空格，请在 `link.ini` 中给路径加上半角双引号，例如：
   ```ini
   linker="C:\Program Files (x86)\e\VC2026linker\bin\link.exe"
   ```
