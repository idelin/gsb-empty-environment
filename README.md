# GSB Log Probability Metrics

面向大模型推理路由层的零外部依赖 C++17 概率信息度量库。所有概率合并与信息度量均在对数域完成，核心只有一个可直接嵌入的头文件：

```cpp
#include <gsb/log_prob_metrics.hpp>
```

## 解决的问题

- 对数得分跨越 `[-1e6, 1e6]` 或叠加任意大常量时，普通 `exp` 会整体下溢为 0 或上溢为 `inf`。
- 未先归一化的对数分布带有常量偏置，会使相同分布的 KL 变成负数或非零。
- 顺序累加 `log-sum-exp` 时，归一化常数和分片结果会随顺序/树形归并产生漂移。
- `0 * (-inf)`、`NaN`、`+inf` 等输入会引发非数雪崩。

本库统一使用“先减当前最大值，再计算 `exp`”的稳定 `log-sum-exp`，并用缩放求和形式直接计算熵与交叉熵。所有指数参数均不大于 0，因此不会发生指数上溢；真正可忽略的远距离项会安全下溢，负无穷项按零概率极限吸收。

## 能力

- 对数域 `log-add-exp`、`log-sum-exp` 和归一化对数权重。
- 香农熵（nats，可用 `nats_to_bits` 转 bits）。
- 两个对数分布的交叉熵与 `KL(P||Q)`，支持不同键集合和缺失键。
- 路由专家混合：流式接收带对数权重的专家分布片段，输出混合分布的归一化对数权重。
- 条件熵：
  - 路由语义 `H(X | E) = Σ_e w_e H(P_e)`，并输出 `H(E)`、`H(E|X)` 和路由信息增益。
  - 任意二维联合分布的 `H(X,Y)`、`H(X)`、`H(Y)`、`H(X|Y)`、`H(Y|X)`。
- 键式 `LogWeightAccumulator` 与固定类别数 `DenseLogAccumulator`，支持分片构造、`merge` 和树形归并。
- 非法 `NaN`、`+inf` 输入立即抛出 `gsb::lpm::LogMetricError`；`-inf` 是合法零概率项。
- 无第三方依赖、无动态库依赖；C++17 即可编译。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/routing_example
./build/bench_log_prob_metrics 10000000 1024 moderate
./build/bench_log_prob_metrics 10000000 1024 extreme
```

CMake 选项：

- `GSB_BUILD_TESTS=ON`：构建 `test_log_prob_metrics`（默认开启）。
- `GSB_BUILD_BENCHMARKS=ON`：构建千万级项基准（默认开启）。
- `GSB_BUILD_EXAMPLES=ON`：构建路由示例（默认开启）。

也可以不使用 CMake，直接将 `include/gsb/log_prob_metrics.hpp` 复制到宿主工程并加入 include 路径。

## 快速示例

```cpp
#include <gsb/log_prob_metrics.hpp>
#include <cmath>

using namespace gsb::lpm;
using Entry = LogEntry<int64_t>;

std::vector<Entry> expert_a = {
    {0, std::log(0.80)}, {1, std::log(0.15)}, {2, std::log(0.05)}};
std::vector<Entry> expert_b = {
    {0, std::log(0.20)}, {1, std::log(0.30)}, {2, std::log(0.50)}};

RoutingMerger<int64_t> router;
router.add_expert_fragment(Span<const Entry>(expert_a), std::log(0.65));
router.add_expert_fragment(Span<const Entry>(expert_b), std::log(0.35));

// 分片可先在独立 merger 中处理，再树形合并。
RoutingMerger<int64_t> shard;
shard.add_expert_fragment(Span<const Entry>(expert_b), std::log(0.10));
router.merge(shard);

RoutingResult<int64_t> result = router.finish();
for (const Entry& item : result.normalized_log_weights) {
    // item.log_value 是归一化后的 log P(key)，可直接 exp 得到概率。
}

std::vector<Entry> reference = {
    {0, std::log(0.50)}, {1, std::log(0.25)}, {2, std::log(0.25)}};
PairInformation info =
    compare_log_entries(Span<const Entry>(result.normalized_log_weights),
                        Span<const Entry>(reference));

// info.entropy_p、info.cross_entropy、info.kl_divergence
```

底层数组接口也可直接使用：

```cpp
std::vector<double> log_scores = {-1'000'000.0, 0.0, 1'000'000.0};
double h = entropy(log_scores);
std::vector<double> log_p = normalized_log_weights(log_scores);
PairInformation pair = compare_aligned_log_distributions(
    p_logs.data(), q_logs.data(), p_logs.size());
```

## 数值约定与不变量

设原始对数得分为 `x_i`，最大值为 `m`，缩放和为 `S = Σ exp(x_i - m)`，则：

```text
log Z = m + log S
log p_i = x_i - log Z = -(m - x_i) - log S
H(P) = log S + Σ exp(x_i-m)(m-x_i) / S
H(P,Q) = Σ p_i (-log q_i)
D_KL(P||Q) = H(P,Q) - H(P)
```

这些公式只使用非正指数参数，并通过 Kahan 补偿求和降低长序列累加误差。公开输出满足：

- 对全部对数输入统一加同一有限常量时，归一化对数权重和信息度量在浮点舍入容差内不变。
- 相同分布（即使传入不同常量偏置）的 KL 为 0，所有返回的 KL 均非负。
- 路由条件熵 `H(X|E)` 不超过混合边际熵 `H(X)`；联合条件熵不超过对应边际熵。
- `H(P,Q) - H(P)` 与 `D_KL(P||Q)` 在高精度容差内守恒。
- 键顺序、片段顺序、反向/随机置换和两两树形归并结果一致；测试使用 `1e-10` 量级容差。
- `log(x) = -inf` 的项按概率 0 吸收；若 `P` 在某个 `Q` 为 `-inf` 的键上有正质量，则 KL/交叉熵按极限返回 `+inf`，且不会产生 NaN。

浮点实现不能恢复“先把输入加超大常量后再舍入”所丢失的信息；对于常规 `±1e6` 和 `1e9` 级偏移，测试中的误差仍在 `1e-8` 以内。

## 内存与性能

- 键式累加器每个唯一键只保存一个合并后的 `double` 对数质量，状态内存为 `O(U)`，不保存原始流历史。
- `DenseLogAccumulator(K)` 使用连续 `vector<double>`，内存严格为 `O(K)`。
- 路由专家的加权熵统计是 `O(1)`  sufficient statistics；联合分析接口按输入条目和键集合分配。
- 在 Apple Silicon、Clang 21、`-O2` 下，本机基准（1000 万项、1024 个键）约为：
  - 连续分布分析：约 `126 M terms/s`。
  - 键式流式合并：中等对数范围约 `46 M terms/s`，极端范围约 `153 M terms/s`。
  - 64 项一片的路由专家合并：中等范围约 `36 M terms/s`，极端范围约 `51 M terms/s`。

## 测试

`tests/test_log_prob_metrics.cpp` 覆盖极端区间、常量偏移、已知熵/KL、负无穷极限、非法输入、路由混合解析值、随机置换、树形分片、稠密/键式归并、联合条件熵和 200 组随机散度不变量。该测试也在 AddressSanitizer + UndefinedBehaviorSanitizer 下运行通过。
