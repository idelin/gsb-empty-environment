# OCFS2 静态漏洞检测库

这是一个可嵌入 C++17 存储审计宿主的 OCFS2 离线元数据检测库。它只依赖 C++17
标准库，不执行挂载、不调用内核，也不会修改镜像。

## 能力范围

- 在 `2 * blocksize` 偏移探测超级块，支持 512、1024、2048、4096 字节块大小。
- 校验 4KB 到 1MB、且为块大小 2 的幂次倍的簇大小。
- 按小端序解析 `ocfs2_dinode`、`ocfs2_extent_list`、`ocfs2_extent_block`、
  `ocfs2_chain_list`、`ocfs2_group_desc` 与内联数据。
- 启用 `META_ECC` 时，用多项式 `0x82F63B78` 的 Castagnoli CRC32C 校验元数据块。
  计算时把块内 8 字节 `ocfs2_block_check` 字段清零，存储值按 32 位小端比较。
- 扫描根目录、系统目录、所有 `INODE01` 候选块，以及调用方额外指定的 inode。
- 检测区段树深度倒挂、重复/自指节点、逻辑簇逆序与重叠、叶簇总数不符。
- 检测物理区间 64 位溢出、越界、侵入元数据/保留块，以及非 Refcount 文件间重叠。
- 检测内联数据计数/大小/簇数字段冲突和分配标志冲突。
- 检测链式分配器组链环路、`bg_chain` 错配、组物理区间重叠、位图容量错误和自由位数篡改。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为静态库 `ocfs2_audit`，公共头文件位于 `include/ocfs2/`。
库和测试均以 `-Wall -Wextra` 编译。

如果 macOS 上的 `/usr/bin/ar` 因未配置 Xcode 工具链而不可用，可显式指定自带
Command Line Tools 的归档器：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 基本用法

```cpp
#include "ocfs2/ocfs2_audit.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

int main() {
    std::ifstream input("disk.img", std::ios::binary);
    std::vector<std::uint8_t> image(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());

    ocfs2_audit::ScanOptions options;
    options.verifyChecksums = true;
    options.checkCrossFileOverlaps = true;

    const auto report = ocfs2_audit::scanImage(image, options);
    for (const auto &issue : report.issues) {
        std::cerr << ocfs2_audit::toString(issue.code) << " block="
                  << issue.block << " inode=" << issue.inode << ": "
                  << issue.message << '\n';
    }
    return report.ok() ? 0 : 1;
}
```

对于块设备或自定义存储后端，可避免一次性加载镜像：

```cpp
auto report = ocfs2_audit::scanReader(
    imageSize,
    [](std::uint64_t offset, void *destination, std::size_t length) {
        return backend.read(offset, destination, length);
    });
```

`ScanOptions::additionalInodeBlocks` 可加入调用方从目录树或其他索引中发现、
但不在连续块区内自动枚举的 inode。将 `scanAllInodes` 设为 `false` 时，只检查
根目录、系统目录和额外列出的 inode，适合增量审计。

## 公共接口

- `scanImage()`、`scanReader()`：执行完整静态扫描并返回 `Report`。
- `Report::ok()`：仅当没有 `Severity::Error` 时返回 `true`。
- `IssueCode`：机器可读的问题分类，`block` 与 `inode` 标识相关元数据。
- `crc32c()`：公开的标准 Castagnoli CRC32C 实现，可用于镜像构造工具。
- `include/ocfs2/ocfs2_layout.h`：盘上结构偏移、签名、标志位与特性常量。

## 安全边界

- 所有读取都做镜像边界与 `uint64_t` 乘法/加法检查。
- 区段树和组链遍历均有访问集合、深度上限和步数预算，避免恶意环路导致无界执行。
- 发现校验和失败后仍继续做结构性检查，以在一次审计中收集更多可操作问题。
- 库不信任块内自标识，`i_blkno`、`h_blkno`、`bg_blkno` 均与实际物理块比对。

测试镜像由 `tests/test_ocfs2_audit.cpp` 内自包含构造器生成，覆盖四种块大小、
合法镜像、区段深度倒挂、区段自环、跨文件物理重叠、内联大小越界、组链环路、
组物理区间重叠、`bg_chain` 错配、位图空闲计数篡改、CRC 篡改和物理越界。
