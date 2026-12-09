多模态特征匹配与词元路由评估管线需要向 Python 宿主交付可导入的批量熵正则化最优传输（EntropyOT / Sinkhorn）求解加速模块，对外接口、收敛判定及返回的 TransportPlan 传输矩阵、DualPotential 对偶势能与 Wasserstein 传输代价须与纯 Python 参考语义完全等价，而核心迭代缩放与极限稳定化计算热点必须下沉至原生 C/C++ 扩展并通过零拷贝内存视图直接读取连续或非连续步长 CostMatrix 视图（不引入第三方运行时依赖）。面对批量 CostMatrix、两侧非负边缘权重（含零质量条目与无穷大禁用边惩罚）、正正则化参数及 BalancedOT 平衡与 UnbalancedKL 松弛边缘约束模式，常规迭代在极小正则化尺度（如 0.001）或悬殊代价值混合下极易上溢或下溢失真。验收同时要求：相比纯 Python 参考在批量规模 64 组 256 乘 256 矩阵上提速不少于 50 倍，单实例迭代期额外辅助空间严格受限于边长线性级（禁止每轮迭代分配整张传输矩阵临时副本），MarginalError 边缘残差达到千万分之一以内且传输代价相对误差低于百万分之一，正确拦截负权重、非正正则化系数与非法维度。

# EntropyOT / Sinkhorn for Python

This workspace implements a dependency-free batched entropy-regularised
optimal-transport solver. The hot loops live in
`w09_fd12e65c49/csinkhorn.c` and are loaded through `ctypes`; no NumPy,
SciPy or other package is required at run time. If NumPy is present, its
arrays are read through `__array_interface__` pointers and byte strides, so
contiguous and non-contiguous views are consumed without a copy.

## Install and import

The package uses a small in-tree PEP 517 backend, so an offline editable
install needs no build dependencies:

```bash
python -m pip install -e .
```

The import name is `w09_fd12e65c49` (aliases `entropy_ot` and `gsb_ot` are
also provided).

## API

```python
import numpy as np
from w09_fd12e65c49 import EntropyOT, BalancedOT, UnbalancedKL, sinkhorn

cost = np.random.default_rng(0).random((64, 256, 256))
a = np.full((64, 256), 1.0 / 256.0)
b = np.full((64, 256), 1.0 / 256.0)

result = EntropyOT(reg=0.05, mode=BalancedOT(), tol=1e-9).solve(cost, a, b)

P = result.plan                  # TransportPlan is array-like
dual = result.dual               # DualPotential(f, g), u = exp(f/reg)
value = result.cost              # Wasserstein transport cost
error = result.marginal_error    # MarginalError

# The result is also unpackable as a three-tuple:
plan, dual_potential, wasserstein_cost = result

# Functional form (cost, a, b), and the common (a, b, cost) order are both
# accepted:
result = sinkhorn(cost, a, b, reg=0.05)
```

For KL-relaxed marginals:

```python
result = EntropyOT(
    reg=0.01,
    mode=UnbalancedKL(tau_a=2.0, tau_b=2.0),
).solve(cost, a, b)
```

`+inf` cost entries are disabled edges. Zero marginal weights are handled
exactly. Negative weights, non-positive/non-finite regularisation and
malformed dimensions raise `ValueError`; infeasible finite support raises
`ValueError` as well.

## Numerical semantics

The multiplicative factorization is

```text
P_ij = exp((f_i + g_j - C_ij) / reg)
```

with `TransportPlan` and `DualPotential` returned in the same convention as
the NumPy reference iteration in `w09_fd12e65c49/_reference.py`. The C
kernel performs row/column log-sum-exp updates, so dual potentials remain
finite and plans remain normalised even when `reg` is very small. For
strongly ill-conditioned balanced problems, a short epsilon-scaling warm-up
is used; the final iteration is always performed at the requested `reg`.

## Native path and memory

- Cost and marginal buffers are addressed by element strides. Both
  `cost[:, ::2]` and reversed views are read directly by the C kernel.
- Each instance uses two potential vectors and two marginal accumulator
  vectors, `O(n + m)` extra space. No `n x m` temporary is allocated per
  iteration; the only `n x m` buffer is the caller-visible plan.
- Batch instances are distributed over system threads with `pthread`.

The C harnesses in `tests/` exercise balanced, zero-mass, `+inf`-edge,
non-contiguous, tiny-regularisation and unbalanced cases.
