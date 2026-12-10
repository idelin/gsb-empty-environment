# 流式双变量相关性统计

纯 C++20 标准库、头文件实现。摘要大小固定，支持逐点增量、批量输入和任意层级分片合并，适用于存在十亿级静态偏置的实时指标审计。

## 使用

```cpp
#include "streaming_correlation.hpp"

streamcorr::BivariateCorrelation corr;

corr.add(1.0e9 + 0.12, -1.0e9 + 0.34);

double xs[] = {1.0e9 + 0.12, 1.0e9 - 0.25, 1.0e9 + 0.07};
double ys[] = {-1.0e9 + 0.34, -1.0e9 + 0.11, -1.0e9 + 0.29};
corr.add_batch(xs, ys, 3);

streamcorr::BivariateCorrelation shard_a;
streamcorr::BivariateCorrelation shard_b;
// ... 各节点独立填充 ...
streamcorr::BivariateCorrelation merged = shard_a.merged_with(shard_b);

const auto result = merged.result();
if (result) {
    // result.value 保证为有限值且位于 [-1, 1]。
} else {
    // result.status 给出确定的退化原因。
}
```

主要接口：

- `add(x, y)`：增量加入一对有限样本；非有限输入返回 `false` 并进入 `invalid_input` 状态。
- `add_batch(x, y, size)`、`add_batch(span_x, span_y)`、`add_ranges(xs, ys)`、`add_pairs(pairs)`：按原顺序批量输入。
- `merge(other)` / `operator+=` / `merged_with(other)` / `combine(a, b)`：常数时间合并任意分片摘要。
- `result()`：返回 `status`、`value`、`count`；退化时 `value` 固定为 `0.0`。
- `correlation()`：成功时返回 `std::optional<double>`，否则返回 `std::nullopt`。
- `correlation_or(fallback)`、`count()`、`empty()`、`invalid()`、`clear()`。

状态值：

| 状态 | 含义 |
| --- | --- |
| `ok` | 有效 Pearson 相关系数 |
| `insufficient_data` | 样本数少于 2 |
| `zero_variance_x` | x 路零方差 |
| `zero_variance_y` | y 路零方差 |
| `zero_variance_both` | 两路均零方差 |
| `invalid_input` | 出现非有限输入、平移溢出或不可恢复的非有限摘要 |

## 数值设计

1. 每个摘要以首个样本为局部原点，只对平移后的差值做 Welford 居中协方差更新。十亿级公共偏置不会进入二阶矩累加。
2. 对角矩采用单调非负增量，因此常数流会稳定得到精确零方差，而不是 `0/0` 或 `sqrt(负数)`。
3. 合并采用 Chan 并行矩公式，并在合并前把另一分片的局部均值和原点平移进当前分片坐标系。局部摘要因此可在任意树形层级组合。
4. 最终系数先检查非有限摘要，再按 `cov / sqrt(m2_x) / sqrt(m2_y)` 分步计算，避免分母乘积溢出，最后钳制到 `[-1, 1]`。
5. 常数平移不改变参与矩计算的差值；正因子缩放按数学恒等性保持相关系数；负因子缩放通过 IEEE 精确符号对称性得到严格反号。

## 复杂度

- 单点更新：常数时间，常数内存。
- 合并：常数时间，常数内存。
- 摘要字段固定为计数、状态标志、两个原点、两个均值、两个二阶矩和一个协方差，共 72 字节（含对齐填充）。

## 构建与验证

```sh
cmake -S . -B "$TMPDIR/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$TMPDIR/build"
ctest --test-dir "$TMPDIR/build" --output-on-failure
"$TMPDIR/build/correlation_bench"
```

`correlation_bench` 以单线程流式处理 1000 万样本，并分别测试逐点与分块批量路径；任一最优耗时超过 1 秒时返回非零。本机 Release 实测两条路径均远低于 1 秒。

输入必须是 `double` 可表示且在差值计算中不溢出的有限数。极端到发生 IEEE 下溢或上溢的缩放无法在有限精度浮点中保持数学恒等性；此类情况会确定地返回 `invalid_input`，不会输出 NaN。
