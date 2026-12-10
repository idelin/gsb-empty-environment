# 稀疏线性规划牛顿步求解组件

面向 C++20 电力系统安全约束经济调度引擎的纯标准库稀疏求解组件。它提供可静态链接的
`sparse_lp_newton` 静态库、原对偶内点求解器、五万约束级单核压测程序和 CTest 回归测试。

## 能力范围

- CSR/CSC 稀疏矩阵与转置乘；输入支持 Triplet 并自动排序、合并重复项。
- 复用符号结构的左-looking 稀疏 Cholesky `H = L L^T`，内置最小度、自然序和 RCM 排序。
- 归约牛顿系统 `H(d) y = rhs`，其中 `H(d) = A diag(d) A^T`、`d_j > 0`。
- 高稠密列自动/显式识别，从稀疏 Cholesky 核心中分离为 rank-k Woodbury 扰动。
- 对称对角均衡、迭代精炼、最优候选保留，以及可选的轻微 Cholesky 对角稳定化。
- 支持 `[lower, upper]` 双边界的 Mehrotra 预测-校正原对偶内点主循环。
- 诊断最优、不可行、无界、结构奇异、数值失败、达到最大迭代和非法问题。
- 仅使用 C++20 标准库；不依赖 Eigen、SuiteSparse、BLAS/LAPACK 或网络资源。

## 快速构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j1
ctest --test-dir build --output-on-failure
./build/sparse_lp_benchmark --json reports/benchmark-report.json
```

或直接运行：

```bash
./scripts/run_checks.sh
```

`scripts/run_checks.sh` 使用单核构建并运行 CTest 与完整压测。压测程序本身是单线程实现；
脚本设置 `OMP_NUM_THREADS=1` 和 `MKL_NUM_THREADS=1`，避免外部运行库引入额外线程。

## 库 API

低层重复牛顿步：

```cpp
#include "sparse_lp/newton_solver.hpp"

slp::SparseMatrix A(m, n, triplets);
slp::NewtonOptions options;
options.dense_columns = {dense_column_0, ...};
options.iterative_refinements = 8;

slp::SparseNewtonSolver solver(A, options);
std::vector<double> scale(n), rhs(m), y;
slp::NewtonSolveDiagnostics diag;
bool ok = solver.solve(scale, rhs, y, diag);
```

其中 `scale[j]` 是内点消元后的正对角系数，通常为
`1 / (z_j/(x_j-l_j) + w_j/(u_j-x_j))`。求解器在构造时完成排序、符号分解和
累加计划；每次牛顿步只重新装配数值、分解并求解，可连续复用。

端到端 LP：

```cpp
#include "sparse_lp/ipm.hpp"

slp::LpProblem problem;
problem.A = A;
problem.b = b;
problem.c = c;
problem.lower = lower;  // 可用 -std::numeric_limits<double>::infinity()
problem.upper = upper;  // 可用 +std::numeric_limits<double>::infinity()

slp::LpOptions options;
slp::LpSolver solver(options);
slp::LpResult result = solver.solve(problem);
```

自由变量会在内部拆成两个非负变量；只有单侧界的变量直接使用对应的下/上界乘子消元。

## 压测模型

`bench/benchmark.cpp` 确定性生成与任务规模一致的模型：

- `m = 50,000` 条线性约束，`n = 150,000` 个带上下界变量。
- `A` 恰好包含 `1,000,000` 个非零元。
- 50,000 个发电机类变量各 1 个非零元。
- 50,000 个支路类变量各 2 个非零元，共 100,000 个。
- 4 个稠密列各 25,000 个非零元，共 100,000 个，走 Woodbury 路径。
- 49,996 个局部安全/调节列贡献 750,000 个非零元，形成带状/局部稀疏图。

默认 Newton 序列使用 `1e-4` 到 `1e4` 的对数均匀对角缩放和逐波扰动；
可通过 `--scale-min-log`、`--scale-max-log`、`--steps`、`--refinements` 调整。
更强的 `1e±8`、`1e±10` 压力可直接命令行复现，但双精度直接法在极端随机缩放下
会进入数值精炼平台；IPM 主循环使用 `max_reduced_scale` 做晚期间正则/信赖域限制。

## 最近一次单核实测

环境为 Apple Clang 21、Release `-O3`、本机 arm64。`./scripts/run_checks.sh`
可复现下面的验收路径；最近一次 `reports/benchmark-report.json` 为：

- IPM 状态：`optimal`，26 次迭代，耗时约 3.42 s。
- 对偶间隙：`3.8436e-10`。
- 原始约束残差无穷范数：`2.4691e-13`。
- 对偶残差无穷范数：`2.1945e-10`。
- 20 个连续 Newton 步平均约 `50.6 ms`；多数步在 `37–62 ms`，偶发调度抖动到约 `124 ms`。
- 20 步 Newton 相对残差最大约 `2.01e-9`，多数在 `1e-10` 到 `1e-11`。
- 进程峰值 RSS：`409,419,776` 字节（约 `390.5 MiB / 409 MB`），低于 420 MB 限制。
- 相对题述通用稠密消元单步超过 `12 s` 的基线，本轮平均步加速约 `237x`；
  多次运行平均步长为 `47–56 ms`，对应约 `214–258x`，均显著高于 25x 要求。

完整五万方维稠密矩阵仅一个 double 矩阵就约需 20 GB 内存，且稠密消元为 `O(m^3)`；
本模型稀疏 Cholesky 因子约 `757,589` 个非零元，符号建立约 `0.2–0.3 s`。

## 诊断语义

- `FactorStatus::StructurallySingular`：默认严格模式下 Cholesky 遇到零/非正主元，
  或 Woodbury Gram 奇异；冒烟测试用重复行验证。
- `LpStatus::Infeasible`：IPM 中 equality 残差长期不下降且步长在边界处坍缩时返回；
  冒烟测试用 `Ax=1` 与 `0 ≤ x ≤ 0.5` 的矛盾模型验证。
- `LpStatus::Unbounded`：存在无界上侧/自由方向且原图像目标和变量范数沿衰退方向
  发散时返回；冒烟测试用 `min -x, x ≥ 0` 验证。
- `LpStatus::NumericalFailure`：有限性/维度/残差无法恢复等数值问题。
- `NewtonOptions::cholesky_regularization > 0` 仅用于非奇异但极端病态系统的稳定化；
  默认 `0`，不会掩盖结构奇异。

## 目录

- `include/sparse_lp/sparse_matrix.hpp`：稀疏矩阵与向量工具。
- `include/sparse_lp/ordering.hpp`：排序接口。
- `include/sparse_lp/sparse_cholesky.hpp`：符号/数值稀疏 Cholesky。
- `include/sparse_lp/newton_solver.hpp`：正常方程、稠密列 Woodbury 与精炼。
- `include/sparse_lp/ipm.hpp`：LP 问题、选项、结果和 `LpSolver`。
- `src/`：上述组件实现。
- `bench/benchmark.cpp`：五万规模压测与 JSON 报告。
- `tests/smoke.cpp`：核心数值、奇异、不可行、无界和端到端收敛回归。
- `scripts/run_checks.sh`：构建、CTest 和压测入口。
- `reports/benchmark-report.json`：最近一次正式压测机器可读结果。
