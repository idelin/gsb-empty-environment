"""Distributed MoCo contrastive objectives and gradient reducers."""

from __future__ import annotations

from typing import Any, Optional, Sequence

import torch
import torch.nn.functional as F
from torch import nn

from ._distributed import (
    InProcessReplicaGroup,
    all_gather_ordered,
    all_reduce_gradients,
    average_gradients,
    distributed_ready,
    process_group_info,
)


def _queue_matrix(queue: Any) -> Optional[torch.Tensor]:
    if queue is None:
        return None
    if isinstance(queue, torch.Tensor):
        return queue
    for name in ("queue", "features", "memory", "keys"):
        value = getattr(queue, name, None)
        if isinstance(value, torch.Tensor):
            return value
    raise TypeError("queue must be a tensor or expose a queue/features tensor")


def _normalise_scale(reduction: str) -> str:
    value = reduction.lower().replace("-", "_")
    aliases = {
        "sum": "sum",
        "global_sum": "sum",
        "mean": "mean",
        "global_mean": "mean",
        "ddp": "mean",
        "ddp_mean": "mean",
        "local_mean": "local_mean",
        "none": "none",
    }
    if value not in aliases:
        raise ValueError(
            "reduction must be one of: sum, global_sum, mean, global_mean, ddp, "
            "local_mean, none"
        )
    return aliases[value]


def distributed_info_nce_loss(
    queries: torch.Tensor,
    keys: torch.Tensor,
    *,
    queue: Any = None,
    temperature: float = 0.07,
    world_size: Optional[int] = None,
    rank: Optional[int] = None,
    process_group: Any = None,
    reduction: str = "mean",
    keys_global: Optional[torch.Tensor] = None,
    all_rank_keys: Optional[Sequence[torch.Tensor]] = None,
    global_sizes: Optional[Sequence[int]] = None,
    local_offset: Optional[int] = None,
    gather_keys: bool = True,
) -> torch.Tensor:
    """InfoNCE over the current global batch plus an optional MoCo queue.

    The global current batch is assembled in rank order.  ``queries`` are this
    replica's anchors and ``keys`` are this replica's matching momentum
    features, so the positive for local row ``j`` is row
    ``local_offset + j`` of the ordered global key tensor.

    ``reduction`` controls how local losses combine:

    * ``"sum"``: local loss is ``sum(local terms) / global_batch_size``.
      Summing this scalar over ranks gives the single-machine global mean loss.
    * ``"mean"`` (default): local loss is multiplied by ``world_size``.
      Averaging (the default DDP behavior) gives the global mean loss.
    * ``"local_mean"``: ordinary per-replica mean, useful for diagnostics but
      not equivalent for unequal micro-batch sizes.
    * ``"none"``: unscaled per-anchor losses.
    """

    if temperature <= 0:
        raise ValueError("temperature must be positive")
    if queries.ndim != 2 or keys.ndim != 2:
        raise ValueError("queries and keys must have shape [batch, dim]")
    if queries.shape[1] != keys.shape[1]:
        raise ValueError("queries and keys must have the same feature dimension")

    mode = _normalise_scale(reduction)
    pg_rank, pg_world_size = process_group_info(process_group)
    if rank is None:
        rank = pg_rank
    if world_size is None:
        world_size = pg_world_size
    world_size = int(world_size)
    rank = int(rank)
    if world_size < 1:
        raise ValueError("world_size must be positive")
    if not 0 <= rank < world_size:
        raise ValueError("rank outside world_size")
    if distributed_ready(process_group) and world_size != pg_world_size:
        raise ValueError("world_size does not match the process group")
    if distributed_ready(process_group) and rank != pg_rank:
        raise ValueError("rank does not match the process group")

    if all_rank_keys is not None:
        if keys_global is not None:
            raise ValueError("pass only one of keys_global and all_rank_keys")
        rank_keys = list(all_rank_keys)
        if not rank_keys:
            keys_global = keys.new_zeros((0, keys.shape[1]))
        else:
            keys_global = torch.cat(rank_keys, dim=0)
        if local_offset is None and rank <= len(rank_keys):
            local_offset = int(
                sum(int(item.shape[0]) for item in rank_keys[:rank])
            )
    elif keys_global is None and gather_keys:
        if distributed_ready(process_group):
            keys_global, sizes = all_gather_ordered(keys, process_group)
            if local_offset is None:
                local_offset = int(sum(sizes[:rank]))
        else:
            keys_global = keys

    if keys_global is None:
        keys_global = keys
    if keys_global.ndim != 2 or keys_global.shape[1] != queries.shape[1]:
        raise ValueError("keys_global has an incompatible shape")

    global_batch_size = int(keys_global.shape[0])
    local_batch_size = int(queries.shape[0])
    if local_offset is None and global_sizes is not None:
        sizes = [int(value) for value in global_sizes]
        if len(sizes) != world_size:
            raise ValueError("global_sizes must have one entry per replica")
        local_offset = int(sum(sizes[:rank]))
    if local_offset is None:
        local_offset = rank * local_batch_size
    local_offset = int(local_offset)
    if local_offset < 0 or local_offset + local_batch_size > global_batch_size:
        raise ValueError("local_offset is inconsistent with the global key batch")

    if local_batch_size == 0:
        return queries.sum() * 0.0
    if global_batch_size == 0:
        return queries.sum() * 0.0

    labels = torch.arange(
        local_offset,
        local_offset + local_batch_size,
        device=queries.device,
        dtype=torch.long,
    )
    logits = torch.mm(queries, keys_global.t()) / float(temperature)
    queue_matrix = _queue_matrix(queue)
    if queue_matrix is not None and queue_matrix.numel():
        queue_matrix = queue_matrix.detach()
        if queue_matrix.ndim != 2 or queue_matrix.shape[1] != queries.shape[1]:
            raise ValueError("queue has an incompatible feature dimension")
        if queue_matrix.device != queries.device or queue_matrix.dtype != queries.dtype:
            queue_matrix = queue_matrix.to(device=queries.device, dtype=queries.dtype)
        logits = torch.cat(
            (logits, torch.mm(queries, queue_matrix.t()) / float(temperature)),
            dim=1,
        )

    per_anchor = F.cross_entropy(logits, labels, reduction="none")
    if mode == "none":
        return per_anchor

    local_sum = per_anchor.sum()
    if mode == "sum":
        return local_sum / float(global_batch_size)
    if mode == "mean":
        return local_sum * (float(world_size) / float(global_batch_size))
    return local_sum / float(local_batch_size)


def global_info_nce_loss(
    queries: torch.Tensor,
    keys: torch.Tensor,
    **kwargs: Any,
) -> torch.Tensor:
    """Alias with an explicit global-step name."""

    return distributed_info_nce_loss(queries, keys, **kwargs)


def moco_contrastive_loss(
    queries: torch.Tensor,
    keys: torch.Tensor,
    queue: Any = None,
    *,
    temperature: float = 0.07,
    **kwargs: Any,
) -> torch.Tensor:
    """Convenience wrapper with queue as a positional argument."""

    return distributed_info_nce_loss(
        queries,
        keys,
        queue=queue,
        temperature=temperature,
        **kwargs,
    )


def info_nce_loss(
    queries: torch.Tensor,
    keys: torch.Tensor,
    **kwargs: Any,
) -> torch.Tensor:
    return distributed_info_nce_loss(queries, keys, **kwargs)


global_contrastive_loss = distributed_info_nce_loss
distributed_contrastive_loss = distributed_info_nce_loss


class DistributedContrastiveLoss(nn.Module):
    """Module wrapper around :func:`distributed_info_nce_loss`."""

    def __init__(
        self,
        temperature: float = 0.07,
        *,
        reduction: str = "mean",
        world_size: Optional[int] = None,
        rank: Optional[int] = None,
        process_group: Any = None,
    ):
        super().__init__()
        self.temperature = float(temperature)
        self.reduction = reduction
        if world_size is None or rank is None:
            pg_rank, pg_world_size = process_group_info(process_group)
            world_size = pg_world_size if world_size is None else world_size
            rank = pg_rank if rank is None else rank
        self.world_size = int(world_size)
        self.rank = int(rank)
        self.process_group = process_group

    def forward(self, queries: torch.Tensor, keys: torch.Tensor, queue: Any = None, **kwargs: Any):
        kwargs.setdefault("world_size", self.world_size)
        kwargs.setdefault("rank", self.rank)
        kwargs.setdefault("process_group", self.process_group)
        return distributed_info_nce_loss(
            queries,
            keys,
            queue=queue,
            temperature=self.temperature,
            reduction=self.reduction,
            **kwargs,
        )


MoCoLoss = DistributedContrastiveLoss
MoCoContrastiveLoss = DistributedContrastiveLoss
InfoNCELoss = DistributedContrastiveLoss


def sync_gradients(
    module: nn.Module,
    *,
    process_group: Any = None,
    replica_group: Optional[InProcessReplicaGroup] = None,
    rank: Optional[int] = None,
    average: bool = True,
) -> None:
    """Reduce trainable gradients through a process or in-process group."""

    if distributed_ready(process_group):
        all_reduce_gradients(module, process_group=process_group, average=average)
        return
    if replica_group is not None:
        if rank is None:
            raise ValueError("rank is required with an in-process replica group")
        replica_group.submit_gradients(module, int(rank), average=average)
        return


def reduce_module_gradients(
    modules: Sequence[nn.Module],
    *,
    average: bool = True,
) -> None:
    """Sum/average gradients for already-materialized local replicas."""

    average_gradients(modules, average=average)


__all__ = [
    "DistributedContrastiveLoss",
    "MoCoLoss",
    "MoCoContrastiveLoss",
    "InfoNCELoss",
    "all_reduce_gradients",
    "distributed_info_nce_loss",
    "global_info_nce_loss",
    "global_contrastive_loss",
    "distributed_contrastive_loss",
    "info_nce_loss",
    "moco_contrastive_loss",
    "reduce_module_gradients",
    "sync_gradients",
]
