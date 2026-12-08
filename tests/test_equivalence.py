"""End-to-end numerical equivalence vs a sequential serial network (CPU torch)."""

import os
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

import pytest  # noqa: E402

torch = pytest.importorskip("torch")

import torch.nn as nn  # noqa: E402

from pipeline_interleaved.chunks import build_interleaved_chunks  # noqa: E402
from pipeline_interleaved.engine import PipelineEngine  # noqa: E402
from pipeline_interleaved.reference import (  # noqa: E402
    build_sequential,
    compare_gradients,
    relative_loss_error,
    run_sequential,
)
from pipeline_interleaved.weights import WeightVersionError  # noqa: E402
from pipeline_interleaved.scheduler import InterleavedScheduler  # noqa: E402


torch.manual_seed(0)


class TinyBlock(nn.Module):
    """A non-trivial layer: Linear -> activation, deterministic given index seed."""

    def __init__(self, index, dim=8):
        super().__init__()
        g = torch.Generator().manual_seed(1000 + index)
        self.linear = nn.Linear(dim, dim)
        with torch.no_grad():
            self.linear.weight.copy_(torch.randn(dim, dim, generator=g))
            self.linear.bias.copy_(torch.randn(dim, generator=g))
        self.act = nn.Tanh()

    def forward(self, x):
        return self.act(self.linear(x))


NUM_LAYERS = 12
DIM = 8


def _make_data(M, dim=DIM):
    g = torch.Generator().manual_seed(42)
    inputs = [torch.randn(4, dim, generator=g) for _ in range(M)]
    targets = [torch.randn(4, dim, generator=g) for _ in range(M)]
    return inputs, targets


def _build_pipeline(P, V, M):
    # Identical layer factories for serial and pipelined networks.
    layers = [TinyBlock(i) for i in range(NUM_LAYERS)]
    chunks = build_interleaved_chunks(layers, P, V)
    loss_fn = nn.MSELoss()
    engine = PipelineEngine(chunks, P, V, loss_fn)
    inputs, targets = _make_data(M)
    return engine, inputs, targets, loss_fn


def _build_serial(inputs, targets, loss_fn):
    serial = build_sequential(lambda i: TinyBlock(i), NUM_LAYERS)
    return run_sequential(serial, inputs, targets, loss_fn)


@pytest.mark.parametrize("P,V,M", [
    (1, 1, 1), (1, 1, 7),
    (2, 1, 1), (2, 1, 4), (2, 1, 9),       # M < P bubble at M=1
    (3, 2, 1), (3, 2, 2), (3, 2, 5), (3, 2, 11),
    (4, 3, 2), (4, 3, 7),
    (2, 4, 3), (5, 2, 2),                    # explicit underfilled M<P
])
def test_loss_and_gradients_match_serial(P, V, M):
    engine, inputs, targets, loss_fn = _build_pipeline(P, V, M)
    result = engine.run_step(inputs, targets)

    ref_loss, ref_grads = _build_serial(inputs, targets, loss_fn)

    # Loss within 1e-6 relative.
    assert relative_loss_error(ref_loss, result.loss) < 1e-6

    # Every layer gradient within 1e-6 relative.
    stats = compare_gradients(ref_grads, engine.parameters(), rtol=1e-6, atol=1e-8)
    assert stats["max_rel_diff"] < 1e-6

    # Slot bound independent of M and never exceeded.
    assert all(peak <= cap for peak, cap in zip(
        result.peak_slots_per_rank, result.slot_capacity_per_rank))
    assert max(result.slot_capacity_per_rank) == P * V


def test_slot_peak_independent_of_microbatch_count():
    P, V = 3, 2
    peaks = []
    for M in (1, 4, 16, 64):
        engine, inputs, targets, _ = _build_pipeline(P, V, M)
        result = engine.run_step(inputs, targets)
        peaks.append(max(result.peak_slots_per_rank))
    # Capacity fixed at P*V regardless of M.
    assert all(cap == P * V for cap in result.slot_capacity_per_rank)
    assert max(peaks) <= P * V


def test_weight_version_guard_detects_premature_overwrite():
    engine, inputs, targets, _ = _build_pipeline(2, 2, 4)
    # Corrupt the registry mid-flight by forcing a version bump before run.
    # We instead simulate a premature overwrite via monkeypatching the snapshot
    # check: bump versions after the first forward is scheduled.
    original_forward = engine._run_forward
    state = {"calls": 0}

    def sabotage(op):
        original_forward(op)
        state["calls"] += 1
        if state["calls"] == 1:
            engine.versions.bump_all()  # illegal mid-iteration commit

    engine._run_forward = sabotage
    with pytest.raises(WeightVersionError):
        engine.run_step(inputs, targets)


def test_commit_only_after_drain():
    engine, inputs, targets, _ = _build_pipeline(2, 2, 3)
    engine.run_step(inputs, targets)
    # All slots released -> legal commit succeeds and advances versions.
    version = engine.commit_weights()
    assert version == 1
    assert all(pool.in_use == 0 for pool in engine.pools)


def test_scheduler_rejects_bad_geometry():
    with pytest.raises(ValueError):
        InterleavedScheduler(0, 1, 1)
    with pytest.raises(ValueError):
        InterleavedScheduler(2, 1, 0)
