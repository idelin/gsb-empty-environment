"""Numerical acceptance configuration matrix.

Every curated case combines:

* a channel count ``C`` (always ``>= 8`` so all shard counts 1..8 are
  non-empty),
* an explicit GroupNorm partition that is either even or deliberately
  unequal (the non-divisible grouping case), and
* one shard count ``S in 1..8`` whose contiguous boundaries are designed to
  cut through group boundaries (plus the ``S=1`` single-copy control).
"""

from __future__ import annotations

from dataclasses import dataclass

import torch

from .partitions import balanced_group_sizes, balanced_shard_sizes


@dataclass(frozen=True)
class AlignmentCase:
    """One matched reference-vs-sharded training configuration."""

    name: str
    channels: int
    group_sizes: tuple[int, ...]
    num_shards: int
    out_channels: int = 8
    batch_size: int = 2
    height: int = 8
    width: int = 8
    steps: int = 15
    lr: float = 1e-2
    eps: float = 1e-5
    dtype: torch.dtype = torch.float64
    seed: int = 20261211

    def __post_init__(self) -> None:
        if self.num_shards < 1 or self.num_shards > 8:
            raise ValueError("num_shards must be in 1..8")
        if self.num_shards > self.channels:
            raise ValueError("num_shards must not exceed channels for this suite")
        if sum(self.group_sizes) != self.channels:
            raise ValueError("group_sizes must sum to channels")
        if any(size <= 0 for size in self.group_sizes):
            raise ValueError("group sizes must be positive")
        if self.steps < 1:
            raise ValueError("steps must be positive")

    @property
    def shard_sizes(self) -> tuple[int, ...]:
        return tuple(balanced_shard_sizes(self.channels, self.num_shards))


# (label, channels, explicit group sizes, shard counts exercised)
_STRICT_SPECS: tuple[tuple[str, int, tuple[int, ...], tuple[int, ...]], ...] = (
    ("gn-even", 8, (4, 4), (1, 2, 3, 4, 5, 8)),
    ("gn-even", 12, (4, 4, 4), (1, 3, 4, 5, 6, 8)),
    ("gn-uneven", 10, (3, 3, 2, 2), (1, 3, 4, 5, 7)),
    ("gn-even", 15, (3, 3, 3, 3, 3), (1, 4, 5, 6, 8)),
    ("gn-uneven", 16, (5, 5, 6), (1, 3, 5, 7, 8)),
    ("gn-even", 24, (6, 6, 6, 6), (1, 5, 7, 8)),
    ("gn-many-groups", 24, (3, 3, 3, 3, 3, 3, 3, 3), (1, 4, 5, 8)),
    ("gn-even", 32, (8, 8, 8, 8), (1, 3, 6, 8)),
)


def _build_strict_cases() -> list[AlignmentCase]:
    cases: list[AlignmentCase] = []
    for label, channels, group_sizes, shard_counts in _STRICT_SPECS:
        for num_shards in shard_counts:
            cases.append(
                AlignmentCase(
                    name=(
                        f"{label}-C{channels}-G{len(group_sizes)}-S{num_shards}"
                    ),
                    channels=channels,
                    group_sizes=group_sizes,
                    num_shards=num_shards,
                )
            )
    return cases


STRICT_CASES: tuple[AlignmentCase, ...] = tuple(_build_strict_cases())


def build_full_grid_cases(
    channels_values: tuple[int, ...] = (8, 10, 12, 15, 16, 20, 24, 32),
    dtype: torch.dtype = torch.float64,
) -> tuple[AlignmentCase, ...]:
    """Exhaustive ``S=1..8`` grid with two group partitions per channel count.

    Partition A uses four balanced groups (even when ``C % 4 == 0``, otherwise
    unequal); partition B uses three balanced groups (typically non-divisible).
    Used by the fast single-step exhaustive gradient/forward test and by
    ``python -m shard_align.verify --full-grid``.
    """
    cases: list[AlignmentCase] = []
    for channels in channels_values:
        partitions = (
            tuple(balanced_group_sizes(channels, 4)),
            tuple(balanced_group_sizes(channels, 3)),
        )
        for partition_index, group_sizes in enumerate(partitions):
            for num_shards in range(1, 9):
                cases.append(
                    AlignmentCase(
                        name=(
                            f"grid-C{channels}-P{partition_index}"
                            f"-G{len(group_sizes)}-S{num_shards}"
                        ),
                        channels=channels,
                        group_sizes=group_sizes,
                        num_shards=num_shards,
                        dtype=dtype,
                    )
                )
    return tuple(cases)


FULL_GRID_CASES: tuple[AlignmentCase, ...] = build_full_grid_cases()


def quick_cases() -> tuple[AlignmentCase, ...]:
    """Small representative smoke subset (still 15 steps)."""
    wanted = {
        "gn-even-C8-G2-S1",
        "gn-even-C8-G2-S3",
        "gn-uneven-C10-G4-S5",
        "gn-uneven-C16-G3-S3",
        "gn-many-groups-C24-G8-S5",
        "gn-even-C32-G4-S8",
    }
    return tuple(case for case in STRICT_CASES if case.name in wanted)
