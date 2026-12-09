"""环形分块缩放点积注意力的 autograd 入口。

输入输出均为整段张量 ``[batch, heads, seq, dim]``，时间维在内核内部按
``split_lengths`` 切分；对外暴露的算子与
``torch.nn.functional.scaled_dot_product_attention`` 同构，可直接放入宿主
训练图并获得 q/k/v 三路梯度。
"""

from __future__ import annotations

from typing import Optional, Sequence

import torch

from .kernel import online_softmax_backward, online_softmax_forward
from .masks import block_attention_mask, block_offsets, normalize_split_lengths
from .ring import RingExchange


def _check_inputs(q: torch.Tensor, k: torch.Tensor, v: torch.Tensor) -> None:
    if not (q.dim() == k.dim() == v.dim() == 4):
        raise ValueError("q/k/v 必须是 [batch, heads, seq, dim] 的四维张量")
    if q.shape[:3] != k.shape[:3] or k.shape != v.shape:
        raise ValueError("q/k/v 的 batch、head、seq、dim 形状必须一致")
    if q.dtype not in (torch.float32, torch.float64):
        raise TypeError("仅支持 torch.float32 与 torch.float64")
    if not (q.is_floating_point() and k.dtype == q.dtype and v.dtype == q.dtype):
        raise TypeError("q/k/v dtype 必须一致且为浮点")


def _shard(tensor: torch.Tensor, lengths: Sequence[int]) -> list[torch.Tensor]:
    return list(torch.split(tensor, list(lengths), dim=-2))


def _ring_forward(
    q: torch.Tensor,
    k: torch.Tensor,
    v: torch.Tensor,
    split_lengths: Sequence[int],
    causal: bool,
    scale: float,
    valid_key_mask: Optional[torch.Tensor],
):
    lengths = normalize_split_lengths(split_lengths, q.shape[-2])
    offsets = block_offsets(lengths)
    q_shards = _shard(q, lengths)
    k_shards = _shard(k, lengths)
    v_shards = _shard(v, lengths)

    ring = RingExchange.from_shards(k_shards, v_shards, offsets)
    B = q.shape[0]
    dtype, device = q.dtype, q.device

    outputs = []
    lses = []
    for rank, q_block in enumerate(q_shards):
        q_len = q_block.shape[-2]
        kv_blocks = []
        for _step, parcel in ring.schedule_for_rank(rank):
            mask_block = block_attention_mask(
                offsets[rank],
                q_len,
                parcel.global_start,
                parcel.key.shape[-2],
                batch_size=B,
                causal=causal,
                valid_key_mask=valid_key_mask,
                dtype=dtype,
                device=device,
            )
            kv_blocks.append((parcel.key, parcel.value, mask_block))

        out_block, lse_block = online_softmax_forward(
            q_block, kv_blocks, scale
        )
        outputs.append(out_block)
        lses.append(lse_block)

    output = torch.cat(outputs, dim=-2)
    return output, lses, offsets, lengths


def _ring_backward(
    q: torch.Tensor,
    k: torch.Tensor,
    v: torch.Tensor,
    grad_output: torch.Tensor,
    lses: Sequence[torch.Tensor],
    lengths: Sequence[int],
    offsets: Sequence[int],
    causal: bool,
    scale: float,
    valid_key_mask: Optional[torch.Tensor],
):
    q_shards = _shard(q, lengths)
    k_shards = _shard(k, lengths)
    v_shards = _shard(v, lengths)
    grad_shards = _shard(grad_output, lengths)

    ring = RingExchange.from_shards(k_shards, v_shards, offsets, with_grad=True)
    B = q.shape[0]
    dtype, device = q.dtype, q.device
    dq_shards = []

    for rank, q_block in enumerate(q_shards):
        lse = lses[rank]
        grad_block = grad_shards[rank]
        q_len = q_block.shape[-2]
        kv_blocks = []
        for _step, parcel in ring.schedule_for_rank(rank):
            mask_block = block_attention_mask(
                offsets[rank],
                q_len,
                parcel.global_start,
                parcel.key.shape[-2],
                batch_size=B,
                causal=causal,
                valid_key_mask=valid_key_mask,
                dtype=dtype,
                device=device,
            )
            kv_blocks.append((parcel.key, parcel.value, mask_block))

        dq_block, dk_blocks, dv_blocks = online_softmax_backward(
            q_block, grad_block, kv_blocks, lse, scale
        )

        for step, parcel in ring.schedule_for_rank(rank):
            parcel.accumulate(dk_blocks[step], dv_blocks[step])

        dq_shards.append(dq_block)

    dq = torch.cat(dq_shards, dim=-2)
    dk = torch.cat(
        [ring.owned_gradients(owner)[0] for owner in range(ring.world_size)],
        dim=-2,
    )
    dv = torch.cat(
        [ring.owned_gradients(owner)[1] for owner in range(ring.world_size)],
        dim=-2,
    )
    return dq, dk, dv


class RingAttentionFunction(torch.autograd.Function):
    @staticmethod
    def forward(
        ctx,
        q: torch.Tensor,
        k: torch.Tensor,
        v: torch.Tensor,
        split_lengths: Sequence[int],
        causal: bool,
        scale: float,
        valid_key_mask: Optional[torch.Tensor],
    ) -> torch.Tensor:
        output, lses, offsets, lengths = _ring_forward(
            q, k, v, split_lengths, causal, scale, valid_key_mask
        )
        ctx.split_lengths = lengths
        ctx.offsets = offsets
        ctx.causal = causal
        ctx.scale = scale
        ctx.has_mask = valid_key_mask is not None
        saved = [q, k, v, *lses]
        if valid_key_mask is not None:
            saved.append(valid_key_mask)
        ctx.save_for_backward(*saved)
        return output

    @staticmethod
    def backward(ctx, grad_output: torch.Tensor):
        saved = ctx.saved_tensors
        q, k, v = saved[0], saved[1], saved[2]
        world_size = len(ctx.split_lengths)
        lses = list(saved[3 : 3 + world_size])
        valid_key_mask = saved[-1] if ctx.has_mask else None
        dq, dk, dv = _ring_backward(
            q,
            k,
            v,
            grad_output,
            lses,
            ctx.split_lengths,
            ctx.offsets,
            ctx.causal,
            ctx.scale,
            valid_key_mask,
        )
        return dq, dk, dv, None, None, None, None


def ring_attention(
    q: torch.Tensor,
    k: torch.Tensor,
    v: torch.Tensor,
    split_lengths: Sequence[int],
    *,
    causal: bool = False,
    scale: Optional[float] = None,
    valid_key_mask: Optional[torch.Tensor] = None,
) -> torch.Tensor:
    """环形分块缩放点积注意力。

    参数
    ----
    q, k, v: ``[batch, heads, seq, dim]``，支持多头。
    split_lengths: 时间维分片长度序列，长度即路数（支持 2~8 路及更多），
        元素之和必须等于 ``seq``，允许极度不均与单元素分片。
    causal: ``True`` 为因果遮蔽（含跨块因果边界），``False`` 为双向遮蔽。
    scale: 打分缩放系数，默认 ``1 / sqrt(dim)``。
    valid_key_mask: ``[batch, seq]`` 或 ``[seq]`` 布尔张量，``False`` 表示填充
        key，可表达尾部整块全屏蔽；双向/因果模式均可叠加。

    返回
    ----
    注意力输出 ``[batch, heads, seq, dim]``，全屏蔽 query 行输出为 0。
    """
    _check_inputs(q, k, v)
    if scale is None:
        scale = q.shape[-1] ** -0.5
    if valid_key_mask is not None:
        valid_key_mask = valid_key_mask.detach()
    return RingAttentionFunction.apply(
        q,
        k,
        v,
        tuple(int(x) for x in split_lengths),
        bool(causal),
        float(scale),
        valid_key_mask,
    )
