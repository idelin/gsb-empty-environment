"""SwiGLU 门控前馈的分块前向与全缓存/重计算反向算子。

数学定义（与单机参考完全一致）::

    p = x @ W_gate^T
    q = x @ W_up^T
    h = silu(p) * q
    y = h @ W_down^T

本模块只依赖 ``torch`` 标准算子，所有矩阵乘都按序列（token）维度分块
批处理，保证中间激活的峰值占用只与块大小有关，与序列长度无关。
"""
from __future__ import annotations

from typing import Iterator, Tuple

import torch
import torch.nn.functional as F

from .memory import note


def _row_blocks(num_rows: int, block_size: int) -> Iterator[Tuple[int, int]]:
    if num_rows == 0:
        return
    for start in range(0, num_rows, block_size):
        yield start, min(start + block_size, num_rows)


def _check_block_size(block_size: int) -> None:
    if not isinstance(block_size, int) or block_size <= 0:
        raise ValueError("block_size 必须为正整数")


def _block_linear(
    x: torch.Tensor,
    weight: torch.Tensor,
    block_size: int,
    label: str,
) -> torch.Tensor:
    """分块计算 ``x @ weight^T``，仅保留块级临时张量。"""
    out = torch.empty(
        (x.shape[0], weight.shape[0]), dtype=x.dtype, device=x.device
    )
    for start, end in _row_blocks(x.shape[0], block_size):
        partial = note(x[start:end] @ weight.t(), label)
        out[start:end].copy_(partial)
    return out


def _block_input_grad(
    grad: torch.Tensor,
    weight: torch.Tensor,
    block_size: int,
    label: str,
) -> torch.Tensor:
    """分块计算 ``grad @ weight``。"""
    out = torch.zeros(
        (grad.shape[0], weight.shape[1]), dtype=grad.dtype, device=grad.device
    )
    for start, end in _row_blocks(grad.shape[0], block_size):
        partial = note(grad[start:end] @ weight, label)
        out[start:end].copy_(partial)
    return out


def _block_weight_grad(
    grad: torch.Tensor,
    x: torch.Tensor,
    block_size: int,
    label: str,
) -> torch.Tensor:
    """分块累加 ``grad^T @ x`` 形式的权重梯度。"""
    acc = torch.zeros(
        (grad.shape[1], x.shape[1]), dtype=x.dtype, device=x.device
    )
    for start, end in _row_blocks(x.shape[0], block_size):
        partial = note(grad[start:end].t() @ x[start:end], label)
        acc += partial
    return acc


# ---------------------------------------------------------------------------
# 前向
# ---------------------------------------------------------------------------


def swiglu_forward_streaming(
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    block_size: int,
) -> torch.Tensor:
    """流式分块前向：任何时刻只存活一个块的门控激活，不产生完整中间张量。"""
    _check_block_size(block_size)
    out = torch.empty(
        (x.shape[0], w_down.shape[0]), dtype=x.dtype, device=x.device
    )
    for start, end in _row_blocks(x.shape[0], block_size):
        x_block = x[start:end]
        p_block = note(x_block @ w_gate.t(), "fwd.gate_block")
        q_block = note(x_block @ w_up.t(), "fwd.up_block")
        g_block = note(F.silu(p_block), "fwd.silu_block")
        h_block = note(g_block * q_block, "fwd.hidden_block")
        y_block = note(h_block @ w_down.t(), "fwd.down_block")
        out[start:end].copy_(y_block)
    note(out, "fwd.output")
    return out


def swiglu_forward_fullcache(
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    block_size: int,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
    """全缓存前向：显式保存完整门控激活，作为重计算的对照基线。"""
    _check_block_size(block_size)
    p = note(_block_linear(x, w_gate, block_size, "fwd.gate_block"), "fwd.gate_preact")
    q = note(_block_linear(x, w_up, block_size, "fwd.up_block"), "fwd.up_preact")
    g = note(F.silu(p), "fwd.silu_full")
    h = note(g * q, "fwd.hidden_full")
    y = note(_block_linear(h, w_down, block_size, "fwd.down_block"), "fwd.output")
    return y, p, q, g, h


# ---------------------------------------------------------------------------
# 反向
# ---------------------------------------------------------------------------


def swiglu_backward_fullcache(
    grad_out: torch.Tensor,
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    p: torch.Tensor,
    q: torch.Tensor,
    g: torch.Tensor,
    h: torch.Tensor,
    block_size: int,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
    """全缓存反向：直接复用前向保存的 ``p/q/g/h``。"""
    _check_block_size(block_size)
    grad_h = note(
        _block_input_grad(grad_out, w_down, block_size, "bwd.grad_h_block"),
        "bwd.grad_h",
    )
    dq = note(grad_h * g, "bwd.dq")
    dg = note(grad_h * q, "bwd.dg")
    sigmoid_term = note(torch.sigmoid(-p), "bwd.sigmoid_block")
    dp = note(dg * (g + sigmoid_term), "bwd.dp")
    dw_down = _block_weight_grad(grad_out, h, block_size, "bwd.down_w_block")
    dw_gate = _block_weight_grad(dp, x, block_size, "bwd.gate_w_block")
    dw_up = _block_weight_grad(dq, x, block_size, "bwd.up_w_block")
    dx_gate = _block_input_grad(dp, w_gate, block_size, "bwd.dx_gate_block")
    dx_up = _block_input_grad(dq, w_up, block_size, "bwd.dx_up_block")
    dx = note(dx_gate + dx_up, "bwd.input_grad")
    note(dw_gate, "bwd.weight_gate")
    note(dw_up, "bwd.weight_up")
    note(dw_down, "bwd.weight_down")
    return dx, dw_gate, dw_up, dw_down


def swiglu_backward_recompute(
    grad_out: torch.Tensor,
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    block_size: int,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
    """重计算反向：逐块重建门控激活并立刻消费，绝不缓存完整中间张量。

    SiLU 导数使用恒等式 ``silu'(p) = silu(p) + sigmoid(-p)``，
    与 autograd 的 ``silu_backward`` 数学等价。
    """
    _check_block_size(block_size)
    dx = torch.zeros(
        (x.shape[0], w_gate.shape[1]), dtype=x.dtype, device=x.device
    )
    dw_gate = torch.zeros_like(w_gate)
    dw_up = torch.zeros_like(w_up)
    dw_down = torch.zeros_like(w_down)
    for start, end in _row_blocks(x.shape[0], block_size):
        x_block = x[start:end]
        go_block = grad_out[start:end]
        p_block = note(x_block @ w_gate.t(), "bwd.gate_block")
        q_block = note(x_block @ w_up.t(), "bwd.up_block")
        g_block = note(F.silu(p_block), "bwd.silu_block")
        h_block = note(g_block * q_block, "bwd.hidden_block")
        grad_h_block = note(go_block @ w_down, "bwd.grad_h_block")
        dq_block = note(grad_h_block * g_block, "bwd.dq_block")
        dg_block = note(grad_h_block * q_block, "bwd.dg_block")
        dp_block = note(
            dg_block * (g_block + torch.sigmoid(-p_block)), "bwd.dp_block"
        )
        dw_gate += note(dp_block.t() @ x_block, "bwd.gate_w_block")
        dw_up += note(dq_block.t() @ x_block, "bwd.up_w_block")
        dw_down += note(go_block.t() @ h_block, "bwd.down_w_block")
        dx_gate = note(dp_block @ w_gate, "bwd.dx_gate_block")
        dx_up = note(dq_block @ w_up, "bwd.dx_up_block")
        dx[start:end].copy_(dx_gate + dx_up)
    note(dx, "bwd.input_grad")
    note(dw_gate, "bwd.weight_gate")
    note(dw_up, "bwd.weight_up")
    note(dw_down, "bwd.weight_down")
    return dx, dw_gate, dw_up, dw_down


class FullCacheSwiGLUFunction(torch.autograd.Function):
    """全缓存模式的 autograd 入口（对照实现）。"""

    @staticmethod
    def forward(  # type: ignore[override]
        ctx,
        x: torch.Tensor,
        w_gate: torch.Tensor,
        w_up: torch.Tensor,
        w_down: torch.Tensor,
        block_size: int,
    ) -> torch.Tensor:
        y, p, q, g, h = swiglu_forward_fullcache(
            x, w_gate, w_up, w_down, block_size
        )
        ctx.block_size = block_size
        ctx.save_for_backward(x, w_gate, w_up, w_down, p, q, g, h)
        return y

    @staticmethod
    def backward(  # type: ignore[override]
        ctx, grad_out: torch.Tensor
    ) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, None]:
        x, w_gate, w_up, w_down, p, q, g, h = ctx.saved_tensors
        dx, dw_gate, dw_up, dw_down = swiglu_backward_fullcache(
            grad_out, x, w_gate, w_up, w_down, p, q, g, h, ctx.block_size
        )
        return dx, dw_gate, dw_up, dw_down, None


class RecomputeSwiGLUFunction(torch.autograd.Function):
    """重计算模式的 autograd 入口：前向只保存输入与权重引用。"""

    @staticmethod
    def forward(  # type: ignore[override]
        ctx,
        x: torch.Tensor,
        w_gate: torch.Tensor,
        w_up: torch.Tensor,
        w_down: torch.Tensor,
        block_size: int,
    ) -> torch.Tensor:
        y = swiglu_forward_streaming(
            x, w_gate, w_up, w_down, block_size
        )
        ctx.block_size = block_size
        ctx.save_for_backward(x, w_gate, w_up, w_down)
        return y

    @staticmethod
    def backward(  # type: ignore[override]
        ctx, grad_out: torch.Tensor
    ) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, None]:
        x, w_gate, w_up, w_down = ctx.saved_tensors
        dx, dw_gate, dw_up, dw_down = swiglu_backward_recompute(
            grad_out, x, w_gate, w_up, w_down, ctx.block_size
        )
        return dx, dw_gate, dw_up, dw_down, None


def swiglu_fullcache(
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    block_size: int = 64,
) -> torch.Tensor:
    """全缓存 SwiGLU 函数式接口。"""
    return FullCacheSwiGLUFunction.apply(
        x, w_gate, w_up, w_down, block_size
    )


def swiglu_recompute(
    x: torch.Tensor,
    w_gate: torch.Tensor,
    w_up: torch.Tensor,
    w_down: torch.Tensor,
    block_size: int = 64,
) -> torch.Tensor:
    """激活重计算 SwiGLU 函数式接口。"""
    return RecomputeSwiGLUFunction.apply(
        x, w_gate, w_up, w_down, block_size
    )
