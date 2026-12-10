"""Kernel-level alignment tests and the regression negative control."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import pytest
import torch

from shard_align.groupnorm import cross_shard_group_norm, group_norm_centralized
from shard_align.partitions import (
    balanced_shard_sizes,
    segments_by_shard,
)
from shard_align.weight_standardization import (
    cross_shard_standardize_weights,
    weight_standardize_centralized,
)

FP64_KERNEL_TOL = 1e-10


KERNEL_GRID = [
    (8, (4, 4), 1),
    (8, (4, 4), 3),
    (10, (3, 3, 2, 2), 4),
    (10, (3, 3, 2, 2), 5),
    (12, (4, 4, 4), 4),
    (12, (4, 4, 4), 8),
    (15, (3, 3, 3, 3, 3), 4),
    (16, (5, 5, 6), 3),
    (16, (4, 4, 4, 4), 3),
    (24, (6, 6, 6, 6), 7),
    (24, (3,) * 8, 5),
    (32, (8, 8, 8, 8), 8),
]


@pytest.mark.parametrize("channels,group_sizes,num_shards", KERNEL_GRID)
def test_cross_shard_group_norm_matches_reference(
    channels: int, group_sizes: tuple[int, ...], num_shards: int
) -> None:
    generator = torch.Generator(device="cpu").manual_seed(1000 + channels + num_shards)
    shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
    x = torch.randn(2, channels, 8, 8, generator=generator, dtype=torch.float64)
    weight = torch.randn(channels, generator=generator, dtype=torch.float64)
    bias = torch.randn(channels, generator=generator, dtype=torch.float64)

    reference = group_norm_centralized(
        x, weight, bias, group_sizes=group_sizes, eps=1e-5
    )
    x_shards = list(x.split(list(shard_sizes), dim=1))
    starts = []
    cursor = 0
    for size in shard_sizes:
        starts.append((cursor, cursor + size))
        cursor += size
    weight_shards = [weight[start:end] for start, end in starts]
    bias_shards = [bias[start:end] for start, end in starts]

    sharded_parts = cross_shard_group_norm(
        x_shards,
        weight_shards,
        bias_shards,
        shard_sizes=shard_sizes,
        group_sizes=group_sizes,
        eps=1e-5,
    )
    sharded = torch.cat(sharded_parts, dim=1)

    error = (reference - sharded).abs().max().item()
    assert error <= FP64_KERNEL_TOL, f"GN max abs error {error}"


@pytest.mark.parametrize("channels,num_shards", [(8, 3), (10, 5), (16, 3), (24, 7), (32, 8)])
def test_cross_shard_weight_standardization_matches_reference(
    channels: int, num_shards: int
) -> None:
    generator = torch.Generator(device="cpu").manual_seed(2000 + channels + num_shards)
    out_channels = 8
    shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
    weight = torch.randn(
        out_channels, channels, 3, 3, generator=generator, dtype=torch.float64
    )
    reference = weight_standardize_centralized(weight, eps=1e-5)
    weight_shards = [
        weight[:, start:end, :, :]
        for start, end in _ranges(shard_sizes)
    ]
    sharded = torch.cat(
        cross_shard_standardize_weights(weight_shards, eps=1e-5), dim=1
    )
    error = (reference - sharded).abs().max().item()
    assert error <= FP64_KERNEL_TOL, f"WS max abs error {error}"


def test_cross_shard_ws_gradient_matches_reference() -> None:
    channels, num_shards, out_channels = 16, 3, 8
    shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
    generator = torch.Generator(device="cpu").manual_seed(31337)
    full_weight = torch.randn(
        out_channels, channels, 3, 3, generator=generator, dtype=torch.float64
    )
    reference_weight = full_weight.detach().clone().requires_grad_(True)
    reference_std = weight_standardize_centralized(reference_weight, eps=1e-5)
    reference_loss = reference_std.pow(2).sum()
    reference_loss.backward()

    shard_weights = [
        full_weight[:, start:end, :, :]
        .detach()
        .clone()
        .requires_grad_(True)
        for start, end in _ranges(shard_sizes)
    ]
    shard_std = cross_shard_standardize_weights(shard_weights, eps=1e-5)
    shard_loss = torch.cat(shard_std, dim=1).pow(2).sum()
    shard_loss.backward()
    assembled_grad = torch.cat([weight.grad for weight in shard_weights], dim=1)

    error = (reference_weight.grad - assembled_grad).abs().max().item()
    assert error <= 1e-9, f"WS gradient max abs error {error}"


def test_cross_shard_group_norm_is_differentiable() -> None:
    channels = 16
    group_sizes = (4, 4, 4, 4)
    shard_sizes = tuple(balanced_shard_sizes(channels, 3))
    x0 = torch.randn(2, 6, 8, 8, dtype=torch.float64, requires_grad=True)
    x1 = torch.randn(2, 5, 8, 8, dtype=torch.float64, requires_grad=True)
    x2 = torch.randn(2, 5, 8, 8, dtype=torch.float64, requires_grad=True)
    w0 = torch.ones(6, dtype=torch.float64, requires_grad=True)
    w1 = torch.ones(5, dtype=torch.float64, requires_grad=True)
    w2 = torch.ones(5, dtype=torch.float64, requires_grad=True)
    b0 = torch.zeros(6, dtype=torch.float64, requires_grad=True)
    b1 = torch.zeros(5, dtype=torch.float64, requires_grad=True)
    b2 = torch.zeros(5, dtype=torch.float64, requires_grad=True)

    def gn_function(x_a, x_b, x_c, w_a, w_b, w_c, b_a, b_b, b_c):
        outputs = cross_shard_group_norm(
            [x_a, x_b, x_c],
            [w_a, w_b, w_c],
            [b_a, b_b, b_c],
            shard_sizes=shard_sizes,
            group_sizes=group_sizes,
            eps=1e-5,
        )
        return torch.cat(outputs, dim=1)

    torch.autograd.gradcheck(
        gn_function,
        (x0, x1, x2, w0, w1, w2, b0, b1, b2),
        eps=1e-6,
        atol=1e-5,
        rtol=1e-5,
    )


def naive_sharded_group_norm(
    x_shards: list[torch.Tensor],
    weight_shards: list[torch.Tensor],
    bias_shards: list[torch.Tensor],
    shard_sizes: tuple[int, ...],
    group_sizes: tuple[int, ...],
    eps: float = 1e-5,
) -> list[torch.Tensor]:
    """Deliberately buggy baseline: per-segment local moments only.

    Each shard normalizes a group fragment with statistics computed from
    that fragment alone -- the exact failure mode described in the task.
    """
    plan = segments_by_shard(shard_sizes, group_sizes)
    outputs: list[torch.Tensor] = []
    for shard_rank, x_shard in enumerate(x_shards):
        local_channels = shard_sizes[shard_rank]
        batch = x_shard.shape[0]
        length = x_shard.shape[2] * x_shard.shape[3]
        flat = x_shard.reshape(batch, local_channels, length)
        pieces = []
        for overlap in plan[shard_rank]:
            segment = flat[:, overlap.local_start : overlap.local_end, :]
            mean = segment.mean(dim=(1, 2), keepdim=True)
            variance = segment.var(dim=(1, 2), unbiased=False, keepdim=True)
            normalized = (segment - mean) * torch.rsqrt(variance + eps)
            local_slice = slice(overlap.local_start, overlap.local_end)
            normalized = normalized * weight_shards[shard_rank][local_slice].reshape(
                1, overlap.length, 1
            )
            normalized = normalized + bias_shards[shard_rank][local_slice].reshape(
                1, overlap.length, 1
            )
            pieces.append(normalized)
        outputs.append(torch.cat(pieces, dim=1).reshape(x_shard.shape))
    return outputs


def test_naive_local_stats_diverge_but_aligned_does_not() -> None:
    # Headline regression: C=16, groups of 4, S=3 slices [6,5,5] split
    # groups 1 and 2 across shard boundaries.
    channels, num_shards = 16, 3
    group_sizes = (4, 4, 4, 4)
    shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
    generator = torch.Generator(device="cpu").manual_seed(777)
    x = torch.randn(2, channels, 8, 8, generator=generator, dtype=torch.float64)
    weight = torch.randn(channels, generator=generator, dtype=torch.float64)
    bias = torch.randn(channels, generator=generator, dtype=torch.float64)
    reference = group_norm_centralized(
        x, weight, bias, group_sizes=group_sizes, eps=1e-5
    )
    x_shards = list(x.split(list(shard_sizes), dim=1))
    weight_shards = [weight[start:end] for start, end in _ranges(shard_sizes)]
    bias_shards = [bias[start:end] for start, end in _ranges(shard_sizes)]

    aligned = torch.cat(
        cross_shard_group_norm(
            x_shards,
            weight_shards,
            bias_shards,
            shard_sizes=shard_sizes,
            group_sizes=group_sizes,
            eps=1e-5,
        ),
        dim=1,
    )
    naive = torch.cat(
        naive_sharded_group_norm(
            x_shards,
            weight_shards,
            bias_shards,
            shard_sizes,
            group_sizes,
        ),
        dim=1,
    )

    aligned_error = (reference - aligned).abs().max().item()
    naive_error = (reference - naive).abs().max().item()
    assert aligned_error <= FP64_KERNEL_TOL
    assert naive_error > 1e-3, (
        f"negative control should expose the straddling bug, got {naive_error}"
    )


def _ranges(sizes: tuple[int, ...]) -> list[tuple[int, int]]:
    ranges: list[tuple[int, int]] = []
    start = 0
    for size in sizes:
        ranges.append((start, start + size))
        start += size
    return ranges
