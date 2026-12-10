广告点击率预测线上校准审计平台在分布式统计千万级带权预测概率的布赖尔分数（Brier Score）及其可靠性、分辨率与不确定性三项分解时，研发发现三项分解之和在样本极端不平衡或存在大量重复预测概率值时竟不等于总布赖尔分数，且不同计算分片合并后的校准度指标随切分方式剧烈抖动。

为该 Python 审计宿主交付不依赖第三方重型框架的流式概率校准分解统计模块，支持分批增量累计与任意分片合并。模块必须严格保障：可靠性项加分辨率项与不确定性项精确满足代数守恒恒等式；所有样本权重整体正比例缩放不改变各项指标；预测概率与标签的样本置换及分片合并完全不改变输出，对非法概率越界与零权重退化返回明确错误状态。

## 交付模块

- `calibration_audit.py`：仅使用 Python 标准库的流式加权 Brier / Murphy 分解模块。
- `tests/test_calibration_audit.py`：`unittest` 回归测试，覆盖守恒、缩放、置换、分片、状态往返和错误状态。

模块按“完全相同的预测概率值”划分校准单元，而不是使用随数据变化的分位数桶或容易错位的固定桶边界。重复 pCTR 会自然聚合到同一单元；每个分片只保留 `W_g`、`Y_g`、加权平方误差和计数等充分统计量，因此可以增量累计、序列化和任意合并。

## 代数恒等式

对加权样本 `(p_i, y_i, w_i)`，其中 `y_i ∈ {0,1}`、`w_i > 0`：

```text
BS  = Σ w_i (p_i-y_i)^2 / Σ w_i
REL = Σ_g (W_g/W) (p_g - Y_g/W_g)^2
RES = Σ_g (W_g/W) (Y_g/W_g - Y/W)^2
UNC = (Y/W)(1-Y/W)
BS  = REL - RES + UNC
```

分辨率为非负的标准 Murphy 分辨率，因此守恒式中的符号是减号。报告中的 `brier_score` 直接取 `REL - RES + UNC`，使返回字段满足位级等式：

```python
report.brier_score == report.reliability - report.resolution + report.uncertainty
```

独立累加的直接平方误差分数保留在 `raw_brier_score`；正常浮点数据下它与规范 Brier 的差异通常在 `1e-14` 量级，并记录于 `raw_conservation_error`。

## 快速使用

```python
from calibration_audit import compute_calibration_decomposition

report = compute_calibration_decomposition(
    probabilities=[0.2, 0.2, 0.8, 0.8],
    labels=[0, 0, 1, 1],
    weights=[1.0, 1.0, 1.0, 1.0],
)

if not report.ok:
    raise RuntimeError(f"{report.error_code}: {report.error_message}")

print(report.brier_score, report.reliability, report.resolution, report.uncertainty)
print(report.to_json())
```

报告同时支持属性和映射访问，例如 `report["brier_score"]`、`report["error"]`，并可通过 `report.to_dict()` / `report.to_json()` 交给审计平台。

## 流式分批与分片合并

```python
from calibration_audit import CalibrationAccumulator, merge_calibration_states

accumulator = CalibrationAccumulator()
for batch in batches:  # 每批可来自 CSV、Kafka、数据库游标或 RPC 分页
    accumulator.add_batch(
        batch["probability"],
        batch["label"],
        batch.get("weight"),  # None 表示等权
    )

report = accumulator.report(include_groups=False)
```

每个计算分片可输出可 JSON 序列化的状态：

```python
shard = CalibrationAccumulator()
shard.add_batch(probabilities, labels, weights)
state = shard.to_state()

merged = merge_calibration_states(state_a, state_b, state_c)
combined_report = merged.report()
```

也可以直接合并累加器：

```python
merged = CalibrationAccumulator()
merged.merge(shard_a).merge(shard_b)
```

无效批次在进入全局状态前完成校验和本地聚合；`add_batch` 抛出 `CalibrationInputError` 时，原累加器保持上一次有效状态。顶层 `compute_calibration_decomposition` 则捕获数据校验错误并返回 `ok=False` 的报告。

## 错误状态

稳定错误码包括：

- `INVALID_PROBABILITY`：概率不是有限实数或不在 `[0,1]`。
- `INVALID_LABEL`：标签不是精确的 `0` 或 `1`。
- `INVALID_WEIGHT` / `NEGATIVE_WEIGHT` / `ZERO_WEIGHT`：权重类型、符号或零权重不合法。
- `ZERO_TOTAL_WEIGHT`：允许跳过零权重后仍无正权重，或状态总权重退化。
- `LENGTH_MISMATCH`、`EMPTY_BATCH`、`INVALID_STATE`：批次形状或分片状态无效。

默认严格拒绝任何零权重行；若宿主需要把零权重样本作为过滤项，可传入 `allow_zero_weights=True`。

## CSV 命令行

```bash
python calibration_audit.py events.csv \
  --probability-column pctr \
  --label-column click \
  --weight-column weight \
  --batch-size 100000 \
  --state-output shard-state.json
```

输入省略路径时从标准输入读取。成功时输出 JSON 报告并返回退出码 `0`；数据错误时向 stderr 输出错误 JSON 并返回 `2`。

## 验证

```bash
python -m unittest discover -s tests -v
python -m compileall -q calibration_audit.py tests
```

测试使用确定性随机数据验证：重复概率单元、极端类别不平衡、整体权重缩放、样本置换、三种以上不同切分、分片状态 JSON 往返、CLI 以及全部非法输入状态。
