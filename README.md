# NAND FTL：动态/静态磨损均衡、坏块抢救与 OP 只读降级

这是一个零外部依赖、可直接嵌入控制器固件的 C++17 头文件 FTL 核心，覆盖：

- 逻辑页 → 物理页映射（L2P）与 PEB 状态机 `FREE / ACTIVE / FULL / BAD`
- 动态最小磨损分配
- 带防抖动滞回的静态冷数据磨损均衡（Static Wear Leveling）
- Cost-Benefit + 磨损惩罚的垃圾回收（GC）
- 运行期编程/擦除失败注入、BBT 登记、OP 预留块原子抢救
- OP 耗尽或健康块低于安全线时的原子只读降级
- 精确 WAF 与全盘磨损方差统计
- 任意时刻可校验的 L2P 映射守恒

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```bash
./build/nand_ftl_tests
```

测试目标使用题目要求的严格选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速使用

```cpp
#include "nand_ftl/ftl.hpp"

nand_ftl::Config config;
config.total_blocks          = 128;   // 物理 PEB 数
config.pages_per_block       = 32;    // 每 PEB 页数
config.page_size             = 512;   // 逻辑页大小（字节）
config.logical_pages         = 2048;  // 暴露给主机的 LBA 数
config.op_reserve_blocks     = 16;    // OP 预留块
config.max_pe_cycles         = 3000;
config.wear_delta_threshold  = 8;
config.wl_min_improvement    = 2;
config.wl_cooldown_ops       = 16;
config.wl_min_age_ops        = 256;

nand_ftl::Ftl ftl(config);

std::vector<uint8_t> page(config.page_size);
ftl.write(/*lba=*/0, page.data(), page.size());
ftl.read(/*lba=*/0, page.data(), page.size());

if (!ftl.validate()) {
  // ftl.validation_issue() 给出失败的 PEB / page / LBA
}
```

`write`/`read` 的 `len` 必须等于 `config.page_size`；不满足时返回
`Status::InvalidArgument`。写入失败时旧映射保持不变。

## 关键设计

### PEB 与页状态

每个 PEB 维护 `erase_count`、写游标、有效页数、无效页数和 OP 预留标记。

| PEB 状态 | 含义 |
|---|---|
| `FREE` | 已擦除，可分配；或属于 OP 预留池 |
| `ACTIVE` | 有有效页且仍有可编程页 |
| `FULL` | 写游标已到块尾 |
| `BAD` | 已登记 BBT 并永久退休 |

页状态为 `Erased / Staged / Valid / Invalid`。迁移先把目标页写成
`Staged`，全部成功后按批次提交 L2P；任何一步失败都不会暴露半完成映射。

### 动态磨损均衡

正常空闲池使用 `(erase_count, peb)` 有序集合。每次新分配取集合首元素，
即擦除次数最小的可用块。静态迁移是唯一显式取“高擦除次数空闲块”的路径。

### 静态磨损均衡与防抖动

触发条件：

```text
max_managed_erase_count - min_cold_data_erase_count > wear_delta_threshold
```

其中 source 是 `FULL`、`valid_pages > 0` 且距最后一次页编程已超过
`wl_min_age_ops` 个编程操作的“冷”块；`max_managed` 排除 BAD 和 OP 预留块。

一次迁移执行：

1. 选择擦除次数最低的满载冷数据块作为 source。
2. 从普通空闲池选择擦除次数最高的块作为 destination。
3. 将 source 的全部有效页写入 destination。
4. 原子提交所有 L2P 与有效页计数。
5. 擦除 source，使其以低擦除次数回到空闲池，随后被动态最小磨损分配用于热数据。

防抖动由三件事共同保证：

- `wl_cooldown_ops`：两次迁移之间至少间隔若干主机写。
- `wl_min_age_ops`：只把长时间未写的满载块当作冷数据，避免把刚由热数据填满的
  低磨损块误判为冷块而反复搬迁。
- 目的块必须满足
  `destination.erase_count >= source.erase_count + wl_min_improvement`，
  且必须严格大于 source；冷数据只能搬到更“老”的块，不会被反向搬回。
- source 擦除后成为低磨损空闲块，动态分配会优先消费它，磨损方向不会逆转。

### GC 受害块选型

候选为含无效页的 `FULL` 块，评分使用 Cost-Benefit 并叠加磨损惩罚：

```text
age     = program_seq - block.last_write_seq
benefit = invalid_pages * (1 + age / 1024)
cost    = valid_pages + 1
score   = (benefit / cost) * (1 + gc_wear_penalty * erase_count / max_pe_cycles)
```

分数越高越优先回收。GC 把有效页复制到新分配的**最小磨损空闲块**，提交映射后
擦除受害块；复制目标若未写满，会重新加入可写前沿，避免浪费块内剩余页。
全无效块无需复制，可直接擦除回收。

### 坏块、BBT 与 OP 抢救

故障注入通过 `set_fault_injector()` 注册，回调可区分：

```cpp
enum class FaultOp      { Program, Erase };
enum class WriteSource  { Host, Gc, StaticWl, Rescue };
```

编程或擦除失败时：

1. 立即退休该 PEB、写入 BBT，并从空闲/打开/OP 集合中移除。
2. 若该块有有效页，从 OP 预留池取健康备用块。
3. 将所有有效页写入备用块并暂存。
4. 全部复制成功后一次性提交 L2P，再擦除/退休原块。
5. 若备用块本身复制失败，则退休该备用块并尝试下一个 OP 块。
6. OP 块耗尽且仍有数据需要抢救时，原子切换为只读。

如果故障块没有有效页（例如新分配块的第一页编程失败），仍需登记 BBT 并退休该块，
但不需要 OP 数据搬迁；容量损失由普通空闲块计数和安全线检查反映。

只读模式下停止 `write`、`trim`、GC 和静态 WL，但保留读取路径和已有映射，
因此已提交数据不会因为无法抢救而丢失。健康块数
`free_block_count() + op_spare_count()` 低于 `readonly_safety_blocks` 时同样
进入只读。

### L2P 映射守恒

`validate()` 检查：

- 每个 `Block::valid_pages` 与逐页 `Valid` 计数一致；
- 每个已映射 LBA 恰好指向一个 `Valid` 物理页；
- 每个 `Valid` 物理页恰好能被其 `page_lba` 反查回 L2P；
- 映射总数与全盘有效页总数一致；
- `FREE/ACTIVE/FULL` 状态与写游标一致；
- 空闲池、OP 池、打开块集合中的元数据与 `erase_count` 键一致；
- 非只读模式下 BAD 块不再持有有效页。

### 统计口径

- `physical_pages_written`：所有成功的 NAND 页编程，包括主机写、GC、静态 WL、
  OP 抢救。
- `host_pages_written`：成功提交的主机页写。
- `WAF = physical_pages_written / host_pages_written`，由
  `Stats::write_amplification()` 或 `Ftl::write_amplification()` 给出。
- `wear_stats()` 默认排除 BAD 与 OP 预留块；可用 `include_op_reserve` 或
  `data_blocks_only` 改变口径。
- `min_cold_data_erase_count()` 只统计满足 `wl_min_age_ops` 的冷数据候选；
  没有候选时返回 `kInvalidIndex`。
- `variance`/`stddev` 使用总体方差，样本为参与统计的 PEB。

## 仿真验证结果

测试配置：

- 128 个 PEB，32 页/块，OP 16 块，逻辑容量 2048 页；
- 90% 写命中 10% 热 LBA，10% 写命中 10% 温 LBA，其余 80% 冷数据长期不变；
- 热/温/冷初始全量写入后，再执行 240000 次偏斜写；
- `wear_delta_threshold = 8`，`wl_cooldown_ops = 16`。

本机观测（Release）：

| 指标 | 仅动态 WL | 开启静态 WL |
|---|---:|---:|
| 全盘擦除差值 max-min | 133 | 8 |
| 稳态最坏差值 | 132 | 9 |
| 擦除次数标准差 | 65.42 | 2.54 |
| WAF | 1.073 | 1.137 |
| 静态迁移次数 | 0 | 507 |

另有三个故障场景：

- 注入 5 次主机页编程失败 + 3 次擦除失败：8 个块进入 BBT，有效页全部抢救，
  L2P 与数据逐字节校验通过。
- OP 只有 2 块时连续注入坏块：OP 耗尽后第三次抢救失败，FTL 原子转只读；
  转只读后全部已提交数据仍可读，映射守恒校验通过。
- 坏块抢救时 2 个 OP 备用块自身也编程失败：备用块全部进入 BBT，FTL 转只读，
  原坏块上的有效页仍可读，零数据丢失。
- `max_pe_cycles = 2` 的寿命测试：磨损到上限的块以 `WearOut` 进入 BBT，
  没有任何块超过擦除上限，已提交数据仍可读。

随机化测试在每个操作后执行 `validate()`，同时覆盖 trim、GC、静态 WL、
主机写故障和擦除故障。

## 目录

```text
include/nand_ftl/ftl.hpp   FTL 核心（头文件、零外部依赖）
tests/ftl_tests.cpp        偏斜磨损、坏块、OP 耗尽、随机不变量测试
CMakeLists.txt             INTERFACE 库 + 严格告警测试目标
docs/DESIGN.md             状态机、事务边界与算法细节
```

## 边界说明

这是一个可嵌入的控制器侧 FTL 核心/仿真模型，不包含真实 NAND 命令时序、ECC、
读干扰、掉电持久化介质与多通道调度。`page_data_` 仅用于仿真读写校验；
生产集成时可将它替换为真实 NAND 读写回调，L2P、BBT、磨损均衡和 GC 逻辑保持不变。

`logical_pages` 应小于普通数据块容量，以保留 GC 可写前沿；默认值为普通容量的
75%。如果把逻辑容量配置成恰好占满全部普通块，首次覆盖写可能返回
`Status::NoSpace`，因为 OP 块只用于坏块抢救而不参与普通 GC 分配。
