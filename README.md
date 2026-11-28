# cgmem — cgroup v2 层级内存保护与回收分配（header-only C++17）

`cgmem` 是一个可嵌入节点资源管理守护进程的零依赖 C++17 头文件库，实现
Linux cgroup v2 内存控制器的核心语义：

- `memory.min` / `memory.low` 的自顶向下有效保护计算（`emin` / `elow`）；
- 超额承诺（overcommit）按实际受保护使用量比例缩放；
- 未使用的保护份额向受压兄弟节点重分配（work-conserving）；
- `memory_recursiveprot` 开关下的“浮动保护”向下透传；
- `elow` → `emin` 两阶段比例回收，页级精确分配；
- 叶子节点 / `oom.group=1` 整组的 OOM 候选与 `oom_score_adj` 决胜；
- `memory.high` 节流超额比例、`memory.max` 超限检测；
- 子树迁入、配置热更新后的增量重算（脏标记 + 惰性级联）。

全部页计数使用 `std::uint64_t`，比例乘除使用 128 位中间量（编译器支持
`__int128` 时），并提供可移植的 64 位回退实现。开启
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警。

## 快速开始

```cpp
#include "cgmem/cgroup_mem.hpp"

using namespace cgmem;

MemoryTree tree(/*mount_recursive_prot=*/false);
Id root = tree.create_root();
constexpr Pages kGiB = (1024ULL * 1024 * 1024) / 4096;  // 4 KiB pages

Config workload_cfg;
workload_cfg.min = 4 * kGiB;
workload_cfg.low = 6 * kGiB;
Id workload = tree.add_child(root, workload_cfg, 0);

Config critical_cfg;
critical_cfg.min = 3 * kGiB;
Id critical = tree.add_child(workload, critical_cfg, 35 * kGiB / 10);

tree.compute_effective_protection();
Protection p = tree.protection(critical);   // {emin, elow}

ReclaimPlan plan = tree.plan_reclaim(root, 5 * kGiB);
if (plan.oom_required) {
    Id victim = plan.oom_victim;
    // plan.oom_candidates is ranked best-first.
}
tree.apply(plan);                            // fails if tree changed meanwhile
```

完整示例见 `examples/daemon_demo.cpp`。

## 数据模型

| 字段 | 含义 |
| --- | --- |
| `self_current` | 直接计入该 cgroup 的页数（进程页） |
| `current` | **层级**使用量，等于 `self_current` 加所有子孙，对应 `memory.current` |
| `min` / `low` | `memory.min` / `memory.low` 配置值 |
| `high` / `max` | `memory.high` / `memory.max`，`kUnlimited` 表示 `max` |
| `oom_group` | `memory.oom.group`，整棵子树作为一个可杀单元 |
| `recursive_prot` | 子树级 `memory_recursiveprot` 覆盖（Inherit/On/Off） |

`MemoryTree` 维护任意深度树。节点 id 为 `(generation << 32) | index`，
删除后的槽位可安全复用，旧 id 不会误指向新节点。所有遍历均为迭代实现，
不会因 cgroup 深度导致调用栈溢出。

## 有效保护算法

对每个节点自顶向下计算。设节点 `i` 的直接子节点集合为 `C`，`p` 为其父节点：

```text
protected_i = min(usage_i, setting_i)           // 实际受保护使用量
S           = Σ_{j∈C} protected_j              // 父节点看到的兄弟总量

若 S > parent_effective:
    effective_i = floor(protected_i * parent_effective / S)   // 超额承诺缩放
否则:
    effective_i = protected_i
    // 仅 recursive_prot 开启时：分配“浮动保护”
    若 parent_effective > S 且 parent_usage > S 且 usage_i > protected_i:
        effective_i += floor((parent_effective - S) *
                             (usage_i - protected_i) /
                             (parent_usage - S))
```

`emin` 使用 `min` 配置，`elow` 使用 `low` 配置，并强制
`elow = max(emin, elow_computed)`。这与内核
`page_counter_calculate_protection()` / `effective_protection()` 的规则一致：

1. **第一层**（根的直系子节点）直接使用声明值：`emin = min`、
   `elow = max(min, low)`。根的自身保护恒为 0，根上的 `min/low` 不会限制
   第一层子节点。
2. **默认模式是自顶向下的**：`effective_i ≤ parent_effective`。如果祖先链路
   没有同步配置保护，子节点即使写了 `memory.min`，有效保护也会被缩放到 0。
3. **超额承诺**：`S > parent_effective` 时按 `min(usage, setting)` 比例裁剪。
   由于分母使用实际使用量，某个子节点“声明了但没用满”的保护不会浪费，
   会自动让给真正受压的兄弟节点。
4. **浮动保护**（`recursive_prot`）：当父节点保护预算未被占满且子节点存在
   超出自身声明的使用量时，剩余预算按各子节点的“未保护使用量”
   (`usage - protected`) 比例分配。未配置保护的子孙因此可以继承祖先保护。

### 数值与舍入

- 保护计算使用整数向下取整（与内核一致），因此各兄弟的 `emin` 之和可能
  比 `parent_effective` 少几页。
- 回收分配使用**最大余数法**，保证 `Σ allocation == min(target, capacity)`，
  不丢页、不超分，并且结果确定（余数相同按节点顺序）。
- 当祖先声明保护大于其实际使用量时（例如根的第一层 `min` 大于
  `usage`），浮动保护可能算出大于 `usage` 的 `emin/elow`。这是内核公式的
  自然结果；此类节点只会被视为“完全受保护”，不影响回收正确性。

### 开关差异示例

```text
root
└── a (min=800, usage=800)
    ├── b (min=0, usage=500)
    └── c (min=0, usage=300)

recursive_prot=off:  b.emin = 0,   c.emin = 0
recursive_prot=on:   b.emin = 500, c.emin = 300
```

`b`、`c` 没有配置 `min`，默认模式下拿不到任何保护；开启
`memory_recursiveprot` 后，父节点 `a` 的 800 页保护预算按未保护使用量
向下透传。若在某个节点上调用 `set_recursive_prot(id, true/false)`，只影响
该子树；`clear_recursive_prot(id)` 恢复为继承。

## 回收分配引擎

`plan_reclaim(from, target)` 从 `from` 子树（可以是根或任意节点）回收
`target` 页。保护值始终按全局树计算；即使从子树回收，祖先的 `emin/elow`
仍然有效。

先定义某节点在给定保护线 `guard` 下的可回收容量：

```text
avail(n) = 0                                       若 usage(n) <= guard(n)
         = min(usage(n) - guard(n),
               self(n) + Σ avail(child))            否则
```

`usage(n) - guard(n)` 保证整棵子树不会跌破自己的保护线；
`self + Σ avail(child)` 保证每个后代也不会跌破它自己的保护线。分配时按
`avail` 比例逐层下钻，使用最大余数法精确到页。

### 两个阶段

1. **阶段 1（软保护）**：`guard = elow`。`usage <= elow` 的节点/子树完全
   跳过；只回收 `elow` 以上的页，按各节点可回收份额比例分配。
2. **阶段 2（硬保护）**：若仍未满足目标，`guard = emin`，放开 `elow`，
   按阶段 1 之后的实际使用量重新计算并继续比例回收。
3. **OOM**：若阶段 2 后仍有缺口，说明剩余页全部处于 `emin` 硬保护之内。
   此时 `oom_required = true`，并给出排序后的 OOM 候选；回收过程绝不
   突破 `emin`。

### OOM 候选

候选单元为：

- `oom.group=1` 的 cgroup：整棵子树作为一个单元，`killable = 子树使用量`，
  `oom_score_adj` 取子树内最大值；其子孙不再单独成为候选；
- 叶子节点，或带有自身页数的内部节点：`killable = self_current`。

排序规则：`killable` 降序 → `oom_score_adj` 降序 → 节点 id 升序（确定性）。
`plan.oom_victim` 是排序后的第一个；`plan.oom_satisfiable` 表示该单元的
`killable` 是否足以覆盖缺口。

`apply(plan)` 会校验 `plan.tree_generation == tree.generation()`，防止在
规划与执行之间树发生变化；成功后按计划扣减 `self_current` 并更新祖先聚合。

## memory.high / memory.max

`throttle(id)` 对层级使用量返回：

- `over_high`、`high_exceeded`；
- `throttle_ppm = floor(over_high * 1e6 / high)`，范围 `[0, 1e6]`
  （`high == 0` 时任何超额均为 `1e6`）；
- `over_max`、`max_exceeded`。

`plan_reclaim_to_max(id)` 等价于以 `excess_over_max(id)` 为目标调用
`plan_reclaim`。

## 增量重算

修改使用量、配置、OOM 属性、递归开关或执行子树迁移时，只标记可能受影响的
节点：

- 使用量变化：沿路径标记每个祖先（其子树聚合变化）以及路径节点的兄弟；
- 配置变化：只影响父节点的 `children_min/low_usage`，因此标记自身与兄弟
  （祖先的保护不依赖子孙配置）；
- 递归开关：标记自身，由重算过程按实际变化级联；
- 迁移：同时标记旧父路径与新父路径，以及被迁移子树。

`recompute_dirty()` 用按深度排序的最小堆处理脏节点，父节点一定先于子节点。
只有以下情况才向子节点级联：

1. 本节点的子树聚合发生了变化（子节点的 `parent_usage` 输入变化）；
2. 本节点的 `emin/elow` 实际发生变化；
3. 本节点解析出的 `recursive_prot` 实际发生变化。

因此一次深叶使用量更新通常只重算“路径 + 兄弟 + 真正发生保护变化的局部”，
而不是整棵树。`stats()` 暴露累计重算次数与节点数，`last_recompute_nodes()`
给出最近一次增量重算的节点数。

## 复杂度

| 操作 | 复杂度 |
| --- | --- |
| `add_child` / `set_current` / `set_config` | 摊还 O(深度)，标记阶段 O(深度 + 兄弟数) |
| `move_subtree` | O(深度 + 被迁移子树节点数) |
| `recompute_dirty` | O((d + e) log d)，d 为实际重算节点数 |
| `compute_effective_protection`（全量） | O(n) |
| `plan_reclaim` | O(n + k log k)，k 为子节点数 |
| `validate` | O(n)（诊断用途） |

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/cgmem_demo
```

单命令严格编译：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude tests/test_cgroup_mem.cpp -o cgmem_tests
./cgmem_tests
```

Sanitizer 构建：

```bash
cmake -S . -B build-san -DCGMEM_SANITIZE=ON
cmake --build build-san -j
ctest --test-dir build-san --output-on-failure
```

CMake 同时构建 `CGMEM_NO_INT128` 版本，覆盖无 `__int128` 的算术回退路径。
当前测试规模为 78,204 个断言（两种算术路径均通过），并额外通过
ASan/UBSan。

## 验收覆盖

| 验收点 | 测试 |
| --- | --- |
| `recursive_prot` 开关差异 | `recursive_prot_switch`、`recursive_floating_distribution` |
| 兄弟节点超额承诺比例裁剪 | `overcommit_scaling`、`overcommit_128bit` |
| 未用保护份额重分配 | `unused_protection_redistribution` |
| 自顶向下保护 / 第一层原值 | `top_down_requirement`、`first_level_raw_settings` |
| `elow >= emin` | `elow_at_least_emin` |
| 两阶段（elow → emin）回收 | `two_phase_reclaim`、`reclaim_phase_boundaries`、`reclaim_exact_remainders` |
| `oom.group=1` 整组 OOM 选优 | `oom_leaf_and_group`、`oom_only_when_emin_saturated` |
| `memory.high` / `memory.max` | `memory_high_and_max` |
| 迁入 / 热更新 / 增量重算 | `move_subtree`、`incremental_matches_full`、`apply_generation_guard`、`fuzz_differential` |
| 任意深度 / 宽扇出、无递归栈溢出 | `deep_tree`（20,000 层）、`wide_tree`（2,000 兄弟） |
| 64 位页计数与 128 位中间量 | `overcommit_128bit` + `CGMEM_NO_INT128` 测试目标 |
| 随机差分与不变量 | `fuzz_differential`（400 步随机变更 + 回收/应用） |

## API 速览

```cpp
class MemoryTree {
  Id create_root();
  Id add_child(Id parent, Config cfg = {}, Pages current = 0);
  bool remove_subtree(Id id);
  bool move_subtree(Id id, Id new_parent);

  bool set_current(Id id, Pages pages);
  bool charge(Id id, Pages pages);
  bool uncharge(Id id, Pages pages);
  bool set_config(Id id, Config cfg);
  bool set_min/set_low/set_high/set_max(Id id, Pages pages);
  bool set_oom_group(Id id, bool enabled);
  bool set_oom_score_adj(Id id, std::int32_t score);
  void set_mount_recursive_prot(bool enabled);
  bool set_recursive_prot(Id id, bool enabled);
  bool clear_recursive_prot(Id id);

  std::size_t compute_effective_protection();  // 全量
  std::size_t recompute_dirty();               // 增量
  Protection protection(Id id) const;

  ReclaimPlan plan_reclaim(Id from, Pages target);
  ReclaimPlan plan_reclaim_to_max(Id from);
  bool apply(const ReclaimPlan& plan);
  ThrottleInfo throttle(Id id) const;

  bool validate(std::string* error = nullptr) const;
  const Stats& stats() const;
};
```

## 限制与约定

- 单线程库；多线程共享同一 `MemoryTree` 时需外部同步。
- 这是**语义模型**，不直接读写 cgroupfs；`current` 需由调用方从
  `memory.current` 等来源同步，`self_current` 与层级 `current` 的区别已在
  上表说明。
- 回收分配是“按保护约束的比例分配”策略，不是内核对 `vmscan` 的逐节点
  扫描模拟；OOM 也只给出候选排序，不执行实际 kill。
- 保护计算遵循内核整数向下取整；回收分配使用最大余数法保证页级精确，
  两者舍入策略不同是有意为之。
- 根节点的 `min/low` 不限制第一层子节点（与内核 `page_counter_calculate_protection`
  的 `parent == root` 特例一致）。

## 文件结构

```text
include/cgmem/cgroup_mem.hpp   # 全部实现（header-only）
include/cgmem.hpp              # umbrella include
tests/test_cgroup_mem.cpp      # 22 个测试组，78k+ 断言
examples/daemon_demo.cpp       # 守护进程场景演示
CMakeLists.txt                 # INTERFACE 库 + 测试 + demo + install
```
