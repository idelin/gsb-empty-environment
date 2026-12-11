"""Small distributed helpers shared by the mixed-precision components."""

from __future__ import annotations

from typing import Optional

import torch
import torch.distributed as dist


def distributed_is_ready(group: Optional[dist.ProcessGroup] = None) -> bool:
    if not dist.is_available():
        return False
    if group is not None:
        return dist.is_initialized()
    return dist.is_initialized()


def world_size(group: Optional[dist.ProcessGroup] = None) -> int:
    if not distributed_is_ready(group):
        if group is not None:
            raise RuntimeError("a process group was supplied but torch.distributed is not initialized")
        return 1
    return dist.get_world_size(group=group)


def rank(group: Optional[dist.ProcessGroup] = None) -> int:
    if not distributed_is_ready(group):
        return 0
    return dist.get_rank(group=group)


def _group_source_rank(group: Optional[dist.ProcessGroup]) -> int:
    if group is None:
        return 0
    get_global_rank = getattr(dist, "get_global_rank", None)
    if get_global_rank is not None:
        return get_global_rank(group, 0)
    ranks = dist.get_process_group_ranks(group)
    return ranks[0]


def broadcast_cpu_tensor(tensor: torch.Tensor, group: Optional[dist.ProcessGroup] = None) -> None:
    """Broadcast a CPU tensor from the first rank in ``group``."""

    if world_size(group) <= 1:
        return
    dist.broadcast(tensor, src=_group_source_rank(group), group=group)


def reduce_overflow(
    local_overflow: bool,
    group: Optional[dist.ProcessGroup] = None,
) -> bool:
    """Return the logical OR of ``local_overflow`` over all replicas.

    Uses CPU int32 traffic so this works with the gloo backend and never
    requires a CUDA device.
    """

    if world_size(group) <= 1:
        return bool(local_overflow)
    flag = torch.tensor([1 if local_overflow else 0], dtype=torch.int32)
    dist.all_reduce(flag, op=dist.ReduceOp.MAX, group=group)
    return bool(flag.item())


def reduce_overflow_and_count(
    local_overflow: bool,
    local_count: int,
    group: Optional[dist.ProcessGroup] = None,
) -> tuple[bool, int]:
    """Synchronize an overflow flag and a micro-batch count in one collective."""

    count = max(0, int(local_count))
    if world_size(group) <= 1:
        return bool(local_overflow), count
    stats = torch.tensor(
        [1 if local_overflow else 0, count],
        dtype=torch.int64,
    )
    dist.all_reduce(stats, op=dist.ReduceOp.SUM, group=group)
    return bool(int(stats[0].item())), int(stats[1].item())


def all_reduce_sum(tensor: torch.Tensor, group: Optional[dist.ProcessGroup] = None) -> None:
    if world_size(group) <= 1:
        return
    dist.all_reduce(tensor, op=dist.ReduceOp.SUM, group=group)


def all_reduce_mean(
    tensors: list[torch.Tensor],
    group: Optional[dist.ProcessGroup] = None,
) -> None:
    """In-place mean of ``tensors`` over replicas.

    Each tensor is reduced separately. This avoids materializing a second
    full-precision flat copy of the model.
    """

    replicas = world_size(group)
    for tensor in tensors:
        all_reduce_sum(tensor, group=group)
        if replicas > 1:
            tensor.div_(float(replicas))


__all__ = [
    "all_reduce_mean",
    "all_reduce_sum",
    "broadcast_cpu_tensor",
    "distributed_is_ready",
    "rank",
    "reduce_overflow",
    "reduce_overflow_and_count",
    "world_size",
]
