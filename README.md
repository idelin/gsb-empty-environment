# ZNS State Engine

零外部依赖、header-only 的 C++17 NVMe Zoned Namespace 状态机与资源会计库。公共入口为
`include/zns.hpp` 或 `include/zns/zns.hpp`，所有类型位于 `zns` 命名空间。

## 能力

- 维护 `EMPTY`、`IMPLICITLY_OPEN`、`EXPLICITLY_OPEN`、`CLOSED`、`FULL`、
  `READ_ONLY`、`OFFLINE` 七种 Zone 状态。
- 严格区分 Zone Size `ZSZE` 与 Zone Capacity `ZCAP`。普通写和 Append 均以 `ZCAP`
  为容量边界，绝不越过 `ZCAP` 写入 `ZSZE` 尾部。
- 普通写必须从当前 `WP` 精确开始，拒绝空洞、覆盖和越界。
- `Zone Append` 在互斥临界区内原子分配 LBA 并推进 `WP`；并发调用返回的区间严格连续、
  无重叠、无空洞，且单次长度受 `ZASL` 限制。
- 精确维护 `MAR` 与 `MOR`。打开 `EMPTY` 区同时消耗两者，`CLOSED` 区只消耗 `MOR`；
  `FULL`、`EMPTY` 不占活跃资源。
- `MOR` 耗尽时只按 LRU 驱逐 `IMPLICITLY_OPEN` 区到 `CLOSED`。任何
  `EXPLICITLY_OPEN` 区都不会被自动驱逐；若没有可驱逐的隐式打开区，返回
  `ZONE_TOO_MANY_OPEN`。
- 提供基于快照、写指针和已提交逻辑块映射的断电重放，报告被截断的未持久化区间，并单独
  报告其中的 Append 区间。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 目标为 `zns::zns`（别名 `zns`、`zns_engine`），构建后生成 `libzns.a`。核心实现
全部内联在头文件中，直接编译时只需包含 `include` 目录并链接线程库；若调用
`zns::library_version()` 则同时链接 `libzns.a`：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude app.cpp -pthread
```

测试套件本身也以 `-Wall -Wextra -Wconversion -Werror -Wpedantic` 编译。

## 快速使用

```cpp
#include <zns.hpp>

zns::NamespaceGeometry geometry;
geometry.mar = 4;
geometry.mor = 2;
geometry.zasl = 8;
geometry.zones.push_back(zns::ZoneGeometry{0, 128, 96, zns::ZoneState::EMPTY});
geometry.zones.push_back(zns::ZoneGeometry{128, 128, 96, zns::ZoneState::EMPTY});

zns::ZnsNamespace namespace_instance(geometry);

zns::Status status = namespace_instance.write(0U, 4U);
if (!status) {
    // status.code / status.message
}

zns::AppendAllocation allocation = namespace_instance.append(0U, 8U);
if (allocation) {
    // allocation.lba 是实际落盘起始 LBA
}

zns::Status committed =
    namespace_instance.commit(allocation.lba, allocation.length);
```

`ZoneGeometry` 的四个字段依次为 `zslba`、`zsze`、`zcap`、`initial_state`。
初始状态只允许 `EMPTY`、`READ_ONLY`、`OFFLINE`。所有方法线程安全。

## 状态与资源规则

| 操作 | 状态迁移与资源行为 |
| --- | --- |
| 普通写 `EMPTY` | 先检查 `MAR`；再按需驱逐 LRU 隐式区以取得 `MOR`；进入 `IMPLICITLY_OPEN`，消耗 `MAR + MOR` |
| 普通写 `CLOSED` | 按需驱逐 LRU 隐式区以取得 `MOR`；进入 `IMPLICITLY_OPEN`，保持已占用的 `MAR` |
| 普通写 `IMPLICITLY_OPEN` / `EXPLICITLY_OPEN` | 继续顺序写，不增加资源 |
| `Open` | `EMPTY` 消耗 `MAR + MOR` 后进入 `EXPLICITLY_OPEN`；`CLOSED` 只消耗 `MOR`；隐式打开区可直接升级为显式打开 |
| `Close` | 释放 `MOR`；若 `WP == ZSLBA` 则回到 `EMPTY` 并同时释放 `MAR`，否则进入 `CLOSED` 并保留 `MAR` |
| `Finish` | `WP` 置为不可用，进入 `FULL`，同时释放 `MOR` 与 `MAR` |
| `Reset` | 仅拒绝 `READ_ONLY` / `OFFLINE`；其余状态回到 `EMPTY`，`WP = ZSLBA`，清除映射和资源占用 |
| 写满 `ZCAP` | 自动进入 `FULL`，同时释放 `MOR` 与 `MAR` |

关键错误码包括：

- `ZONE_INVALID_WRITE`：未从 `WP` 开始、目标不可写或 `WP` 不可用。
- `ZONE_CAPACITY_EXCEEDED`：超过 `ZCAP` 剩余空间，而不是允许写到 `ZSZE`。
- `ZONE_TOO_MANY_OPEN`：`MOR` 已满且没有可驱逐的隐式打开区。
- `ZONE_TOO_MANY_ACTIVE`：`EMPTY` 区打开需要新的 `MAR`，但 `MAR` 已满。
- `ZONE_APPEND_LIMIT_EXCEEDED`：Append 长度超过 `ZASL`。
- `ZONE_READ_ONLY` / `ZONE_OFFLINE`：目标区处于不可管理状态。

## 断电重放

普通写和 Append 成功后，逻辑块映射先标记为未持久化，`WP` 正常推进；调用
`commit(lba, length)`、`commit_zone(zslba)` 或 `flush()` 后相应映射才标记为已持久化。
`snapshot()` 返回可自行序列化的 `NamespaceSnapshot`，其中同时包含当前 Zone 元数据和
每个映射的 `durable` 标志。

`ZnsNamespace::recover(snapshot)` 的规则：

1. 以每个 Zone 的 `ZSLBA` 为起点，只接受连续且标记为 durable 的逻辑块映射前缀。
2. 将恢复后的 `WP` 截断到该持久化前缀末端，绝不让未落盘尾部继续暴露。
3. 在 `RecoveryReport::discarded_ranges` 中报告被丢弃的尾部；在
   `RecoveryReport::unpersisted_append_ranges` 中单独报告其中的 Append 区间。
4. 重新计算状态：空前缀为 `EMPTY`，达到 `ZCAP` 为 `FULL`，其余非空区为 `CLOSED`；
   已记录为 `FULL`、`READ_ONLY`、`OFFLINE` 的 Zone 保留原状态，其中 `FULL` 仍不可续写。
   重启后不存在打开资源，`MOR` 计数归零。
5. 若恢复后的活跃区数超过 `MAR`，或映射出现空洞、重叠、越界、`WP` 与持久化前缀冲突，
   返回 `RECOVERY_INCONSISTENT`，不产出实例。

```cpp
zns::RecoveryOutcome recovered = zns::recover(namespace_instance.snapshot());
if (recovered) {
    for (const zns::DiscardedRange& range : recovered.report.discarded_ranges) {
        // range.lba / range.length 是断电后未持久化的尾部
    }
}
```

恢复出的实例可以继续从截断后的 `WP` 执行写或 Append，因此不会出现跨断电区间的重叠或
空洞。

## 不变量检查

`validate_invariants()` 会重新计算打开/活跃计数，并核对每个 Zone 的 `WP`、状态、映射
连续性及容量边界。测试覆盖了：

- `ZCAP < ZSZE` 时拒绝越界写；
- LRU 驱逐隐式区并保护显式区；
- `Close` 空区归还 `MAR`、`Finish` 同时归还 `MAR/MOR`；
- 并发 Append 的区间完整性与无重叠；
- 多 Zone 状态转换、资源计数和断电重放一致性。
