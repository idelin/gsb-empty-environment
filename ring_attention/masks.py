"""分块布尔掩码构造。

只构造 ``[q_len, k_len]`` 的块级掩码，任何函数都不会分配完整序列长度的
``L x L`` 矩阵，从而保证峰值内存受单块尺寸约束。

约定
----
* 位置索引采用全局绝对位置，因果规则为 ``key_pos <= query_pos`` 可见。
* ``valid_key_mask`` 形状 ``[batch, L]``（亦可传入 ``[L]``），``False`` 表示该
  key 位置是填充，对所有 query 屏蔽，可表达“尾部整块全屏蔽”。
"""

from __future__ import annotations

from typing import Optional, Sequence

import torch


def normalize_split_lengths(split_lengths: Sequence[int], seq_len: int) -> list[int]:
    lengths = [int(x) for x in split_lengths]
    if len(lengths) < 1:
        raise ValueError("split_lengths 至少需要一个分片")
    if any(x < 1 for x in lengths):
        raise ValueError("每个分片长度必须为正整数，空分片请用 valid_key_mask 表达填充")
    if sum(lengths) != seq_len:
        raise ValueError(
            f"split_lengths 之和 {sum(lengths)} 与序列长度 {seq_len} 不一致"
        )
    return lengths


def block_offsets(split_lengths: Sequence[int]) -> list[int]:
    offsets = [0]
    for length in split_lengths:
        offsets.append(offsets[-1] + length)
    return offsets


def block_attention_mask(
    q_global_start: int,
    q_len: int,
    k_global_start: int,
    k_len: int,
    *,
    batch_size: int,
    causal: bool,
    valid_key_mask: Optional[torch.Tensor],
    dtype: torch.dtype,
    device: torch.device,
) -> torch.Tensor:
    """返回加性掩码，形状 ``[batch, 1, q_len, k_len]``，可见位为 0、屏蔽位为 -inf。

    仅分配单块大小的张量；``valid_key_mask`` 只做切片，不复制完整序列矩阵。
    """
    mask = torch.zeros(
        (batch_size, 1, q_len, k_len), dtype=dtype, device=device
    )

    if causal:
        q_pos = torch.arange(
            q_global_start, q_global_start + q_len, device=device
        ).view(q_len, 1)
        k_pos = torch.arange(
            k_global_start, k_global_start + k_len, device=device
        ).view(1, k_len)
        future_mask = k_pos > q_pos
        mask = mask.masked_fill(future_mask.unsqueeze(0).unsqueeze(0), float("-inf"))

    if valid_key_mask is not None:
        if valid_key_mask.dim() == 1:
            key_valid = valid_key_mask[
                k_global_start : k_global_start + k_len
            ].to(torch.bool)
            key_invalid = ~key_valid.view(1, 1, 1, k_len)
        else:
            key_valid = valid_key_mask[
                :, k_global_start : k_global_start + k_len
            ].to(torch.bool)
            key_invalid = ~key_valid.view(batch_size, 1, 1, k_len)
        mask = mask.masked_fill(key_invalid, float("-inf"))

    return mask
