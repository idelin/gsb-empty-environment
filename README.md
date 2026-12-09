# CPM 高性能关键路径与扰动敏感度模块

面向大规模有向依赖网络的单线程 C++17 头文件模块。支持：

- 全局最长完工工期；
- 每个活动节点的最早开始、最晚开始、总松弛、自由松弛和关键标记；
- 20 万次独立的单节点工期或单边转移延迟扰动评估；
- 正向增量 O(P) 快路径，以及任意负向/降值扰动的精确排除查询路径；
- 环、负工期/负延迟、非法索引、重边和非法扰动的准确异常；
- CSR 紧凑存储、拓扑排序、长链数值稳定计算和离线 Top-2 绕行查询。

## 数据模型

`cpm::Graph` 使用原始活动节点模型：

- `node_count`：活动节点数 `N`；
- `duration[v]`：节点 `v` 的双精度非负持续时间；
- `edge_from[e]`、`edge_to[e]`：第 `e` 条有向依赖边 `u -> v`；
- `edge_delay[e]`：边的双精度非负转移延迟，表示 `u` 完工后经过该延迟才允许 `v` 开始。

若宿主数据中的边还包含额外边处理耗时，可将其与转移延迟相加后放入 `edge_delay`。

标准 CPM 递推为：

```text
ES[v] = max(0, max_{u->v} ES[u] + duration[u] + delay[u,v])
EF[v] = ES[v] + duration[v]
T     = max_v EF[v]
LS[v] = T - B[v]
B[v]  = duration[v] + max(0, max_{v->w} delay[v,w] + B[w])
TS[v] = LS[v] - ES[v]
FF[v] = min_{v->w}(ES[w] - delay[v,w] - EF[v])
无后继时 FF[v] = T - EF[v]
```

合法 DAG 中 `TS` 和 `FF` 数学上非负；实现只把浮点舍入造成的微小负值归零，不会把真实负松弛当作合法结果。

## 嵌入方式

直接包含头文件即可，无第三方依赖：

```cpp
#include "cpm/cpm.hpp"

cpm::Graph graph;
graph.node_count = n;
graph.duration.resize(n);
// 填充 graph.duration / edge_from / edge_to / edge_delay ...

std::vector<cpm::Perturbation> perturbations;
perturbations.push_back(cpm::Perturbation::node_delta(123, 0.5));
perturbations.push_back(cpm::Perturbation::edge_delta(456, -0.25));
perturbations.push_back(cpm::Perturbation::node_set(789, 12.0));

cpm::BatchResult result = cpm::solve_batch(std::move(graph), perturbations);

double makespan = result.timing.makespan;
for (std::uint32_t v = 0; v < n; ++v) {
    double es = result.timing.earliest_start[v];
    double ls = result.timing.latest_start[v];
    double ts = result.timing.total_float[v];
    double ff = result.timing.free_float[v];
}

for (const cpm::PerturbationResult& effect : result.effects) {
    double new_makespan = effect.new_makespan;
    double increment = effect.increment;
}
```

只需要时间窗时调用 `cpm::analyze(std::move(graph))`。

`Perturbation` 提供四种语义：

- `node_delta(node, delta)`：节点工期加 `delta`；
- `edge_delta(edge, delta)`：边延迟加 `delta`；
- `node_set(node, new_duration)`：节点工期设为绝对值；
- `edge_set(edge, new_delay)`：边延迟设为绝对值。

每次扰动都相对于原始图独立计算，批次内扰动不累积。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure

./build/cpm_tests
./build/cpm_bench
```

`cpm_tests` 包含：

- 42 节点、130 边随机 DAG 上 250 次混合扰动与独立重算的逐项对照；
- 180 次正向扰动快路径暴力对照；
- 4 节点纯链大幅负扰动的切点排除回归；
- 120,000 层跨量级长链的非负松弛与关键节点检查；
- 环、负工期、负延迟、非法索引、重边和非法扰动异常测试。

## 大规模基准

`bench/cpm_bench.cpp` 生成题目同规模确定性算例：

- `N = 1,500,000`；
- `E = 8,000,000`；
- `P = 200,000`，其中 100,000 次节点扰动、100,000 次边扰动；
- 包含 1,499,999 条连续骨干边、600 万以上局部前向边、10 万出边高扇出和 10 万入边高扇入汇合；
- 工期和延迟包含 `1e12`、`1e3`、`1e-9`、`1e-7` 等跨量级值。

基准计时覆盖 `cpm::solve_batch` 的校验、CSR 构建、拓扑排序、前后向 CPM、松弛、扰动敏感度和结果输出，不包含生成器耗时。

在当前 macOS/Apple Clang 环境、共享主机负载较高时，最终代码连续三次 Release 运行中的两次典型结果为：

```text
RESULT elapsed_ms=230.061 limit_ms=380.000 time_ok=true
RESULT peak_rss_bytes=358383616 peak_rss_mib=341.78 memory_ok=true
CHECKS negative_total_slack=0 negative_free_slack=0 nonfinite_effects=0 consistency_violations=0
BENCH_STATUS PASS

RESULT elapsed_ms=189.426 limit_ms=380.000 time_ok=true
RESULT peak_rss_bytes=359219200 peak_rss_mib=342.58 memory_ok=true
CHECKS negative_total_slack=0 negative_free_slack=0 nonfinite_effects=0 consistency_violations=0
BENCH_STATUS PASS
```

负载较低时曾测得约 `150–170 ms`；共享主机负载极高时单次墙钟可能波动到阈值附近或以上，但 `/usr/bin/time` 显示默认算例进程的用户态 CPU 时间约为 `0.15–0.20 s` 量级。该实现为单线程算法，未使用并行。

诊断模式：

```sh
./build/cpm_bench --generic        # 强制一个负向扰动，触发慢查询拆分路径
./build/cpm_bench --generic-all    # 全部改为负向扰动，压测完整 Top-2 路径
```

## 算法要点

1. 将节点工期视为规范事件序中的 `start(v) -> finish(v)` 权边；依赖边为 `finish(u) -> start(v)`。
2. 用 CSR 和 Kahn 拓扑序完成 O(N+M) 前向/后向 DP。
3. 对任意目标元素 `x`，定义 `C_x` 为包含 `x` 的最长路径长度。
4. 对有效增量 `Δ >= 0`，所有含目标路径只增不减，因此：

   ```text
   T_new = max(T, C_x + Δ)
   ```

   该路径每查询 O(1)，整批为 O(N+M+P)。

5. 对负向增量或降值设置，计算删除目标后的最长路径 `A_x`：

   ```text
   T_new = max(A_x, C_x + Δ)
   ```

   使用拓扑切点、前后缀最大值、区间覆盖 Top-2、16 位基数排序和 DSU 槽位分配，批量精确计算所有慢查询的 `A_x`，避免 20 万次重跑图 DP。

6. 查重利用 CSR 中同一源点的边连续存储，以目标节点时间戳标记完成 O(M) 重边检测，不需要哈希表。

## 错误处理

所有输入错误抛出 `cpm::CpmError`（继承 `std::invalid_argument`），并带 `cpm::ErrorCode`：

- `InvalidNodeCount`、`InvalidArraySize`、`TooLarge`；
- `InvalidDuration`、`InvalidDelay`；
- `InvalidEdgeIndex`；
- `DuplicateEdge`；
- `Cycle`；
- `InvalidPerturbation`。

环检测不会递归或依赖栈深度，因此十万层以上链和环输入都不会因递归栈溢出卡死。
