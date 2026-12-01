# ZNS Log-Structured Storage Library

一个零外部依赖、可嵌入的 C++17 Zoned Namespace（ZNS）日志结构存储层。库使用固定容量 Zone、追加写指针、逻辑块到物理槽位映射，以及带 CRC32C 和单调代际号的双缓冲 Superblock / 增量映射日志，支持崩溃后的确定性恢复与扇区级撕裂写模拟。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/zns_basic_example
```

库目标 `zns_core` 和测试/示例均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic
```

不依赖第三方库；仅使用 C++ 标准库和项目内 CRC32C 实现。

## 核心能力

- Zone 状态机：`Empty`、`ImplicitlyOpen`、`ExplicitlyOpen`、`Closed`、`Full`、`ReadOnly`、`Offline`。
- 严格执行 `max_open_zones` 与 `max_active_zones`。按 ZNS/Linux 语义，Open 集合为 `ImplicitlyOpen + ExplicitlyOpen`；Active 集合还包含 `Closed`，因此配置要求 `max_open_zones <= max_active_zones <= zone_count`。
- Write Pointer 以扇区为单位单调追加，逻辑块大小必须是扇区大小的整数倍；写入不得越过 `zone_capacity_sectors`。
- 写入需要新 Zone 且 Open 槽位已满时，自动关闭满足条件的 `ImplicitlyOpen` 区：无在途写，且当前有效块数最少；并列时选择最小 Zone ID。
- 自动 Close 只释放 Open 槽位，被关闭的部分写 Zone 仍占用 Active 配额；Active 配额不足时返回 `ActiveZoneLimit`，需由主机 Finish 或 Reset 相应 Zone。
- 覆盖写追加新版本物理槽位，旧映射槽位立即从有效位图清除；删除清除映射和位图。
- Zone Reset 回收 Write Pointer 与有效位图；非强制 Reset 在仍有有效映射时返回 `ZoneHasValidData`，`force=true` 会删除位于该 Zone 的逻辑映射。
- 元日志布局：两个 Superblock 扇区槽位 + 追加式增量事务帧段。
  - Superblock 含 magic、版本、单调 `generation`、已提交帧数量/扇区范围、几何配置和 CRC32C。
  - 每个事务帧含映射增量、Zone 状态事件、序列号和 CRC32C；支持变长多扇区帧。
  - `sync()` 先同步数据设备，再把新 Superblock 写入另一个缓冲槽并同步元数据设备。
- 恢复选择 CRC 有效且代际最高的 Superblock，只重放其声明的已提交帧前缀；未同步尾部在逻辑上被截断，恢复后的追加会覆盖该尾部。
- 恢复后从映射日志重建最新逻辑映射、Zone WP 高水位和有效块位图，并执行全量不变量检查。
- `FaultInjectingBlockDevice` 支持下一次写按任意字节前缀撕裂、丢写和字节翻转，用于模拟断电。

## 嵌入方式

将 `include/` 加入包含路径并链接 `zns_core`，或直接把 `src/` 与 `include/zns/` 编入目标。存储后端只需实现 `zns::BlockDevice`：

```cpp
class BlockDevice {
public:
    virtual ~BlockDevice() = default;
    virtual uint32_t sectorSize() const noexcept = 0;
    virtual uint64_t sectorCount() const noexcept = 0;
    virtual void readSectors(uint64_t lba, uint8_t* dst,
                             std::size_t sectors) const = 0;
    virtual void writeSectors(uint64_t lba, const uint8_t* src,
                              std::size_t sectors) = 0;
    virtual void flush() {}
    virtual void sync() { flush(); }
};
```

数据区和元日志可以使用两个独立设备实例，也可以由同一个自定义设备的不同 LBA 区间承载。内置 `MemoryBlockDevice` 适合单元测试和进程内模拟；`FaultInjectingBlockDevice` 在其之上提供故障注入。

## 最小用法

```cpp
#include "zns/zns.hpp"

zns::Geometry geometry;
geometry.zone_count = 4;
geometry.zone_capacity_sectors = 64;
geometry.max_open_zones = 2;
geometry.max_active_zones = 2;

auto data = std::make_shared<zns::MemoryBlockDevice>(
    geometry.sector_size, geometry.data_sector_count());
auto meta = std::make_shared<zns::MemoryBlockDevice>(
    geometry.sector_size, geometry.metadata_sector_count());

auto engine = zns::ZnsEngine::create(geometry, data, meta);
std::vector<uint8_t> block(geometry.block_size, 0x5A);

engine->writeBlock(42, block);  // 自动选择/驱逐 Zone
engine->sync();                 // 最后一个同步提交点

engine.reset();
auto recovered = zns::ZnsEngine::open(geometry, data, meta);
auto value = recovered->readBlock(42);
```

需要精确控制 Zone 时使用：

- `openZone(id, ZoneOpenMode::Explicit)`
- `writeToZone(id, lba, data)`
- `closeZone(id)` / `finishZone(id)`
- `resetZone(id, force)`
- `acquireWriteLease(id)` 模拟或观测在途写
- `zoneInfo(id)`、`mappingInfo(lba)`、`mappingInfos()`
- `checkInvariants()` 验证配额、WP 对齐/边界、位图和物理槽位唯一性

## 测试覆盖

`tests/` 下的无第三方依赖测试包括：

- CRC32C 已知向量与分段计算。
- 全部 Zone 状态转换、非法转换、Open/Active 配额和在途写关闭保护。
- 满槽驱逐、显式/隐式开启竞争、Active 上限竞争、最少有效数据与最小 Zone ID  tie-break。
- Zone 写满拒绝、WP 扇区对齐、Reset 回收、强制 Reset 和 4 KiB 逻辑块。
- 对 Superblock 记录和映射帧逐字节前缀撕裂的 256 组恢复场景。
- 未同步尾部日志忽略/截断、撕裂后继续追加并再次恢复。
- 三个固定种子、共 1100 次随机写/删/强制 Reset 序列，与独立 `ReferenceKeyValueModel` 比较，并在重启恢复后再次比较。

测试统计输出形如 `zns tests: 6134 checks, 0 failures`；断言数量随测试增强可能变化。

## 恢复语义

只有成功执行 `sync()` 的事务进入最新 Superblock 提交点。`writeBlock()` / `writeToZone()` 会先在当前引擎中可见并追加增量帧，但在 `sync()` 更新并落盘新 Superblock 前，不属于崩溃后的最后同步提交点。恢复严格以有效最新 Superblock 指向的已提交帧前缀为准；撕裂 Superblock 会回退到另一个缓冲槽中的旧代际，撕裂或未提交的映射尾部不会改变恢复后的映射、WP 或有效位图。
