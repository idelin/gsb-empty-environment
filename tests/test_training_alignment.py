"""Acceptance tests: 1..8 shards x non-divisible groups, 15-step alignment.

The strict matrix runs the matched centralized reference and the emulated
S-shard aligned host for 15 Adam steps on identical deterministic batches.
Every step checks forward output, all six logical parameter gradients and
the loss value; the gate is max absolute error <= 1e-6 (float64 CPU).
"""

from __future__ import annotations

import dataclasses
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import pytest
import torch

from shard_align.configs import FULL_GRID_CASES, STRICT_CASES
from shard_align.host import LAYER_KEYS, TOLERANCE, run_alignment


def test_strict_matrix_covers_every_shard_count() -> None:
    shard_counts = {case.num_shards for case in STRICT_CASES}
    assert shard_counts == set(range(1, 9))
    assert len(STRICT_CASES) >= 30
    uneven = [
        case
        for case in STRICT_CASES
        if len(set(case.group_sizes)) > 1 or case.channels % case.num_shards != 0
    ]
    assert uneven, "matrix must include non-divisible group/shard configs"


@pytest.mark.parametrize("case", list(STRICT_CASES), ids=lambda case: case.name)
def test_15_step_forward_gradients_loss_alignment(case) -> None:
    assert case.steps == 15
    report = run_alignment(case, tolerance=TOLERANCE)

    assert report.max_forward_err <= TOLERANCE, (
        f"{case.name}: forward max abs err {report.max_forward_err:.3e} > {TOLERANCE}"
    )
    assert report.max_loss_err <= TOLERANCE, (
        f"{case.name}: loss trajectory max abs err {report.max_loss_err:.3e} > "
        f"{TOLERANCE}; ref={report.reference_losses} shard={report.sharded_losses}"
    )
    for layer in LAYER_KEYS:
        error = report.max_grad_err[layer]
        assert error <= TOLERANCE, (
            f"{case.name}: gradient[{layer}] max abs err {error:.3e} > {TOLERANCE}"
        )
    assert report.max_total <= TOLERANCE
    assert len(report.reference_losses) == 15
    assert len(report.sharded_losses) == 15


@pytest.mark.parametrize("case", list(FULL_GRID_CASES), ids=lambda case: case.name)
def test_exhaustive_grid_single_step_forward_and_grads(case) -> None:
    # Exhaustive S=1..8 x C x partition coverage at the gradient level
    # (initial matched parameters, one backward), complementing the expensive
    # 15-step curated trajectory matrix.
    one_step = dataclasses.replace(case, steps=1)
    report = run_alignment(one_step, tolerance=TOLERANCE)
    assert report.max_total <= TOLERANCE, (
        f"{case.name}: single-step max abs err {report.max_total:.3e} > {TOLERANCE}; "
        f"fwd={report.max_forward_err:.3e} loss={report.max_loss_err:.3e} "
        f"grads={report.max_grad_err}"
    )


def test_float32_path_remains_close_on_headline_config() -> None:
    # Real float32 CPU path: reduction-order rounding is larger than fp64, so
    # this is a structural accuracy smoke gate rather than the contractual
    # 1e-6 gate (which is enforced by the float64 matrix above).
    case = dataclasses.replace(
        next(case for case in STRICT_CASES if case.name == "gn-uneven-C16-G3-S3"),
        dtype=torch.float32,
    )
    report = run_alignment(case)
    assert report.max_forward_err < 1e-4
    assert report.max_loss_err < 1e-4
    for layer in LAYER_KEYS:
        assert report.max_grad_err[layer] < 1e-4, (
            f"float32 {layer} grad err {report.max_grad_err[layer]:.3e}"
        )
