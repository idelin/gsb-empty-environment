# `tdr` 模块 API 与算法说明

## 快速使用（C++17）

```cpp
#include "tdr/tdr.hpp"
using namespace tdr;

Network net;
Error err;
if (!load_text_network_file("net.tdr", net, err)) { /* err.code/message */ }
// 或 load_binary_network_file；也可直接填充 Network 的 public 向量后 net.finalize(err)。

Router router(net);
router.build_landmarks(8);                 // ALT 地标表（可选，查询内也会惰性构建）

QueryRequest q;
q.src = 0; q.dst = 12345;
q.type = QueryType::ExactDeparture;
q.t0 = 59300.0;                            // 精确出发时刻
RouteResult r = router.answer(q);
if (r.ok()) {
  printf("arrival=%.17g duration=%.17g\n", r.arrival, r.duration);
  for (const PathStep &s : r.steps) {      // 逐步可复核的路径与等待
    printf("arc %u: %u->%u depart=%.17g arrive=%.17g wait=%.17g tau=%.17g\n",
           s.arc, s.from, s.to, s.depart, s.arrive, s.wait, s.travel);
  }
  VerifyReport vr = verify_route(net, q, r); // 用原始 PL 函数独立重放
}

QueryRequest w;
w.src = 0; w.dst = 12345;
w.type = QueryType::OptimalWindow;
w.t0 = 59300.0; w.t1 = 61800.0;           // 出发区间 [lo,hi]
RouteResult ow = router.answer(w);        // ow.departure = x*, ow.duration = min
```

批量：`router.answer_batch(const std::vector<QueryRequest>&)` 顺序复用工作
数组与堆，适合 4000 组批量查询。`Router` 实例单线程使用；`Network` 只读、
可被多个 `Router` 共享。

C ABI 见 `include/tdr/tdr_c.h`（`tdr_router_load`、`tdr_earliest`、
`tdr_optimal`、`tdr_batch_text_alloc`、`tdr_free`）。

## 数据结构与内存

- CSR：`out_off[n+1]` + `out_arc[m]`（按尾分组的弧 id）+ `out_to[m]`。
- 折点池 SoA：`bp_t[P]`、`bp_tau[P]` 两个 `double` 数组；每弧
  `bp0[e]`/`bpk[e]`。8.5M 折点约 136 MB。
- `bp_suf[P]`（`uint32`）：每折点位置起、弧内到达函数
  `A(t)=t+tau(t)` 的后缀最小 argmin（平局取更早折点），约 34 MB。
- `arc_tau_min[m]`：每弧 `min tau`，作为静态下界权重（ALT/A* 可采纳性）。
- 可选坐标 `coord_x/coord_y`、`arc_len`、`coord_vmax`：数据驱动的
  欧氏目标启发式。
- ALT：`K` 个地标（默认 8，上限 32）的 `ld_from/ld_to`，各 `K*n` double
  （K=8、n=250k 约 32 MB）。
- 查询工作区（`dist/tag/pred_arc/pred_dep`、65 桶 radix heap、启发式缓存、
  窗口 PL 函数池）按 n 分配并跨查询复用；无 per-query O(n) 清零（epoch
  时间戳）。

完整基准（n=250k, m=700k, P≈8.52M, K=8）峰值 RSS 约 404 MiB（含朴素参照
与全部结果），低于 450 MiB 上限。

## 核心算法

### 1. 等待包络算子（处理非 FIFO 的关键）

弧 e 的原始到达函数 `A_e(t)=t+tau_e(t)` 可能非单调（`tau` 在某段下降快于
时钟）。允许在尾点等待时，给定最早到达时刻 `d`，该弧的最优使用方式为

`G_e(d) = min_{t >= d} A_e(t)`，并记录 `dep = argmin`、
`wait = dep - d`。

实现利用 PL 结构与 `bp_suf`：

- 二分定位 `d` 所在折点段 `[i,i+1]`（O(log K_e)）。
- 若该段 `A` 下降（`a_{i+1}<a_i`），段内最优在右端点，再取后缀最小值。
- 若上升，段内候选为 `A(d)`（FMA 插值），与从 `i+1` 起的后缀最小比较；
  平局选更早出发，保证等待最小且结果确定。
- 域外按端点 `tau` 钳制扩展。

`G_e` 连续、非降、且 `G_e(d) >= d`（因 `tau>=0`）。这两条性质使
Dijkstra 式标号设定在“允许等待”模型下对任意非 FIFO 弧仍然精确：松弛算子
单调且扩张， popping 最小标号即最终最优。禁止等待（`allow_wait=false` 或
某顶点 `wait_ok=0` 且其出弧含非 FIFO 段）时退化为原始非单调算子，
标号设定不再成立；此时 `Router` 自动切换到精确的 FIFO 队列
label-correcting 后备搜索 `run_exact_lc`（用于小规模/混合等待场景）。

### 2. 精确出发查询

- 优先级队列：64 位 radix heap，键为非负 double 的 IEEE 位模式（与数值
  序一致），惰性删除 + 每节点 epoch 标号。
- 目标导向 A*：`f(v)=dist[v]+h(v)`，`h=max(ALT_K, 坐标欧氏/V)`。
  ALT 用地标静态最小-τ 距离的三角不等式项；坐标启发式的 `V` 由
  `finalize` 从 `max arc_len/tau_knot` 推导（并乘 `1+1e-12` 保守因子），
  对任意带坐标数据都可采纳且与有效边代价一致，因此早停（目标首次有效
  弹出）返回最优。
- 启发式值按 `(query epoch, node)` 缓存，每触及节点只计算一次。
- 路径重建保存每跳实际出发时刻 `pred_dep` 与弧 id，据此得到各节点等待。

### 3. 出发区间最优

- 小图（`n<=64`）或显式 `use_pl_solver=true`：`run_window_pl` 把每个节点
  的“源出发时刻 x → 最早到达 F_v(x)”表示为精确 PL 函数，做 PL 复合
  （插入所有弧折点与包络内交叉结点的原像）与逐点下界合并（含交叉根），
  规范化共线结点，FIFO 传播至不动点，最后在 `F_dst(x)-x` 的折点上扫描
  全局最小；再用标量引擎在 `x*` 生成规范路径。
- 大图默认 `run_window_fast`：端点/中点多种子策略迭代——标量 A* 给出当前
  出发时刻的全局最优路径，随后对该固定路径做精确 PL 复合求其区间最优
  出发，再在新时刻重路由，有界次数后取最优标量结果。所有候选都由精确
  标量引擎复核并可 `verify_route` 重放。该快速路径在 24 个中等随机图
  （n=70..160）×2 查询上与完整 PL 求解器一致（容差 1e-6）。

### 4. 独立复核

`verify_route` 不信任任何缓存值：沿返回弧链用原始折点函数重新插值
`tau(depart)`、重算到达、比对存储的 `arrive`/`travel`、等待一致性、
端点衔接与 `duration`。全规模 4000 查询最坏链路误差约 `1.46e-11`；
与独立朴素参照（`naive_batch`，O(K) 候选扫描 + `std::priority_queue`）
在 2577 个精确查询上的最大到达差约 `4.37e-11`（时间量级约 2000 s，
即数个 ulp）。

## 数值精度

本平台 arm64 macOS 的 `long double` 与 `double` 同为 binary64，因此全程
使用 double + `std::fma` 插值与保守比较；关键结果以 `%.17g` 序列化。
在任务数据量级下与独立参照的偏差为几个 ulp（~1e-11 量级）。

## 复杂度

设查询触及 S 个节点、R 次松弛、弧均折点数 K̄：

- 单次精确查询约 `O(R·log K̄ + S·K·L_landmark)`（启发式缓存后每节点一次），
  radix heap 摊销 `O(R·log 64)`。
- 建索引：`finalize` O(P)；ALT 为 `2K` 次静态 Dijkstra，
  `O(K·(m+n) log n)`（基准 K=8、250k/700k 约 0.6–1.0 s，不计入查询批
  耗时）。
- 内存 O(n + m + P + K n)。

## 错误模型

`StatusCode`：`Ok / InvalidArgument / BadVertex / BadBreakpoints /
NegativeTravelTime / MalformedNetwork / Unreachable / IoError /
InternalError`。查询级错误写入 `RouteResult.status/error`，批处理不中断；
加载级错误通过 `Error` 返回。CLI 对 `check` 的复核失败返回非零退出码。
