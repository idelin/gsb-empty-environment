# SquashFS v4.0 静态安全准入库

面向物联网固件网关、容器镜像准入与解包前置检查的 C++17 库。实现只做静态结构遍历，不依赖 zlib、xz、zstd 等外部解压库，不把镜像内容写入磁盘。

## 能力范围

- 严格校验 96 字节小端 Superblock：魔数、4.0 版本、4 KiB 到 1 MiB 的 2 的幂块大小、`block_log` 一致性、`bytes_used`、表起始偏移范围/顺序/重叠。
- 解析未压缩 Metadata Block；压缩 Metadata Block 必须通过注入回调解压，否则失败闭合，并执行单块及聚合膨胀比预算。
- 解析 Basic/Extended Directory、Regular、Symlink、Device、FIFO、Socket Inode，支持跨 Metadata Block 的 Inode 与目录流。
- 从 `root_inode` 遍历整棵树，检测目录 Inode 环路、过深嵌套、重名项、`/`、NUL、`.`、`..` 名称，以及路径长度/资源上限。
- 在虚拟根目录语义下规范化 Basic/Extended Symlink 目标，阻断绝对目标和越过根目录的 `..`。
- 对设备节点与 SUID/SGID 权限输出策略化告警。
- 追踪普通文件 `blocks_start`、`block_sizes[]` 的物理区间，检测越界、同 Inode 重叠、跨 Inode 块共享，以及 `total logical / image size` 膨胀炸弹。
- 校验 `fragment_block_index`、`fragment_offset` 及尾部长度不超过 `block_size`。

## 快速使用

```cpp
#include "squashfs_inspector.hpp"

squashfs::InspectionPolicy policy;
policy.max_expansion_ratio = 64.0;
policy.treat_warnings_as_errors = true;

squashfs::SquashFsInspector inspector(policy);

// 可选：为 gzip/xz/zstd 等压缩元数据注入宿主已有解码器。
inspector.setDecompressionCallback(
    [](std::uint16_t compression,
       const std::uint8_t* input,
       std::size_t inputSize,
       std::size_t maxOutput,
       std::vector<std::uint8_t>& output) {
        return hostDecode(compression, input, inputSize, maxOutput, output);
    });

std::vector<std::uint8_t> image = readFirmwareImage();
squashfs::InspectionSummary result = inspector.inspect(image);

if (!result.admitted) {
    for (const squashfs::SquashFsFinding& finding : result.findings) {
        report(squashfs::toString(finding.severity),
               squashfs::toString(finding.code),
               finding.path,
               finding.message);
    }
}
```

也可以使用 `inspect(const uint8_t*, size_t)` 或 `inspectFile(path)`。`inspectFile` 只使用标准库文件流。

## 结果语义

- `InspectionSummary::superblock_valid`：Superblock 与表布局通过严格检查。
- `InspectionSummary::tree_valid`：根目录递归遍历完整结束。
- `InspectionSummary::ok`：没有任何 `Error` 或 `Critical` finding。
- `InspectionSummary::admitted`：在 `ok` 基础上应用 `treat_warnings_as_errors` 策略。
- `findings`：包含 `FindingCode`、`Severity`、文件系统内路径、镜像偏移与说明。

关键代码包括 `TableOverlap`、`TablesNotOrdered`、`MetadataOutOfRange`、`MetadataExpansionLimit`、`DirectoryLoop`、`PathTraversal`、`SymlinkEscape`、`SharedDataBlock`、`BlockSharingBomb`、`FragmentOutOfRange`、`FragmentOffsetOutOfRange`、`ExpansionRatioExceeded`、`DeviceNode` 与 `PrivilegedMode`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试不依赖外部镜像或解压库。`tests/test_squashfs_inspector.cpp` 在内存中合成合法未压缩 SquashFS v4.0 镜像及以下对抗样本：

- 表偏移重叠
- 跨文件共享物理块的膨胀炸弹
- `block_size` / `block_log` 不一致
- 目录引用环路
- 含 `/`、NUL 或 `..` 的目录项
- 绝对路径与越过根目录的相对符号链接
- 碎片索引/偏移越界
- 压缩元数据回调、回调缺失与元数据膨胀超预算
- 设备节点与 SUID 位告警

## 实现边界

- 库不内置 gzip/xz/lzo/lz4/zstd 解码器。未压缩块直接解析；压缩元数据块在无回调时产生 `UnsupportedCompression` 并拒绝准入。
- 默认不主动解压普通文件数据块，只依据 Inode 声明和物理块区间做静态预算。需要逐块验证时可启用 `verify_compressed_data` 并提供回调。
- 设备节点和 SUID/SGID 默认是 `Warning`，通过策略可升级为拒绝。
