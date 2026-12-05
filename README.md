邮件网关与文件准入沙箱的静态分析引擎需嵌入纯 C++17 标准库实现的 7-Zip（.7z）归档静态漏洞检测组件，在交由解压库展开前拦截畸形元数据触发的死循环、越界读与内存耗尽漏洞。组件校验 32 字节 SignatureHeader（魔数 37 7A BC AF 27 1C、版本号、StartHeaderCRC、NextHeaderOffset、NextHeaderSize 与 NextHeaderCRC），先确认 32+NextHeaderOffset+NextHeaderSize 不发生 uint64 回绕且不越界，并实现 7z 特有的变长 REAL_UINT64 解码（依首字节前导 1 位数读取后续 0 至 8 字节，拒绝截断与非规范编码）。随后递归审计 Header 与 EncodedHeader 中的 PackInfo、UnpackInfo（Folder、Coders、BindPairs、PackedStreams、UnpackSizes）及 SubStreamsInfo：在有向流图中检测 BindPair 构成的编解码器环路、重复绑定同一 InIndex/OutIndex 或越界流索引；拦截 PackPos+PackSize 越界与打包流区间重叠；阻断 EncodedHeader 多层嵌套深度超限，以及单 Folder 或汇总 UnpackSize 相对 PackSize 膨胀比超预算的解压炸弹。提供库接口与覆盖上述恶意归档样本的单元测试。

---

# sevenzip_guard —— 7z 静态漏洞检测组件

纯 C++17 标准库实现、零第三方依赖的 `.7z` 元数据静态审计引擎。设计为邮件网关 / 文件准入沙箱在调用解压库之前的第一道闸门：解析并审计元数据，对每一类畸形结构给出稳定的错误码与诊断，`Report::accepted == false` 时拒绝归档。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure   # 46 个单元测试
./build/szguard_tests                        # 直接运行测试
./build/7zguard path/to/archive.7z           # CLI 扫描
```

CLI 退出码：`0` 通过；`1` 发现威胁；`2` 用法 / I/O 错误。可调预算：

```sh
./build/7zguard --max-encoded-depth 4 \
                --max-folder-ratio 64 \
                --max-total-ratio 64 \
                --max-next-header 64 \
                --no-crc --allow-opaque sample.7z
```

在本机工具链中使用 Apple Clang 21（`-std=c++17 -Wall -Wextra -Wpedantic -Werror`）验证；测试另在 `-fsanitize=address,undefined` 下 3000 轮随机 / 变异输入 fuzz 无崩溃、无 UB。

## 库接口

```cpp
#include "szguard/sevenzip_guard.hpp"

szguard::Limits limits;            // 全部预算均有保守默认值
limits.maxEncodedHeaderDepth = 8;  // EncodedHeader 递归层数
limits.maxFolderRatio = 1024;      // 单 Folder unpack/pack 整数比预算
limits.maxTotalRatio  = 1024;       // 汇总膨胀比预算

szguard::Report report = szguard::scanBytes(data, size, limits);
// 或 szguard::scanFile("/path/to.7z", limits);

if (!report.accepted) {
    for (const auto& issue : report.issues) {
        // issue.code / issue.severity / issue.message /
        // issue.fileOffset / issue.depth
        log(szguard::issueCodeName(issue.code), issue.message);
    }
    rejectArchive();
}
```

关键类型：`szguard::Report`（诊断列表、`FolderAudit` 统计、`PackInterval` 区间、`summary()`）、`szguard::IssueCode`（约 40 个稳定错误码）、`szguard::Limits`（深度 / 计数 / 比率 / 绝对体积 / CRC / 规范编码开关）。REAL_UINT64 编解码另在 `include/szguard/real_uint64.hpp` 公开为 `decodeRealU64` / `encodeRealU64`，可独立复用。

## 检测规则与恶意样本覆盖

| 威胁类别 | 错误码 | 测试样本 |
| --- | --- | --- |
| 文件 < 32 字节 / 空输入 | `FileTooSmall` / `InputEmpty` | `signature_empty_and_truncated_rejected` |
| 魔数错误 | `BadMagic` | `signature_bad_magic_rejected` |
| 版本号越界（仅接受 major 0、minor 2–4） | `UnsupportedVersion` | `signature_version_validation` |
| StartHeaderCRC 不符（CRC32 覆盖偏移 12..31 的 20 字节） | `StartHeaderCrcMismatch` | `signature_bad_start_header_crc_rejected` |
| `32+Offset+Size` uint64 回绕 / 越界 | `OffsetOverflow` / `NextHeaderOutOfBounds` | `signature_offset_overflow/out_of_bounds_rejected` |
| NextHeaderCRC 不符 / 元数据截断 | `NextHeaderCrcMismatch` / `MetadataTruncated` / `NumberTruncated` | `signature_next_header_crc_rejected`、`signature_truncated_next_header_detected` |
| REAL_UINT64 截断与非规范（非最短）编码 | `NumberTruncated` / `NumberNonCanonical` | `test_number.cpp` 8 组用例、`non_canonical_number_inside_archive_flagged` |
| BindPair 构成编解码器环路（coder 有向图 Kahn 拓扑） | `CoderCycle` | `graph_bind_cycle_detected` |
| 重复绑定同一 InIndex / OutIndex | `DuplicateBindEndpoint` | `graph_duplicate_bind_{in,out}_index_detected` |
| BindPair / PackedStream 越界索引、重复 Packed 索引、拓扑不一致 | `BindIndexOutOfRange`、`PackedIndexOutOfRange`、`DuplicatePackedIndex`、`PackedInputInconsistent` | `test_graph.cpp` |
| PackPos 回绕、`PackPos+PackSize` 越界 | `PackPosOverflow` / `PackStreamOutOfBounds` | `pack_pos_overflow_detected`、`pack_interval_out_of_bounds_detected` |
| 打包流区间重叠（跨 PackInfo / 跨递归层统一区间图） | `PackIntervalsOverlap` | `pack_overlapping_intervals_across_packinfos_detected` |
| EncodedHeader 嵌套超预算（COPY 链真实递归审计内层 Header） | `EncodedHeaderDepthExceeded` | `encoded_header_depth_limit_{custom,default}_enforced`、`encoded_chain_reaches_deep_bomb_with_depth_attribution` |
| 单 Folder / 汇总膨胀比超预算、绝对体积上限 | `BombFolderRatio` / `BombTotalRatio` / `BombAbsoluteSize` | `bomb_*` 4 个用例（含 ratio 恰好等于预算的边界放行） |
| 非 COPY EncodedHeader 无法静态解码 | `EncodedHeaderOpaque`（默认 Warning，`allowOpaqueEncodedHeaders=false` 时 Error 失败闭合） | `encoded_header_opaque_codec_warns_then_fails_closed` |
| CRC 子块（全定义 / 稀疏位向量）正确跳过、随机变异不崩溃 | — | `crc_blocks_*`、`fuzz_random_and_mutated_inputs_never_crash` |
| 良性 STORE 归档 / 双链 / 多 Folder + FilesInfo 不误报 | `Report::accepted` | `benign_store_archive_passes_with_stats` 等正向用例 |

## 实现要点

- **偏移基准**：按 7z 规范与主流实现（py7zr / Apache Commons Compress），`NextHeaderOffset` 与 `PackInfo.PackPos` 均相对于 SignatureHeader 末尾（文件偏移 32）；打包流按 `PackPos` 起、依 `PackSizes` 顺序连续排布，绝对区间为 `[32+PackPos+累计尺寸, +尺寸)`。所有加法先做 uint64 回绕检查再与文件大小比较。
- **REAL_UINT64**：首字节前导 1 的个数 `k` 即后续字节数（0..8）；`k=1..7` 时首字节低位携带 `7-k` 个高位载荷，`k=8`（首字节 `0xFF`）后随 8 字节大端完整 uint64。严格模式按各级最小取值（`k=1` 需 ≥128，`k≥2` 需 ≥2^(7k)）拒绝非最短编码，消除解析器歧义。
- **文法保真**：完整实现 `Header` / `EncodedHeader` / `MainStreamsInfo` / `AdditionalStreamsInfo` / `PackInfo`（含 `kSize`、`kCRC` 全定义与稀疏位向量）/ `UnpackInfo`（`kFolder`、复杂 Coder 标志位、派生 `NumBindPairs=TotalOut-1`、`kCodersUnPackSize`）/ `SubStreamsInfo` / `FilesInfo` / `ArchiveProperties` 的边界检查解析。
- **流图审计**：把全局 In/Out 流编号映射回 Coder 节点，BindPair 生成 `producerCoder→consumerCoder` 有向边，Kahn 算法检测环路；同时校验端点范围、重复绑定、PackedIndices 唯一性及“Packed 输入恰为未被 Bind 引用的输入”一致性。
- **递归与炸弹**：对单层纯 COPY Folder（单 Coder、单 Pack 流）直接切片出内层元数据并按 `depth+1` 递归；深度受 `Limits::maxEncodedHeaderDepth` 约束。膨胀比使用溢出安全的整数比较 `unpack > pack * budget`（`__uint128` 之外的除法防护），并辅以绝对解压体积天花板；比率边界 `unpack == pack*budget` 视为合规。
- **引擎自身安全**：所有计数受上限约束、所有读取经有界 `Reader`、递归深度有界、无动态长度未知分配；ASan/UBSan 与 3000 轮 fuzz 验证通过。

## 目录

- `include/szguard/sevenzip_guard.hpp`：公共 API（`scanBytes` / `scanFile` / `Limits` / `Report` / `IssueCode`）。
- `include/szguard/real_uint64.hpp`：REAL_UINT64 规范编解码。
- `src/scanner.cpp`：SignatureHeader 校验、元数据文法解析、流图 / 区间 / 炸弹审计与 EncodedHeader 递归。
- `src/crc32.hpp`、`src/byte_reader.hpp`：CRC32 与有界读取器（内部头）。
- `src/file_scan.cpp`：文件读取入口。
- `tools/7zguard_cli.cpp`：命令行扫描器。
- `tests/`：微型注册式测试框架、手工字节级归档构造器（`fixture_builder.hpp`）与 46 个用例。
