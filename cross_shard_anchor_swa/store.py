"""Sharded K/V storage with global-range tile serving.

In a real multi-shard deployment each shard owns its local K/V projection
outputs and cross-shard key ranges are fetched over the communication layer.
This CPU reference models that boundary explicitly: ``ShardKVStore`` holds one
K/V tensor per sequence shard and serves a global key tile as a *differentiable
view* into the owning shard.  No global full K/V matrix is ever concatenated by
the attention kernel (the high-level functional may split a global tensor into
views first).
"""

from __future__ import annotations

from bisect import bisect_right
from dataclasses import dataclass
from typing import Sequence, Tuple

import torch

from .geometry import Bounds


@dataclass
class KVTile:
    """One key/value tile and its global key positions.

    ``key``/``value`` have shape ``(B, H, T, D)`` and ``positions`` has shape
    ``(T,)`` with global sequence indices.
    """

    key: torch.Tensor
    value: torch.Tensor
    positions: torch.Tensor


def split_sequence_into_shards(
    tensor: torch.Tensor,
    bounds: Bounds,
    seq_dim: int = 2,
) -> Tuple[torch.Tensor, ...]:
    """Split a sequence tensor into shard views using global ``bounds``."""
    return tuple(
        tensor.narrow(seq_dim, start, end - start) if end > start
        else tensor.narrow(seq_dim, 0, 0)
        for start, end in bounds
    )


class ShardKVStore:
    """Serves global key ranges from per-shard K/V tensors."""

    def __init__(
        self,
        key_shards: Sequence[torch.Tensor],
        value_shards: Sequence[torch.Tensor],
        bounds: Bounds,
        seq_dim: int = 2,
    ) -> None:
        if len(key_shards) != len(value_shards):
            raise ValueError("key_shards and value_shards must have the same length")
        if len(key_shards) != len(bounds):
            raise ValueError("number of K/V shards must match the shard bounds")
        self.key_shards = tuple(key_shards)
        self.value_shards = tuple(value_shards)
        self.bounds = tuple(bounds)
        self.seq_dim = int(seq_dim)
        self._starts = [start for start, _ in self.bounds]

    def _owner(self, global_start: int, global_end: int) -> int:
        owner = bisect_right(self._starts, global_start) - 1
        if owner < 0 or global_end > self.bounds[owner][1]:
            raise RuntimeError(
                f"global key range [{global_start}, {global_end}) is not contained "
                "in a single shard; tile planning must split at shard boundaries"
            )
        return owner

    def tile(self, global_start: int, global_end: int) -> KVTile:
        """Return the K/V tile for a global range contained in one shard."""
        if global_end <= global_start:
            raise ValueError("empty key tile requested")
        owner = self._owner(int(global_start), int(global_end))
        shard_start, _ = self.bounds[owner]
        local_start = int(global_start) - shard_start
        length = int(global_end) - int(global_start)
        key = self.key_shards[owner].narrow(self.seq_dim, local_start, length)
        value = self.value_shards[owner].narrow(self.seq_dim, local_start, length)
        positions = torch.arange(
            global_start, global_end, device=key.device, dtype=torch.long
        )
        return KVTile(key=key, value=value, positions=positions)
