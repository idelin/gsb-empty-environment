# 精确多模态 Top-K 召回

本项目提供可直接导入的精确批量检索模块：

- 余弦相似度 Top-K：相似度越大越近。
- 广义二次型马氏距离 Top-K：`(x-y)^T M (x-y)` 越小越近。

返回值均为 `(indices, scores)`。`indices` 是 `int64` 底库下标，`scores`
是 `float64` 相似度或距离。结果按得分排序，得分完全并列时按底库下标升序
输出。

## 使用方式

```python
import numpy as np
from multimodal_recall import cosine_topk, mahalanobis_topk

base = np.random.default_rng(1).normal(size=(1_000_000, 96)).astype(np.float32)
queries = base[:20_000].copy()
M = np.eye(96, dtype=np.float64)

idx, sim = cosine_topk(base, queries, k=32)
midx, dist = mahalanobis_topk(base, queries, M, k=32)

assert idx.shape == sim.shape == (20_000, 32)
assert np.all(dist >= 0.0)
assert np.all((sim >= -1.0) & (sim <= 1.0))
```

也可以复用底库对象：

```python
from multimodal_recall import ExactTopKIndex

index = ExactTopKIndex(base, metric=M)
idx, sim = index.cosine(queries, k=32)
midx, dist = index.mahalanobis(queries, k=32)
```

兼容导入入口包括 `multimodal_recall`、`w10b2_07994a3c65`、`recall`、
`solution`、`exact_recall`、`cosine` 和 `mahalanobis`。

## 数值与异常约定

- 输入向量按单精度存储，内部候选筛选使用分块单精度 GEMM，最终候选以
  float64 重新计算并排序。
- 余弦结果被夹紧到 `[-1, 1]`；马氏距离结果被夹紧为不小于零。
- 零范数底库/查询向量、非有限输入、维度失配、非法 `k` 均抛出
  `ValueError`。
- 度量矩阵必须是有限、对称、正定矩阵；非对称或非正定矩阵抛出
  `ValueError`。
- 马氏距离采用完整二次型，不额外开方。

## 实现要点

原生内核 `multimodal_recall/_native.c` 使用 Accelerate CBLAS 分块
`sgemm`，不会物化 `nqueries × nbase` 的全量得分矩阵。每个查询只保留
`K + 有限缓冲` 个候选，因此额外工作内存与底库大小基本无关。最终候选
使用双精度复核，避免单精度累积误差改变 Top-K 边界或产生负马氏距离。

模块优先加载随包提供的 `_native.dylib`；若平台或架构不匹配，会在
`TMPDIR` 中尝试从 `_native.c` 即时编译。无法加载原生库时自动退回
NumPy 分块双精度实现。单核验证可通过
`VECLIB_MAXIMUM_THREADS=1` 固定 Accelerate 线程数。
