"""单 query 分片视角的分块在线 softmax 前向与反向。

调用方（:mod:`ring_attention.attention`）负责按环形推进顺序提供 K/V 分片与
块级掩码；本模块只做运行统计量合并和梯度计算，不感知分布式拓扑。
"""

from __future__ import annotations

from typing import List, Sequence, Tuple

import torch

from .scores import finite_fill, materialize_block_score


def online_softmax_forward(
    q_block: torch.Tensor,
    kv_blocks: Sequence[Tuple[torch.Tensor, torch.Tensor, torch.Tensor]],
    scale: float,
) -> Tuple[torch.Tensor, torch.Tensor]:
    """对一个 query 分片做整轮在线 softmax。

    ``kv_blocks`` 按环形推进顺序排列，每项为 ``(k_block, v_block, mask_block)``。
    返回 ``(output_block, lse_block)``，LSE 形状为 ``[B, H, q_len]``。
    """
    B, H, q_len, _ = q_block.shape
    dtype, device = q_block.dtype, q_block.device
    neg_large = finite_fill(dtype)

    running_max = torch.full(
        (B, H, q_len), neg_large, dtype=dtype, device=device
    )
    running_sum = torch.zeros((B, H, q_len), dtype=dtype, device=device)
    output_acc = torch.zeros_like(q_block)

    for k_block, v_block, mask_block in kv_blocks:
        score, valid = materialize_block_score(
            q_block, k_block, mask_block, scale
        )
        block_max = torch.where(
            valid.any(dim=-1),
            score.max(dim=-1).values,
            torch.full_like(running_max, neg_large),
        )
        new_max = torch.maximum(running_max, block_max)
        rescale_prev = torch.exp(running_max - new_max)
        exp_block = torch.exp(score - new_max.unsqueeze(-1))
        exp_block = torch.where(valid, exp_block, torch.zeros_like(exp_block))
        block_sum = exp_block.sum(dim=-1)

        output_acc = output_acc * rescale_prev.unsqueeze(-1) + torch.matmul(
            exp_block, v_block
        )
        running_sum = running_sum * rescale_prev + block_sum
        running_max = new_max

    row_has_value = running_sum > 0
    safe_sum = torch.where(
        row_has_value, running_sum, torch.ones_like(running_sum)
    )
    output_block = output_acc / safe_sum.unsqueeze(-1)
    output_block = torch.where(
        row_has_value.unsqueeze(-1),
        output_block,
        torch.zeros_like(output_block),
    )
    lse_block = running_max + torch.log(safe_sum)
    return output_block, lse_block


def online_softmax_backward(
    q_block: torch.Tensor,
    grad_output_block: torch.Tensor,
    kv_blocks: Sequence[Tuple[torch.Tensor, torch.Tensor, torch.Tensor]],
    lse_block: torch.Tensor,
    scale: float,
) -> Tuple[torch.Tensor, List[torch.Tensor], List[torch.Tensor]]:
    """重放整轮环形推进，返回该 query 分片贡献的梯度。

    返回 ``(dq_block, dk_blocks, dv_blocks)``，后两者按 ``kv_blocks`` 的
    同序排列，由环形调度器累加进对应 K/V 分片的梯度累加器。
    """
    recomputed = torch.zeros_like(q_block)
    probs: List[torch.Tensor] = []
    valids: List[torch.Tensor] = []
    for k_block, v_block, mask_block in kv_blocks:
        score, valid = materialize_block_score(
            q_block, k_block, mask_block, scale
        )
        prob = torch.exp(score - lse_block.unsqueeze(-1))
        prob = torch.where(valid, prob, torch.zeros_like(prob))
        recomputed = recomputed + torch.matmul(prob, v_block)
        probs.append(prob)
        valids.append(valid)

    # Di = rowsum(dO * O)；全屏蔽行 O=0，天然为 0。
    diag = (grad_output_block * recomputed).sum(dim=-1)

    dq_block = torch.zeros_like(q_block)
    dk_blocks: List[torch.Tensor] = []
    dv_blocks: List[torch.Tensor] = []
    for (k_block, v_block, _mask), prob, valid in zip(
        kv_blocks, probs, valids
    ):
        dv_block = torch.matmul(
            prob.transpose(-1, -2), grad_output_block
        )
        dp = torch.matmul(grad_output_block, v_block.transpose(-1, -2))
        ds = prob * (dp - diag.unsqueeze(-1))
        ds = torch.where(valid, ds, torch.zeros_like(ds))
        dk_block = torch.matmul(ds.transpose(-1, -2), q_block) * scale
        dq_block = dq_block + torch.matmul(ds, k_block) * scale
        dk_blocks.append(dk_block)
        dv_blocks.append(dv_block)

    return dq_block, dk_blocks, dv_blocks
