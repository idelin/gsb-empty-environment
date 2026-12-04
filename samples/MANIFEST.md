# WIM 审计样本清单

这些 `.wim` 不是真实 Windows 镜像，而是由 `tests/wim_sample_builder.hpp`
（与单元测试共用的确定性构建器）按 `src/wim_format.h` 描述的磁盘布局生成的
结构化样本，覆盖合规放行与全部恶意类别。可用 `gen_wim_samples <dir>`
重新生成，或直接运行 `ctest`（`generate_samples` 用例会自动刷新本目录）。

偏移均为**文件内字节偏移（十六进制）**，即报告中 `Finding.offset` 的锚点；
下表数值对应生成器的固定布局，重新生成保持一致。

## 合规样本（CLI 退出码 0，零 Finding）

| 文件 | 覆盖点 |
| --- | --- |
| `valid.wim` | 208 字节头（魔数/版本 0x00010D00/flags=0x2/chunkSize=32768）；四个非零描述符；3 条 50 字节 Lookup 记录；含合法 3 块 Chunk Table 的压缩资源（偏移 12/1212/2712，资源 3012 字节，声明原始 70000）；102 字节固定头 DIRENTRY 树（root→Windows/Program Files→System32/drivers、App 等，全部项链以 `liLength=0` 终止，`liSubdirOffset` 构成无环树）；XML/Boot/Integrity 占位区；所有物理区间互不重叠。 |
| `valid_uncompressed.wim` | 无头压缩标志（flags=0、chunkSize=0）、全部资源未压缩；2 条 Lookup 记录；同一套无环目录树。验证 `dwCompressionSize=0` 的未压缩 WIM 路径。 |

## 恶意样本（CLI 退出码 1）

| 文件 | 违规码 | 锚点偏移 | 精确含义 |
| --- | --- | --- | --- |
| `mal_bad_magic.wim` | `BadMagic` (102) | `0x0` | 偏移 0 的魔数首字节被改为 `'X'`，不再是 `MSWIM\0\0\0`。 |
| `mal_bad_header_size.wim` | `BadHeaderSize` (103) | `0x8` | `cbSize` 字段被改为 200（应为 208）。 |
| `mal_header_truncated.wim` | `HeaderTruncated` (101) | `0x78` (120) | 镜像被截断到 120 字节，不足 208 字节 WIMHeader；锚点为 EOF。 |
| `mal_offset_wrap.wim` | `RangeWrap` (120) | `0x121a` | Lookup[1] 的 64 位 Offset 字段（记录 `0x1212`+8）置为 `0xFFFFFFFF00000000`，56 位长度置为 `0x100000000`，`offset+size=2^64` 回绕。 |
| `mal_range_truncated.wim` | `RangeTruncated` (121) | `0x1244` | Lookup[2] 的 56 位 Size 字段（记录 `0x1244`+0）被夸大到超出 EOF 约 100 KB。 |
| `mal_overlap.wim` | `RegionOverlap` (122) | `0x124c`（related `0x121a`） | Lookup[2] 的 Offset 字段（`0x1244`+8）被移入 Lookup[1] 压缩资源内部 16 字节，造成物理区间重叠别名。 |
| `mal_chunk_regression.wim` | `ChunkOffsetRegression` (131) | `0x5ec` | 压缩资源 Chunk Table（基址 `0x5e8`）第 2 个 u32 偏移（`0x5e8+4`）被改为 5，小于前一项 12，偏移倒退。 |
| `mal_chunk_offset_oob.wim` | `ChunkOffsetOutOfRange` (132) | `0x5f0` | Chunk Table 第 3 项（`0x5e8+8`）被改为 `stored+0x1000`（7108 > 资源长度 3012）。 |
| `mal_decompression_bomb.wim` | `DecompressionBomb` (133) | `0x1222` | Lookup[1] 的 OriginalSize 字段（记录 `0x1212`+0x10）被改为 2^40（1 TiB），相对约 3 KB 存储体积膨胀比超限；同时因块数巨大触发 `ChunkTableTruncated` (130)。 |
| `mal_dir_cycle.wim` | `DirectoryCycle` (144) | `0x270` | `Windows` 记录（元数据节内 `0x68`）的 `liSubdirOffset` 字段（元数据基址 `0x1f8`+`0x68`+`0x10`）被改指向根项链 `0x68`，形成回边环路；`related=0x68`。 |
| `mal_dir_self_loop.wim` | `DirectoryCycle` (144) | `0x2e8` | `Program Files` 记录（节内 `0xe0`）的 `liSubdirOffset` 被改指向其自身记录偏移 `0xe0`，自环；`related=0xe0`。 |
| `mal_dir_subdir_oob.wim` | `DirectorySubdirOutOfBounds` (143) | `0x270` | `Windows` 的 `liSubdirOffset` 被改为 `0xffffffff`，超出 1008 字节元数据节。 |
| `mal_dir_bad_length.wim` | `DirectoryEntryLength` (141) | `0x358` | `readme.txt` 记录（节内 `0x160`）的 `liLength` 字段（`0x1f8+0x160`）被改为 5，小于 102 字节固定头。 |
| `mal_lookup_table_size.wim` | `LookupTableSize` (111) | `0x30` | `rhOffsetTable` 的打包尺寸字（头内 `0x30`）被改为 151（不是 50 的整数倍，余 1），并补 1 字节使表区间仍在文件内。 |

## 复现

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
build/wim_audit_cli samples/mal_dir_cycle.wim     # 退出码 1，打印精确偏移
build/wim_audit_cli --json samples/valid.wim      # 退出码 0，JSON 报告
build/gen_wim_samples samples                     # 重新生成全部样本
```
