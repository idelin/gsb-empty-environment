# wf2q：面向块存储 I/O 的层级 WF2Q+ 调度器

零外部依赖的 C++17 头文件 / 静态库实现，面向多租户块存储 I/O 调度场景。核心调度逻辑全部位于
`include/wf2q_scheduler.hpp`，`src/wf2q_scheduler.cpp` 仅提供编译库所需的版本符号。既可头文件直接嵌入，
也可通过 CMake 静态库链接。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

所有目标默认使用以下告警策略编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 设计要点

### 1. 128 位定点虚拟时钟

`Fixed128` 使用 `unsigned __int128` 的 Q64.64 定点表示：

- 64 位整数部分 + 64 位小数部分。
- `budget / weight` 通过 `(budget << 64) / weight` 精确计算。
- 加法饱和，不因极端累计量发生回绕。
- 虚拟时间 `V` 与实体 `start_time` 单调非降；`V` 只快进、不回退。
- `finish_time` 始终按当前轮次的 `start_time + budget / weight` 重算。

### 2. 每级 WF2Q+ 与最小完成时间选择

每个调度层级维护自己的虚拟时钟：

- 根层时钟即 `Scheduler::virtual_time()`。
- 每个组通过 `Scheduler::level_virtual_time(group)` 暴露其局部时钟。
- 实体 `i` 的标签：

```text
finish_i = start_i + budget_i / weight_i
```

在任一层中：

1. 只考虑 `start_i <= V_level` 的合格实体。
2. 在合格集合中选择 `finish_i` 最小者；平局依次比较 `start_i`、`node id`。
3. 若没有合格实体但仍有活跃工作，将本层 `V_level` 快进到本层最小 `start_i`。

父组先在同层竞争中获胜，调度器才下降一层继续选择；因此叶子队列只有在整条祖先链都被选中时才获得派发机会。
每层独立时钟避免了“父组已获得服务机会，但子组局部时钟尚未到达”导致的层级阻塞，同时保持每层严格的 WF2Q+
合格性约束。

### 3. 预算实耗结算（Charge & Requeue）

一次服务轮次结束时，无论原因是预算耗尽、队列暂时为空、调用方主动 `yield`，还是祖先预算先耗尽，都只按实际
消费量结算：

```text
next_start = old_start + served_sectors / weight
```

绝不按未用完的 `budget` 虚扣。队首标签和祖先组标签都按真实扇区数推进。若实体仍在积压状态，会立即用新的
`next_start` 开启下一轮；若进入空闲，则在下次激活时执行
`start = max(next_start, parent_level_V)`，避免空闲队列积累虚拟时间信用。

对于仍然积压、但因服务时限或祖先预算提前退出的实体，下一轮预算不会低于未消费的预算额度，因此不会通过
“回退完成时间”来抢占其他实体；预算收缩主要发生在队列真正变空之后。

预算控制使用每实体 EWMA 吞吐率与轮次实际使用量共同调整下次预算，并限制在
`[min_budget, max_budget]`：

- 满预算仍有积压：按 `budget_growth` 增长。
- 提前结束：按实际消费量加 headroom 收缩。
- 有可用吞吐估计时，与 `ewma_rate * target_slice_us` 混合。

### 4. 同步顺序读 Idling

队列可标记为 `QueueClass::SyncSequentialRead`。当它在预算未耗尽前暂时变空：

1. 进入 anticipation，保持当前轮次与剩余预算不变。
2. `dispatch()` 返回 `DispatchStatus::IdleWait`，并给出绝对超时时间 `deadline_us`；此期间不会派发其他队列。
3. 超时前到达的新请求若 LBA 与上次请求末尾的向前距离不超过 `lba_continuity_threshold`：
   - 取消 anticipation；
   - 继续使用当前轮次剩余预算。
4. 超时未到达，或新请求 LBA 距离超阈值：
   - 立即取消 anticipation；
   - 按实际已服务扇区结算；
   - 回到严格 WF2Q+ 选择流程（是否再次选中该队列由标签决定）。

### 5. 动态层级维护

- `create_group()` / `create_queue()` 支持任意深度嵌套。
- 新活跃子实体激活时，仅在其第一次被激活时初始化组轮次；组已有活跃子实体时不重置组标签。
- 最后一个活跃子实体退出时，组按实耗关闭轮次并向上传播失活。
- `set_weight()` 先用旧权重结算当前轮次，再更新权重并重开轮次，避免权重变更追溯影响已服务扇区。
- `remove_node()` 支持删除整棵子树；全局及各级虚拟时钟不回退。

## API 摘要

```cpp
#include "wf2q_scheduler.hpp"

wf2q::SchedulerConfig config;
config.idle_slice_us = 4000;
config.lba_continuity_threshold = 128;

wf2q::Scheduler scheduler(config);

wf2q::NodeId tenant = scheduler.create_group(wf2q::kRootNode, 100, "tenant");
wf2q::NodeId service = scheduler.create_group(tenant, 50, "service");
wf2q::NodeId read_q = scheduler.create_queue(
    service, 10, wf2q::QueueClass::SyncSequentialRead, "seq-read");
wf2q::NodeId write_q = scheduler.create_queue(
    service, 5, wf2q::QueueClass::Async, "async-write");

scheduler.enqueue(read_q, 256, 0, /*now_us=*/0);
scheduler.enqueue(write_q, 4096, 0, /*now_us=*/0);

std::uint64_t now_us = 0;
for (;;) {
    wf2q::Dispatch grant = scheduler.dispatch(now_us);
    if (grant.status == wf2q::DispatchStatus::NoWork) {
        break;
    }
    if (grant.status == wf2q::DispatchStatus::IdleWait) {
        now_us = grant.deadline_us;
        continue;
    }

    now_us += grant.max_sectors;
    std::uint64_t served = scheduler.consume(
        grant.queue, grant.max_sectors, now_us);
    (void)served;
}
```

主要接口：

| 接口 | 说明 |
| --- | --- |
| `create_group(parent, weight, name)` | 创建 Cgroup 组 |
| `create_queue(parent, weight, cls, name)` | 创建同步/异步队列 |
| `enqueue(queue, sectors, lba, now_us)` | 在 `now_us` 时刻追加扇区请求 |
| `dispatch(now_us)` | 选择队列；返回 `Ready` / `IdleWait` / `NoWork` |
| `consume(queue, sectors, now_us)` | 上报 `now_us` 时刻完成的实际服务扇区，必要时自动结算/重排队 |
| `yield(queue, now_us)` | 服务时限到达或主动提前退出 |
| `remove_node(id, now_us)` | 动态删除子树 |
| `set_weight(id, weight, now_us)` | 动态修改权重 |
| `info(id)` | 读取实体标签、预算、积压、统计快照 |
| `level_virtual_time(group)` | 读取某一层的虚拟时钟 |

`Dispatch::max_sectors` 已包含叶子预算、积压量以及所有祖先剩余预算的最小值。一次 `consume()` 不会越过任何
层级的预算边界。

## 单元测试覆盖

`tests/test_wf2q.cpp` 覆盖：

- 权重 `1:2:5` 长期扇区吞吐比例误差 `< 2%`（固定预算与自适应预算两种模式）。
- 提前退队仅按实际 `served_sectors` 推进 `start_time`，随后继续调度仍保持长期公平。
- 活跃队列提前退出时保留未消费预算额度，`finish_time` 不回退。
- 同步顺序读 Idling：窗口内连续到达续用剩余预算；超时切走；非连续 LBA 立即中止并按实耗结算。
- 三层 Cgroup 嵌套（tenant -> service -> workload -> queue）的父组权重比例、兄弟队列比例及完整派发路径。
- 运行中修改权重后标签不回退，并在后续长时间运行中收敛到新权重比例。
- 动态删除活跃队列/活跃子树、增加新子队列、修改祖先组权重后调度继续且各级虚拟时钟不回退。

## 复杂度与使用约束

- 层级选择每次从根到叶逐层扫描子节点，复杂度为 `O(路径各层子节点数之和)`；适合中等规模队列树。
- 调度器本身不加锁，假定由单个 I/O 调度线程持有；多线程调用方需外部串行化。
- 虚拟时间使用 `unsigned __int128`，要求 GCC/Clang 等支持该扩展的编译器。
- `enqueue()` 的 `lba` 为请求起始扇区；连续读判断使用“新起始 LBA - 上次请求末尾 LBA <= 阈值”的向前距离。
