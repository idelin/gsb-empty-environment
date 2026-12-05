# exFAT Cluster / Directory-Entry Library (C++17)

面向嵌入式闪存与大容量移动存储驱动的零依赖 exFAT 元数据组件。库只使用
C++17 标准库，可在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 下零告警
编译。

## 核心能力

- `AllocationBitmap`：按 exFAT 簇号 `2..N+1` 管理 Allocation Bitmap，支持
  连续区间首次适配、回绕搜索、位图序列化与尾部填充位封口。
- `FatTable`：32 位 FAT 表、链遍历/长度校验/环路检测、原子批量更新。
- `ClusterAllocator`：Bitmap 与 FAT 双轨分配。新建连续文件只置位 Bitmap，
  FAT 保持空闲；当追加无法紧邻扩展时，先把历史连续区间完整写入 FAT，再切换
  为 `NoFatChain=0`。
- `DirectoryEntrySet`：编码/解码 `File (0x85)`、`Stream Extension (0xC0)`、
  `File Name (0xC1)` 目录项集，校验 16 位旋转和与 NameHash。
- `UpCaseTable`：内置常用 Unicode 大写映射，并支持从真实 `\UpCase` 表字节
  （含压缩格式与 32 位表校验和）加载。
- `ExFatVolume`：目录项、分配器与数据读写的集成层，严格维护
  `ValidDataLength <= DataLength`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖：

1. 连续文件转碎片化时历史簇区间回填 FAT，且旧区间无半截断链。
2. 断电/半写目录项集的校验和拦截、NameHash 校验与删除标记。
3. `[ValidDataLength, DataLength)` 读零保护，且不产生任何设备读。
4. 跨簇文件（`NoFatChain=1` 与 `NoFatChain=0`）删除后 Bitmap/FAT 零泄漏。
5. FAT 环路检测时不进行部分回收。

## 快速使用

```cpp
#include "exfat/device.hpp"
#include "exfat/volume.hpp"

#include <memory>
#include <vector>

auto device = std::make_shared<exfat::MemoryClusterDevice>(1024, 4096);
exfat::ExFatVolume volume(device);

if (volume.create(u"boot.bin", 0) != exfat::Error::None) {
    // 处理创建失败
}

std::vector<std::uint8_t> data(8192, 0x5A);
if (volume.append(u"boot.bin", data.data(), data.size())
        != exfat::Error::None) {
    // 处理写入失败
}

std::vector<std::uint8_t> out(64);
std::size_t actual = 0;
if (volume.read(u"boot.bin", 0, out.data(), out.size(), &actual)
        != exfat::Error::None) {
    // 处理读取失败
}
```

生产环境应加载卷上的真实 `\UpCase` 表，而不是只使用内置近似表：

```cpp
auto table = exfat::UpCaseTable::from_table_bytes(upcase_file_bytes);
if (table) {
    exfat::ExFatVolume volume(device, table.value());
}
```

## 关键实现约定

### Bitmap / FAT 双轨

- exFAT 簇号从 `2` 开始；Bit 0 对应簇 2。
- 新建文件的簇区间若物理连续：仅更新 Bitmap，FAT 项保持 `0`，目录项
  `NoFatChain=1`。
- 追加时先尝试 `last_cluster+1`。若不能紧邻扩展，则分配新碎片并构造覆盖
  “全部历史簇 + 新簇”的完整链，通过 `FatTable::apply_updates_atomic`
  一次性提交。该函数先验证所有簇号与 FAT 值，再统一写入，失败时不会留下
  前缀链。
- 崩溃一致性依赖发布顺序：完整 FAT 链先落盘并同步，之后才更新目录项
  Stream Extension 的 `NoFatChain`/`FirstCluster`/`DataLength`。这样断电时
  旧目录项仍可按连续布局解释，不会看到半截链。

### 目录项集

- `SetChecksum` 覆盖整个目录项集，但跳过 File 条目偏移 `2..3` 的
  `SetChecksum` 字段；算法为 16 位循环右移后累加每个字节。
- `NameHash` 对 UTF-16LE 码元逐项经 Up-case Table 映射后，同样使用 16 位
  循环右移累加。
- `NameLength` 是 UTF-16 码元数，每个 File Name 条目容纳 15 个码元。
- 解码先按 `SecondaryCount` 确定集合边界，再验证校验和、类型序列、名称
  填充、NameHash 以及 `ValidDataLength <= DataLength`，任一失败均拒绝该集。
- 删除时清零条目类型最高位 `InUse`，使后续扫描将集合视为已删除。

### 数据长度

- `DataLength` 决定分配簇数（向上取整）；`ValidDataLength` 只表示已初始化
  前缀。
- `read()` 对 `[ValidDataLength, DataLength)` 直接合成零，不调用
  `ClusterDevice::read_cluster`，因此不会泄露旧残留数据。
- 在 `ValidDataLength` 之后写入时，先零填充空洞，再写新数据，保证新提升的
  有效区间没有旧垃圾。

### 删除与回收

- `NoFatChain=1`：按 `FirstCluster + 簇数` 连续区间直接清 Bitmap，不访问
  FAT。
- `NoFatChain=0`：沿 FAT 链逐簇回收并清 FAT 项；遍历使用已访问集合与期望
  长度校验，检测到环路或长度不符时在释放任何簇之前返回错误。

## 目录结构

```text
include/exfat/
  allocator.hpp   Bitmap/FAT 双轨分配与连续转碎片化
  bitmap.hpp      Allocation Bitmap
  checksum.hpp    16/32 位旋转和、目录项集校验和、NameHash
  common.hpp      错误、字节序、基础类型
  device.hpp      簇设备接口与内存测试设备
  directory.hpp   目录项集编解码
  fat.hpp         FAT 表与链操作
  upcase.hpp      Up-case Table
  volume.hpp      集成卷/文件 I/O 与 VDL 语义
src/              对应实现
tests/            行为测试（无外部测试框架）
```

## 集成说明

`ExFatVolume` 面向驱动层的内存态元数据管理；`AllocationBitmap::to_bytes()`、
`FatTable::to_bytes()` 与 `directory_slots()` 可用于把 Bitmap、FAT 和目录项
集写回实际扇区。默认 `UpCaseTable::standard()` 覆盖 ASCII、Latin-1、
Greek、Cyrillic 与全角字母，完整兼容性应使用卷内真实 Up-case Table。
