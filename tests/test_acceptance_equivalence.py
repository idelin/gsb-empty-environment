"""The headline acceptance: coordinator-with-skips/shuffle/restarts vs reference."""

from pathlib import Path
import copy

import pytest
import torch

from shadow_gsb.acceptance import (
    ACCEPTANCE_TOLERANCE,
    TinyDiffusionHost,
    build_scenario,
    run_acceptance,
)
from shadow_gsb.clock import DecayWarmup
from shadow_gsb.coordinator import CoordinatorConfig, GradAccumShadowCoordinator
from shadow_gsb.reference import SingleCopyContinuousReference


def test_full_acceptance_scenario_passes_1e6(tmp_path: Path):
    report = run_acceptance(checkpoint_root=tmp_path / "accept", verbose=False)
    assert report["passed"], report

    for optimizer_name, info in report["optimizers"].items():
        comp = info["comparison"]
        assert comp["matched"], comp
        assert comp["max_main_abs_diff"] <= ACCEPTANCE_TOLERANCE
        assert comp["max_shadow_abs_diff"] <= ACCEPTANCE_TOLERANCE
        assert comp["max_decay_abs_diff"] == 0.0
        assert comp["decay_monotonic"] is True
        assert comp["decay_alignment_violations"] == []
        assert info["accounting_ok"] is True
        assert info["actual_empty_windows"] == info["expected_empty_windows"] == 2
        assert info["reloads"] >= 3
        assert info["budget_violations"] == []

        # The observed errors should be far below the contractual threshold in
        # this deterministic float32 scenario (keeps the 1e-6 gate meaningful).
        assert comp["max_main_abs_diff"] < 1e-5
        assert comp["max_shadow_abs_diff"] < 1e-5


def test_decay_trace_matches_clock_schedule_after_every_step():
    scenario = build_scenario(ema_warmup_steps=5)
    schedule = DecayWarmup(scenario.config.ema_config())

    ref_model = TinyDiffusionHost()
    ref_opt = torch.optim.SGD(ref_model.parameters(), lr=0.03, momentum=0.9)
    reference = SingleCopyContinuousReference(ref_model, ref_opt, scenario.config)
    reference.run_stream(scenario.windows)

    decays = reference.decay_sequence()
    steps = [point.step for point in reference.trajectory]
    assert steps == list(range(1, len(steps) + 1))
    expected = [schedule.decay_at(step) for step in steps]
    assert decays == pytest.approx(expected, abs=0.0)
    assert all(current >= previous for previous, current in zip(decays, decays[1:]))
    # Warmup of 5 steps with max 0.99: by step 5 the curve reaches 0.99.
    assert decays[4] == pytest.approx(0.99)
    assert decays[-1] == pytest.approx(0.99)


def test_coordinator_matches_reference_with_single_reload_mid_window(tmp_path: Path):
    """A checkpoint taken mid-window must restore the pending reassembly state."""
    scenario = build_scenario(n_windows=6, ema_warmup_steps=3)
    torch.manual_seed(11)

    ref_model = TinyDiffusionHost()
    coord_model = copy.deepcopy(ref_model)
    ref_opt = torch.optim.Adam(ref_model.parameters(), lr=1e-3)
    reference = SingleCopyContinuousReference(ref_model, ref_opt, scenario.config)
    reference.run_stream(scenario.windows)

    coord_opt = torch.optim.Adam(coord_model.parameters(), lr=1e-3)
    coord = GradAccumShadowCoordinator(coord_model, coord_opt, scenario.config)

    # Submit only the first 7 arrival events (almost certainly mid-window),
    # checkpoint, then restart and feed the rest.
    cut = 7
    for batch in scenario.arrival[:cut]:
        coord.submit(batch)
    ckpt = tmp_path / "mid_window.pt"
    coord.save_checkpoint(ckpt)

    resumed_model = TinyDiffusionHost()
    resumed_opt = torch.optim.Adam(resumed_model.parameters(), lr=1e-3)
    coord = GradAccumShadowCoordinator.resume(ckpt, resumed_model, resumed_opt, scenario.config)
    for batch in scenario.arrival[cut:]:
        coord.submit(batch)
    coord.flush()

    assert len(coord.stats.outcomes) == len(reference.outcomes)

    # Direct final-state comparison plus per-step trajectory via a fresh driven
    # coordinator that records snapshots is done in the full acceptance; here we
    # assert the restored final parameters equal the reference final parameters.
    for (name, ref_param), coord_param in zip(
        ref_model.named_parameters(), coord.model.named_parameters()
    ):
        diff = (ref_param.detach() - coord_param.detach()).abs().max().item()
        assert diff <= ACCEPTANCE_TOLERANCE, (name, diff)
    for name, ref_shadow in reference.ema.shadow.items():
        coord_shadow = coord.ema.shadow[name]
        diff = (ref_shadow - coord_shadow).abs().max().item()
        assert diff <= ACCEPTANCE_TOLERANCE, ("shadow", name, diff)
    assert coord.clock.step == reference.clock.step
    assert coord.clock.empty_windows == reference.clock.empty_windows
