# cgv2 Governance Library

可嵌入的 C++17 cgroups v2 层次化内存治理与回收调度库，零外部依赖，仅使用
标准库。所有比例运算均为 64 位整数 Q32.32 定点运算，乘法通过宽中间类型
（`__int128`）或饱和回退实现，不产生浮点误差或整数回绕。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 核心模型

### 层级与统计

- `Node::current()` 与 Linux cgroup v2 一致，表示该 cgroup **及其子树**的
  `memory.current` 汇总；`Node::directUsage()` 是本节点直接计入的用量。
- `CgroupTree` 在增删节点、附加/迁移/分离进程时增量刷新祖先汇总，并可通过
  `verifyConservation()` 做完整审计：字节数、进程数、父子链接、进程索引、
  控制器委托链与保护值边界。
- 非 root 节点同时拥有直接进程与子 cgroup 时会被拒绝（No Internal
  Processes）。root 按 Linux 语义豁免。
- 删除节点要求为空叶子、无进程、无计费用量（对应 `rmdir(2)` 的 `EBUSY`）。

### 控制器委托

- root 默认拥有全部控制器；新建子 cgroup 默认继承父节点的委托集合。
- 可在无子节点时通过 `disableSubtreeController()` 撤销某控制器，此后子孙
  无法再启用或设置该控制器资源。
- 在含直接进程的非 root 节点上启用子树控制器会被拒绝。

### 有效保护值

`memory.min` 与 `memory.low` 分别按同一 Linux 风格公式递归传播：

```
quota      = max(0, effective(parent) - direct_usage(parent))
siblings   = sum(configured(sibling))
effective  = configured                                  if siblings <= quota
           = floor(configured * quota / siblings)        otherwise
```

root 的有效值等于其配置值。因此子节点保护量永远不会超过祖先剩余配额，
兄弟节点按配置值比例分摊；`sum(children.effective) <= parent.effective`。

### PSI 压力状态机

每个节点注入 CPU/Memory/IO 的 `some/full avg10` 与
`memory.current/high/max`。`Governor::evaluate()` 遍历整棵树并输出：

- `Normal`
- `SoftThrottle`：按加权 PSI 计算 CPU/IO 限流比例（带下限）
- `Reclaim`：给出目标字节数与页数，并按叶子把目标分摊到 `ReclaimSlice`
- `Oom`：给出 OOM 击杀集合

回收规划分两阶段：先回收 `memory.low` 以上的空间，仍不足时才使用
`memory.low` 与 `memory.min` 之间的空间；任何阶段都不会越过有效
`memory.min`。

### OOM 选择

- 优先级为 `oom_score_adj` 降序，其次计费内存降序，再按路径与 pid 确定性
  排序；回收路径绝不越过有效 `memory.min`。
- `memory.oom.group` 使用最近的祖先组；选中组后返回该 cgroup 子树内的
  全部进程并置 `wholeGroup = true`，实现原子整组击杀语义。
- 即使从子节点范围发起选择，组击杀仍覆盖整个组子树。

## 最小示例

```cpp
#include "cgv2/cgroup_tree.hpp"
#include "cgv2/governor.hpp"
#include "cgv2/psi.hpp"

cgv2::CgroupTree tree;
cgv2::Node* app = tree.createChild(&tree.root(), "app");
cgv2::Node* left = tree.createChild(app, "left");
cgv2::Node* right = tree.createChild(app, "right");

tree.setMemoryMin(app, 1024);
tree.setMemoryMax(app, 12288);
tree.setBaseUsage(left, 4096);
tree.setBaseUsage(right, 8192);

cgv2::PressureSnapshot psi;
psi.memory.someAvg10 = cgv2::parseAvg10("25.00");  // 25%
tree.setPsi(app, psi);

cgv2::Governor governor;
cgv2::Decision decision = governor.step(&tree.root());
for (const cgv2::ReclaimSlice& slice : decision.reclaim.slices) {
  // slice.node, slice.bytes, slice.pages -> 定向回收
}
for (const cgv2::OomVictim& victim : decision.oom.victims) {
  // victim.pid, victim.oomScoreAdj
}
```

## 兼容性说明

本库是策略与计费模型，不直接读写 `/sys/fs/cgroup`。嵌入方负责把观测值注入
树中，并把 `Decision`/`ReclaimPlan`/`OomPlan` 应用到真实内核接口。所有指针
由 `CgroupTree` 持有；`removeNode()` 后原指针失效。
