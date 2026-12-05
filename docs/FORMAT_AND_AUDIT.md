# UDIF/DMG 结构审计说明

`udif_guard` 是纯 C++17 标准库实现的**静态**检测组件：不挂载、不解压镜像，
只解析声明式结构并审计区间与预算。所有多字节整数均为大端序。

## 1. koly 尾块（镜像末尾 512 字节）

定位方式：镜像最后 512 字节，起始偏移 `image_size - 512`。

| 偏移 | 长度 | 字段 | 约束 |
|---:|---:|---|---|
| 0 | 4 | magic | `0x6B6F6C79`（`koly`） |
| 4 | 4 | version | 必须为 `4` |
| 8 | 4 | headerSize | 期望 `512` |
| 16 | 8 | runningDataForkOffset | 解析保留 |
| 24 | 8 | DataForkOffset | DataFork 区间起点 |
| 32 | 8 | DataForkLength | DataFork 区间长度 |
| 40/48 | 8/8 | RsrcForkOffset/Length | 解析保留 |
| 56/60 | 4/4 | segmentNumber/Count | 解析保留 |
| 64 | 16 | segmentID | 解析保留 |
| 80/84 | 4/4 | DataForkChecksumType/Size | 校验字段 |
| 88 | 128 | DataForkChecksum | 校验字段 |
| 216/220 | 4/4 | RsrcForkChecksumType/Size | 校验字段 |
| 224 | 128 | RsrcForkChecksum | 校验字段 |
| 352 | 8 | XmlOffset | XML 元数据区间起点 |
| 360 | 8 | XmlLength | XML 元数据区间长度 |
| 368 | 8 | reserved1 | 任务契约的全局 `SectorCount` 槽位 |
| 376/380 | 4/4 | ChecksumType/Size | 校验字段 |
| 384 | 128 | Checksum | 校验字段 |

区间校验（DataFork 与 Xml 各做一次）：

- `offset + length` 使用 uint64 溢出检查，回绕即 `range_add_overflow`；
- 区间右端点必须 `<= trailerOffset`（允许与尾块起点恰好相接），否则
  `range_beyond_trailer`；
- DataFork 与 Xml 区间不得相交，否则 `forks_overlap`。

关于 `koly.SectorCount`：标准 Apple koly 布局没有扇区计数字段。本组件按任务
契约复用偏移 368 的保留 u64（`reserved1`，真实镜像中为 0）作为全局逻辑扇区
上界；该值为 0 时回退为所有 mish 表 `FirstSectorNumber + SectorCount` 的
并集上界；`AuditOptions::sector_count_override` 可强制指定。报告中
`sector_bound_source` 标明来源（`options`/`koly`/`derived`/`none`）。

## 2. XML 中的 blkx / mish 块表

XML 为 Apple plist 文本。扫描器按标签上下文找到 `<key>blkx</key>` 对应的
`<array>` 内所有 `<data>` 块，Base64 解码后检查 `mish` 魔数；`<key>plst</key>`
下的非 mish 数据（内嵌分区 plist）自动跳过。blkx 上下文内的 data 即使魔数损坏
也会送入 mish 解析，以产出 `mish_bad_magic`。

mish 头（72 字节）：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | magic `0x6D697368`（`mish`） |
| 4 | 4 | version（文档值 1，不符产生 warning） |
| 8 | 8 | FirstSectorNumber |
| 16 | 8 | SectorCount（本表逻辑扇区数） |
| 24 | 4 | DataStart |
| 28 | 4 | buffersNeeded |
| 32 | 4 | NumberOfBlockChunks（40 字节条目数，含结束标记） |
| 36 | 4 | reserved |
| 40 | 32 | checksum |

每条目 40 字节：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | type |
| 4 | 4 | reserved |
| 8 | 8 | sectorOffset（相对 FirstSectorNumber） |
| 16 | 8 | sectorCount（逻辑 512B 扇区数） |
| 24 | 8 | CompressedOffset（相对 DataFork 起点） |
| 32 | 8 | CompressedLength |

类型标签：`0x00000000` Zero、`0x00000001` Raw、`0x00000002` Ignore、
`0x7FFFFFFE` Comment、`0x80000004` zlib、`0x80000006` bzip2、
`0x80000008` LZFSE、`0xFFFFFFFF` End。未知标签默认按 Error 处理
（`strict_unknown_types=false` 时降为 Warning）。

结束标记走私检测：

- 声明的条目数组不足 72 + count*40 字节（含乘法溢出）：`mish_table_truncated`
  / `mish_entry_count_overflow`，仍解析所有完整条目；
- 数组成员完整但没有 `0xFFFFFFFF`：`mish_missing_end_marker`；
- 结束标记出现在最后一个声明条目之前（其后仍有条目，可被“遇 END 即停”的
  朴素解析器隐藏）：`mish_early_end_marker`；
- blob 在声明数组之后有多余字节：`mish_trailing_bytes`（Warning）。

## 3. 检测引擎规则

逻辑扇区（半开区间 `[start,end)`，邻接不算重叠）：

- `FirstSectorNumber + SectorCount` 或 `first + sectorOffset + sectorCount`
  溢出 uint64：`sector_range_overflow`；
- 块区间超出所属 mish 表声明范围：`sector_exceeds_table`；
- 块区间右端超过全局 `koly.SectorCount` 上界：`sector_exceeds_koly_limit`；
- 任意两个带扇区的块（跨表、跨块）区间相交：`sector_interval_overlap`，
  每对报告一条。

物理偏移（DataFork 相对坐标）：

- `CompressedOffset + CompressedLength` 溢出：`physical_range_overflow`；
- 右端超过 `DataForkLength`：`physical_outside_data_fork`；
- 任意两个块的物理区间相交（同一段压缩数据被多个块引用/别名复用）：
  `physical_alias_reuse`；
- Raw/zlib/bzip2/LZFSE 声明了扇区却 `CompressedLength=0`：`data_chunk_empty`；
- Zero 块携带非零长度：`zero_chunk_with_physical_length`（Warning）。

解压炸弹（全部基于声明值的静态比率，不实际解压）：

- 单块比率 `sectorCount*512 / CompressedLength` 超过
  `max_block_expansion_ratio`（默认 1024）：
  `block_expansion_ratio_exceeded`；
- 总比率 `Σ sectorCount*512 / Σ CompressedLength` 超过
  `max_total_expansion_ratio`（默认 1024）：
  `total_expansion_ratio_exceeded`；无压缩字节但有声明扇区时按无限比率处理；
- `Σ sectorCount*512` 超过 `max_total_expanded_bytes`（默认 0=关闭）：
  `total_expanded_bytes_cap_exceeded`；
- 聚合加法溢出：`expanded_bytes_overflow`。

判定：报告 `safe == (error_count() == 0)`。Warning 不改变 `safe`，但会在文本/
JSON 报告与计数中呈现。CLI 退出码：全部 SAFE 为 0，存在 Error 为 1，用法错误
为 2。

## 4. 样本矩阵

`tests/samples.hpp` 定义 3 个合法镜像与 25 个恶意样本的确定性工厂，
`tools/gen_fixtures.cpp` 将其写入 `tests/fixtures/generated/`（或 CMake
构建目录 `generated_fixtures/`）并生成 `manifest.tsv`。测试同时以内存
（`test_audit.cpp`）和磁盘文件（`test_fixture_files.cpp` + `audit_file`）
两条路径断言每个样本的判定与稳定代码。
