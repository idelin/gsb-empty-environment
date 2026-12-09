# TDR 输入/输出协议

`tdr` 是零第三方依赖的 C++17 模块，提供三种集成面：

1. C++ API：`#include "tdr/tdr.hpp"`，链接 `tdr_core`（见 `docs/API.md`）。
2. 稳定 C ABI：`#include "tdr/tdr_c.h"`，适合嵌入既有 C++ 宿主或 FFI。
3. 命令行：`tdr bench|gen|solve|check|selftest`，使用下面的文本/二进制协议。

所有时间均为 `double` 秒（网络时钟，单位由数据决定；基准生成器使用秒、
`horizon=86400`）。顶点 id 为 `[0, n)` 的 `uint32`。

## 1. 网络文本格式 `TDR-TEXT-1`

基于空白分隔的 token 流，`#` 到行尾为注释。记录顺序：

```text
TDR-TEXT-1
N <顶点数>
M <有向弧数>
P <折点总数，可选，仅用于预留容量>
WAITALL <0|1>                 # 所有顶点是否允许等待，默认 1
VERTEX_WAIT <v> <0|1>          # 可选，逐顶点覆盖
ARC <u> <v> <K>                # 弧 e：尾 u、头 v、K 个折点
<t_0> <tau_0>                  # K 行折点：出发时刻 t 与通行耗时 tau
...
<t_{K-1}> <tau_{K-1}>
ARC ...
```

约束（加载/`finalize` 时校验，违规返回结构化错误码）：

- 每个弧的折点时间严格递增（否则 `BadBreakpoints`）。
- 所有 `t`、`tau` 有限且 `tau >= 0`（否则 `NegativeTravelTime` /
  `MalformedNetwork`）。
- `u,v < N`；CSR 中每条弧恰好出现一次。
- 折点区间之外，`tau(t)` 钳制到最近端点值（因此到达函数
  `A_e(t)=t+tau_e(t)` 在域外斜率为 +1）。

示例（一条带“晚出发反早到达”的弧）：

```text
TDR-TEXT-1
N 2
M 1
ARC 0 1 3
0   1000
100 1000
200 1
```

在 `d=0` 到达尾点且允许等待时，引擎选择等待到 `t=200`，到达时刻 201、
等待 200、通行 1。

## 2. 二进制格式 `TDRBIN1`（版本 2，小端原生）

魔数 8 字节 `TDRBIN1\0`，随后：

| 字段 | 类型 | 说明 |
|---|---|---|
| version | u32 | = 2 |
| n | u32 | 顶点数 |
| m | u32 | 弧数 |
| P | u64 | 折点总数 |
| out_off | u32[n+1] | CSR 偏移 |
| out_arc | u32[m] | 按尾分组的弧 id |
| out_to | u32[m] | 每弧头顶点（按弧 id） |
| bp0 | u32[m] | 每弧折点在池中的起点 |
| bpk | u32[m] | 每弧折点数 |
| bp_t | f64[P] | 折点时刻池 |
| bp_tau | f64[P] | 折点通行耗时池 |
| wait_ok | u8[n] | 逐顶点等待标志 |

`tdr solve`/C ABI 按魔数自动识别文本与二进制。二进制加载后自动
`finalize`（构建后缀最小值、`arc_tau_min`、非 FIFO 标记等）。

## 3. 查询文本格式

每行一条（token 流，`#` 注释）：

```text
E <src> <dst> <departure>                 # 精确出发时刻
O <src> <dst> <lo> <hi>                   # 出发区间最优
```

`E`/`EXACT`、`O`/`OPTIMAL`/`WINDOW` 均可。非法区间（非有限或 `lo>hi`）、
越界顶点返回 `InvalidArgument`/`BadVertex`；不可达返回 `Unreachable`
（结果对象仍带 `status`，不会崩溃）。

## 4. CLI

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 内置规模基准（生成 250k/700k/约 8.5M 折点 + 4000 混合查询）
./build/tdr bench --full                 # 含朴素参照与交叉校验
./build/tdr bench --full --no-naive --no-check
./build/tdr bench --quick                # 25k/60k/300 快速自检
./build/tdr bench --full --radius 12 --local-frac 1.0   # 更宽的本地出行

# 生成网络与查询文件（--binary 写 TDRBIN1）
./build/tdr gen --n 250000 --m 700000 --q 4000 \
    --net net.tdr --queries queries.txt [--binary]

# 对文件跑批量查询，输出 JSON 数组到 stdout 或 --out
./build/tdr solve net.tdr queries.txt --out result.json [--verify] \
    [--landmarks 8] [--no-astar]
./build/tdr solve net.tdr - < queries.txt   # 查询从 stdin

./build/tdr check net.tdr queries.txt        # 批量求解并逐步独立复核
./build/tdr selftest                         # 内置手工用例
```

`bench` 输出机器可读行：

- `TDR_BENCH n=.. m=.. points=.. queries=.. exact=.. window=..`
- `TDR_TIMING generate_ms=.. finalize_ms=.. landmark_ms=.. batch_ms=..
  per_query_us=.. pure_dijkstra_batch_ms=.. naive_batch_ms=..`
- `TDR_PERF speedup_vs_naive=.. peak_rss_mib=.. max_astar_dijkstra_err=..
  max_naive_router_err=.. correctness=ok|FAIL`

计时口径：`batch_ms` 只包含 `Router::answer_batch` 的查询耗时（索引/生成/
落盘不计入），与任务“4000 组查询总耗时”口径一致；`landmark_ms` 等单独报告。

## 5. JSON 结果

`RouteResult::to_json()` 与 CLI 输出字段：

```json
{
  "status": "ok",
  "src": 0, "dst": 2, "type": "exact",
  "departure": 0.0, "arrival": 7.0, "duration": 7.0,
  "wait_total": 0.0, "travel_total": 7.0,
  "settled": 2, "relaxations": 1, "query_ms": 0.01,
  "waits": [0.0, 0.0],
  "path": [
    {"arc": 2, "from": 0, "to": 2, "depart": 0.0, "arrive": 7.0,
     "wait": 0.0, "travel": 7.0}
  ]
}
```

`type` 为 `exact` 或 `optimal_window`；窗口查询的 `departure` 是最优出发
时刻 `x*`，`duration = arrival - x*` 即最小总行程耗时。`waits[v]` 与顶点
序列 `[src,...,dst]` 对齐（末点为 0），`path[i].wait` 是在 `from` 节点的
等待，`path[i].depart = 该节点到达时刻 + wait`，且
`path[i].arrive = depart + tau_arc(depart)`，可逐步独立复核。

C ABI 的 `tdr_earliest` / `tdr_optimal` 直接回填标量并可选写入同一 JSON；
`tdr_batch_text_alloc` 接受查询文本并返回 malloc 的 JSON 数组（用
`tdr_free` 释放）。
