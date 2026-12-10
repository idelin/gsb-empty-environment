# 流式带权中位数与 MAD

本模块提供仅依赖 Python 标准库的增量式带权中位数与中位数绝对偏差（MAD）统计，
支持单条更新、分批更新、分片状态序列化，以及任意分片的精确合并。

模块不会把各分片的中位数/MAD 标量直接相加或近似合并，而是维护按值排序、
相同值权重聚合后的完整加权观测组。因此，分片边界、分片数量和合并顺序都不会
改变最终结果；合并结果与全量单次计算严格一致。

## 快速开始

```python
from streaming_robust_mad import StreamingRobustMAD

stats = StreamingRobustMAD()
stats.add(12.5, weight=2.0)
stats.update(
    values=[1.0, 2.0, 3.0, 4.0],
    weights=[1.0, 2.0, 1.0, 1.0],
)

print(stats.count)
print(stats.median)              # 精确 Fraction，本例为 Fraction(3, 1)
print(stats.mad_raw)             # 未乘一致性系数的原始加权 MAD
print(stats.normalized_mad)      # 原始 MAD * 1.4826
print(stats.median_float())
print(stats.mad_float())         # 使用 mad_scale，默认值为 1
```

一次性计算也可以使用函数式接口：

```python
from streaming_robust_mad import robust_statistics, weighted_mad, weighted_median

values = [1, 2, 3, 4, 5]
weights = [1, 1, 1, 1, 1]
median = weighted_median(values, weights)
mad = weighted_mad(values, weights)
estimate = robust_statistics(values, weights, mad_scale=1.4826)
```

当 `weights` 省略时，也可以直接传入 `(value, weight)` 二元组序列：

```python
weighted_median([(1, 1), (2, 1), (3, 1)])
```

## 分片合并

每个分布式分片持有一个累加器：

```python
from streaming_robust_mad import StreamingRobustMAD, merge_streams

shard_a = StreamingRobustMAD(values_a, weights_a)
shard_b = StreamingRobustMAD(values_b, weights_b)

merged = merge_streams([shard_a, shard_b])

# 也可以就地合并到已有累加器：
shard_a.merge_inplace(shard_b)

# 其他合并形式：
combined = shard_a.merge(shard_b)  # 返回新累加器
combined = shard_a | shard_b       # 返回新累加器
shard_a |= shard_b                 # 就地合并
```

跨进程传输时，可将精确有理状态序列化为 JSON：

```python
payload = shard_a.to_json()
restored = StreamingRobustMAD.from_json(payload)
merged = merge_streams([
    restored,
    StreamingRobustMAD.from_json(shard_b.to_json()),
])
```

JSON 中的有理数使用精确字符串表示，例如 `"1000000001/2"`；下游需要二进制
浮点数时，可调用 `median_float()` 或 `mad_float()`。

## 统计约定与严格保证

- 默认加权中位数取排序后第一个满足累计权重 `>= total_weight / 2` 的观测值；
  传入 `median_rule="upper"` 可使用严格 `>` 边界约定。
- 加权 MAD 是对 `abs(value - weighted_median)` 这组偏差按原样本权重计算
  加权中位数；中位数处的零偏差权重会完整参与分位计算。
- 内部排序和分位运算使用 `fractions.Fraction`，避免十亿级平移、百亿级缩放
  和普通小数输入带来的额外舍入或抵消。
- 对精确仿射变换 `y = a * x + b`（`a > 0`）：
  - `median(y) = a * median(x) + b`
  - `MAD(y) = a * MAD(x)`
- 全相等常数流会聚合成单一零偏差组，直接返回 `MAD = 0`，不会发生除零错误。
- 合并累加器等价于合并完整加权顺序信息，因此任意分片切分和合并顺序都得到
  与全量单次统计相同的结果。

默认 `mad_scale=1`，即返回原始 MAD。需要常用正态一致性估计时，可给累加器传
`mad_scale=1.4826`，或给 `weighted_mad` 传 `scale=1.4826`。
`normalized_mad` 属性始终乘以 `1.4826`，不影响配置后的 `mad` 属性。

## 验证

```bash
python3 -m unittest discover -s tests -v
```

测试覆盖 `10**9`、`10**10`、`10**100` 级平移与缩放、仿射组合变换、常数流、
单条增量、分批更新、任意分片和排列合并、JSON 往返以及非法输入校验。

另提供简洁兼容入口 `robust_mad.py`，其中重新导出了 `streaming_robust_mad`
的全部公共 API，并包含 `StreamingMAD`、`WeightedMAD`、`median`、`mad` 等别名。
