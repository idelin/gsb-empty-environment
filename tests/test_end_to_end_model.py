"""End-to-end test with real ``loss.backward()`` gradients.

Microbatch mean gradients are harvested from a producer model walking the
canonical stream (with the canonical optimizer updates), then the same
detached gradient records are fed to the reordering coordinator under a
shuffled arrival order plus a checkpoint reload.  The coordinator must
reproduce the producer/reference trajectory to 1e-6.
"""

import copy
import random
from pathlib import Path

import pytest
import torch
import torch.nn as nn
import torch.nn.functional as F

from shadow_gsb.aggregate import harvest_gradients
from shadow_gsb.clock import DecayWarmupConfig
from shadow_gsb.coordinator import CoordinatorConfig, GradAccumShadowCoordinator
from shadow_gsb.records import MicroBatch
from shadow_gsb.reference import SingleCopyContinuousReference

TOL = 1e-6


class MiniDiffusionStack(nn.Module):
    def __init__(self):
        super().__init__()
        self.body = nn.Sequential(nn.Linear(6, 12), nn.Tanh(), nn.Linear(12, 2))

    def forward(self, x):
        return self.body(x)


def _build_real_stream(seed: int = 314):
    torch.manual_seed(seed)
    data_rng = torch.Generator().manual_seed(seed + 1)

    config = CoordinatorConfig(
        window_size=5,
        weight_mode="sample_weighted",
        ema_decay_max=0.97,
        ema_decay_start=0.0,
        ema_warmup_steps=4,
        ema_mode="linear",
    )
    producer = MiniDiffusionStack()
    initial_state = copy.deepcopy(producer.state_dict())
    optimizer = torch.optim.SGD(producer.parameters(), lr=0.05, momentum=0.9)
    reference = SingleCopyContinuousReference(producer, optimizer, config)

    n_windows = 8
    forced_empty = {3}
    windows: list[list[MicroBatch]] = []
    flat: list[MicroBatch] = []
    seq = 0
    for wid in range(n_windows):
        size = 3 + (wid % 3)  # 3..5 variable
        window: list[MicroBatch] = []
        for slot in range(size):
            all_bad_window = wid in forced_empty
            bad_slot = all_bad_window or ((wid + slot) % 4 == 0 and not all_bad_window)
            if bad_slot:
                record = MicroBatch(
                    seq=seq, window_id=wid, slot=slot, window_slots=size,
                    shard_id=f"shard-{slot % 2}", valid=False, sample_weight=0.0,
                    reason="qc_nan",
                )
            else:
                n_samples = int(2 + (seq % 4))
                x = torch.randn(n_samples, 6, generator=data_rng)
                y = torch.randn(n_samples, 2, generator=data_rng)
                optimizer.zero_grad(set_to_none=True)
                loss = F.mse_loss(producer(x), y)
                loss.backward()
                gradients = harvest_gradients(producer)
                optimizer.zero_grad(set_to_none=True)
                record = MicroBatch(
                    seq=seq,
                    gradients=gradients,
                    sample_weight=float(n_samples),
                    shard_id=f"shard-{slot % 2}",
                    window_id=wid,
                    slot=slot,
                    window_slots=size,
                    valid=True,
                )
            window.append(record)
            flat.append(record)
            seq += 1
        windows.append(window)
        # The reference executes the window as soon as its records are built;
        # gradients were computed against the pre-step parameters above.
        reference.run_window(window, window_id=wid)

    arrival = list(flat)
    random.Random(seed + 9).shuffle(arrival)
    return config, initial_state, windows, arrival, reference


def test_real_autograd_stream_matches_reference_with_reload(tmp_path: Path):
    config, initial_state, windows, arrival, reference = _build_real_stream()

    coord_model = MiniDiffusionStack()
    coord_model.load_state_dict(copy.deepcopy(initial_state))
    coord_opt = torch.optim.SGD(coord_model.parameters(), lr=0.05, momentum=0.9)
    coord = GradAccumShadowCoordinator(coord_model, coord_opt, config)

    coord_traj: list[dict] = []
    cut = len(arrival) // 2

    def drain(events, coordinator):
        for batch in events:
            for outcome in coordinator.submit(batch):
                if outcome.kind == "optimizer_step":
                    coord_traj.append(
                        {
                            "step": outcome.step,
                            "main": {
                                name: p.detach().clone()
                                for name, p in coordinator.model.named_parameters()
                            },
                            "shadow": {
                                name: t.detach().clone()
                                for name, t in coordinator.ema.shadow.items()
                            },
                        }
                    )

    drain(arrival[:cut], coord)
    ckpt = tmp_path / "e2e.pt"
    coord.save_checkpoint(ckpt)

    resumed_model = MiniDiffusionStack()
    resumed_opt = torch.optim.SGD(resumed_model.parameters(), lr=0.05, momentum=0.9)
    coord = GradAccumShadowCoordinator.resume(ckpt, resumed_model, resumed_opt, config)
    drain(arrival[cut:], coord)
    coord.flush()

    assert len(coord_traj) == len(reference.trajectory)
    worst_main = 0.0
    worst_shadow = 0.0
    for ref_point, coord_point in zip(reference.trajectory, coord_traj):
        assert ref_point.step == coord_point["step"]
        for name, ref_param in ref_point.main_params.items():
            worst_main = max(
                worst_main,
                float((ref_param - coord_point["main"][name]).abs().max().item()),
            )
        for name, ref_shadow in ref_point.shadow_params.items():
            worst_shadow = max(
                worst_shadow,
                float((ref_shadow - coord_point["shadow"][name]).abs().max().item()),
            )
    assert worst_main <= TOL, worst_main
    assert worst_shadow <= TOL, worst_shadow
    assert coord.clock.empty_windows == reference.clock.empty_windows == 1


def test_harvest_requires_grad():
    model = nn.Linear(4, 2)
    with pytest.raises(Exception):
        harvest_gradients(model)
