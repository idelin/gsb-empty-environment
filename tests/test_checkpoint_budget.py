import time
from pathlib import Path

import pytest
import torch
import torch.nn as nn

from shadow_gsb.checkpoint import (
    check_budget,
    load_state_file,
    save_state_file,
    tensor_storage_bytes,
)
from shadow_gsb.coordinator import CoordinatorConfig, GradAccumShadowCoordinator
from shadow_gsb.records import MicroBatch


class BigLinear(nn.Module):
    def __init__(self, width: int = 1024):
        super().__init__()
        self.fc = nn.Linear(width, width)

    def forward(self, x):  # pragma: no cover
        return self.fc(x)


def _gradient_records(
    model: nn.Module,
    count: int,
    window_id: int,
    slots: int,
    seed: int = 0,
    start_slot: int = 0,
):
    rng = torch.Generator().manual_seed(seed)
    records = []
    for offset in range(count):
        slot = start_slot + offset
        gradients = {
            name: torch.randn(parameter.shape, generator=rng)
            for name, parameter in model.named_parameters()
        }
        records.append(
            MicroBatch(
                seq=window_id * slots + slot,
                gradients=gradients,
                sample_weight=1.0 + 0.1 * slot,
                shard_id=f"shard-{slot % 3}",
                window_id=window_id,
                slot=slot,
                window_slots=slots,
            )
        )
    return records


def test_checkpoint_roundtrip_restores_every_tensor(tmp_path: Path):
    torch.manual_seed(5)
    model = nn.Sequential(nn.Linear(8, 16), nn.Tanh(), nn.Linear(16, 4))
    optimizer = torch.optim.SGD(model.parameters(), lr=0.02, momentum=0.9)
    config = CoordinatorConfig(window_size=4, ema_warmup_steps=3, ema_decay_max=0.9)
    coord = GradAccumShadowCoordinator(model, optimizer, config)

    # One completed window (two effective steps? no: one window -> one step).
    window0 = _gradient_records(model, 4, window_id=0, slots=4, seed=1)
    outcomes = []
    for record in window0:
        outcomes.extend(coord.submit(record))
    assert len(outcomes) == 1 and outcomes[0].kind == "optimizer_step"

    # Partial second window held in the reorder buffer.
    partial = _gradient_records(model, 2, window_id=1, slots=4, seed=2)
    for record in partial:
        coord.submit(record)
    assert coord.buffer.pending_record_count() == 2

    ckpt = tmp_path / "full.pt"
    report = coord.save_checkpoint(ckpt)
    assert ckpt.exists()
    assert not list(tmp_path.glob(".full.pt.tmp-*"))

    restored_model = nn.Sequential(nn.Linear(8, 16), nn.Tanh(), nn.Linear(16, 4))
    restored_optimizer = torch.optim.SGD(restored_model.parameters(), lr=0.02, momentum=0.9)
    restored = GradAccumShadowCoordinator.resume(ckpt, restored_model, restored_optimizer, config)

    # Main parameters exact.
    for (name, original), (_, loaded) in zip(model.named_parameters(), restored_model.named_parameters()):
        assert torch.equal(original, loaded), name
    # Shadow exact.
    for name, tensor in coord.ema.shadow.items():
        assert torch.equal(tensor, restored.ema.shadow[name]), name
    # Clock / schedule alignment.
    assert restored.clock.step == coord.clock.step == 1
    assert restored.ema.schedule.config == coord.ema.schedule.config
    # Pending buffer records exact (gradients included).
    assert restored.buffer.pending_record_count() == 2
    original_state = coord.buffer.state_dict()
    restored_state = restored.buffer.state_dict()
    assert restored_state["drain_cursor"] == original_state["drain_cursor"] == 1
    for wid in ("1",):
        orig_records = original_state["windows"][wid]["records"]
        rest_records = restored_state["windows"][wid]["records"]
        assert len(orig_records) == len(rest_records) == 2
        for o, r in zip(orig_records, rest_records):
            assert o["seq"] == r["seq"]
            for name in o["gradients"]:
                assert torch.equal(o["gradients"][name], r["gradients"][name])
    # Optimizer momentum buffers restored.
    orig_opt_state = optimizer.state_dict()["state"]
    rest_opt_state = restored_optimizer.state_dict()["state"]
    assert len(orig_opt_state) == len(rest_opt_state)
    for index in orig_opt_state:
        assert torch.equal(
            orig_opt_state[index]["momentum_buffer"],
            rest_opt_state[index]["momentum_buffer"],
        )
    assert report.bytes_written > 0

    # Continue with the missing slots 2 and 3 of window 1 (new seq numbers).
    remaining = _gradient_records(
        model, 2, window_id=1, slots=4, seed=3, start_slot=2
    )
    remaining_for_original = _gradient_records(
        model, 2, window_id=1, slots=4, seed=3, start_slot=2
    )
    for record in remaining:
        restored.submit(record)
    restored.flush()
    for record in remaining_for_original:
        coord.submit(record)
    coord.flush()
    for (name, a), (_, b) in zip(model.named_parameters(), restored_model.named_parameters()):
        assert torch.equal(a, b), name
    for name, tensor in coord.ema.shadow.items():
        assert torch.equal(tensor, restored.ema.shadow[name]), name


def test_save_load_time_and_size_budget(tmp_path: Path):
    model = BigLinear(width=1024)  # ~1.05M parameters -> ~4.2 MiB per tensor copy
    optimizer = torch.optim.SGD(model.parameters(), lr=0.01, momentum=0.9)
    config = CoordinatorConfig(window_size=4, ema_warmup_steps=100)
    coord = GradAccumShadowCoordinator(model, optimizer, config)

    records = _gradient_records(model, 4, window_id=0, slots=4, seed=9)
    for record in records:
        coord.submit(record)

    parameter_bytes = sum(p.numel() * p.element_size() for p in model.parameters())
    assert parameter_bytes > 4_000_000

    ckpt = tmp_path / "big.pt"
    started = time.perf_counter()
    report = coord.save_checkpoint(ckpt)
    save_wall = time.perf_counter() - started
    assert report.save_seconds <= save_wall + 1e-9

    loaded_state, load_seconds = load_state_file(ckpt)
    report.load_seconds = load_seconds
    violations = check_budget(report, parameter_bytes)
    assert violations == [], violations

    # Structural storage accounting: checkpoint contains model + optimizer state
    # + EMA shadow (plus small metadata); never an unbounded buffer.
    state_bytes = tensor_storage_bytes(loaded_state)
    assert state_bytes <= 4 * parameter_bytes + 2_000_000
    assert save_wall < 10.0 and load_seconds < 10.0


def test_coordinator_extra_memory_is_bounded(tmp_path: Path):
    model = nn.Linear(32, 32)
    optimizer = torch.optim.SGD(model.parameters(), lr=0.01)
    config = CoordinatorConfig(window_size=4)
    coord = GradAccumShadowCoordinator(model, optimizer, config)
    parameter_bytes = sum(p.numel() * p.element_size() for p in model.parameters())

    # Quiescent after a completed window: only the required shadow copy is extra.
    for record in _gradient_records(model, 4, 0, 4, seed=0):
        coord.submit(record)
    report = coord.memory_report()
    assert report["ema_shadow_bytes"] == parameter_bytes
    assert report["reorder_buffer_bytes"] == 0
    assert report["coordinator_extra_bytes"] == parameter_bytes

    # Mid-window: at most window_size contribution sets are buffered.
    for record in _gradient_records(model, 2, 1, 4, seed=1):
        coord.submit(record)
    mid = coord.memory_report()
    assert mid["reorder_buffer_bytes"] <= 2 * parameter_bytes
    assert mid["coordinator_extra_bytes"] <= 3 * parameter_bytes


def test_state_file_validation_rejects_bad_format(tmp_path: Path):
    from shadow_gsb.checkpoint import save_state_file
    from shadow_gsb.errors import CheckpointFormatError

    bad = tmp_path / "bad.pt"
    save_state_file(bad, {"format": "something_else", "version": 1})
    with pytest.raises(CheckpointFormatError):
        from shadow_gsb.checkpoint import load_state_file

        load_state_file(bad)
