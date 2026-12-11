"""Mask geometry and shard/block planning in global sequence coordinates.

For a query at global position ``i`` and key at global position ``j`` the
anchor + sliding-window causal pattern is::

    allowed(i, j) = (j <= i)
                    and (j >= i - window + 1 or j < anchor_len)

``[0, anchor_len)`` are the fixed leading anchor tokens (attention sinks), and
the second operand of the ``or`` is the causal sliding window of ``window``
tokens including the query token itself.  All planners use global coordinates,
so a key range that crosses one or several shard boundaries is handled by the
same logic as a range inside one shard.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable, List, Optional, Sequence, Tuple

import torch

Interval = Tuple[int, int]
Bounds = Tuple[Tuple[int, int], ...]


def anchor_sliding_window_mask(
    seq_len: int,
    anchor_len: int,
    window: int,
    *,
    device: Optional[torch.device] = None,
    dtype: torch.dtype = torch.bool,
) -> torch.Tensor:
    """Build the dense ``(S, S)`` boolean reference mask (oracle only)."""
    q_pos = torch.arange(int(seq_len), device=device).view(seq_len, 1)
    k_pos = torch.arange(int(seq_len), device=device).view(1, seq_len)
    return attention_allowed(q_pos, k_pos, anchor_len, window).to(dtype)


def attention_allowed(
    q_pos: torch.Tensor,
    k_pos: torch.Tensor,
    anchor_len: int,
    window: int,
) -> torch.Tensor:
    """Broadcastable exact predicate for query/key global position tensors."""
    causal = k_pos <= q_pos
    in_window = k_pos >= q_pos - int(window) + 1
    is_anchor = k_pos < int(anchor_len)
    return causal & (in_window | is_anchor)


def merge_intervals(intervals: Iterable[Interval]) -> List[Interval]:
    """Merge overlapping or adjacent half-open ``[start, end)`` intervals."""
    cleaned = sorted((int(start), int(end)) for start, end in intervals if end > start)
    merged: List[List[int]] = []
    for start, end in cleaned:
        if not merged or start > merged[-1][1]:
            merged.append([start, end])
        elif end > merged[-1][1]:
            merged[-1][1] = end
    return [(start, end) for start, end in merged]


def qblock_key_segments(
    q0: int,
    q1: int,
    anchor_len: int,
    seq_len: int,
    window: int,
) -> List[Interval]:
    """Union of key intervals reachable by queries in global ``[q0, q1)``.

    The anchor branch contributes ``[0, min(anchor_len, q1, S))`` (causality
    caps keys at the last query position), and the window branch contributes
    ``[max(0, q0 - window + 1), min(q1, S))``.  The returned disjoint segments
    are a *superset plan*: the kernel still evaluates the exact per-element
    predicate on every tile, so overlapping anchor/window regions are never
    double weighted and no legal key can be skipped.
    """
    q0 = int(q0)
    q1 = int(q1)
    anchor_end = min(int(anchor_len), q1, int(seq_len))
    window_left = max(0, q0 - int(window) + 1)
    window_right = min(q1, int(seq_len))
    return merge_intervals([(0, anchor_end), (window_left, window_right)])


@dataclass(frozen=True)
class ShardPlan:
    """Resolved sequence sharding: per-shard lengths and global bounds."""

    sizes: Tuple[int, ...]
    bounds: Bounds

    def __len__(self) -> int:
        return len(self.sizes)


def resolve_shard_bounds(
    seq_len: int,
    *,
    shard_sizes: Optional[Sequence[int]] = None,
    num_shards: Optional[int] = None,
    shard_size: Optional[int] = None,
) -> ShardPlan:
    """Resolve one sharding specification into contiguous global bounds.

    Exactly one of ``shard_sizes`` / ``num_shards`` / ``shard_size`` may be
    given; with none the whole sequence is a single shard.

    * ``shard_sizes``: explicit per-shard lengths summing to ``S``; zero entries
      model trailing fully-empty shards.
    * ``shard_size``: fixed local block length; the final shard is a partial
      block when ``S`` is not divisible.
    * ``num_shards``: exactly ``n`` balanced slots ``ceil``-style
      (``S // n`` plus one for the first ``S % n`` slots).  When ``n > S``
      the trailing slots are zero-length empty shards.
    """
    seq_len = int(seq_len)
    if seq_len < 0:
        raise ValueError("seq_len must be non-negative")
    specs = (shard_sizes is not None, num_shards is not None, shard_size is not None)
    if sum(specs) > 1:
        raise ValueError("at most one of shard_sizes/num_shards/shard_size may be set")

    if shard_sizes is not None:
        sizes = tuple(int(size) for size in shard_sizes)
        if any(size < 0 for size in sizes):
            raise ValueError("shard_sizes entries must be non-negative")
        if sum(sizes) != seq_len:
            raise ValueError(
                f"shard_sizes sum {sum(sizes)} does not match sequence length {seq_len}"
            )
    elif shard_size is not None:
        block = int(shard_size)
        if block < 1:
            raise ValueError("shard_size must be >= 1")
        sizes = []
        start = 0
        while start < seq_len:
            end = min(start + block, seq_len)
            sizes.append(end - start)
            start = end
        sizes = tuple(sizes)
    elif num_shards is not None:
        count = int(num_shards)
        if count < 1:
            raise ValueError("num_shards must be >= 1")
        base, remainder = divmod(seq_len, count)
        sizes = tuple(base + (1 if index < remainder else 0) for index in range(count))
    else:
        sizes = (seq_len,)

    bounds: List[Interval] = []
    start = 0
    for size in sizes:
        bounds.append((start, start + size))
        start += size
    return ShardPlan(sizes=tuple(sizes), bounds=tuple(bounds))


def iter_global_key_tiles(
    segments: Sequence[Interval],
    bounds: Bounds,
    kv_block: int,
) -> Iterable[Interval]:
    """Yield global ``[start, end)`` key tiles.

    Every yielded tile is (1) clipped to a single shard bound so the store can
    serve it from one shard's K/V slice, and (2) at most ``kv_block`` long.
    Tiles are yielded in ascending global order.
    """
    block = int(kv_block)
    if block < 1:
        raise ValueError("kv_block must be >= 1")
    for segment_start, segment_end in segments:
        for shard_start, shard_end in bounds:
            tile_start = max(int(segment_start), int(shard_start))
            tile_end = min(int(segment_end), int(shard_end))
            if tile_start >= tile_end:
                continue
            cursor = tile_start
            while cursor < tile_end:
                next_cursor = min(cursor + block, tile_end)
                yield cursor, next_cursor
                cursor = next_cursor
