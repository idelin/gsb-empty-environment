"""Feature-dimension shard layouts for AdaLN modulation."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Sequence


@dataclass(frozen=True)
class ShardPlan:
    """Contiguous feature-axis partitions for one or more compute units."""

    num_shards: int
    sizes: tuple[int, ...]
    remainder_location: str = "first"

    def __post_init__(self) -> None:
        if isinstance(self.num_shards, bool) or not isinstance(self.num_shards, int):
            raise TypeError("num_shards must be an integer")
        if self.num_shards < 1:
            raise ValueError("num_shards must be at least 1")
        if len(self.sizes) != self.num_shards:
            raise ValueError("sizes length must equal num_shards")
        if any(not isinstance(size, int) or isinstance(size, bool) for size in self.sizes):
            raise TypeError("each shard size must be an integer")
        if any(size < 0 for size in self.sizes):
            raise ValueError("shard sizes must be non-negative")
        if self.remainder_location not in ("first", "last"):
            raise ValueError("remainder_location must be 'first' or 'last'")

    @property
    def total_size(self) -> int:
        return sum(self.sizes)

    @property
    def offsets(self) -> tuple[int, ...]:
        offsets: list[int] = []
        offset = 0
        for size in self.sizes:
            offsets.append(offset)
            offset += size
        return tuple(offsets)

    def bounds(self) -> tuple[tuple[int, int], ...]:
        return tuple((offset, size) for offset, size in zip(self.offsets, self.sizes))

    def slice_for(self, shard_index: int) -> slice:
        offset, size = self.bounds()[shard_index]
        return slice(offset, offset + size)


def balanced_shard_sizes(
    hidden_size: int,
    num_shards: int,
    remainder_location: str = "first",
) -> tuple[int, ...]:
    """Return balanced contiguous sizes, preserving every remainder channel."""

    if isinstance(hidden_size, bool) or not isinstance(hidden_size, int):
        raise TypeError("hidden_size must be an integer")
    if hidden_size <= 0:
        raise ValueError("hidden_size must be positive")
    if isinstance(num_shards, bool) or not isinstance(num_shards, int):
        raise TypeError("num_shards must be an integer")
    if num_shards < 1:
        raise ValueError("num_shards must be at least 1")
    if remainder_location not in ("first", "last"):
        raise ValueError("remainder_location must be 'first' or 'last'")

    base, remainder = divmod(hidden_size, num_shards)
    if remainder_location == "first":
        return tuple(base + int(index < remainder) for index in range(num_shards))
    return tuple(base + int(index >= num_shards - remainder) for index in range(num_shards))


def make_shard_plan(
    hidden_size: int,
    num_shards: int,
    shard_sizes: Sequence[int] | None = None,
    remainder_location: str = "first",
) -> ShardPlan:
    """Create a validated plan, using explicit sizes or balanced partitioning."""

    if shard_sizes is None:
        sizes = balanced_shard_sizes(hidden_size, num_shards, remainder_location)
    else:
        sizes = tuple(int(size) for size in shard_sizes)
        if len(sizes) != num_shards:
            raise ValueError("shard_sizes length must equal num_shards")
        if sum(sizes) != hidden_size:
            raise ValueError(
                f"shard sizes sum to {sum(sizes)}, expected hidden_size {hidden_size}"
            )
    return ShardPlan(num_shards=num_shards, sizes=sizes, remainder_location=remainder_location)
