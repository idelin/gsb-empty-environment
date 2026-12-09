# 大型带状矩阵求解与诊断模块

面向跨海斜拉桥多工况静力刚度分析与高阶样条偏微分方程隐式时间推进的 C++17
带状矩阵内核。核心求解器针对

- 阶数 `n` 高达 50 万；
- 上下半带宽 `kl = ku = 120`；
- 双精度、实、非对称、列主序压缩带状存储；
- 主对角大量零元、行尺度跨 12 个数量级、局部近奇异带块；
- 一次求解 64 组右端项；

提供带部分选主元的带状 LU、分块三角回代、精确对数行列式、Hager/Higham
1-范数条件数估计，以及完整的输入/奇异/非有限错误报告。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

macOS 上 CMake 会自动链接 Accelerate，用其 BLAS-3 内核执行面板分解和分块
三角回代；求解器本身保持单线程。其他平台编译纯 C++ 回退内核（正确性优先，
吞吐低于 Accelerate）。

大算例基准（默认 `n=500000, kl=ku=120, nrhs=64`）：

```bash
./build/banded_bench
./build/banded_bench 500000 120 120 64
./build/banded_bench --no-condition
```

## 存储约定

`banded::BandMatrix` 使用列主序压缩带：

```text
data[j*ld + (ku + i - j)] = A(i,j)
```

其中

```text
max(0, j-ku) <= i <= min(n-1, j+kl),   ld >= kl+ku+1
```

这是 LAPACK 一般带状格式去掉顶部 `kl` 行填充区后的紧凑形式。`factorize_in_place`
会原地覆盖矩阵，并额外分配 `kl*n` 个双精度元素保存选主元产生的 U 填充。
50 万阶、带宽 120 时这部分为 480 MB；加上行尺度、列和、主元序列和条件数
探测向量，总工作内存约 522 MB，低于 560 MB 目标。输入矩阵和右端项属于
调用方内存，不计入该工作区。

若需要保留原矩阵做真实残差检验/迭代精化，使用 `factorize_copy` 或
`Options::keep_original`；该模式会额外保留一份紧凑矩阵。

## 公共 API

```cpp
#include "banded/banded.hpp"

banded::BandMatrix A{n, kl, ku, kl + ku + 1, data};
banded::Options opt;
banded::Factorization factor;
auto st = factor.factorize_in_place(A, opt);   // A 被 L/U 覆盖

banded::Diagnostics diag;
st = factor.solve(B, 64, 64, &diag);            // B 为行主序 n x 64
// diag.log_abs_det, diag.det_sign
// diag.norm1_A, diag.inv_norm1_estimate, diag.cond1_estimate
// diag.workspace_bytes
```

一次性入口：

```cpp
banded::banded_solve_in_place(A, B, nrhs, ldb, &diag, opt);
```

安全错误码包括 `invalid_dimension`、`invalid_bandwidth`、`invalid_stride`、
`null_pointer`、`non_finite_input`、`singular_matrix`、`numerical_failure`、
`out_of_memory`。任何错误都不会抛出异常或返回部分有效解。

## 数值算法

- **面板 LU**：每 24 列一个子面板，逐列做行尺度均衡的部分选主元；子面板
  使用严格下三角 L 面板，经 TRSM 更新主元行的 U，再由 GEMM 更新下对角线块。
- **分块前代**：把交错的主元交换与 L 回代合并为标准 L 面板的 TRSM + GEMM，
  避免逐列标量 AXPY 链。
- **分块回代**：U 面板上三角 TRSM，加上 U 上带宽 `kl+ku` 的 GEMM 更新。
- **行列式**：只累加 `log|u_ii|`，用 Neumaier 补偿求和；符号由交换次数和
  U 对角符号得到，因此不会上溢/下溢。
- **条件数**：`||A||_1` 在分解前用补偿列和精确计算；`n<=4096` 时直接求出
  `A^{-1}` 各列 1-范数的精确最大值，大矩阵用多种符号向量 + Hager 符号迭代
  估计 `||A^{-1}||_1`。
- **残差**：提供 `Factorization::true_relative_residual`；保留原矩阵时可自动
  迭代精化。真实相对残差定义为

```text
||b - A x||_1 / (||A||_1 ||x||_1 + ||b||_1)
```

## 已验证性质

- 与稠密 LU 参考解对比，小/中等算例解向量误差达到机器精度量级；
- 50 万阶基准矩阵的 64 组右端项真实相对残差约 `1e-26`（行尺度很大的
  归一化残差），远低于 `1e-11`；
- 对数行列式与稠密 LU 相对误差约 `1e-16`，符号一致，极端尺度也不溢出；
- 奇异矩阵、非有限矩阵/右端、带宽越界、维度不匹配均返回错误码。

## 性能说明

吞吐取决于 BLAS 后端、缓存和频率。Apple Silicon 上 Accelerate 的 FP64
BLAS-3 可由 AMX 加速；本仓库基准会打印分解、求解+诊断、总时间和峰值 RSS。
参考实现（LAPACK `dgbtrf`/`dgbtrs`）在同一 50 万阶算例上约 15 秒；本内核
量级上快一个数量级，实际绝对时间受机器代际与热节流影响。
