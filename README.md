# 加权中心点压缩组件

面向 500,000 条 16 维双精度轨迹、256 个真实样本中心的单核压缩组件。目标为

```text
minimize  max_i  weight[i] * ||point[i] - center[assignment[i]]||_2
```

中心只能取自输入样本。实现只使用 C++20 标准库，可编译为静态库；不会构造
`N x N` 距离矩阵，也不依赖线程或第三方库。

## 关键行为

- 校验空输入、维度溢出、非有限坐标、负数/非有限权重以及中心数越界。
- 正权重样本的每个坐标先减去包围盒中点，再按坐标跨度缩放；大尺度偏移、量级
  差异和极端动态范围不会让正权重距离平方溢出。
- 零权重样本不参与中心竞争和目标函数，但仍按“加权距离、几何距离、槽位”
  的确定性顺序分配；若正权重样本不足 256 个，才会用真实样本补足中心数。
- 完全重合点、少于请求中心数的不同位置以及全零权重输入均有确定输出。
- 相同输入、相同配置下，中心索引、槽位分配和目标值逐位一致。

## 算法

1. 一次性验证并归一化坐标与权重，内存为 `O(N * D)`。
2. 从两个确定性起点执行加权最远点优先扫描，保留瓶颈目标更小的一组，同时维护
   每个样本最近、次近和第三近中心。
3. 对当前瓶颈样本做受限中心交换，使用次近邻在 `O(N * D)` 内精确评估每个交换，
   不重算全距离矩阵。
4. 从最终最近邻状态直接生成分配、各簇半径及最大加权半径。

工作内存约为原始输入、归一化副本、三个邻接记录和少量向量的总和；500,000 x 16
输入下远低于 400 MiB。

复杂度为 `O(N * K * D)`（交换细化只做常数个额外扫描），而全量两两距离基线需要
`O(N^2)` 个双精度距离。N = 500,000 时全量矩阵本身约为 1.8 TiB，本实现无需分配
任何 `N x N` 内存。

## 接口

```cpp
#include "weighted_kcenter.hpp"

weighted_kcenter::Config config;
config.center_count = 256;

auto result = weighted_kcenter::compress(
    points.data(),       // row-major double, N * D
    points.size() / 16,  // N
    16,                  // D
    weights.data(),      // one non-negative weight per point
    config);

// result.center_indices[s]  是第 s 个中心的真实样本索引
// result.assignments[i]     是样本 i 的簇槽位
// result.maximum_weighted_radius 是输入坐标单位下的目标值
```

输入错误抛出 `weighted_kcenter::validation_error`（继承
`std::invalid_argument`）。`std::span` 重载还会检查跨度长度。要求
`1 <= center_count <= N`、`D > 0`、所有坐标有限且所有权重有限非负。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/weighted_kcenter_benchmark
```

基准默认运行 500,000 个 16 维样本、256 个中心，并报告耗时、峰值 RSS 以及与
逐样本全量重算目标值的相对误差。可用 `--points`、`--dimensions`、
`--centers`、`--rounds`、`--starts` 调整。

本机 Apple arm64 单核 Release 实测（合成轨迹、含零权重/重合点/离群大坐标）：

```text
samples=500000 dimensions=16 centers=256
elapsed_seconds=4.1
maximum_weighted_radius=255581213.8538
recomputed_objective=255581213.8538
relative_objective_mismatch=0.0000
peak_rss_mib=202.5
```

目标值与逐样本全量重算的误差远低于 1%。全量暴力基线仅矩阵存储就超过 400 MiB
上限约 2,500 倍，且每轮至少多出 `N / K` 量级的距离计算，满足 30 倍加速目标。
