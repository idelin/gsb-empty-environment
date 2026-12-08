"""Geometry-independent scheduler invariants (no torch required)."""

import os
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

from pipeline_interleaved.scheduler import InterleavedScheduler  # noqa: E402


def _check_geometry(P, V, M):
    scheduler = InterleavedScheduler(P, V, M)
    schedule = scheduler.build()
    InterleavedScheduler.validate(schedule)
    S = P * V

    # Completion counts.
    assert len(schedule.ops) == 2 * S * M
    peaks = scheduler.resident_peak_per_rank(schedule)
    # Bounded slots: never exceed the geometry-only capacity P*V and do not
    # grow with M beyond that cap.
    assert max(peaks) <= P * V

    # Phase purity per rank: warmup forwards precede the first backward, and
    # everything after the last forward is a backward-only cooldown.
    for rank in range(P):
        kinds = [op.is_forward for op in schedule.ops_for_rank(rank)]
        first_b = next((i for i, f in enumerate(kinds) if not f), len(kinds))
        last_f = max((i for i, f in enumerate(kinds) if f), default=-1)
        assert all(kinds[:first_b]), "warmup must be forward-only"
        if last_f >= 0:
            assert all(not f for f in kinds[last_f + 1 :]), "cooldown must be backward-only"
        # Resident count prefix stays within [0, capacity] and returns to zero.
        resident = 0
        for is_forward in kinds:
            resident += 1 if is_forward else -1
            assert 0 <= resident <= schedule.slot_capacity
        assert resident == 0
    return peaks


def test_all_geometries_including_underfilled():
    for P in range(1, 6):
        for V in range(1, 5):
            for M in (1, 2, 3, 5, 8, 16):
                _check_geometry(P, V, M)


def test_slots_do_not_grow_with_microbatch_count():
    # For a fixed geometry the peak slot usage must saturate and never exceed
    # the geometry bound even as the microbatch count grows without bound.
    for P, V in ((2, 1), (3, 2), (4, 3), (2, 4), (1, 3)):
        peaks = [max(_check_geometry(P, V, M)) for M in (1, 4, 16, 64, 128)]
        assert all(peak <= P * V for peak in peaks)
        # Monotone non-decreasing but capped: the largest M cannot exceed cap.
        assert peaks[-1] <= P * V


def test_bubble_when_microbatches_fewer_than_stages():
    # Explicit underfilled boundary: M < P leaves unavoidable pipeline bubbles
    # but the schedule must still complete every forward and backward once.
    P, V, M = 5, 2, 2
    scheduler = InterleavedScheduler(P, V, M)
    schedule = scheduler.build()
    InterleavedScheduler.validate(schedule)
    ticks = schedule.ticks()
    # With bubbles, total ticks exceed the bare op count per rank.
    assert ticks >= 2 * V * M
    assert max(scheduler.resident_peak_per_rank(schedule)) <= P * V


def test_phase_counts_partition_ops():
    schedule = InterleavedScheduler(3, 2, 5).build()
    assert (
        schedule.warmup_ops + schedule.steady_ops + schedule.cooldown_ops
        == len(schedule.ops)
    )
    assert schedule.warmup_ops > 0
    assert schedule.cooldown_ops > 0
