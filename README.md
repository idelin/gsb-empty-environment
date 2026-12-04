# JFFS2 OTA 静态安全分析组件

这是一个 C++17 纯标准库实现的 Linux JFFS2 原始闪存镜像静态分析器。组件只解析字节流，不做解压、不挂载镜像，也不依赖 mtd-utils、zlib 或任何第三方库，适合由 OTA 审核宿主在接纳固件包前调用。

## 主要能力

- 自动识别 JFFS2 魔数大小端，拒绝同一镜像混用两种端序。
- 校验 common header CRC、inode 数据区 CRC、dirent 节点 CRC 与文件名校验和。
- 检查节点起点对齐、物理节点跨度 `PAD(totlen)` 的越界截断、擦除块跨界，以及节点体内嵌入另一个合法节点的重叠布局。Linux JFFS2 的原始 `totlen` 对变长 dirent 和压缩数据通常是未对齐的，分析器默认按 `PAD(totlen)` 推进；需要拒绝此类节点时可将 `strictTotlenAlignment` 设为 `true`。
- 按 inode 聚合所有 accurate 数据分片，检查 `offset + dsize` 的 32 位回绕、单节点 `dsize` 上限、空洞上限、`dsize/csize` 膨胀比、每 inode 分片数、累计解压尺寸与 version 跨度。
- 忽略带 `JFFS2_NODE_ACCURATE` 清除位的过期节点对当前命名空间的语义影响，但仍校验其结构、长度与 CRC。
- 选取每个 `(pino, name)` 的最新 dirent，构建 `pino -> ino` 图并迭代检测环路；忽略 `.`/`..` 自引用，避免合法目录项误报。
- 检查目录项文件名长度、`nsize` 越界、NUL、斜杠、反斜杠、控制字符等非法路径字节。
- 对解析过程设置节点数、分片数、累计尺寸和 finding 数上限，避免分析器自身被畸形镜像拖入内存耗尽。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

单元测试不依赖外部测试框架，覆盖：

- 合法小端、大端多擦除块镜像；
- 头部 CRC、inode 数据 CRC、dirent 节点 CRC 与名称 CRC 损坏；
- 严格模式下的 `totlen` 非对齐、截断、擦除块跨界、节点重叠；
- `offset + dsize` 回绕、压缩比炸弹、空洞炸弹、version 跨度、累计 `dsize` 与分片数超限；
- 目录环路、超长名称、名称越界、非法路径字符；
- 全擦除闪存、大小端混用与非 JFFS2 数据。

## 宿主 API

```cpp
#include "jffs2_analyzer.h"

std::vector<std::uint8_t> image = readFirmwarePartition();

jffs2_audit::Config config;
config.eraseBlockSize = 128 * 1024;

const jffs2_audit::Report report = jffs2_audit::analyze(image, config);
if (!report.isSafe()) {
    for (const auto& finding : report.findings) {
        rejectOrQuarantine(finding);
    }
}
```

`Report::findings` 中每条结果都带有稳定的 `FindingCode`、严重级别、镜像内偏移以及可得的 inode/version。`Report::hasErrors()` 只关注 `Error` 级别；`Report::isSafe()` 还要求分析完整结束。`Warning` 表示可疑但不一定违反 JFFS2 结构，宿主可自行决定策略。

## 配置说明

`Config::eraseBlockSize` 必须由宿主按目标设备闪存几何设置，因为原始 JFFS2 镜像本身不携带擦除块尺寸。默认值为 128 KiB；设为 `0` 关闭擦除块跨界检查。

`Config::strictTotlenAlignment` 默认为 `false`，以兼容真实 `mkfs.jffs2`/内核写出的非四字节原始 `totlen`。默认模式下，inode/dirent 的 `totlen` 必须等于“头部加实际数据/文件名长度”或其四字节补齐值，其他不一致会报 `NodeLengthUnaligned`；设为 `true` 时，任何原始 `totlen` 非四字节倍数都会额外报错。

主要阈值默认值：

| 字段 | 默认值 |
| --- | --- |
| `maxNameLength` | 254 |
| `maxCompressionRatio` | 1024 |
| `maxDsizePerNode` | 64 MiB |
| `maxHoleSize` | 64 MiB |
| `maxTotalDsizePerInode` | 256 MiB |
| `maxFragmentsPerInode` | 65536 |
| `maxVersionSpan` | 1000000 |
| `maxNodes` | 1000000 |
| `maxFindings` | 10000 |

除 `maxNodes`、`maxFindings` 外，尺寸、比例、分片数和 version 跨度阈值设为 `0` 表示关闭该单项检查。生产环境应根据固件体积、页大小和压缩算法实测分布收紧阈值。

## 命令行工具

```sh
./build/jffs2_audit_cli firmware.jffs2 131072
```

退出码：`0` 表示未发现 `Error` 且分析完整，`1` 表示拒绝，`2` 表示文件或参数错误。
