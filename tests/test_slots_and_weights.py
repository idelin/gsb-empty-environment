"""Unit tests for slot bookkeeping (torch-free) and weight registry (if torch)."""

import os
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

import pytest  # noqa: E402

from pipeline_interleaved.slots import (  # noqa: E402
    ActivationSlotPool,
    SlotExhaustedError,
    SlotOwnershipError,
)
from pipeline_interleaved.weights import WeightVersionRegistry  # noqa: E402


def test_pool_bounded_and_recycles_indices():
    pool = ActivationSlotPool(rank=0, capacity=3)
    slots = [pool.acquire(m) for m in range(3)]
    assert pool.in_use == 3 and pool.peak_used == 3
    with pytest.raises(SlotExhaustedError):
        pool.acquire(99)
    # Release middle slot; its fixed index must be reused, not a new one.
    freed_index = slots[1].index
    pool.release(slots[1], 1)
    reused = pool.acquire(7)
    assert reused.index == freed_index
    assert pool.peak_used == 3  # high-water mark unchanged


def test_double_release_and_owner_mismatch_rejected():
    pool = ActivationSlotPool(rank=2, capacity=2)
    slot = pool.acquire(0)
    with pytest.raises(SlotOwnershipError):
        pool.release(slot, 1)  # wrong microbatch owner
    pool.release(slot, 0)
    with pytest.raises(SlotOwnershipError):
        pool.release(slot, 0)  # double release


def test_duplicate_acquire_same_microbatch_rejected():
    pool = ActivationSlotPool(rank=0, capacity=4)
    pool.acquire(5)
    with pytest.raises(SlotOwnershipError):
        pool.acquire(5)


def test_capacity_does_not_scale_with_microbatches():
    # Even conceptually handling 10k microbatches, the pool stays size 3.
    pool = ActivationSlotPool(rank=1, capacity=3)
    for m in range(10_000):
        slot = pool.acquire(m)
        pool.release(slot, m)
    assert pool.capacity == 3
    assert pool.in_use == 0
    assert pool.peak_used == 1


def test_weight_registry_version_guard():
    torch = pytest.importorskip("torch")
    import torch.nn as nn

    lin = nn.Linear(3, 2)
    reg = WeightVersionRegistry()
    reg.register_module(lin)
    param = lin.weight
    snap = reg.snapshot([param])
    reg.assert_matches(snap)  # no change -> ok
    reg.bump_all()
    with pytest.raises(Exception):
        reg.assert_matches(snap)
