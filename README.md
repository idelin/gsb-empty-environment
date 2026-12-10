# 流式多分类评估统计模块（纯标准库）

面向多分类模型在线评估平台的 Python 宿主模块，用于在分布式、分批、分片场景下
稳定汇总**带权交叉熵（Cross-Entropy）**与**加权预期校准误差（ECE）**。
不依赖 NumPy / PyTorch 等重型第三方框架，仅使用 Python 标准库（`math`、
`json`、`dataclasses` 等），要求 Python >= 3.10（代码同时兼容 3.9 语法）。

## 解决的问题

- 样本权重跨越十余个数量级时，朴素顺序求和 / 分片均值再平均会丢失小权重贡献，
  分片合并结果与全量单次扫描严重偏离。
- 概率严格等于 `0/1` 的极端预测导致 `log(0) = -inf`、`+inf` 污染合并结果。
- 置信度分箱边界（如 `0.1/0.3/0.7`）在不同归约路径下因浮点抖动落入不同箱。
- 权重单位整体缩放（克 ↔ 千克、`1e-6` ↔ `1`）后指标不应变化。

## 三条硬性保证

1. **权重尺度不变**：所有正权重同乘任意正常数 `c`，CE / ECE / 准确率等比率型
   指标完全不变（精确有理聚合中 `c` 在分子分母同时消去）。`c` 为 2 的幂时结果
   位级一致；任意 `c` 下仅受输入浮点舍入影响（实测相对偏差 ~`1e-15`）。
2. **概率向量整体缩放不变**：输入向量先经 max-ratio 稳定归一化
   `r_k = v_k / max(v)`、`p_k = r_k / Σr`，整向量乘正常数在比值中消去，
   交叉熵不变（实测最大相对偏差 < `5e-15`）。
3. **置换 / 分片严格一致**：每个样本的特征是输入的纯函数；所有聚合量都以
   `float.as_integer_ratio()` + 任意精度整数做**精确有理求和**。整数加法满足
   结合律 / 交换律，因此任意样本顺序、任意分片切分、任意层级合并得到的内部状态
   与最终浮点指标**逐位相同**。

## 快速使用

```python
from multiclass_eval import StreamingMulticlassEvaluator, evaluate

probs = [
    [0.70, 0.20, 0.10],
    [0.05, 0.90, 0.05],
    [0.01, 0.01, 0.98],
]
labels = [0, 1, 2]
weights = [1.0, 2.5, 10.0]

result = evaluate(probs, labels, weights, num_classes=3, num_bins=15)
print(result.cross_entropy, result.ece, result.accuracy)
print(result.to_dict()["bins"])   # 每箱 accuracy / confidence / gap / 贡献
```

分批增量 + 任意分片合并：

```python
shard_a = StreamingMulticlassEvaluator(num_classes=10, num_bins=15)
shard_a.update_batch(batch_a_probs, batch_a_labels, batch_a_weights)

shard_b = StreamingMulticlassEvaluator(10, 15)
shard_b.update_records([(p, y, w) for p, y, w in batch_b])

total = shard_a.merge(shard_b)          # 原地合并，返回自身
# 也可以跨进程/跨机器传递 JSON 状态：
state = shard_a.to_json()               # JSON-safe（大整数以十进制数字保存）
restored = StreamingMulticlassEvaluator.from_json(state)
restored.merge(shard_b)
print(restored.result().metrics())
```

扁平缓冲（如 `array('d')`、展平 list / numpy 一维数组）可用
`update_flat(flat_probs, labels, weights)`，长度须为 `n * num_classes`。

也可使用包形式导入：`from streaming_multiclass import StreamingMulticlassEvaluator`
（`streaming_multiclass` 包是根模块 `multiclass_eval` 的重导出）。

## 数值设计要点

- **精确求和器 `ExactSum`**：把每个叶子浮点表示为 `num / 2^k`，对齐到公共
  分母指数后用 Python 大整数累加；合并两个求和器只需对齐后整数相加。最终输出时
  做一次正确舍入的整数除法。相比 Kahan / `math.fsum` 局部缓冲，它天然支持
  跨分片、跨顺序的位级一致与状态序列化。
- **稳定交叉熵**：`CE = log(Σ r_k) - log(r_y)`；真实类概率严格为 `0` 时返回
  `+inf`（数学上正确），并通过 `infinite_ce_samples` /
  `infinite_ce_weight` 可观测；`inf` 以标志位进入聚合，合并确定性传播，不会产生
  `NaN` 或负无穷。对 `+inf` 概率条目按“所有无穷位置等概率”确定性处理。
- **ECE（加权）**：箱 `j` 采用固定左闭右开、末箱闭于 `1` 的规则
  `bin = min(B-1, floor(confidence * B))`。每箱精确计算
  `accuracy_b = Σ w·1[正确] / Σ w`、`confidence_b = Σ w·conf / Σ w`，
  再以 `Σ (W_b/W)·|acc_b - conf_b|` 汇总（等价于
  `Σ |A_b - C_b| / W` 的精确有理形式），空箱跳过。
- **权重校验**：权重必须是有限非负数；`0` 权重样本计入样本数与分箱计数但不进入
  任何加权统计；负数 / NaN / 无穷权重抛出 `EvalError`。

## 运行验证

```bash
python -m unittest discover -s tests -v      # 完整 unittest 套件（pytest 亦可）
python scripts/verify_guarantees.py         # 三条保证的确定性属性验证
python scripts/verify_guarantees.py --stress # 20 万行吞吐 + 合并冒烟
python multiclass_eval.py                   # 内置小例子，打印 JSON 指标
```

测试覆盖：精确求和器与 `math.fsum` 预言机、权重/概率尺度不变、60+ 组随机对抗
数据下的置换与任意分片位级一致、层级合并、极端 0/1 与 `inf` 合并、分箱边界规则、
已知 ECE 数值（`0` 与 `0.2`）、扁平 API、JSON 状态往返、输入校验与性能冒烟。

## 文件结构

- `multiclass_eval.py`：唯一实现模块（纯标准库），可直接复制到宿主仓库。
- `streaming_eval.py`：更短的顶层导入别名（重导出同一实现）。
- `streaming_multiclass/`：包形式导出层。
- `tests/test_multiclass_eval.py`：验收测试套件。
- `scripts/verify_guarantees.py`：可独立执行的契约验证脚本。
- `conftest.py` / `pyproject.toml`：pytest 路径引导与配置（无运行时依赖）。

## 语义约定与边界说明

- 输入概率向量为非负“概率样”向量，不要求求和为 1；模块按上述 max-ratio 过程
  归一化。若调用方在传入前已把向量缩放到溢出（产生 `inf`）或下溢（产生严格
  `0`），模块按其看到的浮点值做确定性处理。
- “严格一致”指同一模块的全量单次扫描与任意分片/置换合并路径；与其他参考实现
  （如 NumPy 顺序求和）在普通数据上的差异在 `1e-15` 量级，极端动态范围下本模块
  的稳定/精确路径更接近数学真值。
- 指标为加权比率：`total_weight` 会随权重整体缩放而缩放（它是分母统计量，不是
  评估指标）；CE / ECE / accuracy 不随权重尺度变化。
