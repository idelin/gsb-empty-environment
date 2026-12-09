# GSB 精确多项式求解组件

零第三方依赖的 C++20 头文件库，面向高次、大系数一元整系数多项式，提供精确正内容因子、按重数递增的本原无平方互素因子分解、全实根精确隔离、任意二进制位宽精化以及可独立核验证书。

## 构建与验证

```bash
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake -j2
ctest --test-dir build-cmake --output-on-failure
./build-cmake/gsb_example
./build-cmake/gsb_bench all 100
```

测试覆盖常数/零多项式/空输入/超限拦截、`x^2048`、`10^-30` 紧邻有理根簇、高重根混合、`sqrt(2)` 无理区间，以及 250 组随机整数/小分母有理根模糊用例。ASan+UBSan 已在本机通过。

## 快速使用

```cpp
#include "gsb/solver.hpp"
using namespace gsb;

Poly p = poly_from_strings({"-60", "-7", "6", "1"});
Solver solver(SolveLimits{2048, 256, 64});
Solution s = solver.solve(p);

// P = s.leading_sign * s.positive_content *
//     product(factor.polynomial ^ factor.multiplicity)
std::string report;
verify_solution(p, s, &report);
```

`Solution::factors` 按重数严格递增；`Solution::roots` 按数值递增。有理根以最简分数单点输出；无理根给出 dyadic 有理端点区间和对应无平方因子的精确异号证书。`SolveLimits::refine_bits` 是基础精度；极端紧邻簇需要更深时，求解器会自动继续二分并执行全局不交化。

## 源码结构

- `include/gsb/bigint.hpp`：有符号任意精度整数、128 位 limb 运算、GCD、移位和十进制转换。
- `include/gsb/polynomial.hpp`：多项式规范化、内容、导数、精确乘除、本原 GCD、模素数 GCD 快速认证、dyadic/有理精确求值。
- `include/gsb/root_isolation.hpp`：Descartes–Bernstein 精确隔离、dyadic 归约、连分数有理根恢复与区间包含检查。
- `include/gsb/solver.hpp`：端到端 Yun 无平方分解、全局排序/不交化、`Solver`、`Solution` 和 `verify_solution`。
- `include/gsb/integer_factor.hpp`：可选 256 位整数分解与有理根定理工具；主路径不依赖昂贵系数因式分解。

## 正确性与边界

- 重构公式为 `P = leading_sign * positive_content * ∏ F_m^m`；`positive_content` 恒正。
- `verify_solution` 检查系数比特级重构、因子无平方且两两 GCD 为 1、重数一致、有理根零值、无理区间端点异号及相邻区间严格不交。
- 空系数向量返回 `EmptyInput`；全零向量返回 `ZeroPolynomial`；次数或系数位宽超限返回对应错误。
- 所有根判定均为精确整数运算，不使用浮点结果作为正确性依据。

## 性能基准

`bench/bench_gsb.cpp` 的 `max_mixed_2048` 包含 2048 次多项式、256 位内系数、`10^-30` 簇、`x^1984`、`(x+1)^30`、`(x-1)^32`；`sparse_alternating_2048` 包含 `x^1984` 与 64 次 256 位交替系数因子。本机 Release/100 次稳态的代表性最佳值分别约为 20 ms 和 8 ms，均值受共享机器负载影响；验收应在专用单核环境取稳态中位数。
