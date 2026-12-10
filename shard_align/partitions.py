"""Deterministic channel, group and shard partition plans.

A *shard* owns one contiguous slice of the channel axis and represents one
tensor-parallel CPU unit.  A *group* is a GroupNorm group; group sizes are
allowed to be unequal so that non-divisible channel/group configurations are
first-class.  Both partitions are contiguous splits of the same ``[0, C)``
channel range, which makes every possible group/shard crossing explicit.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Sequence


def balanced_sizes(total: int, parts: int) -> list[int]:
    """Split ``total`` into ``parts`` contiguous sizes differing by at most 1.

    Extra channels are assigned to the leading pieces so the plan is fully
    deterministic.  ``parts`` may exceed ``total``; trailing pieces are then
    empty (callers in this project keep ``num_shards <= channels``).
    """
    if not isinstance(total, int) or total < 0:
        raise ValueError(f"total must be a non-negative int, got {total!r}")
    if not isinstance(parts, int) or parts < 1:
        raise ValueError(f"parts must be a positive int, got {parts!r}")
    base, remainder = divmod(total, parts)
    return [base + (1 if index < remainder else 0) for index in range(parts)]


def balanced_shard_sizes(channels: int, num_shards: int) -> list[int]:
    """Contiguous channel slice sizes for ``num_shards`` tensor-parallel units."""
    return balanced_sizes(channels, num_shards)


def balanced_group_sizes(channels: int, num_groups: int) -> list[int]:
    """Balanced GroupNorm group sizes (groups may be unequal when ``C % G``)."""
    if num_groups > channels:
        raise ValueError(
            f"num_groups={num_groups} cannot exceed channels={channels} "
            "for positive-size groups"
        )
    return balanced_sizes(channels, num_groups)


def normalize_group_sizes(
    channels: int,
    group_sizes: Sequence[int] | None = None,
    num_groups: int | None = None,
) -> tuple[int, ...]:
    """Resolve an explicit ``group_sizes`` tuple or a ``num_groups`` count."""
    if group_sizes is not None:
        sizes = tuple(int(size) for size in group_sizes)
        if any(size <= 0 for size in sizes):
            raise ValueError(f"group sizes must all be positive, got {sizes}")
        if sum(sizes) != channels:
            raise ValueError(
                f"group sizes {sizes} sum to {sum(sizes)} != channels {channels}"
            )
        return sizes
    if num_groups is None:
        raise ValueError("either group_sizes or num_groups must be provided")
    return tuple(balanced_group_sizes(channels, int(num_groups)))


def cumulative_starts(sizes: Sequence[int]) -> list[int]:
    starts = [0]
    for size in sizes:
        starts.append(starts[-1] + int(size))
    return starts


def ranges_of(sizes: Sequence[int]) -> list[tuple[int, int]]:
    """Return ``(start, end)`` global channel ranges for each piece."""
    starts = cumulative_starts(sizes)
    return [(starts[index], starts[index + 1]) for index in range(len(sizes))]


@dataclass(frozen=True)
class ChannelOverlap:
    """One intersection of a GroupNorm group with one shard channel slice."""

    group: int
    shard: int
    group_start: int
    group_end: int
    shard_start: int
    shard_end: int
    local_start: int
    local_end: int
    length: int


def group_shard_overlaps(
    shard_sizes: Sequence[int], group_sizes: Sequence[int]
) -> list[list[ChannelOverlap]]:
    """Partition every group into the shard pieces it spans.

    ``overlaps[group_index]`` lists the intersections with shards in rank
    order and the records partition that group's full channel range.
    """
    shard_ranges = ranges_of(shard_sizes)
    group_ranges = ranges_of(group_sizes)
    result: list[list[ChannelOverlap]] = []
    for group_index, (group_start, group_end) in enumerate(group_ranges):
        hits: list[ChannelOverlap] = []
        for shard_index, (shard_start, shard_end) in enumerate(shard_ranges):
            overlap_start = max(group_start, shard_start)
            overlap_end = min(group_end, shard_end)
            if overlap_start < overlap_end:
                hits.append(
                    ChannelOverlap(
                        group=group_index,
                        shard=shard_index,
                        group_start=group_start,
                        group_end=group_end,
                        shard_start=shard_start,
                        shard_end=shard_end,
                        local_start=overlap_start - shard_start,
                        local_end=overlap_end - shard_start,
                        length=overlap_end - overlap_start,
                    )
                )
        if not hits:
            raise RuntimeError(
                f"group {group_index} [{group_start},{group_end}) touches no shard"
            )
        result.append(hits)
    return result


def segments_by_shard(
    shard_sizes: Sequence[int], group_sizes: Sequence[int]
) -> list[list[ChannelOverlap]]:
    """Return, per shard, its overlap segments ordered by local channel index.

    The segments of one shard are contiguous and cover exactly its local
    channel slice, which lets the kernel assemble the local normalized output
    with a single ``cat`` along the channel axis.
    """
    overlaps = group_shard_overlaps(shard_sizes, group_sizes)
    per_shard: list[list[ChannelOverlap]] = [[] for _ in shard_sizes]
    for group_hits in overlaps:
        for overlap in group_hits:
            per_shard[overlap.shard].append(overlap)
    for segments in per_shard:
        segments.sort(key=lambda overlap: overlap.local_start)
    return per_shard
