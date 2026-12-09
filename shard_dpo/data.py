"""Preference pair containers and sharding utilities.

A :class:`PreferenceBatch` stores the chosen and rejected responses of every
preference pair as *separate* right-padded matrices.  The two responses are
allowed to have different lengths; padding positions and the shared prompt
prefix positions share the same boolean mask convention:

* ``mask[b, t] == 1`` -- a real response token whose log-probability belongs to
  the preference loss;
* ``mask[b, t] == 0`` -- either a prompt token or a padding token.  Such
  positions are never gathered, so they can never contribute a gradient to any
  policy parameter (the double-layer mask requirement).

A pair whose chosen or rejected side contains no valid token is an *invalid*
pair.  Invalid pairs are tracked explicitly, never enter any reduction and
always yield a zero gradient contribution.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch


def _as_mask(ids: torch.Tensor, mask: torch.Tensor | None) -> torch.Tensor:
    if mask is None:
        mask = torch.ones_like(ids, dtype=torch.bool)
    mask = mask.to(torch.bool)
    if mask.shape != ids.shape:
        raise ValueError(f"mask shape {tuple(mask.shape)} != ids shape {tuple(ids.shape)}")
    return mask


@dataclass(frozen=True)
class PreferenceBatch:
    """An immutable batch of (chosen, rejected) response token matrices."""

    chosen_ids: torch.Tensor
    chosen_mask: torch.Tensor
    rejected_ids: torch.Tensor
    rejected_mask: torch.Tensor

    def __post_init__(self) -> None:
        if self.chosen_ids.dtype != torch.long or self.rejected_ids.dtype != torch.long:
            raise ValueError("token id tensors must be torch.long")
        if self.chosen_ids.dim() != 2 or self.rejected_ids.dim() != 2:
            raise ValueError("token id tensors must be 2-D [batch, time]")
        if self.chosen_ids.shape[0] != self.rejected_ids.shape[0]:
            raise ValueError("chosen and rejected batch sizes must agree")
        object.__setattr__(self, "chosen_mask", _as_mask(self.chosen_ids, self.chosen_mask))
        object.__setattr__(self, "rejected_mask", _as_mask(self.rejected_ids, self.rejected_mask))

    @property
    def size(self) -> int:
        return int(self.chosen_ids.shape[0])

    def valid_pair_mask(self) -> torch.Tensor:
        """Boolean [B] flag: both sides contain at least one response token."""
        chosen_ok = self.chosen_mask.sum(dim=1) > 0
        rejected_ok = self.rejected_mask.sum(dim=1) > 0
        return chosen_ok & rejected_ok

    def num_valid_pairs(self) -> int:
        return int(self.valid_pair_mask().sum().item())

    def num_valid_tokens(self) -> int:
        """Total response tokens on both sides, including invalid pairs."""
        return int(self.chosen_mask.sum().item() + self.rejected_mask.sum().item())

    def take(self, indices: torch.Tensor) -> "PreferenceBatch":
        """Return the rows at ``indices`` (an empty index tensor is allowed)."""
        indices = indices.to(torch.long)
        if indices.numel() == 0:
            return self._empty_like()
        return PreferenceBatch(
            chosen_ids=self.chosen_ids.index_select(0, indices).contiguous(),
            chosen_mask=self.chosen_mask.index_select(0, indices).contiguous(),
            rejected_ids=self.rejected_ids.index_select(0, indices).contiguous(),
            rejected_mask=self.rejected_mask.index_select(0, indices).contiguous(),
        )

    def _empty_like(self) -> "PreferenceBatch":
        return PreferenceBatch(
            chosen_ids=self.chosen_ids.new_empty((0, self.chosen_ids.shape[1])),
            chosen_mask=self.chosen_mask.new_zeros((0, self.chosen_mask.shape[1]), dtype=torch.bool),
            rejected_ids=self.rejected_ids.new_empty((0, self.rejected_ids.shape[1])),
            rejected_mask=self.rejected_mask.new_zeros(
                (0, self.rejected_mask.shape[1]), dtype=torch.bool
            ),
        )


def build_shards(
    batch: PreferenceBatch,
    shard_sizes: list[int] | tuple[int, ...],
    *,
    permutation: torch.Tensor | None = None,
) -> list[PreferenceBatch]:
    """Split ``batch`` into uneven shards.

    Args:
        batch: full preference batch.
        shard_sizes: number of pairs per shard; zero-sized entries produce
            empty shards.  The sizes must sum to ``batch.size``.
        permutation: optional permutation of row indices, making it possible to
            verify that shard reassignment cannot change the reduced result.
    """
    sizes = [int(s) for s in shard_sizes]
    if any(s < 0 for s in sizes):
        raise ValueError("shard sizes must be non-negative")
    if sum(sizes) != batch.size:
        raise ValueError(f"shard sizes {sum(sizes)} != batch size {batch.size}")

    if permutation is None:
        order = torch.arange(batch.size, dtype=torch.long)
    else:
        order = permutation.to(torch.long)
        if order.numel() != batch.size:
            raise ValueError("permutation must cover every pair exactly once")
        if torch.bincount(order, minlength=batch.size).ne(1).any():
            raise ValueError("permutation must contain each row index exactly once")

    shards: list[PreferenceBatch] = []
    start = 0
    for size in sizes:
        shards.append(batch.take(order[start : start + size]))
        start += size
    return shards


def even_shard_sizes(num_pairs: int, num_shards: int) -> list[int]:
    """Balanced sizes for ``num_shards`` workers (remainder spread up front)."""
    if num_shards < 1:
        raise ValueError("num_shards must be >= 1")
    base, extra = divmod(num_pairs, num_shards)
    return [base + (1 if i < extra else 0) for i in range(num_shards)]
