# Pair-wise GSB 最近点对计算组件

纯 C++20 标准库实现的二维双精度点集最近点对引擎，面向单核百万点、大量精确重合、
退化轴对齐分布、极端坐标跨度以及一万次轴对齐矩形窗口查询。

## 交付内容

- `include/nearest_pair.hpp`：公共 API、结果类型、异常类型和可复用 `QueryContext`。
- `src/nearest_pair.cpp`：静态库 `nearest_pair` 的全部实现，仅依赖 C++ 标准库。
- `tests/test_nearest_pair.cpp`：校验、退化输入、随机暴力对照、矩形查询和 Top-K 测试。
- `tools/benchmark.cpp`：百万点/一万窗口混合压测、高精密暴力抽样校验、RSS 与加速比报告。
- `tools/query_perf.cpp`：均匀点集和固定候选规模的分层查询性能工具。

## 快速使用

```cpp
#include "nearest_pair.hpp"

using namespace nearest_pair;

std::vector<Point> points = {
    {0.0, 0.0}, {3.0, 4.0}, {10.0, 10.0}
};

Engine engine(points);

if (auto best = engine.nearest()) {
    // best->distance_sq 是 double 平方距离；
    // best->distance_sq_precise 保留 long double 计算值。
}

Rectangle window{0.0, 0.0, 5.0, 5.0};
QueryContext context;  // 一万次查询复用，避免重复分配
if (auto local_best = engine.nearest_in_rectangle(window, context)) {
    // local_best->first / second 是原始输入下标
}

std::vector<PairResult> top_pairs = engine.top_k(64);
```

也提供一次性便捷函数：`find_nearest`、`find_nearest_in_rectangle`、`find_top_k`，
以及测试/基准使用的 `brute_nearest`、`brute_nearest_in_rectangle`、`brute_top_k`。

## 正确性与健壮性

- 所有输入点在构造时检查 `std::isfinite(x)` 和 `std::isfinite(y)`；非有限坐标抛出
  `nearest_pair::InvalidInput`。
- 矩形边界必须全部有限且满足 `xmin <= xmax`、`ymin <= ymax`；非法窗口抛出
  `nearest_pair::InvalidRectangle`。边界为闭区间，零宽矩形合法。
- 距离比较使用保守浮点余量和溢出安全返回路径；极端值不会发生整数溢出或未定义行为。
  超出 double 可表示范围的平方距离以 `+infinity` 返回，算法不会崩溃。
- 精确重合坐标在排序后压缩为重复站点索引；窗口命中重复站点时直接返回距离 0 和确定的
  原始点对，避免在千万级重合点对上退化为平方枚举。
- 矩形查询先由紧凑 KD 树按 AABB 收集候选；小候选集使用连续内存暴力路径，较大候选集
  使用按 x 排序的扫描线、y 序位图和打包邻域检查。
- 全局 Top-K 使用 KD 节点对最佳优先搜索、AABB 下界剪枝和 K 个最优候选堆；相同距离按
  `(distance, first, second)` 确定性排序。

## 复杂度与内存

- 建索引主要为排序和 KD 树构建，约 `O(n log n)`；树和排序数组均为紧凑连续容器。
- 单次局部窗口查询包含 KD 范围遍历、候选排序和扫描线；典型局部窗口接近
  `O(k log k + visited nodes)`，其中 `k` 是窗内候选数。
- 全局最近对扫描在排序后为线性邻域检查；存在精确重复时直接得到零距离。
- Top-K 搜索由 K 个候选和节点对下界剪枝控制；小 K 下只需展开少量空间邻接节点。
- 百万点混合压测中引擎自身约 35 MiB，进程峰值 RSS 约 51 MiB，显著低于 400 MiB 限制。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

./build/nearest_pair_bench
./build/nearest_pair_query_perf 256 2000
```

本仓库在 Apple Silicon + AppleClang 21、C++20、`-O3` 环境验证。完整单元测试包含
122,153 项检查，并在 AddressSanitizer + UndefinedBehaviorSanitizer 下通过。

## 验收压测摘要

默认 `nearest_pair_bench` 生成 1,000,000 个混合退化点（35% 精确重复组、35% 局部簇、
20% 均匀点、10% 极端跨度点）和 10,000 个随机洗牌矩形窗口，`top_k=64`。一次实测：

- 建索引：约 0.49 s；10,000 次窗口查询：约 0.006 s。
- 126 个窗口与 long-double 暴力参照比对：最大绝对误差 `0`，无正确性失败。
- 同窗口朴素扫描基线样本加速约 650 倍；按样本均值投影的全量查询加速约 2500 倍。
- 峰值 RSS：约 51 MiB；验收阈值 35 倍、400 MiB、`1e-10` 误差均为 PASS。

压测程序会自行输出 `acceptance_query_speedup_35`、
`acceptance_memory_400mib` 和 `acceptance_accuracy_1e-10`；任一不满足时返回非零退出码。
