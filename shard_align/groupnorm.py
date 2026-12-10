"""GroupNorm with arbitrary group sizes and cross-shard statistic alignment.

The centralized oracle :func:`group_norm_centralized` normalizes every group
with its own global mean/variance over ``(batch, group channels, spatial)``.

The sharded kernel :func:`cross_shard_group_norm` never computes moments from
a shard-local fragment of a group.  For every ``(batch item, group)`` it
accumulates the per-shard partial ``sum`` and ``sum_of_squares`` over the
channels that the shard owns inside that group, reduces those sufficient
statistics across shards, and derives the global mean/population variance.
Each shard then applies the shared global statistics to its local channels
with its local affine slice.  Because count is known from the plan, the
protocol is exact up to floating-point reduction order and is fully
differentiable through the sum reduction.
"""

from __future__ import annotations

import math
from typing import Sequence

import torch
from torch import nn

from .collectives import emulated_reduce_sum
from .partitions import (
    group_shard_overlaps,
    normalize_group_sizes,
    segments_by_shard,
)


def _spatial_length(x: torch.Tensor) -> int:
    return math.prod(int(dim) for dim in x.shape[2:])


def group_norm_centralized(
    x: torch.Tensor,
    weight: torch.Tensor | None = None,
    bias: torch.Tensor | None = None,
    group_sizes: Sequence[int] | None = None,
    num_groups: int | None = None,
    eps: float = 1e-5,
) -> torch.Tensor:
    """Single-copy GroupNorm reference supporting unequal group sizes.

    ``x`` has shape ``[N, C, *spatial]``; ``weight``/``bias`` are optional
    per-channel affine parameters of shape ``[C]``.
    """
    if x.dim() < 3:
        raise ValueError(f"expected x with shape [N, C, *spatial], got {tuple(x.shape)}")
    channels = int(x.shape[1])
    sizes = normalize_group_sizes(channels, group_sizes, num_groups)

    batch = int(x.shape[0])
    length = _spatial_length(x)
    flat = x.reshape(batch, channels, length)
    weight_flat = weight.reshape(-1) if weight is not None else None
    bias_flat = bias.reshape(-1) if bias is not None else None

    pieces: list[torch.Tensor] = []
    channel_start = 0
    for group_size in sizes:
        segment = flat[:, channel_start : channel_start + group_size, :]
        mean = segment.mean(dim=(1, 2), keepdim=True)
        variance = segment.var(dim=(1, 2), unbiased=False, keepdim=True)
        normalized = (segment - mean) * torch.rsqrt(variance + eps)
        channel_slice = slice(channel_start, channel_start + group_size)
        if weight_flat is not None:
            normalized = normalized * weight_flat[channel_slice].to(
                normalized.dtype
            ).reshape(1, group_size, 1)
        if bias_flat is not None:
            normalized = normalized + bias_flat[channel_slice].to(
                normalized.dtype
            ).reshape(1, group_size, 1)
        pieces.append(normalized)
        channel_start += group_size

    return torch.cat(pieces, dim=1).reshape(x.shape)


def cross_shard_group_norm(
    x_shards: Sequence[torch.Tensor],
    weight_shards: Sequence[torch.Tensor | None] | None = None,
    bias_shards: Sequence[torch.Tensor | None] | None = None,
    *,
    shard_sizes: Sequence[int],
    group_sizes: Sequence[int] | None = None,
    num_groups: int | None = None,
    reduce_partials=emulated_reduce_sum,
    eps: float = 1e-5,
) -> list[torch.Tensor]:
    """Align GroupNorm across channel shards.

    Args:
        x_shards: one tensor ``[N, c_s, *spatial]`` per shard, in rank order.
        weight_shards/bias_shards: per-shard affine slices of shape ``[c_s]``
            or ``None`` entries for affine-free normalization.
        shard_sizes: channel count owned by each shard (must match inputs).
        group_sizes/num_groups: global GroupNorm partition of all ``C``
            channels; groups may be unequal.
        reduce_partials: callable combining a list of equal-shape partial
            statistic tensors with a cross-shard sum.
        eps: variance epsilon, identical to the reference.

    Returns:
        One normalized (and optionally affine-transformed) tensor per shard
        with the same shapes as ``x_shards``.
    """
    x_shards = list(x_shards)
    shard_sizes = tuple(int(size) for size in shard_sizes)
    num_shards = len(x_shards)
    if num_shards == 0:
        raise ValueError("at least one shard input is required")
    if len(shard_sizes) != num_shards:
        raise ValueError(
            f"got {num_shards} shard tensors but {len(shard_sizes)} shard sizes"
        )
    for rank, (shard_x, size) in enumerate(zip(x_shards, shard_sizes)):
        if int(shard_x.shape[1]) != size:
            raise ValueError(
                f"shard {rank} has {int(shard_x.shape[1])} channels but plan "
                f"declares {size}"
            )

    channels = sum(shard_sizes)
    sizes = normalize_group_sizes(channels, group_sizes, num_groups)
    overlaps = group_shard_overlaps(shard_sizes, sizes)
    segments_plan = segments_by_shard(shard_sizes, sizes)

    batch = int(x_shards[0].shape[0])
    length = _spatial_length(x_shards[0])
    group_count = len(sizes)
    dtype = x_shards[0].dtype
    device = x_shards[0].device

    # Per-shard sufficient statistics: sum and sum-of-squares per (n, group).
    sum_partials: list[torch.Tensor] = []
    square_partials: list[torch.Tensor] = []
    for shard_rank, shard_x in enumerate(x_shards):
        local_channels = shard_sizes[shard_rank]
        flat = shard_x.reshape(batch, local_channels, length)
        sum_rows: list[torch.Tensor] = []
        square_rows: list[torch.Tensor] = []
        for group_index, group_hits in enumerate(overlaps):
            hit = next(
                (overlap for overlap in group_hits if overlap.shard == shard_rank),
                None,
            )
            if hit is None:
                zero_row = flat.new_zeros((batch,))
                sum_rows.append(zero_row)
                square_rows.append(zero_row)
            else:
                segment = flat[:, hit.local_start : hit.local_end, :]
                sum_rows.append(segment.sum(dim=(1, 2)))
                square_rows.append((segment * segment).sum(dim=(1, 2)))
        sum_partials.append(torch.stack(sum_rows, dim=1))
        square_partials.append(torch.stack(square_rows, dim=1))

    total_sum = reduce_partials(sum_partials)
    total_square = reduce_partials(square_partials)

    counts = torch.tensor(
        [group_size * length for group_size in sizes],
        dtype=dtype,
        device=device,
    ).unsqueeze(0)
    mean = total_sum / counts
    variance = total_square / counts - mean * mean
    inverse_std = torch.rsqrt(variance + eps)

    weight_list = list(weight_shards) if weight_shards is not None else None
    bias_list = list(bias_shards) if bias_shards is not None else None

    outputs: list[torch.Tensor] = []
    for shard_rank, shard_x in enumerate(x_shards):
        local_channels = shard_sizes[shard_rank]
        flat = shard_x.reshape(batch, local_channels, length)
        weight_slice = weight_list[shard_rank] if weight_list is not None else None
        bias_slice = bias_list[shard_rank] if bias_list is not None else None
        pieces: list[torch.Tensor] = []
        for overlap in segments_plan[shard_rank]:
            group_index = overlap.group
            group_mean = mean[:, group_index].reshape(batch, 1, 1)
            group_inv_std = inverse_std[:, group_index].reshape(batch, 1, 1)
            segment = flat[:, overlap.local_start : overlap.local_end, :]
            normalized = (segment - group_mean) * group_inv_std
            local_slice = slice(overlap.local_start, overlap.local_end)
            if weight_slice is not None:
                normalized = normalized * weight_slice[local_slice].to(
                    normalized.dtype
                ).reshape(1, overlap.length, 1)
            if bias_slice is not None:
                normalized = normalized + bias_slice[local_slice].to(
                    normalized.dtype
                ).reshape(1, overlap.length, 1)
            pieces.append(normalized)
        local_output = torch.cat(pieces, dim=1).reshape(shard_x.shape)
        outputs.append(local_output)

    return outputs


class AlignedGroupNorm(nn.Module):
    """Standalone centralized GroupNorm module with arbitrary group sizes."""

    def __init__(
        self,
        num_channels: int,
        group_sizes: Sequence[int] | None = None,
        num_groups: int | None = None,
        eps: float = 1e-5,
        affine: bool = True,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        self.num_channels = int(num_channels)
        self.group_sizes: tuple[int, ...] = normalize_group_sizes(
            self.num_channels, group_sizes, num_groups
        )
        self.eps = float(eps)
        self.affine = bool(affine)
        if self.affine:
            self.weight = nn.Parameter(
                torch.ones(self.num_channels, dtype=dtype)
            )
            self.bias = nn.Parameter(torch.zeros(self.num_channels, dtype=dtype))
        else:
            self.register_parameter("weight", None)
            self.register_parameter("bias", None)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return group_norm_centralized(
            x,
            self.weight,
            self.bias,
            group_sizes=self.group_sizes,
            eps=self.eps,
        )

    def extra_repr(self) -> str:
        return (
            f"num_channels={self.num_channels}, group_sizes={self.group_sizes}, "
            f"eps={self.eps}, affine={self.affine}"
        )
