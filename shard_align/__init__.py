"""Cross-shard GroupNorm and Weight Standardization alignment for CPU hosts.

When a channel axis is sliced across ``S`` tensor-parallel shards, a GroupNorm
group (or a convolution kernel fan-in) can cross shard boundaries.  Naive
per-shard moments then describe only a fragment of each group and the training
trajectory diverges within a few steps.

This package provides:

* :mod:`shard_align.partitions` -- deterministic channel/group/shard plans,
  including unequal ("non-divisible") group sizes.
* :mod:`shard_align.collectives` -- the cross-shard sum-reduction seam, with a
  differentiable single-process emulation used by the CPU test host.
* :mod:`shard_align.groupnorm` -- centralized reference GroupNorm and the
  cross-shard sufficient-statistics kernel.
* :mod:`shard_align.weight_standardization` -- centralized and cross-shard
  Weight Standardization plus the input-channel-parallel WS convolution.
* :mod:`shard_align.model` / :mod:`shard_align.host` -- matched single-copy
  reference and ``S``-shard aligned training hosts with a 15-step comparison.
* :mod:`shard_align.verify` -- command-line numerical acceptance runner.

The strict acceptance matrix runs in ``torch.float64`` on CPU and gates
forward outputs, every logical layer's weight gradients and the full loss
trajectory at ``1e-6`` max absolute error against the centralized reference.
"""

from .collectives import EmulatedShardWorld, ShardWorld, emulated_reduce_sum
from .configs import FULL_GRID_CASES, STRICT_CASES, AlignmentCase
from .groupnorm import (
    AlignedGroupNorm,
    cross_shard_group_norm,
    group_norm_centralized,
)
from .host import TOLERANCE, AlignmentReport, run_alignment
from .model import CentralizedAlignNet, ShardedAlignNet, build_matched_pair
from .partitions import (
    balanced_group_sizes,
    balanced_shard_sizes,
    group_shard_overlaps,
    normalize_group_sizes,
    segments_by_shard,
)
from .weight_standardization import (
    cross_shard_standardize_weights,
    cross_shard_ws_conv,
    weight_standardize_centralized,
    ws_conv_centralized,
)

__all__ = [
    "TOLERANCE",
    "AlignmentCase",
    "AlignmentReport",
    "AlignedGroupNorm",
    "CentralizedAlignNet",
    "EmulatedShardWorld",
    "FULL_GRID_CASES",
    "STRICT_CASES",
    "ShardWorld",
    "ShardedAlignNet",
    "balanced_group_sizes",
    "balanced_shard_sizes",
    "build_matched_pair",
    "cross_shard_group_norm",
    "cross_shard_standardize_weights",
    "cross_shard_ws_conv",
    "emulated_reduce_sum",
    "group_norm_centralized",
    "group_shard_overlaps",
    "normalize_group_sizes",
    "run_alignment",
    "segments_by_shard",
    "weight_standardize_centralized",
    "ws_conv_centralized",
]

__version__ = "0.1.0"
