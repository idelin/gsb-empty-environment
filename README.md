# ODS-2 / ODS-5 静态漏洞检测库

零外部依赖的 C++17 静态库，直接读取原始小端序 OpenVMS 磁盘镜像字节流，在挂载遗留卷之前完成结构完整性、映射越界和元数据一致性检查。

## 能力范围

- 校验 Home Block 的两个 16 位累加校验和（偏移 58 与 510）。
- 解析 `hm2$w_cluster`、最大文件数、索引文件位图起始 LBN 与位图块数。
- 校验 512 字节文件头末尾累加校验和，并检查 `fh2$b_idoffset`、`mpoffset`、`acoffset`、`rsoffset` 的单调性。
- 沿 `ext_fid` 扩展头链继续收集映射区，检测越界文件号、越界头块和环路。
- 逐字解码 FM2 Format 0/1/2/3 变长映射指针，检测映射区尾部截断及 `LBN + 块数` 越界。
- 读取索引文件位图判定活跃文件头；读取 `BITMAP.SYS`（文件 4）存储位图判定数据块是否空闲。
- 检测同一 LBN 被多个活跃文件映射的别名问题。
- 解析目录块记录，检查偶数对齐、记录越界、版本项长度和目录图环路。
- 输出结构化 `ScanReport`，包含卷信息、文件映射 extents 和带绝对字节偏移的 findings。

## 目录

```text
include/ods_scan.hpp     公共 C++17 API
src/ods_scan.cpp         扫描实现
tests/ods_scan_tests.cpp 合成镜像单元测试
tools/ods_scan_cli.cpp   JSON 命令行工具
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

命令行工具只依赖标准库：

```sh
./build/ods_scan_cli disk-image.raw
```

有 `error` 级 finding 时返回码为 `1`，仅告警或干净时返回 `0`。

## 库接口

```cpp
#include "ods_scan.hpp"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

std::ifstream input("disk-image.raw", std::ios::binary);
std::vector<std::uint8_t> image(
    (std::istreambuf_iterator<char>(input)),
    std::istreambuf_iterator<char>());

ods_scan::ScanOptions options;
options.home_lbn = 1;
ods_scan::ScanReport report =
    ods_scan::scan_volume(image.data(), image.size(), options);

for (const ods_scan::Finding& finding : report.findings) {
    // finding.code, finding.severity, finding.byte_offset,
    // finding.lbn, finding.file_number, finding.segment
}
```

低层映射指针解码也可独立调用，`available` 必须传当前映射区末尾的字节偏移，而不是整个 512 字节块，否则尾部截断不会被发现：

```cpp
ods_scan::Fm2DecodeResult decoded =
    ods_scan::decode_fm2(header_block, map_end, pointer_offset);
```

## FM2 变长指针

所有指针首字最高两位是格式号，剩余位按小端序逐 16 位字读取：

| Format | 占用 | 字段布局 |
| --- | --- | --- |
| 0 | 1 word | `[format:2][LBN:14]`，隐含单块计数 |
| 1 | 2 words | `[format:2][highLBN:6][count:8]` + `lowLBN:16` |
| 2 | 3 words | `[format:2][count:14]` + `LBN:32` |
| 3 | 4 words | `[format:2]` + `count:16` + `LBN:32` |

Format 0 的 14 位内联 LBN、Format 1 的 22 位 LBN、Format 2/3 的 32 位 LBN 均按无符号值处理。`LBN == 0xFFFFFFFF` 的 Format 2/3 指针视为稀疏区，不参与物理块范围与位图分配检查。

## 主要 finding

| code | 含义 |
| --- | --- |
| `home_checksum1_mismatch` / `home_checksum2_mismatch` | Home Block 双校验和错误 |
| `file_header_checksum_mismatch` | 文件头 16 位累加校验和错误 |
| `header_offsets_non_monotonic` | ident/map/ACL/reserved 分区偏移未递增 |
| `fm2_truncated` | FM2 指针在映射区末尾被截断 |
| `fm2_lbn_range_overflow` | `LBN + block_count` 超出镜像总扇区 |
| `extension_fid_out_of_range` | `ext_fid` 文件号越界 |
| `extension_chain_cycle` | 扩展头链成环 |
| `mapped_lbn_marked_free` | 活跃文件映射的 LBN 在存储位图中为空闲 |
| `lbn_alias` | 同一 LBN 被多个活跃文件映射 |
| `directory_record_unaligned` | 目录记录长度非偶数 |
| `directory_record_out_of_bounds` | 目录记录越过 512 字节块 |
| `directory_cycle` | 目录图存在环路 |

## 静态检查假设

- Home Block 默认位于 LBN 1，可通过 `ScanOptions::home_lbn` 调整。
- 文件头表从 `index_bitmap_lbn + index_bitmap_blocks` 开始，文件号 `n` 的文件头位于 `first_file_header_lbn + n - 1`，与常规 ODS-2/ODS-5 顺序布局一致。
- 索引位图 bit 0 对应文件 1，字节内按 LSB-first 编号；置位表示活跃。
- `BITMAP.SYS` 的 VBN 1 是存储控制块，VBN 2 起是 4096 位分配位图块；置位表示空闲，清零表示已分配。
- 存储位图不可用时只跳过空闲块检查，不影响别名、扩展链、FM2 和目录检查。

这些检查面向静态取证和挂载前阻断，不尝试修复镜像。`ScanReport::has_errors()` 可用于决定是否拒绝挂载。
