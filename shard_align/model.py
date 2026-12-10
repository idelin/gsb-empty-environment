"""Matched centralized reference and cross-shard aligned training models.

Both networks implement the same small visual-generation block:

    WS Conv2d (input-channel parallel) -> aligned GroupNorm -> ReLU
    -> WS Conv2d (input-channel parallel) -> output

The centralized network owns the full logical parameters.  The sharded
network owns one :class:`ShardUnit` per tensor-parallel unit with contiguous
slices of every channel-axis parameter; its forward uses the alignment
kernels so straddling GN groups and straddling WS fan-ins get global
statistics.  Shard parameters are initialized by slicing the reference
parameters, so the two hosts start from bit-identical logical weights.
"""

from __future__ import annotations

import math

import torch
import torch.nn.functional as F
from torch import nn

from .collectives import EmulatedShardWorld, ShardWorld
from .configs import AlignmentCase
from .groupnorm import AlignedGroupNorm
from .weight_standardization import cross_shard_ws_conv, ws_conv_centralized


KERNEL_SIZE = 3
CONV_PADDING = 1


class CentralizedAlignNet(nn.Module):
    """Single-copy centralized reference implementation."""

    def __init__(self, case: AlignmentCase) -> None:
        super().__init__()
        self.case = case
        channels = case.channels
        out_channels = case.out_channels
        fan_in = channels * KERNEL_SIZE * KERNEL_SIZE

        init_generator = torch.Generator(device="cpu").manual_seed(case.seed)
        weight_scale = 1.0 / math.sqrt(fan_in)
        self.w1 = nn.Parameter(
            torch.randn(
                channels,
                channels,
                KERNEL_SIZE,
                KERNEL_SIZE,
                generator=init_generator,
                dtype=case.dtype,
            )
            * weight_scale
        )
        self.b1 = nn.Parameter(torch.zeros(channels, dtype=case.dtype))
        self.gn = AlignedGroupNorm(
            channels,
            group_sizes=case.group_sizes,
            eps=case.eps,
            dtype=case.dtype,
        )
        self.w2 = nn.Parameter(
            torch.randn(
                out_channels,
                channels,
                KERNEL_SIZE,
                KERNEL_SIZE,
                generator=init_generator,
                dtype=case.dtype,
            )
            * weight_scale
        )
        self.b2 = nn.Parameter(torch.zeros(out_channels, dtype=case.dtype))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        hidden = ws_conv_centralized(
            x,
            self.w1,
            self.b1,
            padding=CONV_PADDING,
            eps=self.case.eps,
        )
        hidden = self.gn(hidden)
        hidden = F.relu(hidden)
        output = ws_conv_centralized(
            hidden,
            self.w2,
            self.b2,
            padding=CONV_PADDING,
            eps=self.case.eps,
        )
        return output


class ShardUnit(nn.Module):
    """Local parameter slices of one tensor-parallel shard."""

    def __init__(
        self,
        rank: int,
        channel_count: int,
        w1_slice: torch.Tensor,
        gn_weight_slice: torch.Tensor,
        gn_bias_slice: torch.Tensor,
        w2_slice: torch.Tensor,
    ) -> None:
        super().__init__()
        self.rank = int(rank)
        self.channel_count = int(channel_count)
        self.w1 = nn.Parameter(w1_slice)
        self.gn_weight = nn.Parameter(gn_weight_slice)
        self.gn_bias = nn.Parameter(gn_bias_slice)
        self.w2 = nn.Parameter(w2_slice)


class ShardedAlignNet(nn.Module):
    """S-shard aligned model emulated in one CPU process.

    The channel axis of the input/GroupNorm and the input-channel axis of
    both convolution kernels use the same contiguous shard plan.  Conv
    output-channel biases are replicated logical parameters applied after
    the cross-shard activation reduction.
    """

    def __init__(
        self,
        case: AlignmentCase,
        reference: CentralizedAlignNet,
        world: ShardWorld | None = None,
    ) -> None:
        super().__init__()
        self.case = case
        self.shard_sizes: tuple[int, ...] = case.shard_sizes
        if world is None:
            world = EmulatedShardWorld(case.num_shards)
        if world.num_shards != case.num_shards:
            raise ValueError(
                f"world has {world.num_shards} shards but case requires "
                f"{case.num_shards}"
            )
        self.world = world

        units: list[ShardUnit] = []
        channel_start = 0
        for rank, channel_count in enumerate(self.shard_sizes):
            channel_end = channel_start + channel_count
            units.append(
                ShardUnit(
                    rank=rank,
                    channel_count=channel_count,
                    w1_slice=reference.w1[:, channel_start:channel_end, :, :]
                    .detach()
                    .clone(),
                    gn_weight_slice=reference.gn.weight[
                        channel_start:channel_end
                    ]
                    .detach()
                    .clone(),
                    gn_bias_slice=reference.gn.bias[channel_start:channel_end]
                    .detach()
                    .clone(),
                    w2_slice=reference.w2[:, channel_start:channel_end, :, :]
                    .detach()
                    .clone(),
                )
            )
            channel_start = channel_end
        self.shards = nn.ModuleList(units)
        self.b1 = nn.Parameter(reference.b1.detach().clone())
        self.b2 = nn.Parameter(reference.b2.detach().clone())

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        case = self.case
        sections = list(self.shard_sizes)
        x_shards = list(x.split(sections, dim=1))
        reduce_partials = self.world.reduce

        first_partials = cross_shard_ws_conv(
            x_shards,
            [unit.w1 for unit in self.shards],
            bias=None,
            padding=CONV_PADDING,
            eps=case.eps,
            reduce_partials=reduce_partials,
        )
        hidden = first_partials + self.b1.reshape(1, -1, 1, 1)

        hidden_shards = list(hidden.split(sections, dim=1))
        normalized_shards = cross_shard_group_norm(
            hidden_shards,
            weight_shards=[unit.gn_weight for unit in self.shards],
            bias_shards=[unit.gn_bias for unit in self.shards],
            shard_sizes=self.shard_sizes,
            group_sizes=case.group_sizes,
            reduce_partials=reduce_partials,
            eps=case.eps,
        )
        activated_shards = [F.relu(shard_output) for shard_output in normalized_shards]

        output = cross_shard_ws_conv(
            activated_shards,
            [unit.w2 for unit in self.shards],
            bias=None,
            padding=CONV_PADDING,
            eps=case.eps,
            reduce_partials=reduce_partials,
        )
        output = output + self.b2.reshape(1, -1, 1, 1)
        return output


def build_matched_pair(
    case: AlignmentCase,
) -> tuple[CentralizedAlignNet, ShardedAlignNet]:
    """Build a reference and a sharded model with identical logical init."""
    reference = CentralizedAlignNet(case)
    sharded = ShardedAlignNet(case, reference)
    return reference, sharded
