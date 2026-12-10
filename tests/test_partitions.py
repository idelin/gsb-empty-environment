"""Tests for channel/group/shard partition plans and straddling geometry."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import pytest

from shard_align.partitions import (
    balanced_group_sizes,
    balanced_shard_sizes,
    group_shard_overlaps,
    normalize_group_sizes,
    segments_by_shard,
)


def test_balanced_sizes_sum_and_balance() -> None:
    for total in range(1, 49):
        for parts in range(1, 9):
            sizes = balanced_shard_sizes(total, parts)
            assert len(sizes) == parts
            assert sum(sizes) == total
            assert max(sizes) - min(sizes) <= 1
            if parts <= total:
                assert all(size >= 1 for size in sizes)


def test_non_divisible_group_sizes_are_supported() -> None:
    assert balanced_group_sizes(10, 4) == [3, 3, 2, 2]
    assert balanced_group_sizes(15, 4) == [4, 4, 4, 3]
    assert normalize_group_sizes(16, group_sizes=(5, 5, 6)) == (5, 5, 6)
    with pytest.raises(ValueError):
        normalize_group_sizes(16, group_sizes=(4, 4, 4))
    with pytest.raises(ValueError):
        balanced_group_sizes(4, 8)


def test_headline_group_crosses_shard_boundary() -> None:
    # C=16, four groups of 4 (bounds 4, 8, 12); S=3 balanced slices are
    # [6, 5, 5] with shard bounds 6 and 11.  Group 1 ([4, 8)) is split
    # across shard 0 (local channels 4..6) and shard 1 (local 0..2).
    shard_sizes = balanced_shard_sizes(16, 3)
    assert shard_sizes == [6, 5, 5]
    group_sizes = (4, 4, 4, 4)
    overlaps = group_shard_overlaps(shard_sizes, group_sizes)

    group_one = overlaps[1]
    assert [(hit.shard, hit.local_start, hit.local_end, hit.length) for hit in group_one] == [
        (0, 4, 6, 2),
        (1, 0, 2, 2),
    ]
    assert sum(hit.length for hit in group_one) == 4

    plan = segments_by_shard(shard_sizes, group_sizes)
    assert [segment.local_start for segment in plan[0]] == [0, 4]
    assert [segment.local_end for segment in plan[0]] == [4, 6]


@pytest.mark.parametrize("channels", [8, 9, 10, 12, 15, 16, 20, 24, 32, 40])
@pytest.mark.parametrize("num_shards", range(1, 9))
@pytest.mark.parametrize("num_groups", [2, 3, 4, 5, 8])
def test_overlaps_exactly_partition_channels(
    channels: int, num_shards: int, num_groups: int
) -> None:
    if num_shards > channels or num_groups > channels:
        pytest.skip("configuration has empty pieces")
    shard_sizes = balanced_shard_sizes(channels, num_shards)
    group_sizes = balanced_group_sizes(channels, num_groups)
    overlaps = group_shard_overlaps(shard_sizes, group_sizes)
    plan = segments_by_shard(shard_sizes, group_sizes)

    group_covered = sum(
        overlap.length for hits in overlaps for overlap in hits
    )
    shard_covered = sum(
        segment.length for segments in plan for segment in segments
    )
    assert group_covered == channels
    assert shard_covered == channels

    for shard_index, segments in enumerate(plan):
        assert segments
        assert segments[0].local_start == 0
        assert segments[-1].local_end == shard_sizes[shard_index]
        for previous, current in zip(segments, segments[1:]):
            assert previous.local_end == current.local_start
