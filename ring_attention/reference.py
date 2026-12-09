"""整段未切分的稠密注意力参考实现。

与 :mod:`ring_attention` 内核共享完全一致的数值约定：

* 屏蔽位用 ``finfo(dtype).min`` 有限值，全程不产生 ``-inf``；
* 整行全屏蔽的 query 输出显式置零；
* 打分先钳制到安全区间，保证大动态范围下也不溢出。

该实现会显式分配 ``L x L`` 打分矩阵，仅作为离线数值基准，不参与环形内核。
"""

from __future__ import annotations

import math
from typing import Optional

import torch


def dense_reference_attention(
    q: torch.Tensor,
    k: torch.Tensor,
    v: torch.Tensor,
    *,
    causal: bool = False,
    scale: Optional[float] = None,
    valid_key_mask: Optional[torch.Tensor] = None,
) -> torch.Tensor:
    if q.dim() != 4:
        raise ValueError("q/k/v 必须是 [batch, heads, seq, dim] 的四维张量")
    B, H, L, D = q.shape
    if scale is None:
        scale = D ** -0.5
    dtype = q.dtype
    device = q.device
    neg_large = float(torch.finfo(dtype).min)
    cap = math.log(float(torch.finfo(dtype).max)) - 20.0

    scores = torch.matmul(q, k.transpose(-1, -2)) * scale
    scores = scores.clamp(min=-cap, max=cap)

    valid = torch.ones((B, 1, L, L), dtype=torch.bool, device=device)
    if causal:
        positions = torch.arange(L, device=device)
        future = positions.view(1, 1, 1, L) > positions.view(1, 1, L, 1)
        valid = valid & (~future)
    if valid_key_mask is not None:
        if valid_key_mask.dim() == 1:
            key_valid = valid_key_mask.to(torch.bool).view(1, 1, 1, L)
        else:
            key_valid = valid_key_mask.to(torch.bool).view(B, 1, 1, L)
        valid = valid & key_valid

    masked_scores = torch.where(
        valid, scores, torch.full_like(scores, neg_large)
    )
    row_max = torch.where(
        valid.any(dim=-1),
        masked_scores.max(dim=-1).values,
        torch.full((B, H, L), neg_large, dtype=dtype, device=device),
    )
    exp_scores = torch.exp(masked_scores - row_max.unsqueeze(-1))
    exp_scores = torch.where(valid, exp_scores, torch.zeros_like(exp_scores))
    denom = exp_scores.sum(dim=-1)
    row_has_value = denom > 0
    safe_denom = torch.where(
        row_has_value, denom, torch.ones_like(denom)
    )
    prob = exp_scores / safe_denom.unsqueeze(-1)
    output = torch.matmul(prob, v)
    output = torch.where(
        row_has_value.unsqueeze(-1), output, torch.zeros_like(output)
    )
    return output
