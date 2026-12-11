"""Scalar collectives used by the sharded optimizer.

The optimizer never gathers parameters or gradients.  The only values that
cross shard boundaries are one small scalar vector per optimizer step:

``[found_inf, local_squared_norm]``

Everything else (parameters, gradients, first and second moments) stays in
the shard that owns it.
"""

from __future__ import annotations

import threading
import weakref
from typing import Optional

import torch


_DEFAULT_LOCAL_GROUPS = weakref.WeakValueDictionary()


class Collective:
    """Minimal collective interface required by the optimizer."""

    world_size: int = 1
    rank: int = 0

    def all_reduce_sum_(self, tensor: torch.Tensor) -> torch.Tensor:
        return tensor

    def all_reduce_max_(self, tensor: torch.Tensor) -> torch.Tensor:
        return tensor

    def broadcast_(self, tensor: torch.Tensor, src: int) -> torch.Tensor:
        return tensor

    def barrier(self) -> None:
        return None


class NullCollective(Collective):
    """Single-shard collective (all operations are no-ops)."""

    def __init__(self) -> None:
        self.world_size = 1
        self.rank = 0


class TorchDistributedCollective(Collective):
    """Adapter for :mod:`torch.distributed` (Gloo is sufficient on CPU)."""

    def __init__(self, process_group=None) -> None:
        if not torch.distributed.is_available():
            raise RuntimeError("torch.distributed is not available in this build")
        if not torch.distributed.is_initialized():
            raise RuntimeError(
                "torch.distributed must be initialized before constructing "
                "TorchDistributedCollective"
            )
        self._group = process_group
        self.rank = torch.distributed.get_rank(group=process_group)
        self.world_size = torch.distributed.get_world_size(group=process_group)

    def all_reduce_sum_(self, tensor: torch.Tensor) -> torch.Tensor:
        torch.distributed.all_reduce(
            tensor, op=torch.distributed.ReduceOp.SUM, group=self._group
        )
        return tensor

    def all_reduce_max_(self, tensor: torch.Tensor) -> torch.Tensor:
        torch.distributed.all_reduce(
            tensor, op=torch.distributed.ReduceOp.MAX, group=self._group
        )
        return tensor

    def broadcast_(self, tensor: torch.Tensor, src: int) -> torch.Tensor:
        torch.distributed.broadcast(tensor, src=src, group=self._group)
        return tensor

    def barrier(self) -> None:
        torch.distributed.barrier(group=self._group)


class LocalCollectiveGroup:
    """Shared reduction state for a set of thread-based rank handles."""

    def __init__(self, world_size: int) -> None:
        if world_size < 1:
            raise ValueError("world_size must be >= 1")
        self.world_size = int(world_size)
        self._condition = threading.Condition()
        self._arrived = 0
        self._generation = 0
        self._buffers: list[Optional[torch.Tensor]] = [None] * self.world_size
        self._results: dict[int, torch.Tensor] = {}
        self._op: Optional[str] = None

    def reduce(self, tensor: torch.Tensor, op: str, rank: int) -> torch.Tensor:
        if self.world_size == 1:
            return tensor
        with self._condition:
            generation = self._generation
            self._buffers[rank] = tensor.detach().clone()
            self._arrived += 1
            if self._op is None:
                self._op = op
            elif self._op != op:
                raise RuntimeError("collective operations must be called in the same order")

            if self._arrived == self.world_size:
                reduced = self._buffers[0].clone()
                for other in self._buffers[1:]:
                    if op == "sum":
                        reduced.add_(other)
                    elif op == "max":
                        reduced.copy_(torch.maximum(reduced, other))
                    else:  # pragma: no cover - defensive
                        raise RuntimeError(f"unknown reduction: {op}")
                self._results[generation] = reduced
                self._buffers = [None] * self.world_size
                self._arrived = 0
                self._op = None
                self._generation += 1
                self._condition.notify_all()
            else:
                self._condition.wait_for(lambda: self._generation > generation)
            result = self._results.pop(generation)
            tensor.copy_(result)
            return tensor


class LocalCollective(Collective):
    """Thread-based in-process collective for rank-local shard objects.

    This is useful for testing several ``ShardedAdamW(..., shard_index=i)``
    instances on one CPU.  Every participating rank must enter the same
    collective in the same order.  Handles for one group share a
    :class:`LocalCollectiveGroup`, so rank handles can be created independently.
    For lock-step execution from a single Python thread use
    :class:`sharded_adamw.ShardedAdamW` without a ``shard_index`` instead (it
    orchestrates the shards internally and never blocks).
    """

    def __init__(
        self,
        world_size: int,
        rank: int,
        group: Optional[LocalCollectiveGroup] = None,
    ) -> None:
        if world_size < 1:
            raise ValueError("world_size must be >= 1")
        if not 0 <= rank < world_size:
            raise ValueError("rank must satisfy 0 <= rank < world_size")
        if group is None:
            group = _DEFAULT_LOCAL_GROUPS.get(world_size)
            if group is None:
                group = LocalCollectiveGroup(world_size)
                _DEFAULT_LOCAL_GROUPS[world_size] = group
        elif group.world_size != world_size:
            raise ValueError("collective group world_size mismatch")
        self.world_size = int(world_size)
        self.rank = int(rank)
        self.group = group

    def all_reduce_sum_(self, tensor: torch.Tensor) -> torch.Tensor:
        return self.group.reduce(tensor, "sum", self.rank)

    def all_reduce_max_(self, tensor: torch.Tensor) -> torch.Tensor:
        return self.group.reduce(tensor, "max", self.rank)

    def barrier(self) -> None:
        if self.world_size == 1:
            return
        self.group.reduce(torch.zeros(1), "sum", self.rank)


def make_collective(process_group=None) -> Collective:
    """Return a distributed collective when initialized, else a null one."""

    if torch.distributed.is_available() and torch.distributed.is_initialized():
        return TorchDistributedCollective(process_group=process_group)
    return NullCollective()
