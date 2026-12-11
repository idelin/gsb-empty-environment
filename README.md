# 精确格基约减与近邻点引擎

零外部依赖的 C++20 数值格计算库。它面向多天线整周模糊度、格基密码分析和其他需要
大整数精确线性代数的场景，提供：

- 任意精度有符号整数 `lattice::BigInt` / `lattice::Integer`
- 精确整数 LLL 约减和幺模变换矩阵
- 精确 LLL 证书检查
- 基于约减基的批量 Babai 近邻平面求解
- 明确的秩亏、全零行、维度不匹配等错误返回

实现不依赖 Boost、GMP、MPFR 或其他第三方库。

## 构建与链接

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `lattice`，同时提供 `lattice::lattice` 和 `Lattice::lattice` 别名：

```cmake
add_subdirectory(path/to/lattice_engine)
target_link_libraries(my_app PRIVATE lattice::lattice)
```

公共头文件为 `include/lattice/lattice.hpp`；也提供转发头
`include/lattice.hpp` 和 `include/lattice.h`。

## 快速使用

```cpp
#include <lattice/lattice.hpp>

using lattice::BigInt;
using lattice::Matrix;
using lattice::Vector;

Matrix basis = {
    {BigInt("123456789012345678901234567890"), BigInt(17), BigInt(-3)},
    {BigInt(42), BigInt("987654321098765432109876543210"), BigInt(5)},
    {BigInt(-8), BigInt(11), BigInt("555555555555555555555")},
};

lattice::ReductionOptions options;
options.delta = 0.99L;

auto reduced = lattice::lll_reduce(basis, options);
if (!reduced) {
  // reduced.error.code / reduced.error.message
  return 1;
}

// reduced.transform * basis == reduced.basis, exactly.
// det(reduced.transform) is +/- 1.
const auto certificate =
    lattice::certify_lll(basis, reduced.basis, reduced.transform, 0.99L);
```

批量近邻点：

```cpp
std::vector<Vector> targets = { /* each target has the basis column count */ };
auto points = lattice::nearest_plane_batch(
    reduced.basis, targets, reduced.transform);
for (const auto& point : points) {
  if (!point) { /* point.error */ }
  // point.coefficients are coordinates in reduced.basis.
  // point.original_coefficients are coordinates in the original basis.
  // point.point, point.residual and point.distance_squared are exact integers.
}
```

## 接口与不变量

- `lll_reduce()` 接受行向量基矩阵 `n x m`（`n <= m`）、`delta` 和
  `ReductionOptions`。`0.25 <= delta < 1`。
- 成功时输出新基 `basis` 和幺模矩阵 `transform`，满足
  `transform * original == basis`，且 `transform_determinant` 为 `+1` 或 `-1`。
- 输出满足精确 LLL 判据：
  - 尺寸约减：`2 * |lambda[i][j]| <= d[j+1]`，对所有 `i > j`；
  - Lovász：`delta * d[k]^2 <= d[k+1] * d[k-1] + lambda[k][k-1]^2`。
- `certify_lll()` 独立重算整数 Gram–Schmidt 的 `d/lambda` 数据，并精确检查
  回乘、幺模性和全部不等式。
- 全零行返回 `ErrorCode::zero_row`；秩亏返回
  `ErrorCode::rank_deficient`；形状错误返回 `ragged_matrix` 或
  `dimension_mismatch`。
- 所有基和变换更新均为整数运算。快速路径只使用高精度浮点做 LLL 决策，
  不回写近似基；基行和变换行始终通过精确大整数行操作维护。小维度输出还会
  经过整数证书复核，边界情形自动回退到全整数 `d/lambda` LLL。
- `force_exact_arithmetic = true` 可强制使用全整数路径进行审计。

## 算法与性能

引擎采用：

1. 以 `d_i = det(Gram_i)` 和整数 `lambda` 表示精确 Gram–Schmidt；
2. 高精度二进制浮点 LLL 快路径，避免高维下反复进行数万位大整数除法；
3. 端点重算 GSO，小维度精确证书复核；
4. 必要时回退到全整数 LLL；
5. 近邻点使用任意精度浮点 GSO 做 Babai 近邻平面，返回精确整数点、残差和
   距离平方。

本机 Release 单核样例（128 维、每分量 8 个 32 位 limb，即 256 位量级）约
10–15 秒，峰值常驻内存约 10 MB。实际时间取决于基的条件数、`delta` 和
约减步数。朴素多精度有理 GSO 参照在同类问题上需要数十分钟量级。

```sh
./build/lattice_bench 128 8          # 128 维，8 个 32-bit limb/分量
./build/lattice_bench 32 8 certify   # 约减后立即做精确证书检查
```

## 目录

- `include/lattice/`：公共头文件
- `src/`：大整数与格算法实现
- `tests/lattice_tests.cpp`：精确性、错误路径和近邻测试
- `benchmark/lattice_bench.cpp`：128 维基准驱动
