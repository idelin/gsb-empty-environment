# sparse_ba：零依赖稀疏鲁棒非线性最小二乘库

`sparse_ba` 是面向 C++20 的块稀疏 Levenberg–Marquardt 求解器。它针对
大规模位姿/路标联合优化、稀疏重投影残差和强离群观测设计，不依赖 Eigen、
Ceres、SuiteSparse 或任何第三方库。库只使用 C++ 标准库，可由 CMake 直接
链接。

## 主要能力

- 参数按连续块组织，残差按稀疏块组织；每个残差块通过解析回调给出残差和
  行主序局部 Jacobian，块间耦合自动组装。
- 支持 `None`、`Huber`、`Cauchy`、`Tukey` 和 `PseudoHuber` 鲁棒核。
- 采用块状最小度排序、精确符号填充和稀疏块 Cholesky；填充超过内存预算时
  自动切换到矩阵无关的对称块 Gauss-Seidel 预条件共轭梯度。
- 逐变量对角缩放，处理跨数量级参数和弱纹理病态子块。
- 阻尼 LM、预测下降比控制、回溯线搜索和严格一阶最优性终止。
- 对非法维度、错误初值长度、越界块号、回调失败、非有限残差/Jacobian 安全
  停止并返回状态码。
- 未观测参数块、零残差完美初值、全离群观测块和局部秩亏子块均有明确处理。

## 目标函数

对第 `b` 个残差块令 `s_b = ||r_b||²`，目标函数为

```text
F(x) = 0.5 * sum_b rho(s_b)
```

其中 `rho` 是所选鲁棒核。`Huber` 和 `Tukey` 的阈值作用于残差范数：
`||r|| <= threshold` 时进入二次区。`Cauchy`/`PseudoHuber` 使用
`threshold²` 作为平方残差尺度。默认核为 `Huber`，默认阈值为 `1.0`。

输出的 `gradient_inf_norm` 是 `max_i |dF/dx_i|`。终止判定还使用按
`sqrt(diag(JᵀJ))` 缩放后的梯度，以适配不同物理量纲；缩放梯度保存在
`Result::relative_gradient_norm`。

## 快速使用

```cpp
#include <sparse_ba/sparse_ba.hpp>

sparse_ba::Problem problem;
problem.parameter_block_sizes = {6, 6, 3};  // 参数块 0、1、2

sparse_ba::ResidualBlock block;
block.residual_dimension = 2;
block.parameter_blocks = {0, 2};            // 本残差依赖的块
block.evaluate = [](std::span<const double> x,
                    std::span<double> residual,
                    std::span<double> jacobian) {
    // x 是完整全局参数向量；residual 长度 2。
    // jacobian 是 2 x (6+3) 行主序局部 Jacobian：
    // 列顺序为 parameter_blocks 中块尺寸的串联顺序。
    residual[0] = /* ... */;
    jacobian[0] = /* ... */;
    return true;
};
problem.residual_blocks.push_back(std::move(block));

sparse_ba::Options options;
options.robust_kernel = sparse_ba::RobustKernel::Huber;
options.robust_threshold = 1.0;

std::vector<double> initial = /* ... */;
sparse_ba::Result result = sparse_ba::optimize(problem, initial, options);

if (result.converged()) {
    // result.parameters, result.objective, result.gradient_inf_norm
}
```

也可以把残差和 Jacobian 拆成两个回调：

```cpp
block.residual = [](std::span<const double> x, std::span<double> r) { /*...*/ };
block.jacobian = [](std::span<const double> x, std::span<double> J) { /*...*/ };
```

回调可返回 `bool`（`false` 表示失败）或返回 `void`；参数既可用
`std::span`，也可用裸指针。回调抛出的异常不捕获，库只保证对失败返回值和
非有限数值的安全中止。

## 状态码

| 值 | `StatusCode` | 含义 |
|---:|---|---|
| 0 | `Success` | 满足一阶最优性目标 |
| 1 | `MaxIterations` | 达到迭代上限 |
| 2 | `InvalidArgument` | 维度/块号/初值/选项非法 |
| 3 | `NonFiniteEvaluation` | 回调失败或产生非有限值 |
| 4 | `NumericalFailure` | 线性系统、排序或内存失败 |
| 5 | `Stalled` | 无法继续下降但尚未达到一阶目标 |

`Result` 还包含 `parameters`、`objective`、`gradient_inf_norm`、
`relative_gradient_norm`、`iterations` 和 `accepted_steps`。

## 构建与链接

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CMake 目标为 `sparse_ba::sparse_ba`，另提供 `robust_optimizer`、`sba` 和
`numerical_optimizer` 别名。头文件可直接包含：

```cpp
#include <sparse_ba/sparse_ba.hpp>
// 或 #include <sparse_ba/optimizer.hpp>
// 或 #include <optimizer.hpp>
```

安装后可通过 `find_package(sparse_ba CONFIG REQUIRED)` 使用。

## 稀疏求解与内存

默认工作内存预算由 `Options::max_solver_memory_bytes` 控制，默认 300 MiB。
库先尝试块状精确 Cholesky；如果在符号消元阶段预计填充或内存超限，就立即
停止排序并改用 PCG。PCG 使用对称块 Gauss-Seidel 预条件，并且始终使用
逐变量对角缩放。
`allow_iterative_fallback=false` 时，超限会返回 `NumericalFailure` 而不是
切换算法。

为保持峰值内存，因子存储、符号图和 PCG 工作向量都按规模一次性估计；
`std::bad_alloc` 会被转换成 `NumericalFailure`。

## 验证

自带测试覆盖：

- 完美零残差初值（零迭代成功）；
- 秩亏系统和未观测参数块；
- 多个数量级差异的参数尺度；
- Huber、Tukey、全离群观测；
- 非法维度、错误初值长度、非有限回调；
- 标量块和混合尺寸块的随机稀疏线性系统；
- 强制 PCG 回退路径。

`benchmarks/large_sparse.cpp` 可构建 30,000 个参数、100,000 个残差块的
稀疏问题：

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release \
  -DSBA_BUILD_TESTS=OFF -DSBA_BUILD_EXAMPLES=OFF \
  -DSBA_BUILD_BENCHMARKS=ON
cmake --build build-bench -j
./build-bench/sparse_ba_benchmark        # 随机稀疏图，PCG 回退
./build-bench/sparse_ba_benchmark banded # 带状图，精确块 Cholesky
```

在交付验证机器上，随机图案例单核耗时约 0.9 秒、峰值 RSS 约 114 MiB；带状
案例约 0.09 秒、峰值 RSS 约 72 MiB。实际数值取决于编译器、CPU 和回调成本。

