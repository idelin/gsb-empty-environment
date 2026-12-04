# EROFS Guard

`erofs_guard` 是一个只依赖 C++17 标准库的 EROFS（Enhanced Read-Only File System）
原始镜像静态安全检测库与命令行扫描器。它离线读取镜像，不挂载、不解压不可信数据，
用于容器镜像准入、OTA 网关和固件扫描宿主识别畸形超级块、越界元数据、目录穿越、
目录环和压缩炸弹。

## 检测能力

| 阶段 | 检查内容 | 典型问题码 |
| --- | --- | --- |
| 超级块 | 偏移 `1024` 的 128 字节小端 `erofs_super_block`、魔数 `0xE0F5E1E2`、`blkszbits ∈ [9,16]`、块容量乘法溢出与镜像长度、`meta_blkaddr`/`xattr_blkaddr` 范围、CRC32C | `BAD_MAGIC`、`INVALID_BLOCK_BITS`、`BLOCK_COUNT_OVERFLOW`、`META_BLOCK_OUT_OF_RANGE`、`SUPERBLOCK_CRC_MISMATCH` |
| Inode | `meta_offset + nid * 32` 槽位公式、32/64 字节 Inode、`i_format` 低 4 位、五种数据布局、`i_size`、内联 xattr 区、普通/内联/chunk/压缩数据块范围 | `INODE_SLOT_OUT_OF_RANGE`、`INVALID_INODE_FORMAT`、`XATTR_REGION_OUT_OF_RANGE`、`DATA_BLOCK_OUT_OF_RANGE`、`CHUNK_INDEX_OUT_OF_RANGE` |
| 目录 | 12 字节 `erofs_dirent` 数组、首项 `nameoff == dirent_count * 12`、后续 `nameoff` 严格递增、块尾边界、空名、`/`、NUL、`.`/`..`、文件类型与 Inode 模式一致性 | `NAME_OFFSET_NOT_MONOTONIC`、`NAME_OFFSET_OVERLAP`、`PATH_TRAVERSAL_NAME`、`ILLEGAL_FILE_NAME_BYTE` |
| 目录图 | 显式 DFS 访问栈、祖先 NID 环、重复目录 NID/目录硬链接、可配置嵌套深度 | `DIRECTORY_CYCLE`、`DIRECTORY_HARD_LINK`、`DIRECTORY_DEPTH_EXCEEDED` |
| 压缩元数据 | 8 字节 `z_erofs_map_header`、8 字节 lcluster 索引、算法 ID `0..3`、HEAD/PLAIN `pblkaddr` 范围、索引长度、逻辑/物理分配长度比值 | `INVALID_COMPRESSION_ALGORITHM`、`COMPRESSED_BLOCK_OUT_OF_RANGE`、`COMPRESSION_INDEX_TRUNCATED`、`COMPRESSION_RATIO_TOO_HIGH` |

CRC32C 使用 Castagnoli 反射多项式 `0x82F63B78`，标准初值/异或输出；
`"123456789"` 的已知校验值为 `0xE3069283`。库内超级块校验按任务约定覆盖
偏移 `1024` 起的 128 字节超级块，并将偏移 `4` 的 checksum 字段按零参与计算。

压缩比值不执行解压：扫描器统计 HEAD/PLAIN lcluster 引用的物理块分配量，
以 `ceil(i_size / physical_allocated_bytes)` 作为保守膨胀比；默认红线为 `256`，
可通过 `ScanOptions::max_compression_ratio` 或 CLI `--max-ratio` 调整。

## 目录结构

- `include/erofs_guard/erofs_guard.hpp`：公共 C++17 API、报告和选项。
- `src/erofs_guard.cpp`：二进制读取、CRC32C、全部静态检查与 JSON/文本报告。
- `tools/erofs_scan.cpp`：命令行扫描器。
- `tests/test_erofs_guard.cpp`：无第三方测试框架的断言测试集和 fixture 生成入口。
- `tests/erofs_fixture.hpp`：确定性合规镜像及攻击镜像构造器。
- `tests/fuzz_smoke.cpp`：3500 组随机/变异输入的边界稳定性冒烟测试。
- `CMakeLists.txt`：静态库、CLI、CTest/CDash 测试和安装规则。

## 构建与测试

要求支持 C++17 的编译器和 CMake 3.16+。

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

当前测试集包含 15 个 CTest 用例：

- C++ 单元断言：CRC32C 已知向量、合规多布局镜像、CRC 篡改、非单调 `nameoff`、
  路径穿越、目录环、目录硬链接、深度限制、压缩块越界、压缩炸弹、非法算法、
  超级块几何攻击、截断/空输入。
- 随机稳定性冒烟：3000 组随机字节镜像和 500 组合规镜像变异，验证所有读取路径
  均有边界保护且不会挂起。
- CLI 集成：`--help`、合规镜像 JSON，以及 10 个攻击 fixture 的非零退出码。

测试程序也可以把全部确定性 fixture 写入目录：

```sh
./build/erofs_guard_tests --write-fixtures build/fixtures
./build/erofs_scan build/fixtures/valid.ero --json
./build/erofs_scan build/fixtures/compress-bomb.ero
```

在某些 macOS 命令行环境中，系统 `/usr/bin/ar` 可能指向需要 GUI 选择 Xcode 的
垫片；CMake 会在存在 `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动回退。
也可以显式传入：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 命令行用法

```sh
erofs_scan [options] <erofs-image>

--json                  输出 JSON 报告
--max-depth <n>         最大目录嵌套深度，默认 128
--max-ratio <n>         最大逻辑/物理压缩比，默认 256
--max-name-bytes <n>    最大文件名长度，默认 255
--no-crc                跳过超级块 CRC32C 校验
-h, --help              显示帮助
```

退出码：

- `0`：未发现 Error/Critical 问题，镜像通过准入扫描。
- `1`：发现安全/结构问题，或镜像无法读取。
- `2`：命令行参数错误。

文本报告按检查阶段输出 `[CRITICAL]`、`[ERROR]`、`[WARNING]`  findings，
并在末尾打印解析统计和 `PASS/FAIL`。JSON 适合接入容器准入流水线或 SIEM。

## 库 API

```cpp
#include "erofs_guard/erofs_guard.hpp"

int main() {
    erofs_guard::ScanOptions options;
    options.max_directory_depth = 64;
    options.max_compression_ratio = 128;

    const erofs_guard::ScanReport report =
        erofs_guard::scan_file("/path/to/image.ero", options);

    if (!report.safe()) {
        for (const auto& finding : report.findings) {
            std::cerr << finding.code_name << " @ " << finding.offset
                      << ": " << finding.message << '\n';
        }
        return 1;
    }
    return 0;
}
```

也可以使用 `erofs_guard::scan_bytes(image, options)` 直接扫描内存镜像。
`ScanReport::has(FindingCode::DirectoryCycle)`、`count(...)` 和 `first(...)`
提供稳定的程序化判定；`format_text()` 与 `format_json()` 直接生成报告。

## 安全设计说明

- 所有多字节整数均按小端显式解码，不依赖宿主机字节序或磁盘结构体对齐。
- 所有偏移和长度先做 uint64 溢出与镜像边界检查，再访问字节。
- 扫描器不调用 `mount`、不执行解压、不跟随符号链接或访问镜像外路径。
- 目录遍历使用已访问 NID 集合和当前祖先栈，环与重复目录链接不会导致无限递归。
- 压缩检查只解析索引和地址，不分配按 `i_size` 放大的解压缓冲区。
- 库只使用 C++17 标准库；测试 fixture 构造器同样是确定性的，不依赖 `mkfs.erofs`。

该实现聚焦任务要求的核心准入向量和 EROFS 核心磁盘布局；完整 EROFS 运行时还包含
设备表、metabox、48 位地址和新版编码 extent 等扩展。接入真实大规模镜像时，
可在此解析器上继续补充这些 profile，而所有现有边界和报告接口保持不变。
