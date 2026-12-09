# GSB 流式加权高阶矩模块

纯标准库 C++17 header-only 模块，提供加权均值、方差、标准差、偏度和超额峰度的
流式增量更新、批量更新、任意二叉树状态合并与文本状态序列化。

核心头文件：`include/gsb/weighted_moments.hpp`。
顶层兼容入口：`include/weighted_moments.hpp`。

## 快速使用

```cpp
#include "gsb/weighted_moments.hpp"

gsb::WeightedMoments moments;

moments.update(1.5, /*weight=*/2.0);

const double values[] = {1.0, 2.0, 3.0};
const double weights[] = {1.0, 1.0, 1.0};
moments.update_batch(values, weights, 3);

const gsb::MomentSnapshot snapshot = moments.snapshot();
// snapshot.mean, snapshot.variance, snapshot.standard_deviation,
// snapshot.skewness, snapshot.excess_kurtosis

gsb::WeightedMoments shard_a;
gsb::WeightedMoments shard_b;
shard_a.update(1.0, 1.0);
shard_b.update(2.0, 1.0);
shard_a.merge(shard_b);  // 可按任意分片/二叉树重复合并

const std::string state = shard_a.serialize();
auto restored = gsb::WeightedMoments::deserialize(state);
```

批量接口也支持只传观测值的等权重载，以及任意迭代器区间：

```cpp
moments.update_batch(values, values_count);
moments.update_range(values.begin(), values.end(), weights.begin());
```

## 统计定义

模块使用加权总体中心矩：

- `W = Σ wᵢ`
- `μ = Σ wᵢxᵢ / W`
- `M₂ = Σ wᵢ(xᵢ-μ)²`
- `M₃ = Σ wᵢ(xᵢ-μ)³`
- `M₄ = Σ wᵢ(xᵢ-μ)⁴`

输出：

- `variance = M₂ / W`
- `standard_deviation = sqrt(variance)`
- `skewness = (M₃ / W) / variance^(3/2)`
- `excess_kurtosis = (M₄ / W) / variance² - 3`

## 数值与稳定性设计

- 使用加权 Welford 递推维护中心矩，不以绝对原点计算 `Σxᵏ`，因此十亿级常量
  平移不会导致高阶矩抵消或方差变负。
- 合并使用完整的加权中心矩并行公式；每个分片只保存 O(1) 摘要，合并结果与
  分片切分和二叉拓扑无关。
- 普通量级走纯 `double` 热路径，并对矩累加器使用 Kahan 补偿求和。
- 当观测值或权重超出 `[1e-50, 1e50]` 时，自动提升到指数-尾数缩放路径。
  该路径用 `mantissa * 2^exponent` 表示权重和各阶矩，避免 `x⁴`、
  `w·x⁴` 等中间量溢出，也避免极小尺度的平方和直接下溢。
- 所有状态固定大小，不保存样本数组；当前平台 `sizeof(WeightedMoments)` 为
  256 字节，且不随记录数增长。
- 所有更新与合并均为 `noexcept`。零权重计数并跳过；负权重和非有限数值
  计数并拒绝；全部相等或只有一个有效点时返回 `MomentStatus::Degenerate`，
  方差、标准差、偏度和超额峰度确定性地为零。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/weighted_moments_bench 10000000 single
./build/weighted_moments_bench 10000000 batch
```

本机 Apple Silicon + Apple Clang 21 `-O3` 的参考结果：一千万条加权记录的
单条更新路径约 `0.15s`，批量路径（含分块数据生成）约 `0.22s`。

额外随机压力程序可手动编译：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude \
  benchmark/numeric_stress.cpp -o numeric_stress
./numeric_stress
```

## 文件

- `include/gsb/weighted_moments.hpp`：核心实现与公开 API。
- `tests/weighted_moments_test.cpp`：基准公式、平移、缩放、置换、任意树合并、
  极端指数、异常输入、序列化和批量 API 回归测试。
- `benchmark/throughput.cpp`：千万级吞吐基准。
- `benchmark/numeric_stress.cpp`：多随机种子误差压力程序。

模块只依赖 C++17 标准库；测试和基准也不需要第三方依赖。
