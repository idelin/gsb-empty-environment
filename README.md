# 在线加权回归统计库

一个可嵌入宿主进程的零依赖 C++17 头文件库，用于多租户算力成本归因中的
流式加权线性回归。它维护带截距模型

```
y = intercept + coefficients^T x + residual
```

所需的中心化加权充分统计量，支持单条更新、微批更新，以及任意树形拓扑的
状态合并。求解时输出斜率、截距、残差平方和（RSS）、残差方差与系数标准误。

## 集成

只需要包含 `include/online_regression.hpp`，无第三方依赖：

```cpp
#include "online_regression.hpp"

online_regression::RegressionStats stats(feature_count);

stats.update(features.data(), target, weight);       // 单条更新
stats.update_batch(x_row_major, y, rows, weights);   // 微批更新

online_regression::RegressionStats left(feature_count);
online_regression::RegressionStats right(feature_count);
// ... 节点本地更新 ...
left.merge(right);                                  // 分层/树形合并

const auto fit = left.fit();
if (fit.solved) {
    // fit.coefficients, fit.intercept, fit.rss
    // fit.residual_variance, fit.coefficient_standard_errors
}
```

CMake 可链接 `online_regression::online_regression`：

```cmake
add_subdirectory(path/to/library)
target_link_libraries(your_target PRIVATE
                      online_regression::online_regression)
```

构建与测试：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## 数值设计

- **高偏移稳定**：内部以首观测为锚点保存特征/响应的相对均值，中心化协方差
  使用加权 Welford 更新，避免十亿级绝对量进入二阶累计。
- **可交换合并**：分片状态只含 `W, N, origin, mean_offset, Sxx, Sxy, Syy`，
  合并使用 Chan/Welford 的加权偏移公式，因此分片顺序和树形拓扑不影响
  数学结果。
- **稳健求解**：对中心化 `Sxx` 做 Jacobi 缩放后用循环 Jacobi 特征分解求
  伪逆；缩放在正特征缩放下保持不变，因此不会因列量纲差异放大病态性。
- **最小范数**：秩亏或欠定时在原始特征坐标中求欧氏最小范数解，而不是在
  缩放坐标中给出依赖于列量纲的任意解。
- **非负 RSS**：以 `Syy - Sxy^T beta` 计算并经补偿求和，舍入导致的小负值
  被截断为 0。

## 不变性

记拟合结果为 `beta, a, rss, sigma2, se`：

| 变换 | 斜率 | 截距 | RSS / 残差方差 | 标准误 |
| --- | --- | --- | --- | --- |
| `y -> y + c` | 不变 | `a + c` | 不变 | 不变 |
| `x_j -> x_j + c` | 不变 | `a - beta_j*c` | 不变 | 不变 |
| `y -> c*y`, `c>0` | `c*beta` | `c*a` | `c^2*rss` | `c*se` |
| `x_j -> c*x_j`, `c>0` | `beta_j/c` | 不变 | 不变 | `se_j/c` |

这些关系由中心化统计与伪逆公式直接保证；测试同时覆盖十亿级平移、响应/
特征缩放、乱序更新和随机分片树合并。

## 状态与统计量

`FitStatus` 明确区分：

- `Ok`：满秩且数值条件正常。
- `IllConditioned`：满秩，但均衡化条件数超过阈值（默认 `1e7`）；仍返回解，
  并置 `ill_conditioned = true`。
- `RankDeficient`：有效秩小于特征数；返回最小范数解。
- `InsufficientSamples`：观测数不足以确定含截距模型；返回最小范数解。
- `NoData` / `InvalidState` / `SolverFailure`：明确的无数据、非法状态或
  求解失败状态。

秩亏和欠定时 `minimum_norm = true`。`condition_number` 是均衡化系统
`D^-1 Sxx D^-1` 的条件数，因而对任意正特征缩放保持一致；秩亏时为 `inf`。

标准误采用经典 WLS 约定：

```
sigma2 = rss / dof
Cov(beta) = sigma2 * Sxx^+
se_j = sqrt(Cov(beta)_jj)
```

默认 `dof = N - (rank + 1)`（`N` 为观测条数，`rank + 1` 含截距）。若业务
把权重解释为频数，可在 `SolverOptions` 中选择
`DegreesOfFreedomMode::EffectiveWeight`，此时 `dof = sum(weights) - rank - 1`。
最小范数解的标准误没有唯一经典定义，因此该状态下
`standard_errors_available = false`，对应标准误为 `NaN`。

## 复杂度

- 状态内存：`O(p^2)`，`p` 为特征维数。
- 单条更新：`O(p^2)`；两条状态合并：`O(p^2)`。
- 参数求解：`O(p^3)`，没有 `O(N)` 历史数据重放。

在当前开发机 Release 构建、`O2` 下，`100000 x 16` 单条更新约十余毫秒；
`100000 x 48` 约七十毫秒，满足十万级流式更新的百毫秒目标量级。
