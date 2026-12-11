"""Fixed-size MoCo momentum queues with global-step semantics."""

from __future__ import annotations

from typing import Any, Dict, Optional, Tuple

import torch
from torch import nn

from ._distributed import (
    InProcessReplicaGroup,
    acquire_in_process_group,
    collect_global_tail,
    distributed_ready,
    process_group_info,
)


def _resolve_dtype(dtype: Any) -> torch.dtype:
    if isinstance(dtype, torch.dtype):
        return dtype
    if isinstance(dtype, str):
        candidate = getattr(torch, dtype, None)
        if isinstance(candidate, torch.dtype):
            return candidate
    raise TypeError(f"unsupported dtype: {dtype!r}")


class MomentumQueue(nn.Module):
    """A fixed-capacity FIFO of detached momentum features.

    The queue stores exactly ``capacity * dim`` scalar values.  An update is a
    bulk, vectorized ring write: a batch larger than the queue keeps only its
    last ``capacity`` rows, and the pointer advances by the full global batch
    size modulo ``capacity``.

    Multi-replica mode has two transports:

    * an initialized PyTorch process group (``process_group=...``);
    * :class:`InProcessReplicaGroup` for CPU tests in one interpreter.

    If ``world_size > 1`` is supplied without a process group or explicit
    replica group, a process-local auto group is selected.  Its calls are
    synchronous and staged: all ranks must enqueue before any of them observes
    the completed queue transition.
    """

    def __init__(
        self,
        capacity: Optional[int] = None,
        dim: Optional[int] = None,
        *,
        feature_dim: Optional[int] = None,
        feat_dim: Optional[int] = None,
        queue_size: Optional[int] = None,
        K: Optional[int] = None,
        world_size: Optional[int] = None,
        rank: Optional[int] = None,
        num_replicas: Optional[int] = None,
        replica_id: Optional[int] = None,
        process_group: Any = None,
        group: Any = None,
        replica_group: Optional[InProcessReplicaGroup] = None,
        auto_group: bool = True,
        auto_group_key: Any = None,
        device: Any = "cpu",
        dtype: Any = torch.float32,
    ):
        super().__init__()

        capacities = [value for value in (capacity, queue_size, K) if value is not None]
        if not capacities:
            raise TypeError("capacity (or queue_size/K) is required")
        if len(set(int(value) for value in capacities)) != 1:
            raise ValueError("capacity aliases disagree")
        self.capacity = int(capacities[0])
        if self.capacity <= 0:
            raise ValueError("capacity must be positive")

        dims = [value for value in (dim, feature_dim, feat_dim) if value is not None]
        if not dims:
            raise TypeError("dim (or feature_dim/feat_dim) is required")
        if len(set(int(value) for value in dims)) != 1:
            raise ValueError("feature dimension aliases disagree")
        self.dim = int(dims[0])
        if self.dim <= 0:
            raise ValueError("feature dimension must be positive")

        if process_group is None and group is not None:
            process_group = group
        self.process_group = process_group

        pg_rank, pg_world_size = process_group_info(process_group)
        replica_counts = [
            value for value in (world_size, num_replicas) if value is not None
        ]
        if len(set(int(value) for value in replica_counts)) > 1:
            raise ValueError("world_size/num_replicas aliases disagree")
        if replica_counts:
            world_size = replica_counts[0]
        replica_ids = [value for value in (rank, replica_id) if value is not None]
        if len(set(int(value) for value in replica_ids)) > 1:
            raise ValueError("rank/replica_id aliases disagree")
        if replica_ids:
            rank = replica_ids[0]
        rank_auto = (
            rank is None
            and replica_group is None
            and not distributed_ready(process_group)
            and (world_size is not None and int(world_size) > 1)
        )
        if replica_group is not None:
            if world_size is None:
                world_size = replica_group.world_size
            if rank is None:
                rank = replica_group.next_free_rank()
        if world_size is None:
            world_size = pg_world_size
        if rank is None:
            rank = pg_rank
        self.world_size = int(world_size)
        self.rank = int(rank)
        if self.world_size < 1:
            raise ValueError("world_size must be positive")
        if not 0 <= self.rank < self.world_size:
            raise ValueError("rank outside world_size")

        self.dtype = _resolve_dtype(dtype)
        self.device = torch.device(device)
        self.register_buffer(
            "queue",
            torch.zeros(self.capacity, self.dim, dtype=self.dtype, device=self.device),
            persistent=True,
        )
        self.register_buffer(
            "queue_ptr",
            torch.zeros(1, dtype=torch.long, device=self.device),
            persistent=True,
        )
        self.register_buffer(
            "queue_count",
            torch.zeros(1, dtype=torch.long, device=self.device),
            persistent=True,
        )

        self.replica_group = replica_group
        if distributed_ready(process_group) and self.world_size != pg_world_size:
            raise ValueError("world_size does not match the process group")
        if distributed_ready(process_group) and self.rank != pg_rank:
            raise ValueError("rank does not match the process group")
        if (
            self.replica_group is None
            and self.world_size > 1
            and not distributed_ready(process_group)
            and auto_group
        ):
            self.replica_group = acquire_in_process_group(
                self.world_size,
                self.capacity,
                self.dim,
                self.dtype,
                self.device,
                auto_group_key,
            )

        if self.replica_group is not None:
            if self.replica_group.world_size != self.world_size:
                raise ValueError("replica group world_size mismatch")
            if rank_auto:
                self.rank = self.replica_group.next_free_rank()
            self.replica_group.register(self, self.rank)

    @property
    def ptr(self) -> int:
        return int(self.queue_ptr.item())

    @property
    def pointer(self) -> int:
        return self.ptr

    @property
    def K(self) -> int:
        return self.capacity

    @property
    def queue_size(self) -> int:
        return self.capacity

    @property
    def feature_dim(self) -> int:
        return self.dim

    @property
    def feat_dim(self) -> int:
        return self.dim

    @property
    def count(self) -> int:
        return int(self.queue_count.item())

    @property
    def num_filled(self) -> int:
        return self.count

    @property
    def filled(self) -> int:
        return self.count

    @property
    def features(self) -> torch.Tensor:
        return self.queue

    @property
    def memory(self) -> torch.Tensor:
        return self.queue

    @property
    def keys(self) -> torch.Tensor:
        return self.queue

    @property
    def is_full(self) -> bool:
        return self.count >= self.capacity

    def __len__(self) -> int:
        return self.count

    def _normalise_keys(self, keys: Any) -> torch.Tensor:
        if not isinstance(keys, torch.Tensor):
            keys = torch.as_tensor(keys)
        if keys.ndim == 0:
            keys = keys.reshape(1, 1)
        elif keys.ndim == 1:
            if keys.numel() == 0:
                keys = keys.new_zeros((0, self.dim))
            elif self.dim == 1:
                keys = keys.reshape(-1, 1)
            else:
                keys = keys.reshape(1, -1)
        elif keys.ndim != 2:
            raise ValueError("features must have shape [batch, dim]")

        if keys.shape[0] == 0 and keys.shape[1] == 0:
            keys = keys.new_zeros((0, self.dim))
        if keys.shape[1] != self.dim:
            raise ValueError(
                f"feature dimension mismatch: expected {self.dim}, got {keys.shape[1]}"
            )
        return keys.detach().to(device=self.queue.device, dtype=self.queue.dtype).contiguous()

    @torch.no_grad()
    def _apply_global_step(self, tail: torch.Tensor, total: int) -> None:
        """Apply one global enqueue whose tail is already in rank order."""

        total = int(total)
        if total <= 0:
            return
        expected = min(total, self.capacity)
        if tail.ndim != 2 or tail.shape[0] != expected or tail.shape[1] != self.dim:
            raise ValueError(
                f"expected a global tail of shape [{expected}, {self.dim}], "
                f"got {tuple(tail.shape)}"
            )

        old_ptr = self.ptr
        new_ptr = (old_ptr + total) % self.capacity
        if total >= self.capacity:
            # With a full overwrite, queue[new_ptr] is the oldest retained row.
            if new_ptr == 0:
                self.queue.copy_(tail)
            else:
                split = self.capacity - new_ptr
                self.queue[new_ptr:].copy_(tail[:split])
                self.queue[:new_ptr].copy_(tail[split:])
        else:
            space = self.capacity - old_ptr
            if total <= space:
                self.queue[old_ptr : old_ptr + total].copy_(tail)
            else:
                self.queue[old_ptr:].copy_(tail[:space])
                self.queue[: total - space].copy_(tail[space:])

        self.queue_ptr.fill_(new_ptr)
        self.queue_count.fill_(min(self.capacity, self.count + total))

    @torch.no_grad()
    def enqueue(self, keys: Any) -> None:
        """Enqueue one replica's current batch as part of one global step."""

        local_keys = self._normalise_keys(keys)
        if self.world_size == 1 and self.replica_group is None and not distributed_ready(
            self.process_group
        ):
            self._apply_global_step(
                local_keys[-self.capacity :],
                int(local_keys.shape[0]),
            )
            return

        if self.replica_group is not None:
            self.replica_group.submit_enqueue(self, self.rank, local_keys)
            return

        if distributed_ready(self.process_group):
            tail, total, _ = collect_global_tail(
                local_keys,
                self.capacity,
                self.process_group,
            )
            self._apply_global_step(tail, total)
            return

        raise RuntimeError(
            "multi-replica enqueue requires torch.distributed or an InProcessReplicaGroup"
        )

    @torch.no_grad()
    def enqueue_global(self, rank_batches: Any) -> None:
        """Apply one already-collected global batch in explicit rank order."""

        if isinstance(rank_batches, torch.Tensor):
            rank_batches = [rank_batches]
        batches = [self._normalise_keys(batch) for batch in rank_batches]
        if batches:
            keys = torch.cat(batches, dim=0)
        else:
            keys = self.queue.new_zeros((0, self.dim))
        self._apply_global_step(keys[-self.capacity :], int(keys.shape[0]))

    def dequeue_and_enqueue(self, keys: Any) -> None:
        """MoCo-compatible alias for :meth:`enqueue`."""

        self.enqueue(keys)

    def update(self, keys: Any) -> None:
        self.enqueue(keys)

    def push(self, keys: Any) -> None:
        self.enqueue(keys)

    @torch.no_grad()
    def initialize(self, keys: Any) -> None:
        """Reset and fill the queue in one bulk operation."""

        self.reset()
        self.enqueue(keys)

    @torch.no_grad()
    def reset(self) -> None:
        self.queue.zero_()
        self.queue_ptr.zero_()
        self.queue_count.zero_()

    def snapshot(self) -> Dict[str, Any]:
        return {
            "queue": self.queue.detach().clone(),
            "queue_ptr": self.ptr,
            "count": self.count,
        }

    def extra_repr(self) -> str:
        return (
            f"capacity={self.capacity}, dim={self.dim}, world_size={self.world_size}, "
            f"rank={self.rank}, ptr={self.ptr}, count={self.count}"
        )


DistributedMomentumQueue = MomentumQueue
DistributedMoCoQueue = MomentumQueue
DistributedQueue = MomentumQueue
MoCoQueue = MomentumQueue
NegativeQueue = MomentumQueue
RingQueue = MomentumQueue
FIFOQueue = MomentumQueue


def make_replica_queues(
    world_size: int,
    capacity: int,
    dim: int,
    **kwargs: Any,
) -> Tuple[InProcessReplicaGroup, list[MomentumQueue]]:
    """Create explicitly isolated in-process replicas.

    This avoids relying on the auto-group heuristic when several independent
    scenarios run in one process.
    """

    group = InProcessReplicaGroup(world_size)
    options = dict(kwargs)
    options.pop("replica_group", None)
    options.pop("auto_group", None)
    queues = [
        MomentumQueue(
            capacity=capacity,
            dim=dim,
            world_size=world_size,
            rank=rank,
            replica_group=group,
            auto_group=False,
            **options,
        )
        for rank in range(world_size)
    ]
    return group, queues


__all__ = [
    "DistributedMoCoQueue",
    "DistributedMomentumQueue",
    "DistributedQueue",
    "FIFOQueue",
    "MoCoQueue",
    "MomentumQueue",
    "NegativeQueue",
    "RingQueue",
    "make_replica_queues",
]
