科学机器学习训练引擎将不同 ConditionNumber 与规模特征的物理约束系统拼入同一批次联合求解并反向求导时，批量化统一截断阈值或不同步分解策略常让同一正常样本因同批邻近病态样本的存在而出现解向量与 ImplicitDiff 隐式梯度跳变。请交付供该训练引擎调用的 Python 批量线性求解与微分对齐组件（结合 NumPy、SciPy 与 CPU 版 PyTorch 定制微分桥梁）。须满足：任一样本在单独运行、乱序重组拼批以及与高条件数或 RankDeficient 秩亏系统混批执行时，其前向解和反传梯度误差均控制在百万分之一以内，并通过线性系统灵敏度校验；同时在大批量中等规模矩阵压测中显著快于循环逐个求解；妥善处理 Singular 奇异矩阵、零 Damping 阻尼边界及极端尺度矩阵。

---

## 组件说明：`sciml_batch_solve`

批量线性求解与微分对齐组件，供训练引擎在同一批次内联合求解不同
ConditionNumber / 规模 / 秩特征的物理约束系统并反向求导。

### 设计原则：每样本数值路径独立

批间串扰（同一正常样本因邻近病态样本而解/梯度跳变）的根因是批统一
截断阈值与不同步的分解策略。本组件保证每个样本的数值路径只依赖该
样本自身数据：

- 适定方阵走批量 LU 快速路径（`numpy.linalg.solve` 的 gufunc 循环，
  每个矩阵由同一 LAPACK `dgesv` 独立处理，与逐个求解逐位一致）；
- 每个样本单独做尺度感知的相对残差校验，未通过者自动改走 SVD 路径；
- SVD 截断阈值按该样本自身谱自适应（`eps * max(m, n) * sigma_max`），
  绝不使用批统一阈值；
- 批内出现精确奇异矩阵时，仅该样本落入 SciPy `dgesv` 安全回退 +
  SVD 路径，其余样本结果不受影响。

因此任一样本在单独运行、乱序拼批、与高条件数 / RankDeficient 样本
混批时，前向解与反传梯度保持一致（误差 << 1e-6）。

### 微分桥梁（ImplicitDiff）

- NumPy 侧：`solve_batch_vjp(A, b, x, g, cache)` 解析伴随 VJP；
- PyTorch 侧（CPU）：`batched_linear_solve(A, b, damping)`，
  `torch.autograd.Function` 定制前向/反向，内部全程 float64，
  不展开任何迭代、不依赖 torch 内部 SVD/LU 反向。

梯度公式：

| 情形 | 公式 |
| --- | --- |
| 非奇异方阵 | `lambda = A^{-T} g`，`grad_A = -lambda x^T`，`grad_b = lambda` |
| 秩亏最小范数解（damping=0） | Golub–Pereyra 伪逆微分（含残差与零空间修正项） |
| Tikhonov 阻尼（damping>0） | `H = A^T A + delta I` 的解析伴随（含零空间 `1/delta` 项） |

### 边界与病态情形

- **Singular / RankDeficient**：返回截断伪逆最小范数最小二乘解
  （与 `numpy.linalg.lstsq` 一致），梯度为固定秩下的解析伪逆梯度，
  零矩阵等退化输入返回有限值而不发散；
- **零 Damping 边界**：`damping=0.0` 显式走截断伪逆路径，
  `damping<0` 直接报错；
- **极端尺度矩阵**：残差校验为尺度感知（`||r|| / (||A||||x||+||b||)`），
  LU 路径失效时自动落入对尺度鲁棒的 SVD 路径。

### 使用

```python
import numpy as np
from sciml_batch_solve import solve_batch, solve_batch_vjp, sensitivity_report, taylor_check

x, cache = solve_batch(A, b, damping=0.0, return_cache=True)   # A: (B, m, n), b: (B, m)
grad_A, grad_b = solve_batch_vjp(A, b, x, g, cache)            # g = dL/dx
rep = sensitivity_report(A, b, x)                              # 残差/秩/条件数/误差界
chk = taylor_check(A, b)                                       # 梯度 Taylor 校验
```

```python
import torch
from sciml_batch_solve import batched_linear_solve

x = batched_linear_solve(A_torch, b_torch, damping=1e-3)       # 可反传
loss = x.square().sum()
loss.backward()
```

### 校验与压测

```bash
pytest tests/ -q                    # 一致性 / 边界 / 灵敏度 / torch 桥梁测试
python benchmarks/benchmark.py      # 大批量压测：批量 vs 循环逐个求解
```
