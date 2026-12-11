"""Thin wrappers around ``torch.distributed`` that degrade gracefully to
single-process behaviour when no process group is initialised."""

from __future__ import annotations

import torch
import torch.distributed as dist


def distributed_active() -> bool:
    return dist.is_available() and dist.is_initialized()


def world_size() -> int:
    if distributed_active():
        return dist.get_world_size()
    return 1


def rank() -> int:
    if distributed_active():
        return dist.get_rank()
    return 0


def all_reduce_sum(tensor: torch.Tensor) -> torch.Tensor:
    """In-place sum all-reduce; no-op without a process group."""
    if distributed_active():
        dist.all_reduce(tensor, op=dist.ReduceOp.SUM)
    return tensor


def broadcast(tensor: torch.Tensor, src: int = 0) -> torch.Tensor:
    """In-place broadcast; no-op without a process group."""
    if distributed_active():
        dist.broadcast(tensor, src=src)
    return tensor
