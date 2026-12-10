"""Weight Standardization aligned across input-channel shards.

Weight Standardization normalizes every convolution output channel's kernel
to zero mean and unit population variance over its full fan-in
``(InC, kH, kW)``.  When the convolution weight is sliced along the input
channel axis across S units, each shard only owns a fan-in fragment;
normalizing the local fragment produces different statistics and gradients.

:func:`cross_shard_standardize_weights` aggregates per-shard ``sum`` and
``sum_of_squares`` over the local kernel elements for every output channel,
derives the global per-filter moments, and returns the standardized local
weight slices.  :func:`cross_shard_ws_conv` then runs the local convolutions
and sums their partial outputs (the cross-shard activation reduction).
"""

from __future__ import annotations

from typing import Sequence

import torch
import torch.nn.functional as F

from .collectives import emulated_reduce_sum


def weight_standardize_centralized(
    weight: torch.Tensor, eps: float = 1e-5
) -> torch.Tensor:
    """Canonical Weight Standardization over dims ``(1, 2, 3)`` per output channel."""
    mean = weight.mean(dim=(1, 2, 3), keepdim=True)
    variance = weight.var(dim=(1, 2, 3), unbiased=False, keepdim=True)
    return (weight - mean) * torch.rsqrt(variance + eps)


def cross_shard_standardize_weights(
    weight_shards: Sequence[torch.Tensor],
    *,
    eps: float = 1e-5,
    reduce_partials=emulated_reduce_sum,
) -> list[torch.Tensor]:
    """Return globally standardized input-channel weight slices.

    Each ``weight_shards[s]`` has shape ``[OutC, InC_s, kH, kW]``; the
    returned list has the same shapes and equals the corresponding slice of
    :func:`weight_standardize_centralized` applied to the concatenated weight.
    """
    weight_shards = list(weight_shards)
    if not weight_shards:
        raise ValueError("at least one weight shard is required")
    out_channels = int(weight_shards[0].shape[0])
    dtype = weight_shards[0].dtype
    device = weight_shards[0].device

    sum_partials: list[torch.Tensor] = []
    square_partials: list[torch.Tensor] = []
    fan_in_counts: list[int] = []
    for shard_index, weight in enumerate(weight_shards):
        if weight.dim() != 4:
            raise ValueError(
                f"weight shard {shard_index} must be 4D [OutC, InC, kH, kW], "
                f"got {tuple(weight.shape)}"
            )
        if int(weight.shape[0]) != out_channels:
            raise ValueError("all weight shards must share the output channel count")
        sum_partials.append(weight.sum(dim=(1, 2, 3)))
        square_partials.append((weight * weight).sum(dim=(1, 2, 3)))
        fan_in_counts.append(
            int(weight.shape[1]) * int(weight.shape[2]) * int(weight.shape[3])
        )

    total_sum = reduce_partials(sum_partials)
    total_square = reduce_partials(square_partials)
    total_fan_in = sum(fan_in_counts)
    counts = torch.full(
        (out_channels,), float(total_fan_in), dtype=dtype, device=device
    )
    mean = total_sum / counts
    variance = total_square / counts - mean * mean
    inverse_std = torch.rsqrt(variance + eps)

    mean_view = mean.reshape(out_channels, 1, 1, 1)
    inv_std_view = inverse_std.reshape(out_channels, 1, 1, 1)
    return [(weight - mean_view) * inv_std_view for weight in weight_shards]


def ws_conv_centralized(
    x: torch.Tensor,
    weight: torch.Tensor,
    bias: torch.Tensor | None = None,
    *,
    stride: int | tuple[int, ...] = 1,
    padding: int | tuple[int, ...] = 0,
    eps: float = 1e-5,
) -> torch.Tensor:
    """Single-copy Weight-Standardized convolution."""
    standardized = weight_standardize_centralized(weight, eps=eps)
    return F.conv2d(
        x, standardized, bias=bias, stride=stride, padding=padding
    )


def cross_shard_ws_conv(
    x_shards: Sequence[torch.Tensor],
    weight_shards: Sequence[torch.Tensor],
    bias: torch.Tensor | None = None,
    *,
    stride: int | tuple[int, ...] = 1,
    padding: int | tuple[int, ...] = 0,
    eps: float = 1e-5,
    reduce_partials=emulated_reduce_sum,
) -> torch.Tensor:
    """Input-channel-parallel WS convolution with cross-shard alignment.

    The WS moments are aligned via sufficient statistics; each shard runs a
    local convolution on its channel slice and the partial outputs are summed
    by the same cross-shard reduction.  A replicated ``bias`` (if given) is
    added once after the reduction.
    """
    standardized_weights = cross_shard_standardize_weights(
        weight_shards, eps=eps, reduce_partials=reduce_partials
    )
    partial_outputs = [
        F.conv2d(
            x_shard,
            standardized_weight,
            bias=None,
            stride=stride,
            padding=padding,
        )
        for x_shard, standardized_weight in zip(x_shards, standardized_weights)
    ]
    output = reduce_partials(partial_outputs)
    if bias is not None:
        output = output + bias.reshape(1, -1, 1, 1).to(output.dtype)
    return output
