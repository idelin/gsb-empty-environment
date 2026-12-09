import random

import pytest

from seqclosed import mine_closed_sequences
from seqclosed._pure import mine_pure


def records_by_pattern(records):
    return {tuple(record["pattern"]): record for record in records}


def test_full_sequence_is_only_closed_pattern():
    sequences = [[0, 1, 2], [0, 1, 2], [0, 1, 2]]
    records = mine_closed_sequences(
        sequences, min_support=3, max_length=3, max_gap=None
    )
    assert [record["pattern"] for record in records] == [[0, 1, 2]]
    assert records[0]["support"] == 3
    assert records[0]["first_position_mean"] == 0.0
    assert isinstance(records[0], dict)
    assert records[0].pattern == [0, 1, 2]
    assert records[0].support == 3


def test_equal_support_contained_patterns_are_removed():
    sequences = [[0, 1, 2], [0, 1], [0, 2]]
    records = mine_closed_sequences(
        sequences, min_support=2, max_length=3, max_gap=None
    )
    assert [record["pattern"] for record in records] == [[0], [0, 1], [0, 2]]
    by_pattern = records_by_pattern(records)
    assert by_pattern[(0,)]["support"] == 3
    assert by_pattern[(0, 1)]["support"] == 2
    assert by_pattern[(0, 2)]["support"] == 2
    assert by_pattern[(0, 2)]["first_position_mean"] == 0.0


def test_first_position_mean_uses_earliest_start():
    sequences = [[5, 0, 2], [0, 2, 9]]
    records = mine_closed_sequences(
        sequences, min_support=2, max_length=2, max_gap=None
    )
    by_pattern = records_by_pattern(records)
    assert (0, 2) in by_pattern
    assert by_pattern[(0, 2)]["first_position_mean"] == 0.5


def test_skipped_event_gap_semantics():
    sequences = [[0, 1, 2]]
    adjacent = mine_closed_sequences(
        sequences, min_support=1, max_length=2, max_gap=0
    )
    assert [record["pattern"] for record in adjacent] == [[0, 1], [1, 2]]

    one_skipped = mine_closed_sequences(
        sequences, min_support=1, max_length=2, max_gap=1
    )
    assert [record["pattern"] for record in one_skipped] == [
        [0, 1],
        [0, 2],
        [1, 2],
    ]


def test_distance_gap_semantics():
    sequences = [[0, 1, 2]]
    too_small = mine_closed_sequences(
        sequences,
        min_support=1,
        max_length=2,
        max_gap=1,
        gap_mode="distance",
    )
    assert all(record["pattern"] != [0, 2] for record in too_small)

    allowed = mine_closed_sequences(
        sequences,
        min_support=1,
        max_length=2,
        max_gap=2,
        gap_mode="distance",
    )
    assert [record["pattern"] for record in allowed] == [
        [0, 1],
        [0, 2],
        [1, 2],
    ]


def test_empty_inner_sequences_are_allowed():
    records = mine_closed_sequences(
        [[], [1], [], [1, 1]], min_support=1, max_length=1
    )
    assert [record["pattern"] for record in records] == [[1]]
    assert records[0]["support"] == 2


def test_identical_sequences_are_weighted_not_collapsed_support():
    sequences = [[7, 0], [7, 0], [7, 0], [7, 1]]
    records = mine_closed_sequences(
        sequences, min_support=3, max_length=2, max_gap=None
    )
    by_pattern = records_by_pattern(records)
    assert [record["pattern"] for record in records] == [[7], [7, 0]]
    assert by_pattern[(7,)]["support"] == 4
    assert by_pattern[(7,)]["first_position_mean"] == 0.0
    assert by_pattern[(7, 0)]["support"] == 3
    assert by_pattern[(7, 0)]["first_position_mean"] == 0.0


@pytest.mark.parametrize(
    "kwargs,message",
    [
        ({"min_support": 0}, "min_support"),
        ({"min_support": -2}, "min_support"),
        ({"min_support": 2, "max_length": 0}, "max_length"),
        ({"min_support": 2, "max_gap": -1}, "max_gap"),
        ({"min_support": 2, "gap_mode": "bad"}, "gap_mode"),
        ({"min_support": 2, "position_base": 2}, "position_base"),
    ],
)
def test_invalid_parameters(kwargs, message):
    with pytest.raises(ValueError, match=message):
        mine_closed_sequences([[1]], **kwargs)


def test_empty_sequence_set_rejected():
    with pytest.raises(ValueError, match="at least one"):
        mine_closed_sequences([], min_support=1)


def test_negative_event_id_rejected():
    with pytest.raises(ValueError, match="negative event id"):
        mine_closed_sequences([[1, -2, 3]], min_support=1)


def test_native_and_pure_backends_match_random_cases():
    rng = random.Random(20261210)
    for case_id in range(80):
        sequences = [
            [rng.randrange(5) for _ in range(rng.randrange(0, 9))]
            for _ in range(rng.randrange(1, 10))
        ]
        min_support = rng.randrange(1, 4)
        max_length = rng.randrange(1, 5)
        max_gap = rng.choice([None, 0, 1, 2, 4])
        distance_mode = rng.choice([False, True])

        native = mine_closed_sequences(
            sequences,
            min_support=min_support,
            max_length=max_length,
            max_gap=max_gap,
            gap_mode="distance" if distance_mode else "skipped",
            backend="native",
        )
        pure = mine_pure(
            sequences,
            min_support,
            max_length,
            max_gap,
            distance_mode,
        )

        native_key = [
            (tuple(record["pattern"]), record["support"],
             record["first_position_sum"])
            for record in native
        ]
        pure_key = [
            (tuple(record["pattern"]), record["support"],
             record["first_position_sum"])
            for record in pure
        ]
        assert native_key == pure_key, case_id


def test_output_is_sorted_by_support_desc_and_pattern():
    sequences = [
        [0, 1],
        [0, 2],
        [1, 2],
        [0, 1, 2],
    ]
    records = mine_closed_sequences(
        sequences, min_support=2, max_length=3, max_gap=None
    )
    keys = [(-record["support"], record["pattern"]) for record in records]
    assert keys == sorted(keys)
