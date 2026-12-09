"""End-to-end acceptance scenario for the coordinated scheduling component.

The scenario reproduces every failure mode called out in the task:

* bad microbatches interleaved with valid ones (QC skip),
* two accumulation windows whose slots are all bad -> empty steps,
* out-of-order arrival across four shards (seeded shuffle),
* three atomic checkpoint save / process-restart / load cycles, including
  snapshots taken while windows are still partially reassembled,
* SGD-with-momentum and Adam optimizers.

After every effective optimizer step the coordinator's main and shadow parameters
are compared against the single-copy continuous reference with a hard
``1e-6`` maximum-absolute-error threshold.  It also checks the monotonic decay
trace, clock/empty-step accounting and checkpoint time/size budgets.

Run:
    python -m shadow_gsb.acceptance
    # or: python run_acceptance.py
"""

from __future__ import annotations

import copy
import json
import os
import random
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import torch
import torch.nn as nn

from .checkpoint import check_budget
from .clock import DecayWarmup
from .coordinator import CoordinatorConfig, GradAccumShadowCoordinator
from .records import MicroBatch
from .reference import SingleCopyContinuousReference

ACCEPTANCE_TOLERANCE = 1e-6
SCENARIO_SEED = 20261210
N_WINDOWS = 24
FORCED_EMPTY_WINDOWS = (5, 13)
SHARD_COUNT = 4


class TinyDiffusionHost(nn.Module):
    """Small CPU stand-in for a diffusion host's trainable stack."""

    def __init__(self) -> None:
        super().__init__()
        self.net = nn.Sequential(
            nn.Linear(12, 24),
            nn.Tanh(),
            nn.Linear(24, 4),
        )

    def forward(self, x: torch.Tensor) -> torch.Tensor:  # pragma: no cover - unused
        return self.net(x)


@dataclass
class Scenario:
    config: CoordinatorConfig
    windows: list[list[MicroBatch]]
    arrival: list[MicroBatch]
    segment_boundaries: list[int]
    forced_empty_windows: tuple[int, ...]
    seed: int


def _window_size(window_id: int) -> int:
    return 3 + (window_id * 7 + 1) % 4  # deterministic 3..6 variable accumulation


def _is_bad_slot(window_id: int, slot: int) -> bool:
    if window_id in FORCED_EMPTY_WINDOWS:
        return True
    return ((window_id + 2 * slot) % 5) == 0


def build_scenario(
    *,
    seed: int = SCENARIO_SEED,
    n_windows: int = N_WINDOWS,
    ema_warmup_steps: int = 8,
    weight_mode: str = "sample_weighted",
    shuffle_seed: int | None = None,
) -> Scenario:
    """Build the canonical window stream and a shuffled arrival order."""
    config = CoordinatorConfig(
        window_size=6,  # upper bound; windows carry explicit variable slot counts
        weight_mode=weight_mode,
        ema_decay_max=0.99,
        ema_decay_start=0.0,
        ema_warmup_steps=ema_warmup_steps,
        ema_mode="linear",
    )

    torch.manual_seed(seed)
    template = TinyDiffusionHost()
    param_shapes = {name: tuple(p.shape) for name, p in template.named_parameters()}
    grad_rng = torch.Generator().manual_seed(seed + 1)

    windows: list[list[MicroBatch]] = []
    canonical_flat: list[MicroBatch] = []
    seq_counter = 0
    for window_id in range(n_windows):
        size = _window_size(window_id)
        window_records: list[MicroBatch] = []
        for slot in range(size):
            seq = seq_counter
            seq_counter += 1
            bad = _is_bad_slot(window_id, slot)
            shard_id = f"shard-{(window_id + slot) % SHARD_COUNT}"
            if bad:
                record = MicroBatch(
                    seq=seq,
                    gradients=None,
                    sample_weight=0.0,
                    shard_id=shard_id,
                    window_id=window_id,
                    slot=slot,
                    window_slots=size,
                    valid=False,
                    reason="qc_corrupt_microbatch",
                )
            else:
                scale = 0.5 + ((window_id * 3 + slot) % 5) * 0.2
                gradients = {
                    name: torch.randn(shape, generator=grad_rng, dtype=torch.float32).mul_(scale)
                    for name, shape in param_shapes.items()
                }
                weight = 1.0 + ((window_id * 13 + slot * 5) % 10) * 0.25
                record = MicroBatch(
                    seq=seq,
                    gradients=gradients,
                    sample_weight=weight,
                    shard_id=shard_id,
                    window_id=window_id,
                    slot=slot,
                    window_slots=size,
                    valid=True,
                )
            window_records.append(record)
            canonical_flat.append(record)
        windows.append(window_records)

    arrival = list(canonical_flat)
    rng = random.Random(seed + 777 if shuffle_seed is None else shuffle_seed)
    rng.shuffle(arrival)

    total = len(arrival)
    boundaries = [max(1, total // 4), total // 2, (3 * total) // 4]
    boundaries = sorted(set(boundaries))
    return Scenario(
        config=config,
        windows=windows,
        arrival=arrival,
        segment_boundaries=boundaries,
        forced_empty_windows=FORCED_EMPTY_WINDOWS,
        seed=seed,
    )


def _new_model_and_optimizer(optimizer_name: str, lr: float) -> tuple[nn.Module, Any]:
    torch.manual_seed(SCENARIO_SEED)
    model = TinyDiffusionHost()
    if optimizer_name == "sgd_momentum":
        optimizer = torch.optim.SGD(model.parameters(), lr=lr, momentum=0.9)
    elif optimizer_name == "adam":
        optimizer = torch.optim.Adam(model.parameters(), lr=lr, betas=(0.9, 0.999))
    else:  # pragma: no cover
        raise ValueError(optimizer_name)
    return model, optimizer


def _snapshot_coordinator(coord: GradAccumShadowCoordinator, outcome: Any) -> dict[str, Any]:
    return {
        "step": outcome.step,
        "decay": outcome.decay,
        "main": {
            name: parameter.detach().clone()
            for name, parameter in coord.model.named_parameters()
        },
        "shadow": {
            name: tensor.detach().clone() for name, tensor in coord.ema.shadow.items()
        },
    }


def _run_coordinator_with_reloads(
    scenario: Scenario,
    *,
    optimizer_name: str,
    lr: float,
    checkpoint_dir: Path,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Drive the shuffled stream through the coordinator with reload cycles."""
    model, optimizer = _new_model_and_optimizer(optimizer_name, lr)
    coord = GradAccumShadowCoordinator(model, optimizer, scenario.config)

    trajectory: list[dict[str, Any]] = []
    timings: dict[str, list[float]] = {"save_seconds": [], "load_seconds": []}
    sizes: list[int] = []
    reloads = 0
    memory_reports: list[dict[str, int]] = []

    boundaries = set(scenario.segment_boundaries)
    for event_index, batch in enumerate(scenario.arrival):
        outcomes = coord.submit(batch)
        for outcome in outcomes:
            if outcome.kind == "optimizer_step":
                trajectory.append(_snapshot_coordinator(coord, outcome))

        if (event_index + 1) in boundaries:
            cycle = reloads
            path = checkpoint_dir / f"cycle_{cycle}.pt"
            report = coord.save_checkpoint(path)
            timings["save_seconds"].append(report.save_seconds)
            sizes.append(report.bytes_written)
            memory_reports.append(coord.memory_report())

            # Simulate process restart: fresh model/optimizer objects, then load
            # the full snapshot (including the in-flight reorder buffer).
            resumed_model, resumed_optimizer = _new_model_and_optimizer(optimizer_name, lr)
            new_coord = GradAccumShadowCoordinator(
                resumed_model, resumed_optimizer, scenario.config
            )
            _, load_report = new_coord.load_checkpoint(
                path, model=resumed_model, optimizer=resumed_optimizer
            )
            timings["load_seconds"].append(load_report.load_seconds or 0.0)
            coord = new_coord
            reloads += 1

    leftover = coord.flush()
    for outcome in leftover:
        if outcome.kind == "optimizer_step":
            trajectory.append(_snapshot_coordinator(coord, outcome))

    parameter_bytes = sum(
        parameter.numel() * parameter.element_size() for parameter in model.parameters()
    )
    budget_violations: list[str] = []
    if timings["save_seconds"] and max(timings["save_seconds"]) > 10.0:
        budget_violations.append("save time budget exceeded")
    if timings["load_seconds"] and max(timings["load_seconds"]) > 10.0:
        budget_violations.append("load time budget exceeded")
    if sizes:
        from .checkpoint import CheckpointReport

        fake = CheckpointReport(
            path=str(checkpoint_dir),
            bytes_written=max(sizes),
            save_seconds=max(timings["save_seconds"] or [0.0]),
            load_seconds=max(timings["load_seconds"] or [0.0]),
        )
        budget_violations.extend(check_budget(fake, parameter_bytes))

    final_stats = coord.stats.to_dict()
    final_clock = coord.clock.state_dict()
    return trajectory, {
        "reloads": reloads,
        "timings": timings,
        "checkpoint_bytes": sizes,
        "memory_reports": memory_reports,
        "budget_violations": budget_violations,
        "stats": final_stats,
        "clock": final_clock,
        "parameter_bytes": parameter_bytes,
    }


def _run_reference(scenario: Scenario, *, optimizer_name: str, lr: float) -> list[dict[str, Any]]:
    model, optimizer = _new_model_and_optimizer(optimizer_name, lr)
    reference = SingleCopyContinuousReference(model, optimizer, scenario.config)
    reference.run_stream(scenario.windows)
    return [
        {
            "step": point.step,
            "decay": point.decay,
            "main": point.main_params,
            "shadow": point.shadow_params,
        }
        for point in reference.trajectory
    ]


def _compare(
    reference_traj: list[dict[str, Any]],
    coordinator_traj: list[dict[str, Any]],
    schedule: DecayWarmup,
    tolerance: float,
) -> dict[str, Any]:
    max_main = 0.0
    max_shadow = 0.0
    max_decay = 0.0
    worst_main_at = -1
    worst_shadow_at = -1

    if len(reference_traj) != len(coordinator_traj):
        return {
            "matched": False,
            "reason": f"trajectory length mismatch: reference={len(reference_traj)} "
            f"coordinator={len(coordinator_traj)}",
            "max_main_abs_diff": None,
            "max_shadow_abs_diff": None,
            "max_decay_abs_diff": None,
            "tolerance": tolerance,
        }

    monotonic_violations: list[int] = []
    previous_decay: float | None = None
    for index, (ref_point, coord_point) in enumerate(zip(reference_traj, coordinator_traj)):
        if ref_point["step"] != coord_point["step"]:
            return {
                "matched": False,
                "reason": f"step mismatch at trajectory index {index}: "
                f"ref={ref_point['step']} coord={coord_point['step']}",
                "max_main_abs_diff": max_main,
                "max_shadow_abs_diff": max_shadow,
                "max_decay_abs_diff": max_decay,
                "tolerance": tolerance,
            }

        for name, ref_tensor in ref_point["main"].items():
            diff = float(
                (ref_tensor - coord_point["main"][name]).abs().max().item()
            )
            if diff > max_main:
                max_main = diff
                worst_main_at = index
        for name, ref_tensor in ref_point["shadow"].items():
            diff = float(
                (ref_tensor - coord_point["shadow"][name]).abs().max().item()
            )
            if diff > max_shadow:
                max_shadow = diff
                worst_shadow_at = index

        decay_ref = float(ref_point["decay"])
        decay_coord = float(coord_point["decay"])
        max_decay = max(max_decay, abs(decay_ref - decay_coord))
        expected_decay = schedule.decay_at(ref_point["step"])
        if abs(decay_ref - expected_decay) > 0.0:
            monotonic_violations.append(index)
        if previous_decay is not None and decay_ref + 1e-15 < previous_decay:
            monotonic_violations.append(index)
        previous_decay = decay_ref

    passed = (
        max_main <= tolerance
        and max_shadow <= tolerance
        and max_decay == 0.0
        and not monotonic_violations
    )
    return {
        "matched": passed,
        "reason": None if passed else "tolerance or schedule invariant violated",
        "max_main_abs_diff": max_main,
        "max_shadow_abs_diff": max_shadow,
        "worst_main_step_index": worst_main_at,
        "worst_shadow_step_index": worst_shadow_at,
        "max_decay_abs_diff": max_decay,
        "decay_monotonic": not any(
            float(reference_traj[i]["decay"]) + 1e-15
            < float(reference_traj[i - 1]["decay"])
            for i in range(1, len(reference_traj))
        ),
        "decay_alignment_violations": monotonic_violations,
        "tolerance": tolerance,
        "steps_compared": len(reference_traj),
    }


def run_acceptance(
    *,
    tolerance: float = ACCEPTANCE_TOLERANCE,
    checkpoint_root: str | Path | None = None,
    verbose: bool = True,
) -> dict[str, Any]:
    """Run the full acceptance scenario across both optimizers. Returns a report."""
    started = time.perf_counter()
    scenario = build_scenario()
    schedule = DecayWarmup(scenario.config.ema_config())

    root = Path(checkpoint_root) if checkpoint_root is not None else Path(
        tempfile.mkdtemp(prefix="shadow_gsb_accept_", dir=os.environ.get("TMPDIR") or None)
    )
    root.mkdir(parents=True, exist_ok=True)

    optimizer_reports: dict[str, Any] = {}
    all_passed = True
    for optimizer_name, lr in (("sgd_momentum", 0.05), ("adam", 1e-3)):
        ref_traj = _run_reference(scenario, optimizer_name=optimizer_name, lr=lr)
        coord_traj, runtime_info = _run_coordinator_with_reloads(
            scenario,
            optimizer_name=optimizer_name,
            lr=lr,
            checkpoint_dir=root / optimizer_name,
        )
        comparison = _compare(ref_traj, coord_traj, schedule, tolerance)
        expected_empty = len(scenario.forced_empty_windows)
        actual_empty = runtime_info["clock"]["empty_windows"]
        accounting_ok = (
            runtime_info["clock"]["step"] == comparison.get("steps_compared", -1)
            and actual_empty == expected_empty
            and runtime_info["reloads"] >= 3
            and not runtime_info["budget_violations"]
        )
        case_passed = bool(comparison["matched"] and accounting_ok)
        all_passed = all_passed and case_passed
        optimizer_reports[optimizer_name] = {
            "comparison": comparison,
            "accounting_ok": accounting_ok,
            "expected_empty_windows": expected_empty,
            "actual_empty_windows": actual_empty,
            "clock_step": runtime_info["clock"]["step"],
            "reloads": runtime_info["reloads"],
            "save_seconds_max": max(runtime_info["timings"]["save_seconds"] or [0.0]),
            "load_seconds_max": max(runtime_info["timings"]["load_seconds"] or [0.0]),
            "checkpoint_bytes_max": max(runtime_info["checkpoint_bytes"] or [0]),
            "parameter_bytes": runtime_info["parameter_bytes"],
            "budget_violations": runtime_info["budget_violations"],
            "stats": runtime_info["stats"],
            "memory_reports": runtime_info["memory_reports"],
            "passed": case_passed,
        }

    report = {
        "passed": all_passed,
        "tolerance": tolerance,
        "scenario_seed": SCENARIO_SEED,
        "n_windows": N_WINDOWS,
        "checkpoint_root": str(root),
        "elapsed_seconds": time.perf_counter() - started,
        "optimizers": optimizer_reports,
    }

    if verbose:
        _print_report(report)
    return report


def _print_report(report: dict[str, Any]) -> None:
    print("=" * 72)
    print("shadow_gsb acceptance report")
    print(f"  passed      : {report['passed']}")
    print(f"  tolerance   : {report['tolerance']:.0e} max abs")
    print(f"  elapsed     : {report['elapsed_seconds']:.3f}s")
    print(f"  checkpoints : {report['checkpoint_root']}")
    for name, info in report["optimizers"].items():
        comp = info["comparison"]
        print("-" * 72)
        print(f"  optimizer   : {name}")
        print(f"    steps compared      : {comp.get('steps_compared')}")
        print(f"    max main abs diff   : {comp.get('max_main_abs_diff')}")
        print(f"    max shadow abs diff : {comp.get('max_shadow_abs_diff')}")
        print(f"    max decay abs diff  : {comp.get('max_decay_abs_diff')}")
        print(f"    decay monotonic     : {comp.get('decay_monotonic')}")
        print(f"    empty windows        : {info['actual_empty_windows']} "
              f"(expected {info['expected_empty_windows']})")
        print(f"    reload cycles       : {info['reloads']}")
        print(f"    save/load max (s)   : {info['save_seconds_max']:.4f} / "
              f"{info['load_seconds_max']:.4f}")
        print(f"    checkpoint max (MiB): {info['checkpoint_bytes_max'] / 1048576:.3f}")
        print(f"    budget violations    : {info['budget_violations']}")
        print(f"    case passed         : {info['passed']}")
    print("=" * 72)


def main() -> int:
    report = run_acceptance(verbose=True)
    if os.environ.get("SHADOW_GSB_REPORT_JSON"):
        with open(os.environ["SHADOW_GSB_REPORT_JSON"], "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=2, default=str)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
