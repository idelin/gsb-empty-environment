"""序列/维度切分工具。

所有切分均为连续窄切片（narrow），不复制数据；空分片返回长度为 0 的张量，
下游矩阵乘对零长度维度天然合法，从而支持不可整除序列长度与空序列分片。
"""
from __future__ import annotations

from typing import List, Sequence, Tuple

import torch


def balanced_partition(num_items: int, world_size: int) -> List[Tuple[int, int]]:
    """把 ``num_items`` 个元素尽量均匀地分给 ``world_size`` 个分片。

    返回 ``[(start, end), ...]``，采用“前若干分片多一个元素”的约定，
    元素总数不足分片数时，靠后的分片为 ``(start, start)`` 空区间。
    """
    if world_size <= 0:
        raise ValueError("world_size 必须为正整数")
    if num_items < 0:
        raise ValueError("num_items 不能为负")
    base, remainder = divmod(num_items, world_size)
    bounds: List[Tuple[int, int]] = []
    start = 0
    for rank in range(world_size):
        size = base + (1 if rank < remainder else 0)
        bounds.append((start, start + size))
        start += size
    return bounds


def split_dim(
    tensor: torch.Tensor,
    dim: int,
    world_size: int,
    partition: Sequence[Tuple[int, int]] | None = None,
) -> List[torch.Tensor]:
    """沿 ``dim`` 把张量切成 ``world_size`` 个连续分片（允许空分片）。"""
    if partition is None:
        partition = balanced_partition(tensor.shape[dim], world_size)
    return [tensor.narrow(dim, start, end - start) for start, end in partition]


def gather_dim(chunks: Sequence[torch.Tensor], dim: int) -> torch.Tensor:
    """``split_dim`` 的逆操作，空分片可直接参与拼接。"""
    if not chunks:
        raise ValueError("chunks 不能为空")
    return torch.cat(list(chunks), dim=dim)
