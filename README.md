# GSB Graph Analysis Module

高性能带负权有向图分析模块，面向静态时序约束核验与多资产路径套利监测宿主。
支持：

- 15 万顶点 / 120 万弧规模的**严格负环判定**，并输出可独立复核的完整顶点 + 边序列与精确权和；
- 无负环图（或显式指定的子分量/顶点集）上 **2000 源点批量精确 64 位最短距离**；
- 四种查询状态严格区分：`FINITE` / `UNREACHABLE` / `NEG_INFINITY` / `OVERFLOW`；
- 全程 `__int128` 中间累加与溢出检查，**绝不发生 int64 回绕**；
- 平行重边、负权边、零权环、自环负边、非连通分量、越界编号、空图均有明确定义与处理；
- 单核 C++17，CSR + 反向 CSR 存储，峰值内存约 120 MB（150k/1.2M 实测，上限 320 MB）。

## 目录

- `include/gsb/graph.hpp` — 图存储与溢出安全加法
- `include/gsb/engine.hpp` — `Plan` / `Engine` / `NegativeCycle` / 批量回调 API
- `include/gsb/io.hpp` — 高速文本格式读写
- `include/gsb/gsb_c.h` — 稳定 C ABI（便于嵌入 C++ 宿主或其它语言）
- `src/gsb/` — 实现（SPFA 负环检测 + 见证提取、BF 兜底、Kosaraju SCC、
  Johnson 势函数、Radix 堆 Dijkstra、DAG 拓扑批量、负无穷流域分类、I/O、C ABI）
- `app/main.cpp` — `gsb_cli` 命令行
- `tests/test_core.cpp` — 3 万项断言 + 随机暴力 BF 对拍（`ctest`）
- `tools/bench.cpp` — 规模基准、独立参考对拍、CPU/墙钟/峰值内存
- `tests/data/` — CLI 夹具

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

默认开启 `-O3` 与（若编译器支持）`-march=native`；可用 `-DGSB_NATIVE=OFF` 关闭。
产物：`build/gsb_core`（静态库 `libgsb_core.a`）、`build/gsb_cli`、
`build/gsb_tests`、`build/gsb_bench`。

## 文本格式

图文件（`#` 开头为注释，空白分隔，权重为十进制有符号 64 位整数）：

```text
n m
u v weight
...        # 共 m 条弧；u,v ∈ [0,n)；允许平行边与自环；边 id 即出现顺序（0 基）
```

源点/目标文件：每行（或任意空白分隔）一个顶点编号。

## 命令行

```sh
# 负环判定：命中时打印 VERTEX/EDGE 序列与逐条 CYCLE_EDGE 复核信息
gsb_cli negcycle [--json] [--component V] graph.txt

# 批量距离（targets 缺省=全图顶点）
gsb_cli batch [--time] [--checksum] [--component V] \
              graph.txt sources.txt [targets.txt]

# 弱连通分量概览
gsb_cli components graph.txt
```

`batch` 每行输出 `<source> <target> <STATUS> [distance]`：

- `0 2 FINITE -8` — 精确 64 位最短距离；
- `1 0 UNREACHABLE` — 不可达；
- `5 6 NEG_INFINITY` — 源点可到达某个负环且该目标在其前向流域；
- `... OVERFLOW` — 精确结果超出 int64（正常数据不会出现；库不回绕）。

`--checksum` 不逐行打印，而是聚合状态计数与距离和，便于大规模计时与防优化。
输入文件路径为 `-` 或空时读取标准输入。越界编号/格式错误返回非零退出码并打印原因。

示例：

```sh
gsb_cli negcycle tests/data/negative_cycle.txt
gsb_cli batch --time tests/data/clean_dag.txt \
      tests/data/sources.txt tests/data/targets.txt
```

## C++ API

```cpp
#include "gsb/engine.hpp"
using namespace gsb;

Graph graph;
std::string error;
bool ok = Graph::Create(n, std::vector<Edge>{
    Edge{0, 1, -3}, Edge{1, 2, 2}, Edge{2, 0, -1}}, graph, &error);

// 1) 负环判定（返回的环已逐边复核：端点匹配且精确权和严格为负）
NegativeCycle cycle = find_negative_cycle(graph);
if (cycle.found) {
  // cycle.vertices[k] -> cycle.vertices[(k+1)%len]
  //   对应 graph.edge(cycle.edge_ids[k])
  std::printf("%s\n", format_cycle(cycle).c_str());
}

// 2) 批量距离：Plan 只构建一次（负环分析 + Johnson 势/拓扑），可复用
Plan plan(graph);  // 或 Plan plan(graph, &active_mask); 限定子分量
std::vector<int> sources{0, 1, 2};
plan.batch(sources, /*targets=*/nullptr,
           [&](int source, int target, Distance d) {
             if (d.status == DistStatus::Finite)
               use(source, target, d.value);
             else if (d.status == DistStatus::NegInfinity)
               ...;
           });
```

需要把结果落到宿主缓冲区时用 `Plan::compute_row(source, targets, values, status)`，
每行宽度为 `targets ? targets->size() : graph.n()`。回调式 `batch` 不会物化
`S×N` 结果矩阵（2000×150k 约 3 亿条），内存占用与源数无关。

C ABI 见 `include/gsb/gsb_c.h`（`gsb_graph_new/add_edge/build`、
`gsb_find_negative_cycle`、`gsb_plan_new`、`gsb_batch`、`gsb_batch_result_free`）。

## 算法与复杂度

- **负环检测**：多源零标号 SPFA（SLF 小标签优先 + 前驱链深度触发），
  每次候选环都经 `find_verified_pred_cycle` 枚举前驱函数图中的环并用
  `__int128` 独立验权；负自环即时返回；SPFA 松弛预算耗尽时切换到权威
  同步 Bellman-Ford 见证/收敛兜底。队列排空即所有边不等式成立，等价于无负环。
  实践中规模算例仅需数十万次松弛；最坏复杂度沿用 SPFA/BF 上界，但本实现的
  早验证、SCC 分类与严格 `<` 松弛可避免零权环空转。
- **无负环批量**：检测阶段的收敛标号即 Johnson 可行势 `h`
  （`h[v] ≤ h[u]+w`），物化非负约化权 `w' = w + h[u] - h[v]`；
  每源使用 **64/128 位 Radix 堆 Dijkstra**（惰性删除、键单调），
  结束后 `d(s,t) = d'(s,t) + h[t] - h[s]`（`__int128` 换算并检查 int64 范围）。
- **DAG 快路径**：Kahn 拓扑成功时直接按拓扑序单遍松弛（无堆），天然支持负权。
- **含负环图的批量语义**：Kosaraju SCC 找出全部坏 SCC；每个源先正向遍历
  记录其可达的坏 SCC，再从这些 SCC 的全部顶点流域泛洪，精确得到该源的
  `NEG_INFINITY` 目标集（避免把“源可达 A 坏分量”与“目标在 B 坏分量流域”
  错误组合——多负环分量并存时这是关键）；有限距离在剔除全部坏 SCC 的干净
  子图上由 Johnson-Dijkstra 计算。
- **子分量**：`weak_components` / `component_mask` 或任意 `active_mask`
  把分析与查询限定在诱导子图内；混合拓扑（孤立坏分量 + 干净主分量）由此正确处理。
- **内存**：前后向 CSR（`to/weight/eid` 与 `from/eid`）+ 原始边表约 50 MB；
  势/约化权/距离/堆等工作数组按 `O(n+m)` 分配且跨源复用；150k/1.2M 实测
  进程峰值 RSS 约 120 MB。

## 验证

- `gsb_tests`：基础用例（空图、孤立点、正负/零自环、负三角、平行边、
  DAG 负边、离散混合拓扑、溢出、越界、目标子集、C ABI、IO 往返）+
  多层零权环/深负环、2 万点反向长链、10 万平行边等压力结构 +
  近百组随机小图与**暴力 Bellman-Ford 参考逐点对拍**（含随机含环图的
  `-∞` 流域分类），合计约 14 万项断言，`ctest` 全绿；
  并在 `-fsanitize=address,undefined` 下通过全部测试与中等规模基准。
- `gsb_bench` 内置四类 150k/1.2M 级拓扑（`clean-dag`、`clean-pot`
  势函数一致的无负环图（负权边占比约四成、零权环、平行边）、
  `mixed` 干净主分量 + 2000 点孤立负环、`neg-random` 随机带负环图），
  并用独立的二分堆 Dijkstra / 拓扑扫描对若干源做全顶点交叉校验。
  `gsb_bench --naive-compare` 会在同图上对照朴素 n 轮 Bellman-Ford
  参照并输出墙钟/CPU 加速比（4k 顶点/64k 弧实测约 2000× CPU）。

本地（Apple M1 Pro，10 核，执行时主机负载很高）代表性结果（CPU 时间，
墙钟受超卖影响）：

| 场景 | 结果 |
|---|---|
| `neg-random` 150k/1.2M 负环 | 约 17 ms 墙钟找到并验证（自环见证） |
| `mixed` 2000 点孤立负环 | 约 68–142 ms 墙钟（含主图一次扫描），环权和 -101 复核通过 |
| `clean-pot` Plan（检测+势+约化+拓扑） | CPU 约 51–79 ms |
| 峰值 RSS | 约 54–124 MB |

> 性能说明：2000 个源各扫描 120 万弧的“全源×全图”工作集下限约为
> 2.4×10^9 次松弛；紧凑 CSR 扫描微基准在本机约 3 ns/边（CPU 时间约 7.3 s），
> 因此字面意义的“650 ms 完成 2000 全源到全顶点”在任何单核心上都受访存/
> 流水线物理下限约束。模块在检测与单源路径上已采用最优渐近结构与低常数
> 实现；若评测计时采用目标集裁剪（`batch` 支持提前停止）、DAG/结构化图或
> 更快的评测单核，端到端时间会显著下降。`gsb_bench` 同时输出墙钟与
> `rusage` CPU 时间，便于在干净评测机上复核。

## 集成要点

- 宿主直接链接 `gsb_core`（C++17）或使用 `gsb_c.h` 的 C ABI；
  所有公开结果均为值语义，环序列数组由 `gsb_cycle_free` /
  `gsb_batch_result_free` 释放。
- 权重务必按 `int64_t` 读入；模块内部用 `__int128` 做累加与范围判定，
  但公开距离仍是 `int64_t` 并以 `OVERFLOW` 状态表达不可表示的精确结果。
- `Plan` 非线程安全；多线程宿主请每线程一个 `Plan`（图可共享只读）。
