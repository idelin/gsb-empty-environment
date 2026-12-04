# wim_audit — 不受信任 MSWIM 镜像的解析前静态安全审计库

供系统镜像安全网关在调用任何 WIM 解包/解析代码**之前**调用的可导入
C++17 静态漏洞检测库。**仅使用 C++ 标准库，零外部依赖**，提供字节缓冲 /
文件两种审计入口，输出带精确文件偏移的结构化违规报告（文本 + JSON）。

> 任务目标：对不受信任的 Microsoft WIM（MSWIM）二进制镜像执行解析前安全审计。
> 引擎解析 208 字节 WIMHeader（魔数、版本、标志位、分块大小及
> `rhOffsetTable`、`rhXmlData`、`rhBootMetadata`、`rhIntegrity` 描述符）、
> Lookup Table 中的 56 位压缩尺寸与 64 位物理偏移、压缩资源分块表
> （Chunk Table）及镜像元数据目录项链表（DIRENTRY 与 `liSubdirOffset`）；
> 捕获 64 位偏移加资源长度的无符号整数回绕、超文件边界截断、多资源或
> 元数据区物理偏移重叠别名冲突、分块偏移倒退或高膨胀解压炸弹、
> `liSubdirOffset` 形成的目录环路，同时放行合规镜像并输出精确违规偏移。

## 检测项与违规码

所有发现都携带 `Finding.offset`——违规字段/记录在输入文件中的**精确字节偏移**；
范围类发现还带 `related_offset`（如被重叠的前一区域锚点）与 `record_index`
（Lookup 条目序号 / 元数据序号）。仅 `Error` 级发现会使 `AuditReport::valid`
为 `false`（网关据此拒绝解包）。

| 攻击/畸形类别 | 违规码 | 典型锚点 |
| --- | --- | --- |
| 魔数错误 | `BadMagic` (102) | 文件偏移 `0x0` |
| `cbSize != 208` | `BadHeaderSize` (103) | 头内 `0x08` |
| 分块大小非法 | `BadChunkSize` (104) | 头内 `0x14` |
| 头不足 208 字节 | `HeaderTruncated` (101) | EOF 偏移 |
| 缺少 Lookup 表 | `LookupTableMissing` (110) | `0x30` 描述符 |
| 表长不是 50 的倍数 | `LookupTableSize` (111) | `rhOffsetTable` 尺寸字 `0x30` |
| `offset + size56` uint64 回绕 | `RangeWrap` (120) | 该记录的 Offset 字段 |
| 声明区间超出 EOF | `RangeTruncated` (121) | 该记录的 Size 字段 |
| 物理区间重叠/别名 | `RegionOverlap` (122) | 后声明区域的 Offset 字段（`related` 指向前一区域） |
| Chunk Table 装不下声明块数 | `ChunkTableTruncated` (130) | 资源起始（Chunk Table） |
| 分块偏移倒退 | `ChunkOffsetRegression` (131) | 倒退的 u32 表项文件偏移 |
| 分块偏移越界/侵入表区 | `ChunkOffsetOutOfRange` (132) | 对应 u32 表项 |
| 高膨胀/超大声明 | `DecompressionBomb` (133) | Lookup 条目的 OriginalSize 字段 |
| DIRENTRY 记录截断/长度非法/名字越界 | `DirectoryEntryTruncated` (140) / `DirectoryEntryLength` (141) / `DirectoryNameOverrun` (142) | `liLength` / `wFileNameLength` 字段 |
| `liSubdirOffset` 越界 | `DirectorySubdirOutOfBounds` (143) | 该 DIRENTRY 的 `liSubdirOffset` 字段（记录内 `0x10`） |
| 目录环路 / 项链别名 | `DirectoryCycle` (144) / `DirectoryAlias` (145) | 形成回边的 `liSubdirOffset` 字段 |

策略阈值可通过 `wim_audit::AuditOptions` 调整（膨胀比默认 100000、单资源
声明原始大小上限 64 GiB、Chunk 大小上限 256 MiB、目录深度/记录数上限）。

## 格式模型（与真实 MSWIM 布局对齐）

- **WIMHeader = 208 字节**：`0x00` 魔数 `4D 53 57 49 4D 00 00 00`（`MSWIM\0\0\0`）；
  `0x08` cbSize=208；`0x0C` version（样本用 `0x00010D00`=1.13）；`0x10` flags；
  `0x14` dwCompressionSize（0 表示未压缩）；`0x18` GUID[16]；`0x28/0x2A`
  PartNumber/TotalParts；`0x2C` ImageCount；`0x30/0x48/0x60/0x78` 为四个
  24 字节 `RESHDR_DISK_SHORT` 描述符。
- **RESHDR_DISK_SHORT（24 字节，小端、紧凑）**：`0x00` 7 字节尺寸 + `0x07`
  flags（低 56 位为存储尺寸，高 8 位为标志：`FREE=0x01`、`METADATA=0x02`、
  `COMPRESSED=0x04`、`SPANNED=0x08`）；`0x08` le64 物理偏移；`0x10` le64
  未压缩尺寸。
- **Lookup Table**：`rhOffsetTable` 指向的数组，每条 50 字节
  `RESHDR_DISK` = 24 字节基础头 + le16 PartNumber(`0x18`) + le32 RefCount(`0x1A`)
  + 20 字节 SHA-1 哈希(`0x1E`)。表长必须是 50 的倍数。
- **Chunk Table**：压缩资源载荷起始处为 `n=ceil(OriginalSize/chunkSize)` 个
  le32 偏移（相对资源起点）；首块位于表后（`offset[0] >= 4n`），偏移单调
  非递减，末块结束于资源存储尺寸。引擎做几何校验与膨胀比/块数策略检查，
  **不解码任何压缩算法**（预解析门禁只做结构审计）。
- **DIRENTRY（修正版紧凑布局，固定头 102 字节）**：`0x00` le64 `liLength`
  （整条记录字节数，8 字节对齐填充）；`0x08` 属性（目录 `0x10`）；`0x0C`
  SecurityId；`0x10` le64 `liSubdirOffset`（相对元数据节起点的子项链偏移，
  文件中锚点 = 元数据物理基址 + 节内记录偏移 + 0x10）；`0x28/0x30/0x38`
  三个时间戳；`0x40` SHA-1[20]；`0x58` reparse/hardlink 联合体；`0x60/0x62/0x64`
  三个 le16（流数/短名长/文件名长）；`0x66` 起 UTF-16LE 文件名。
  兄弟条目沿 `liLength` 顺序组成“项链”，以 `liLength==0` 终止；目录经
  `liSubdirOffset` 指向子项链。遍历使用活跃路径集合做环检测、已完成集合做
  别名检测，并带深度/记录数上限。

## 目录结构

```
include/wim_audit/wim_audit.h   公共 API（AuditReport / Finding / AuditOptions）
src/wim_format.h                磁盘布局常量与偏移
src/wim_audit.cpp               解析与全部安全检查、文本/JSON 报告
tools/wim_audit_cli.cpp         命令行审计工具（网关可直接调用）
tools/gen_samples.cpp           合规/恶意样本生成器
tests/wim_sample_builder.hpp    确定性 WIM 样本构建器（测试与生成器共用）
tests/test_wim_audit.cpp        126 项断言的单元测试（含样本文件清单）
examples/basic_audit.cpp        网关集成最小示例（链接安装后的静态库）
samples/*.wim + MANIFEST.md     16 个合规/恶意样本及偏移清单
CMakeLists.txt                  静态库 + CLI + 生成器 + CTest
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（已用 Apple clang 21 / CMake 4.2 验证；
项目本身只用标准库）。

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 包含：`generate_samples`（刷新 `samples/`）、`unit`（126 项检查，
逐类攻击断言违规码与精确偏移、策略开关、空/垃圾输入、样本文件清单、缺失文件）、
`cli_valid`（合规样本退出码 0）、`cli_cycle_malicious` 与 `cli_bomb_json`
（恶意样本非零退出）。

额外验证（本仓库开发时执行过）：

- `-Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast` 零警告；
  再加 `-Werror -Wconversion -Wsign-conversion` 整树零警告、测试通过。
- `-fsanitize=address,undefined` 构建下全部测试通过，无越界/UB 报告。
- `cmake --install` 后用 `examples/basic_audit.cpp` 链接安装的
  `libwim_audit.a` 编译运行成功。

> 沙箱注意：若 macOS 上 `/usr/bin/ar` 是触发 `xcode-select` 报错的占位程序，
> `CMakeLists.txt` 会自动优先使用 `/Library/Developer/CommandLineTools/usr/bin/ar`
> （仅在该路径存在时生效，其他平台/正常主机不受影响）。

## 样本

`samples/` 内 2 个合规镜像与 14 个单点变异恶意镜像由同一确定性构建器生成，
每个恶意样本对应上表一类检测，详细锚点见 `samples/MANIFEST.md`。重新生成：

```sh
build/gen_wim_samples samples
```

## 库用法

```cpp
#include "wim_audit/wim_audit.h"

// 网关已把不可信镜像读入缓冲时（推荐入口）：
wim_audit::AuditReport report =
    wim_audit::audit_buffer(data.data(), data.size());

if (!report.valid) {
    for (const auto& f : report.findings) {
        // f.code / f.offset（精确文件偏移）/ f.related_offset / f.message
        gateway_log(f.code, f.offset, f.message);
    }
    return /* reject and do not unpack */;
}

// 或直接审计文件路径；读取失败返回 IoReadFailed，不抛异常：
wim_audit::AuditReport r = wim_audit::audit_file("/incoming/image.wim");
std::string json = r.to_json();   // 供策略引擎/日志消费
std::string text = r.to_text();   // 人类可读，含十六进制偏移
```

也可 `add_subdirectory` 后链接 `wim_audit::wim_audit`，或
`cmake --install` 后链接 `libwim_audit.a`（示例见 `examples/basic_audit.cpp`）。

## CLI

```sh
wim_audit_cli [--json] [--max-ratio N] [--max-uncompressed 1G]
              [--max-chunk-size 1M] [--no-overlaps|--no-chunks|--no-directories]
              <image.wim>
```

退出码：`0` 审计通过；`1` 发现违规或文件不可读；`2` 命令行用法错误。

## 设计边界

- 这是**解析前结构审计器**：不实现 XPRESS/LZX/LZMS 解压与 SHA-1 校验，
  因此不验证压缩载荷内容或哈希正确性；压缩资源以 Chunk Table 几何、
  声明尺寸/膨胀策略与区间完整性为准。
- DIRENTRY 项链遍历针对**未压缩元数据区**直接进行（样本与绝大多数结构
  攻击向量均如此）；压缩元数据仍受 Chunk Table/炸弹检查覆盖。接入解压层后
  可把解压出的元数据缓冲以同一套项链遍历逻辑复用。
- 多分段（spanned）WIM 的跨片物理偏移、SECURITYBLOCK 安全表头不在本次
  静态审计模型内；遇到相关标志/结构会按现有字段保守解析，不做跨片重组。
- 所有长度/偏移运算使用溢出安全的 u64 检查，所有读取都先校验边界，
  恶意字节流不会导致越界读或整数回绕漏判。
