"""CPU 版 PyTorch 定制微分桥梁。

``batched_linear_solve`` 把 NumPy/SciPy 批量求解引擎包装为
``torch.autograd.Function``：前向在 float64 下求解，反向通过
隐式微分（ImplicitDiff）解析伴随计算精确梯度，不展开任何迭代、
不依赖 torch 内部的 SVD/LU 反向（避免病态样本处的梯度跳变）。

精度说明：内部一律以 float64 计算。要获得 1e-6 级前向/梯度精度，
请以 float64 张量调用；float32 输入会先提升到 float64 求解，
输出与梯度再 cast 回输入 dtype。
"""

from __future__ import annotations

import numpy as np
import torch

from ._engine import solve_batch, solve_batch_vjp

__all__ = ["batched_linear_solve", "BatchLinearSolve"]


def _to_f64_numpy(t):
    return t.detach().to(dtype=torch.float64, device="cpu").contiguous().numpy()


class BatchLinearSolve(torch.autograd.Function):
    """x = solve(A, b) 的可微批量算子（支持任意批维与矩形系统）。"""

    @staticmethod
    def forward(ctx, A, b, damping=0.0):
        damping = float(damping)
        A_np = _to_f64_numpy(A)
        b_np = _to_f64_numpy(b)
        x_np, cache = solve_batch(A_np, b_np, damping=damping, return_cache=True)
        x = torch.from_numpy(np.ascontiguousarray(x_np))
        ctx.save_for_backward(
            torch.from_numpy(np.ascontiguousarray(A_np)),
            torch.from_numpy(np.ascontiguousarray(b_np)),
            x,
        )
        ctx.cache = cache
        ctx.out_dtypes = (A.dtype, b.dtype)
        return x.to(A.dtype)

    @staticmethod
    def backward(ctx, grad_out):
        A64, b64, x64 = ctx.saved_tensors
        g_np = _to_f64_numpy(grad_out)
        gA, gb = solve_batch_vjp(
            A64.numpy(), b64.numpy(), x64.numpy(), g_np, ctx.cache
        )
        dt_A, dt_b = ctx.out_dtypes
        grad_A = torch.from_numpy(np.ascontiguousarray(gA)).to(dt_A)
        grad_b = torch.from_numpy(np.ascontiguousarray(gb)).to(dt_b)
        return grad_A, grad_b, None


def batched_linear_solve(A: torch.Tensor, b: torch.Tensor, damping: float = 0.0):
    """可微批量线性求解。

    参数
    ----
    A : (..., m, n) torch.Tensor（CPU）
    b : (..., m) torch.Tensor（CPU）
    damping : float
        Tikhonov 阻尼，0.0 表示零阻尼边界（截断伪逆最小范数解）。

    返回
    ----
    (..., n) torch.Tensor，对 A、b 可反传。
    """
    return BatchLinearSolve.apply(A, b, damping)
