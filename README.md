# gsb-trend — 变步长流式趋势与在线变点统计（纯标准库 C++17）

面向算力集群功耗 / 延迟遥测的宿主侧模块：对不规则采样、突发重复时间戳、
超长静默间隔、纳秒级大基准时间戳的非平稳序列，连续输出局部窗口的
线性趋势斜率、截距、拟合优度与在线结构变点统计量。

- 单头文件、零第三方依赖：`include/gsb/stream_trend.hpp`，仅使用 C++17 标准库。
- 单调时间戳流式更新 `gsb::TrendStream`：每点 O(1)，内存 O(窗口长度)，与总流长无关。
- 乱序有限缓存 `gsb::OutOfOrderStream`：有界缓存、按 `(时间戳, 到达序号)` 确定性排序后归流。
- 分段状态归并 `gsb::SegmentSummary::mergedWith`：可跨进程 / 跨分片合并充分统计量。
- 高精度批处理参照 `gsb::batchFit` / `gsb::batchChangepoint` / `gsb::batchAnalyze`。

原始需求存档见 [`docs/REQUIREMENTS.md`](docs/REQUIREMENTS.md)。

## 需求对照与验证

| 硬约束 | 实现手段 | 自动化验证 |
| --- | --- | --- |
| 任意时间轴平移，斜率 / 变点相对误差 ≤ 1e-10 | 时间偏移一律先做 `int64/uint64` 精确整数差、再转浮点；锚点随窗口最旧样本移动；平移后整数偏移序列逐位相同 | `tests/test_stream_trend.cpp` `test_time_translation_invariance`、`test_large_dc_bias_and_tiny_trend`：多组平移（含 `1.7e18` ns 基准、负平移）最大误差 **0.0**（bit 级一致） |
| `y → a·y + b (a>0)`：斜率一次齐次、变点统计完全不变 | 观测矩在 `v = y - y_anchor` 中心化坐标累计（大直流不引发相消）；主变点量为归一化 SSE 增益 `G=(SSE0-SSEL-SSER)/SSE0`，缩放时 SSE 乘 `a²` 后约去 | `test_affine_observation_invariance`：8 组 `(a,b)`，斜率齐次相对误差 ≤ 6.6e-13，cp 绝对差 ≤ 9.5e-11；demo 中 cp 差 6e-12 |
| 流式增量与高精度批处理一致 | 双栈归并队列 + FMA 中心化公式；批处理使用扩展精度 / 局部锚点稳定算法 | `test_stream_matches_high_precision_batch`、`test_analytic_linear`、`test_long_stream_drift_and_rebuild`（2 万点）：斜率相对差 ≤ 5e-15（抽点） |
| 重复时间戳 / 零方差 / 非有限观测 / 非法参数 → 确定性退化，不崩溃 | 显式 `Status` 枚举与有限确定性载荷；时间零跨度、`Sxx≤0`、`Syy≤0`、`y_min==y_max` 全部分类处理；`NaN/±Inf` 拒绝并计数、保持上一有效状态；非法窗口返回 `InvalidParameter` | `test_degenerate_and_invalid_inputs` 等；ASan + UBSan 全绿 |
| 内存与流长无关；500 万点单核 ≤ 0.9 s | 窗口双栈有界；每点常数次归并；无随流长增长的结构 | `bench/bench_5m.cpp`：本机（Apple Silicon arm64，AppleClang 21，CMake Release `-O3`）500 万点 W=64 约 **0.61–0.63 s**（约 123–125 ns/点，8.0 M 点/s），基准内置 0.9 s 预算闸门 |

测试规模：`gsb_tests` 共 26,281 项断言，全部通过；`ctest` 约 0.13–0.3 s。

## 快速开始

```bash
# 构建测试、基准、示例（CMake >= 3.16）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 500 万点性能基准（默认 W=64，含 2 万次 O(W) 扫描计时）
./build/gsb_bench 5000000 64 20000

# 最小示例
./build/gsb_demo
```

不使用 CMake 时，单文件直接编译：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude \
  tests/test_stream_trend.cpp -o /tmp/gsb_tests && /tmp/gsb_tests
clang++ -std=c++17 -O3 -Iinclude bench/bench_5m.cpp -o /tmp/gsb_bench \
  && /tmp/gsb_bench
clang++ -std=c++17 -O2 -Iinclude examples/demo.cpp -o /tmp/gsb_demo \
  && /tmp/gsb_demo
```

CMake 选项：`GSB_BUILD_TESTS`、`GSB_BUILD_BENCH`、`GSB_BUILD_EXAMPLES`（默认均 ON）。
基准支持 `GSB_BENCH_LIMIT_SECONDS` 调整预算闸门；`GSB_BENCH_EXTRA=1` 追加 W=256 对照跑。

## API 概览

```cpp
#include "gsb/stream_trend.hpp"
using namespace gsb;

Config cfg;                 // window_points=64, min_segment_points=2,
cfg.window_points = 64;     // scan_on_update=false

TrendStream stream(cfg);    // 非法配置时 configValid()==false，不抛异常
for (const Point& p : telemetry) {
    TrendResult r = stream.update(p.t, p.y);   // t: int64 整数刻度（如 ns）
    // r.status / r.valid 描述当前状态；数值字段始终有限
    double slope     = r.slope;         // dy / 整数时间刻度
    double intercept = r.intercept;     // 锚点时间 r.anchor_timestamp 处的拟合值
    double r2        = r.r2;
    double cp        = r.changepoint;   // O(1) 固定中点两段归一化增益 [0,1]
    // r.changepoint_best / *_split 由 scanChangepoint() 或
    // Config::scan_on_update=true 填充（O(W) 稳定全分裂扫描）
}
TrendResult scanned = stream.scanChangepoint();

// 乱序有限缓存：满 cache_capacity 后按 (t, seq) 排序归流；flush 释放残余
OutOfOrderStream ooo(cfg, /*cache_capacity=*/256);
ooo.push(t, y);
ooo.flush();

// 分段状态归并：每个分片生成 Summary，再合并为整段统计
SegmentSummary s1 = SegmentSummary::fromPoints(chunk1.data(), chunk1.size());
SegmentSummary s2 = SegmentSummary::fromPoints(chunk2.data(), chunk2.size());
SegmentSummary all = s1.mergedWith(s2);   // 自动按整数锚点差重新居中
LineFit fit = all.fit();                  // slope/intercept/r2/sse...

// 高精度批处理参照
LineFit batchLine = batchFit(points);
SplitReport best  = batchChangepoint(points, /*min_segment=*/2);
TrendResult br    = batchAnalyze(points, cfg);
```

`TrendResult.status` 取值：`Ok`、`WarmingUp`、`InsufficientPoints`、
`DegenerateTime`（时间零跨度 / 时间矩退化）、`DegenerateFlat`（观测恒定）、
`InvalidParameter`、`InvalidObservation`（NaN/±Inf 被拒绝）、
`OutOfOrderTimestamp`（单调模式收到回退时间戳）、`NumericalRange`
（极端有限值触发缩放兜底）。被拒绝的观测计入
`invalid_observations` / `out_of_order_observations`，引擎保持上一有效窗口状态。

## 数学与数值设计

- **时间坐标**：窗口锚点为当前最旧样本时间 `t0`（`int64`）。每个点的时间偏移
  `x = t - t0` 用整数减法得到（有序路径走 `uint64` 差值，天然避免溢出 UB），
  之后才转 `double`。纳秒时间戳 `~1.7e18` 超过 `2^53`，先转 double 再相减会被
  量化到 256 的倍数；本模块从根上消除该问题。
- **观测坐标**：每个 `SegmentSummary` 同时保存 y 锚点（段首观测值），矩在
  `v = y - y_anchor` 上累计。相近 double 的减法满足 Sterbenz 精确性，
  因此叠加任意大直流偏置不会让中心化平方和发生灾难性相消。
- **回归**：由充分统计量 `Σx, Σx², Σv, Σv², Σxv, n` 经 FMA 计算中心化交叉积，
  `slope = Sxv/Sxx`；截距还原到时间锚点：
  `intercept = y_anchor + (mean_v - slope·mean_x)`。
- **变点统计量**：对窗口按中点（或扫描的任意分裂 `k`）分两段各自拟合直线，
  定义归一化增益
  `G = clamp((SSE_full - SSE_left - SSE_right) / SSE_full, 0, 1)`，
  并附带 Chow 型 `F` 统计量。`G` 是 SSE 的齐次比值，对 `y→a y+b` 严格不变；
  时间平移只改变坐标原点、不改变残差。零 SSE（全平 / 单一线性段）确定性输出 0。
- **滑动实现**：窗口由两个 `detail::MergeQueue`（双栈 + 前缀/后缀归并摘要）
  组成左右两半。每点入右半，溢出则把最旧点移到左半，左半溢出则淘汰全局最旧点；
  每个点均摊 O(1) 次栈转移与归并。归并只做“把较新段正向平移到较旧锚点”，
  没有矩减法、没有原点前移的相消 recenter，因此不存在随流长累积的漂移。
- **复杂度 / 内存**：`update` O(1)（常数次归并与拟合）；`scanChangepoint`
  为 O(W) 后缀归并扫描；内存 O(W)（`W = window_points`），与已处理总点数无关。
  `SegmentSummary` 为纯值类型，可序列化 / 跨线程传递（实例本身非线程安全，
  多线程请每线程一个实例或由宿主加锁）。

## 目录

- `include/gsb/stream_trend.hpp` — 全部模块实现（header-only，`#pragma once`）。
- `tests/test_stream_trend.cpp` — 无第三方框架的断言测试与不变量 / 健壮性 / 合并 / 乱序 / 性能一致性用例。
- `bench/bench_5m.cpp` — 500 万不规则点单核吞吐与 0.9 s 预算闸门。
- `examples/demo.cpp` — 端到端用法与三项不变量自检。
- `CMakeLists.txt` — `gsb_trend` INTERFACE 目标及 `gsb_tests` / `gsb_bench` / `gsb_demo`。
- `docs/REQUIREMENTS.md` — 原始任务书。

## 环境备注

上述性能数字来自当前交付环境（macOS arm64、Apple clang 21、CMake Release）。
基准数据为确定性生成（xorshift），包含 12% 重复时间戳、12% 1–5 ns 密集跨度、
68% 常规间隙与 8% 的 10–100 s 超长静默，并在 `1.7e18` ns 基准上累加趋势 / 正弦 /
噪声 / 周期跳变；不同 CPU / 编译选项下绝对值会变化，但 `update` 的复杂度与
内存上界不随流长改变。
