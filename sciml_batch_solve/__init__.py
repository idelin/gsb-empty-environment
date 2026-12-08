"""科学机器学习训练引擎的批量线性求解与微分对齐组件。

核心保证：任一样本的前向解与隐式微分梯度，与其单独运行、乱序拼批、
与高条件数/秩亏样本混批执行时的结果一致（误差 << 1e-6）。
"""

from ._engine import BatchSolveCache, solve_batch, solve_batch_vjp
from .sensitivity import sensitivity_report, taylor_check

__all__ = [
    "solve_batch",
    "solve_batch_vjp",
    "BatchSolveCache",
    "sensitivity_report",
    "taylor_check",
    "batched_linear_solve",
    "BatchLinearSolve",
    "HAS_TORCH",
]

try:
    from .torch_bridge import BatchLinearSolve, batched_linear_solve

    HAS_TORCH = True
except Exception:  # pragma: no cover - torch 为可选依赖
    HAS_TORCH = False
