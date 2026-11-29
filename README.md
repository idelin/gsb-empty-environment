# cgroup_io_scheduler

零外部依赖、header-only 的 C++17 层级 I/O 调度库，用于把 Linux cgroup v2
的 `io.weight` 与 `io.max` 语义嵌入容器存储调度引擎。一个
`HierarchicalIoScheduler` 实例对应一个块设备（cgroup v2 的 `io.max` 本身也是
按设备配置的）；多设备场景按设备各建一个实例。

核心能力：

- 任意深度树：动态添加/删除节点，修改 `io.weight` 和四维 `io.max`
  (`rbps`/`wbps`/`riops`/`wiops`)，按子树请求数实时传播 active 状态。
- 层级比例调度：按父节点下活跃兄弟的权重做 start-time fair queueing，
  空闲子树自动退出竞争，忙碌兄弟获得全部空闲带宽（work-conserving）。
- 溢出捐赠：`AllocationResult computeAllocation(...)` 对每一维做带硬上限的
  加权水位分配（water-filling）；某个子组被 `io.max` 卡住时，剩余份额在
  同一层继续迭代分配，直到无剩余或全部达到 `io.max`/需求上限。
- 四维独立令牌桶：请求沿自身到根节点的完整祖先链检查，另外可叠加一个
  物理设备令牌桶；任一维触顶都会节流，并精确计算最早可放行时间。
- 防饥饿：节点从空闲或被限流状态恢复时，虚拟时间只允许有限滞后信用
  （`max_lag_credit`，默认 0），不会因长期空闲而瞬间抢占。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试和示例目标统一按以下告警策略编译（接口目标不会把 `-Werror` 强加给下游）：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速使用

```cpp
#include "cgroup_io_scheduler.hpp"

using namespace cgroup_io;

HierarchicalIoScheduler scheduler;

const NodeId tenant_a = scheduler.addChild(scheduler.root(), 100U);
const NodeId tenant_b = scheduler.addChild(scheduler.root(), 300U);
const NodeId a_db = scheduler.addChild(tenant_a, 100U);
const NodeId b_batch = scheduler.addChild(tenant_b, 100U);

IoLimits db_limits;
db_limits.rbps = 64U * 1024U * 1024U;   // 64 MiB/s
db_limits.riops = 20000U;
scheduler.setLimits(tenant_a, db_limits);

// 可选：给物理设备本身设置总吞吐上限。不设置时调度器只做顺序和 cgroup
// 硬限流，不做额外的人为限速。
IoLimits device;
device.rbps = 2U * 1024U * 1024U * 1024U;
device.wbps = 2U * 1024U * 1024U * 1024U;
scheduler.setDeviceLimits(device);

IoRequest read;
read.id = 1;
read.op = IoOp::Read;
read.bytes = 128U * 1024U;
read.iops = 1;
scheduler.enqueue(a_db, read);

while (auto dispatch = scheduler.dispatchNext()) {
    // dispatch->admitted_at 是虚拟纳秒时间戳；
    // dispatch->queue_delay() 可用于租户延迟观测。
    submit_to_block_layer(dispatch->request);
}
```

`dispatchNext()` 会自动把内部时钟推进到最早可放行时间；如果调用方自己驱动
时钟，则使用 `tryDispatch(now)`：当前时刻没有满足硬限流的请求时返回
`std::nullopt`，随后可用 `nextEligibleTime()` 查询下一次唤醒时间。时间参数
必须单调不减，单位是纳秒。若待派发请求被零速率上限永久阻塞，
`nextEligibleTime()` 返回 `kNeverTime`（`int64_t` 最大值）。

## 速率规划接口

调度器使用层级 SFQ 决定“下一个请求是谁”；规划器用于回答“在当前活跃集合和
硬上限下，每个 cgroup 应获得多少稳态带宽/IOPS”。二者共享同一棵树、权重和
`io.max` 配置。

```cpp
std::map<NodeId, IoRates> demand;
demand[a_db].rbps = 1.0e15;       // 饱和需求
demand[b_batch].rbps = 1.0e15;

IoRates capacity;
capacity.rbps = 2.0e9;
capacity.riops = 200000.0;

AllocationResult plan = scheduler.computeAllocation(capacity, demand);
double db_share = plan.share(a_db, IoResource::ReadBps);
double unused = plan.unused.rbps;
```

`by_node` 同时包含叶子份额和内部节点的子树聚合值。若总需求低于容量，`unused`
会保留剩余容量，不会为了凑满权重而人为限速。

## 算法说明

### 1. 有效权重与活跃传播

每个节点的 `weight` 只在它与同父节点的活跃兄弟之间生效。节点是否活跃由
`subtree_pending > 0` 决定；`enqueue`/出队只沿祖先链加减计数，因此任意深度
的 active 传播是 O(depth)。

调度选择是递归的：父节点为每个活跃子节点计算
`start = max(child.vtime, floor)`、`finish = start + cost / child.weight`，
选择 `finish` 最小的子节点并继续下钻。`cost` 默认是请求字节数，也可以通过
`CostMetric::Iops` 切换为请求数。空闲子树没有候选，不会占用份额。

### 2. 虚拟时间、空闲恢复与防饥饿

每个节点维护自己的虚时间。节点从空闲转为活跃时，虚时间会被抬到父节点的
当前参考时间（可保留 `max_lag_credit` 的有限信用）。
核心点：

- 空闲期间节点不会积累无限追赶信用；
- 已活跃、只是因为权重较低而暂时没被选中的节点会保留正常公平队列信用，
  这样低权重组仍能收敛到自己的比例；
- 被自身或子树 `io.max` 卡住的节点在阻塞期间会被保持在与父层参考时间同步的
  虚拟时间上，解除限流时不会回补被阻塞的份额；
- 共享设备桶或上层全局瓶颈导致的暂时不可派发不会重置各租户的权重历史；
- 默认 `max_lag_credit = 0`，即长期空闲后不允许任何瞬时抢占信用。需要
  容忍短突发时可显式调大，但上限始终存在。

### 3. 迭代捐赠 / 水位分配

对 `rbps`、`wbps`、`riops`、`wiops` 四个维度分别执行：

1. 自底向上计算每个子树在祖先硬上限内的最大可交付量；
2. 在每个父节点把可用额度按活跃子节点权重分配；
3. 若某子节点的可交付量小于其权重份额，先满足它，把剩余额度在剩余兄弟中
   按权重重分；
4. 递归进入子节点，继续按同样的规则分配；
5. 重复直到没有剩余额度，或所有兄弟都达到 `io.max`/需求上限。

这等价于带嵌套上限的加权水位算法。内部节点的 `io.max` 限制整个子树；子节点
的硬上限吃不完的份额会自然回到父层，再捐赠给父层的活跃兄弟。

### 4. 四维令牌桶与最早放行时间

每个节点有四个独立令牌桶，只有非空的 `io.max` 维度才启用。读请求消耗
`rbps + riops`，写请求消耗 `wbps + wiops`。一次派发必须同时通过：

- 请求所在叶子到根节点的每一个祖先桶；
- 可选的物理设备桶。

每个桶的容量为 `rate * burst_window`，默认 `burst_window = 1s`。令牌连续
补充，不按 tick 量化。若当前令牌不足 `cost`，最早放行时间为

```text
now + ceil((cost - tokens) * 1e9 / rate)    // 纳秒
```

请求必须同时满足整条链上所有约束，因此取各桶最早时间的最大值。单个请求
大于桶容量时，桶容量会临时扩到请求大小，使其在积累足够令牌后仍可放行，
而不是永久卡死。

## 语义与边界

- `io.weight` 合法范围 `1..10000`，默认 `100`。
- `io.max` 使用 `std::optional`：`std::nullopt` 表示 `max`（不限），
  `0` 表示该维度零速率。
- cgroup v2 通常只在叶子 cgroup 放进程。本库允许任意节点挂本地请求；若一个
  内部节点同时有子节点和本地队列，本地队列作为权重为 `1` 的本地流参与该节点
  内部竞争。
- `removeSubtree` 会递归删除整棵子树并清除其中的待派发请求；
  `removeNode` 只允许删除无子节点的节点。根节点不可删除。
- 调度器不是线程安全的；每个设备调度器应由单一存储调度线程驱动。
- `computeAllocation` 是纯规划接口，不消耗令牌、不推进虚拟时间。

## 测试覆盖

`tests/test_scheduler.cpp` 覆盖：

- 三层嵌套、权重 `1:3` / `1:3` / `1:1` 的规划份额精确收敛，以及
  1:3:6:6 的实际派发序列收敛；
- 子组触发 `io.max` 后多余带宽在同一层兄弟间捐赠，以及所有子节点都触顶后
  向父层兄弟捐赠；
- 需求上限、全局限流和设备容量同时存在时的未使用容量；
- 祖先硬限流覆盖子组、多个祖先取最严约束、大块 I/O 的最早放行时间精确值；
- `rbps`/`wbps`/`riops`/`wiops` 四维独立节流；
- 空闲子树自动让渡、设备容量低于需求时的 work-conserving 派发；
- 设备桶耗尽时轮询 `tryDispatch()` 不会破坏权重历史；
- 节点从长期空闲恢复、以及解除 `io.max` 后均不会回补滞后信用；
- 动态增删节点、修改权重、pending/active 传播和删除含待派发请求的子树。
