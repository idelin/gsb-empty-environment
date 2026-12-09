"""单块缩放点积打分的数值安全工具。

所有打分矩阵都在此模块分配，并通过 :mod:`ring_attention._monitor` 上报，
便于测试侧断言峰值形状严格受单块尺寸约束。
"""

from __future__ import annotations

import math
from typing import Tuple

import torch

from ._monitor import record_score_block


def finite_fill(dtype: torch.dtype) -> float:
    """替代 ``-inf`` 的有限屏蔽值。"""
    return float(torch.finfo(dtype).min)


def safe_score_bounds(dtype: torch.dtype) -> Tuple[float, float]:
    """给 ``exp`` 预留 20 的余量，保证任何动态范围下都不溢出。"""
    cap = math.log(float(torch.finfo(dtype).max)) - 20.0
    return -cap, cap


def materialize_block_score(
    q_block: torch.Tensor,
    k_block: torch.Tensor,
    additive_mask: torch.Tensor,
    scale: float,
) -> Tuple[torch.Tensor, torch.Tensor]:
    """生成单块打分并转为“有限屏蔽”形式。

    返回 ``(score, valid)``，形状均为 ``[B, H, q_len, k_len]``：
    ``score`` 中所有元素均为有限浮点，``valid`` 标记可见位置。
    """
    score = torch.matmul(q_block, k_block.transpose(-1, -2)) * scale
    lo, hi = safe_score_bounds(score.dtype)
    score = score.clamp(min=lo, max=hi)

    neg_large = finite_fill(score.dtype)
    finite_mask = torch.where(
        additive_mask == float("-inf"),
        torch.full_like(additive_mask, neg_large),
        additive_mask,
    )
    score = score + finite_mask
    valid = score > neg_large
    score = torch.where(valid, score, torch.full_like(score, neg_large))
    record_score_block(score)
    return score, valid
