# 有界离散频次统计模块

纯 C++20、仅依赖标准库的流式加权离散键频次统计。模块面向分布式汇总场景，
支持精确的总权重、自然对数熵、Simpson 优势度、Gini-Simpson 多样性指数和
头部占比。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

宿主工程可直接包含 `include/traffic_frequency.hpp`，或链接 `traffic_frequency`
这个 INTERFACE target。

## 使用

```cpp
#include "traffic_frequency.hpp"

traffic_audit::WeightedFrequencyStats summary(
    1U << 16,  // 最多保留的不同键数量
    256        // 单个键的最大字节数
);

summary.add("10.0.0.1", 3.5e99);
summary.add("10.0.0.2", 1.0e-80);
summary.add("10.0.0.1", 2.0e99);

traffic_audit::WeightedFrequencyStats shard;
shard.add("10.0.0.3", 7.0e50);
summary.merge(shard);

auto metrics = summary.metrics();
metrics.total_weight;                  // long double
metrics.scaled_total;                  // significand * 2^exponent
metrics.entropy;                       // nats
metrics.entropy_bits;                  // bits
metrics.simpson_dominance;             // D = sum(p_i^2)
metrics.gini_simpson_diversity;        // 1 - D
metrics.head_share;                    // max(p_i)
```

`metrics.scaled_total` 以 `value = ldexp(significand, exponent)` 表示总权重，
即使精确总权重超出 binary64 的有限范围也不会丢失数量级。`total_weight` 是
对应的 `long double` 近似值。

## 数值设计

- 每个键和全局总量使用固定 40 个 `uint64_t` limb 的非负整数超高精度累加器。
  finite binary64 被精确展开到公共二进制小数点，因此重复键求和、分片合并
  和样本置换都是精确且可交换/结合的，不受普通浮点加法顺序影响。
- 归一化概率直接由精确整数权重做高位除法得到，不先计算可能上溢或下溢的
  原始权重平方。
- Gini-Simpson 多样性使用稳定的 `sum(p_i * (1-p_i))`，其中 `1-p_i` 由
  精确整数差 `total - weight_i` 再做比值得到。单点占绝对主导时不会因
  `1 - sum(p_i^2)` 的抵消而把微小多样性舍入为 0。
- 单键退化分布直接返回 `H = 0`、`D = 1`、`1-D = 0`、`head_share = 1`，
  不会产生 `0 * log(0)` 或 NaN。
- 所有概率型输出会限制在 `[0, 1]`，熵限制在 `[0, ln(K)]`。

## 不变性与精度

- 对同一批 binary64 事件，任意切分、任意分片合并顺序和任意样本置换给出的
  指标逐位一致。
- 公共比例因子为 2 的幂时，熵、Simpson 优势度、Gini-Simpson 多样性和头部
  占比逐位不变。
- 对任意正常数公共缩放，数学值严格不变；当调用方以 binary64 表示缩放后的
  权重时，乘法本身可能引入一次舍入，因此实际输入只保留舍入后的二进制值。
  模块不再对输入幅度做任何二次近似。

## 内存边界与失败语义

- 不缓存任何原始样本，只保存“键 -> 固定长度精确累加器”。
- 内存上界由构造参数固定：
  `max_distinct_keys * (固定累加器 + 最多 max_key_bytes 的键数据 + 固定节点开销)`。
- 新键导致不同键数超过 `max_distinct_keys` 时，`add()` 或 `merge()` 返回
  `false`，且不修改当前汇总；调用方可转储、扩容后重放或拒绝该分片。
- 键超过 `max_key_bytes` 时抛出 `std::length_error`；非正或非有限权重抛出
  `std::invalid_argument`。

## 统计口径

- 熵采用自然对数；同时提供以 2 为底的 `entropy_bits`。
- Simpson 优势度 `D = sum(p_i^2)`。
- Gini-Simpson 多样性为 `1 - D`。
- 头部占比是权重最大的单个键占总权重的比例。
