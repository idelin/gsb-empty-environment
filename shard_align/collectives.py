"""Cross-shard reduction seam for the alignment kernels.

The alignment protocol only needs a sum of per-shard partial statistics
(sufficient statistics: channel/spatial sums and sum-of-squares, plus the
known element count).  In the single-process CPU verification host all shards
are emulated as tensor slices in one graph, so
:func:`emulated_reduce_sum` stacks the partials and sums them; this op is
differentiable and lets PyTorch autograd route gradients across shards exactly
like a differentiable all-reduce.

For a real multi-process host, replace the reduction with
``torch.distributed.all_reduce`` (or ``torch.distributed.nn.functional
.all_reduce`` when gradients must traverse the collective) on the same
``[N, G]`` / ``[OutC]`` statistic tensors.
"""

from __future__ import annotations

from typing import Callable, Sequence

import torch

ReducePartials = Callable[[Sequence[torch.Tensor]], torch.Tensor]


def emulated_reduce_sum(partials: Sequence[torch.Tensor]) -> torch.Tensor:
    """Sum a list of equal-shape per-shard tensors in one CPU process."""
    partials = list(partials)
    if not partials:
        raise ValueError("emulated_reduce_sum requires at least one partial")
    return torch.stack(partials, dim=0).sum(dim=0)


class ShardWorld:
    """Number of shards plus the collective used to combine partial stats."""

    def __init__(
        self,
        num_shards: int,
        reduce_partials: ReducePartials | None = None,
    ) -> None:
        if not isinstance(num_shards, int) or num_shards < 1:
            raise ValueError(f"num_shards must be a positive int, got {num_shards!r}")
        self.num_shards = num_shards
        self.reduce_partials: ReducePartials = (
            reduce_partials or emulated_reduce_sum
        )

    def reduce(self, partials: Sequence[torch.Tensor]) -> torch.Tensor:
        return self.reduce_partials(partials)


class EmulatedShardWorld(ShardWorld):
    """Single-process world that emulates ``num_shards`` CPU tensor units."""

    def __init__(self, num_shards: int) -> None:
        super().__init__(num_shards, emulated_reduce_sum)


def dist_all_reduce_sum(local: torch.Tensor, group=None) -> torch.Tensor:
    """Production helper: in-place SUM all-reduce of one rank's partial.

    The caller must initialize ``torch.distributed`` (CPU/gloo or CPU-only
    process group).  Prefer the functional all-reduce variant inside a
    differentiable training graph.
    """
    import torch.distributed as dist

    if not dist.is_available() or not dist.is_initialized():
        raise RuntimeError(
            "torch.distributed is not initialized; use EmulatedShardWorld for "
            "the single-process CPU numerical suite"
        )
    dist.all_reduce(local, op=dist.ReduceOp.SUM, group=group)
    return local
