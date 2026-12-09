# 稀疏多维列联表诊断模块

纯 Python 标准库实现的多维列联表分析模块。表以 `coord -> frequency`
的稀疏字典存储，分析成本与非零单元格数成正比，不会物化
`product(shape)` 大小的稠密矩阵。

## 快速使用

```python
from contingency_analysis import SparseContingencyTable, analyze_table

records = [
    ((0, 0, 0), 12),
    ((0, 0, 1), 7),
    ((0, 1, 0), 5),
    ((1, 1, 1), 19),
]

table = SparseContingencyTable.from_records(records)  # 自动推断三维
result = analyze_table(table)

print(result.statistic)             # G2 对数似然比统计量
print(result.degrees_of_freedom)    # 剥离零边际后的精确自由度
print(result.effect_size)           # [0, 1] 内的归一化关联效应量
print(result.p_value)               # 卡方独立性检验 p 值
print(result.status)                # ok / empty / degenerate / ...
```

二维表也可以从稠密数据构造，空行和空列会保留在 `original_shape`
中，并在分析时自动剥离：

```python
table = SparseContingencyTable.from_dense(
    [[0, 0, 0], [0, 4, 2], [0, 3, 5]],
    row_labels=["zero-row", "a", "b"],
    col_labels=["zero-col", "x", "y"],
)
```

## 稀疏流与分片

```python
table = SparseContingencyTable(ndim=3, labels=[..., ..., ...])
for coord, count in stream:       # coord 是三元组，count 是整数
    table.add(coord, count)       # 重复坐标自动累加

merged = shard_a.merge(shard_b)   # 返回新表；in_place=True 可原地合并
merged_statistics = merged.analyze()
```

`add` 同时支持 `table.add((row, col), count)`、`table.add(row, col, count)`
和 `table.add(row, col, count=count)`。负频数默认不抛异常，而是记录
结构化 `negative_frequency` 状态；传入 `strict=True` 可改为立即抛出
`ValueError`。

## 统计保证

- 先移除一维边际为零的行、列或轴层级，再计算自由度
  `prod(active_levels[axis] - 1)`，因此不会出现零期望频数除法。
- 独立乘积表通过整数等式精确识别，`G2` 严格返回 `0.0`。
- 单元格对数项先按数值排序，再用 `math.fsum` 求和；行列置换、
  轴置换和矩阵转置得到逐位一致的统计量。
- 所有频数先按其最大公约数缩放，`G2` 对正整数倍缩放严格一次齐次，
  效应量完全不受绝对频数尺度影响。
- 效应量使用 Cramér's V 的 `G2` 归一化形式并显式截断到 `[0, 1]`；
  另提供 `mutual_information` 与 `normalized_mutual_information`。
- 非法或退化输入不会产生 `NaN`/异常：`status` 为 `negative_frequency`、
  `empty` 或 `degenerate`，数值字段保持为零。
- `chi2_survival` 使用标准库实现的正则化不完全 Gamma 函数，不依赖
  SciPy 或 NumPy。

## 导出

```python
result.to_dict()
result.to_json(indent=2)
table.export_statistics(format="json", path="statistics.json")
table.export_statistics(format="csv", path="statistics.csv")
table.to_json()                   # 稀疏单元格本身
```

兼容模块名包括 `sparse_contingency`、`contingency` 和
`multiway_contingency`，均可直接导入同一套 API。

运行标准库测试：

```bash
python -m unittest discover -s tests -v
```
