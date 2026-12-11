# GSEIGS

纯 C++20、零第三方依赖的稀疏广义特征值库。求解

```text
A x = lambda B x
```

其中 `A`、`B` 为双精度 CSR 稀疏矩阵，`B` 可以为半正定奇异矩阵。库返回指定数量的复特征值及归一化左右特征向量。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

可选目标：

- `gseigs_cli`：读取两个 Matrix Market 文件并输出谱。
- `-DGSEIGS_BUILD_BENCH=ON`：构建 `gseigs_benchmark`。

## 公共接口

```cpp
#include <gseigs/gseigs.hpp>

gseigs::SparseMatrix A = /* CSR */;
gseigs::SparseMatrix B = /* CSR */;

gseigs::Options options;
options.num_eigenvalues = 64;
options.target = gseigs::Target::largest_magnitude;
options.shift = {0.0, 0.0};
options.tolerance = 1.0e-11;
options.compute_left = true;

gseigs::EigenResult result = gseigs::solve(A, B, options);
if (!result.ok()) {
  // result.status 与 result.message 描述失败原因。
}
```

便捷入口：

```cpp
auto nearest = gseigs::solve(A, B, {4.2, 0.4}, 64,
                             gseigs::Target::nearest_shift);
```

构造 CSR 时可用 `gseigs::make_sparse_matrix(rows, cols, triplets, out)`；重复三元组会被求和，显式零会被删除。

## 语义

- `Target::largest_magnitude`：返回有限特征值中 `|lambda|` 最大的特征对；由奇异 `B` 引起的无穷远谱被排除。
- `Target::nearest_shift`：返回有限特征值中最接近 `shift` 的特征对。
- 右特征向量满足 `||x||_2 = 1`，左特征向量满足 `||y||_2 = 1`，并按最大分量相位归一化。
- 广义相对残差定义为

```text
||A x - lambda B x||_2 / (||A x||_2 + |lambda| ||B x||_2)
```

  左残差同理，使用 `A^H`、`B^H` 和 `conj(lambda)`。
- `EigenResult::info` 给出重启次数、线性求解次数、投影维数和实测最大残差。

## 错误状态

以下情况返回 `Status`，不会越界访问或抛出异常：

- 非方阵、`A`/`B` 维度不一致、零维矩阵；
- `num_eigenvalues == 0` 或大于矩阵阶数；
- CSR 的 `row_ptr`/`col_ind` 非法；
- 矩阵项、目标移位或容差为 `NaN`/`Inf`；
- 移位矩阵数值奇异、分解失败、内存不足或迭代未达容差。

## 数值方法

- RCM 结构排序、静态主元匹配与行列均衡，构造稀疏 LU；实频移使用实数分解，复频移使用复数分解。
- `B` 非奇异时，最大模问题在 `B^{-1} A` 上做块 Krylov；接近指定移位时在 `(A - shift B)^{-1} B` 上做移位反演。
- 重启采用厚重启，并注入 Ritz 残差方向；投影小问题用复 Hessenberg QR 与逆迭代求解。
- 左右向量分别由投影左右 Ritz 向量映射回原空间，最终以广义残差而非简化指标收敛。
- 实矩阵、实频移路径保持实数基向量，避免不必要的复数内存开销。

## 命令行

```bash
./build/gseigs_cli A.mtx B.mtx --nev 64 --nearest --shift 4.2 0.4 --tol 1e-11
```

`A.mtx`、`B.mtx` 使用 Matrix Market `coordinate real general/symmetric` 格式。
