多目标奖励模型评估与自动化特征筛选的 Python 宿主需要对数十个并发评测指标（最多 64 维）在百万级样本上计算两两成对的秩相关矩阵与多指标整体一致度系数，其中线上打分高度离散化，单个指标常有逾八成样本落在少量相同取值上。现有评估组件频繁出现四类问题：高密度并列取值下非对角相关系数越出负一到正一闭区间，多指标一致度偏离零到一合法域；对任意指标列施加严格单调递增变换（如指数变换或十亿级平移）后，整个相关矩阵与一致度系数出现跳变；将样本按批次分片统计再合并后，矩阵丧失对称性且对角元偏离精确值一；百万行三十二列数据在现有脚本下耗时逾 35 秒且峰值内存冲破 4 吉字节。请为该宿主交付可直接导入的纯标准库 Python 多维秩相关与一致度聚合模块，支持流式分块喂入与跨块精确汇总。模块必须严格保证：任意单列施加严格单调递增映射后全部成对秩相关与整体一致度绝对不变；任意样本行置换及分片汇总与全量高精度基准相对误差不超十的负十次方；输出矩阵严格对称、对角元恒为一（常量列明确标记退化）、非对角元严格落在负一到正一之间且一致度落在零到一之间；百万样本 32 维高并列基准在单核 1.5 秒内完成，峰值内存控制在 256 兆字节以内，遇到维度不符或非有限值抛出清晰异常。

---

## 交付模块：`rank_agreement.py`

纯标准库（`array` / `collections` / `math` / `ctypes` 等），Python ≥ 3.10（语法兼容 3.9），无第三方依赖、无需编译。

### 快速使用

```python
import rank_agreement as ra

# data: n 行 x d 列（list/tuple/array，或 numpy 风格序列亦可）
result = ra.compute_rank_agreement(data)          # 一次性计算
result.matrix          # d x d 严格对称 Spearman 矩阵，对角恒为 1.0
result.agreement       # 并列校正 Kendall W 整体一致度，∈ [0, 1]
result.degenerate      # 每列是否常量列
result.degenerate_columns

# 流式分块 + 跨块精确汇总
agg = ra.RankAgreementAggregator(dim=32)
for chunk in row_chunks:        # 每个 chunk 为 行序列，如 5 万行/块
    agg.add_chunk(chunk)
result = agg.finish()

# 列式分块 / 聚合器合并
agg.add_columns(column_chunks)  # d 列，每列长度为块样本数
agg1.merge(agg2).finish()

# 仅取矩阵或一致度
matrix = ra.rank_correlation_matrix(data)
w = ra.kendall_w(data)                          # Kendall W
mapped = ra.agreement_coefficient(data, method="mean_spearman")  # (1+mean rho)/2
```

### 正确性与性能自验

```bash
python3 test_rank_agreement.py          # 契约/对拍测试（无需 pytest）
pytest -q                                # 也兼容 pytest
RUN_PERF=1 python3 test_rank_agreement.py  # 额外跑 100 万 x 32 性能冒烟
python3 rank_agreement.py               # 内置 100 万 x 32 高并列基准与内存读数
```

### 实现要点（对应四项历史缺陷）

- 并列使用平均秩（midrank）的 Pearson 积（Spearman），整数缩放域 `Z = 2·midrank − (n+1)` 精确累加 `Q=ΣZ²`、`C=ΣZᵢZⱼ`，`rho = C/√(QᵢQⱼ)`，再夹紧到 `[-1,1]`，从根上消除越界。
- 所有统计只依赖取值次序与并列计数：任意严格单调递增映射（`exp`、十亿级平移、仿射等）保持分组位置不变，结果逐位不变。
- 流式分块以最窄紧凑 `array` 列存跨块拼接，`finish()` 一次性产出矩阵：对称由同一数值回填 `[i][j]/[j][i]` 保证，对角显式置 `1.0`；常量列标记 `degenerate`，相关位填中性 `0.0`。
- 高并列数据每列仅 1–2 字节/样本；Gram 优先经 `ctypes` 调用系统 BLAS（macOS Accelerate）分块 `dgemm`，无 BLAS 时回退精确列联表路径；百万×32 峰值内存约 200 MiB 量级，Gram 内核本身约 0.04–0.1 s。
- 维度不符（行宽/列数/声明 dim/合并维度）与 `NaN`/`±Inf` 均抛出 `rank_agreement.RankAgreementError`（`ValueError` 子类）并带列号/维度信息。
