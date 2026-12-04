# HFS+ Guard

`hfs_guard` 是一个可嵌入终端磁盘审计宿主的 C++17 静态库，用于在挂载
Apple HFS+ 卷镜像前检查内存破坏与逻辑绕过风险。实现只依赖 C++ 标准库，
不会挂载镜像，也不会修改输入字节。

## 覆盖范围

- 主卷头与副卷头：`H+`/`HX` 签名、对应版本、512 字节以上 2 的幂块大小、
  块数与镜像大小一致性、主副卷头几何及 fork 描述一致性。
- Catalog 与 Extents Overflow B-Tree：头节点、索引节点、叶节点、树高、
  根节点、首尾叶节点、`leafRecords` 计数和 `fLink`/`bLink` 双向链表。
- 节点记录偏移表：尾部逆序表、表项越界、空闲区边界、记录区间反转或重叠、
  记录数无法容纳偏移表。
- Fork 区段：内联及 Extents Overflow 区段、`startBlock + blockCount`
  的 32 位回绕、超出 `totalBlocks`、区段数量与 fork 声明不一致。
- 物理分配别名：不同目录项 CNID 的区段部分或完全覆盖同一分配块，并覆盖
  Catalog、Extents Overflow 等卷内元数据分配。
- CNID 引用图：目录父边、文件父边、硬链接到间接节点边、目录硬链接边；
  检测自引用和多节点环路。硬链接链本身的 `prevLinkID`/`nextLinkID`
  不会被误当成有向环。
- Catalog 记录：文件、目录、thread 记录的基本结构，thread 与对象记录之间
  的父 CNID/类型一致性。

所有发现项都包含绝对镜像字节偏移；如适用，同时包含 B-Tree 类型、节点号、
记录号。扫描器对截断或恶意字段返回违规，而不是抛出越界异常。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

测试会生成确定性的 64 KiB HFS+ 样本，包括正常 H+/HX 镜像，以及逐项注入的
签名、副卷头、链表环、偏移表、树高、索引环、32 位区段回绕、别名和 CNID
环攻击。文件 API 测试只在 `TMPDIR` 中创建临时样本。

## 接入示例

```cpp
#include <hfs_guard/hfs_guard.hpp>

#include <iostream>

int main() {
    hfs_guard::Scanner scanner;
    hfs_guard::ScanResult result = scanner.scan_file("/path/to/image");

    for (const auto& violation : result.violations) {
        std::cerr << hfs_guard::to_string(violation.code)
                  << " tree=" << hfs_guard::to_string(violation.tree)
                  << " offset=" << violation.offset
                  << " node=" << violation.node
                  << " record=" << violation.record
                  << ": " << violation.detail << '\n';
    }
    return result.clean() ? 0 : 2;
}
```

内存输入同样可用：

```cpp
std::vector<std::uint8_t> bytes = /* image bytes */;
hfs_guard::ScanResult result = hfs_guard::Scanner().scan(bytes);
```

`hfs_guard::scan(...)`、`hfs_guard::scan_file(...)` 提供同等功能的自由函数。
`ScanOptions` 可关闭别名或 CNID 检查，并限制最大发现项数和最大扫描节点数。

## CMake 导入

构建树中：

```cmake
add_subdirectory(path/to/hfs_guard)
target_link_libraries(your_auditor PRIVATE hfs_guard::hfs_guard)
```

`install` 目标会安装静态库、公开头文件和 `hfs_guardTargets.cmake`。库目标
使用 `POSITION_INDEPENDENT_CODE`，可链接进宿主进程或插件。

安装后也可直接查找包：

```cmake
find_package(hfs_guard 1 CONFIG REQUIRED)
target_link_libraries(your_auditor PRIVATE hfs_guard::hfs_guard)
```

## 设计边界

- 扫描器不解析 HFS+ 分区封装、APFS、HFS 标准卷或压缩 DMG 容器；宿主应先
  提供原始 HFS+ 分区字节流。
- 不执行 Catalog/Extents 键的全序比较；检测重点是结构完整性、分配关系和
  引用图安全。正常样本与键顺序无关。
- 为抵御超大恶意树，默认最多扫描 `1,000,000` 个 B-Tree 节点并最多保留
  `10,000` 条发现项，可通过 `ScanOptions` 调整。
