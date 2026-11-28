# NTFS Forensics

`ntfs_forensics` 是一个零第三方依赖、可嵌入的 C++17 静态库，用于在用户态直接分析原始 NTFS 分区镜像。它不会挂载卷，也不依赖操作系统 NTFS 驱动。

## 覆盖范围

- 解析并验证 512 字节 NTFS VBR：OEM ID、扇区/簇大小、卷大小、MFT/MFTMirr 起始簇、负数或正数编码的 `ClustersPerFileRecordSegment`。
- 校验 MFT 记录头、`BytesAllocated`/`BytesInUse`、属性区偏移和每条记录的 USA（Update Sequence Array）。
- 校验每个扇区尾部的 USN，恢复被 Fixup 替换的原始尾字节后解析属性。
- 顺序遍历属性链，拒绝过短、未对齐、越过 `BytesInUse`、零长度或缺少 `0xFFFFFFFF` 终止符的属性。
- 完整解码 Data Runs：无符号簇长、二进制补码相对 LCN、稀疏 Run、8 字节字段上限和 64 位溢出检查。
- 拒绝负 LCN、越过 `TotalSectors` 的簇引用，以及 VCN 覆盖范围不匹配。
- 从 `$MFT` 的 `$DATA` Runlist 读取全部记录；无可用 Runlist 时可回退到从 `MftCluster` 开始的连续扫描。
- 检测任意非驻留 `$DATA` 流之间的簇区间重叠，包括同一文件的多个流（Cross-linked Clusters）。
- 从 `$FILE_NAME` 重建目录父子图，检测非根目录环路；根目录 MFT 5 的自引用是合法的。
- 报告所有 `NameLength > 0` 的 `$DATA` 命名流，包括驻留和稀疏流，输出 UTF-8/UTF-16LE 流名和已分配簇范围。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `ntfs_forensics`，别名目标为 `ntfs_forensics::ntfs_forensics`。公共头文件为 `include/ntfs_forensics.hpp`。

## 快速使用

```cpp
#include <ntfs_forensics.hpp>

#include <iostream>

int main() {
    const ntfs::Result<ntfs::AnalysisReport> result =
        ntfs::analyze_file("partition.img");
    if (!result) {
        std::cerr << result.error().message << " @ "
                  << result.error().offset << '\n';
        return 1;
    }

    const ntfs::AnalysisReport& report = result.value();
    for (const ntfs::NamedDataStreamFinding& ads :
         report.named_data_streams) {
        std::cout << "MFT " << ads.mft_number << " stream "
                  << ads.stream_name << " clusters " << ads.first_lcn
                  << '-' << ads.last_lcn_inclusive << '\n';
    }
    for (const ntfs::ClusterOverlap& overlap : report.cluster_overlaps) {
        std::cout << "cross-link at LCN " << overlap.overlap_first_lcn
                  << '\n';
    }
    for (const ntfs::DirectoryCycle& cycle : report.directory_cycles) {
        std::cout << "directory cycle with "
                  << cycle.mft_numbers.size() << " records\n";
    }
    return report.has_critical_findings() ? 2 : 0;
}
```

`analyze_image()` 对结构性损坏返回失败的 `Result`（例如 Fixup 失配、恶意属性长度或 Runlist 越界）。可成功完成解析但包含攻击特征时，返回成功报告，并在 `findings`、`cluster_overlaps`、`directory_cycles` 和 `named_data_streams` 中给出证据；`has_critical_findings()` 可用于快速判定。

低层接口 `parse_boot_sector()`、`decode_runlist()` 和 `parse_mft_record()` 也公开，便于对已有取证流水线中的单个扇区、Runlist 或记录进行独立验证。

## 测试

单元测试使用自构造的原始 NTFS 镜像，覆盖：

- 合法 VBR、正负记录长度编码、驻留与非驻留文件；
- Fixup USN 篡改、USA 越界和 USA 数量错误；
- 恶意属性长度与缺失终止符；
- 负相对 LCN、超过 8 字节字段、稀疏 Run、VCN/LCN 64 位溢出；
- 跨文件交叉簇和同一文件多流交叉簇；
- `$FILE_NAME` 目录父引用环路；
- 命名 ADS 隐藏流及精确簇范围。
