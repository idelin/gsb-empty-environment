"""Matched 15-step training host and numerical comparison report."""

from __future__ import annotations

from dataclasses import dataclass, field

import torch
import torch.nn.functional as F

from .configs import AlignmentCase
from .model import CentralizedAlignNet, ShardedAlignNet, build_matched_pair

TOLERANCE = 1e-6

LAYER_KEYS: tuple[str, ...] = (
    "w1",
    "b1",
    "gn_weight",
    "gn_bias",
    "w2",
    "b2",
)


@dataclass
class StepRecord:
    step: int
    forward_max_abs: float
    loss_reference: float
    loss_sharded: float
    loss_max_abs: float
    grad_max_abs: dict[str, float] = field(default_factory=dict)


@dataclass
class AlignmentReport:
    case: AlignmentCase
    steps: list[StepRecord]
    max_forward_err: float
    max_loss_err: float
    max_grad_err: dict[str, float]
    max_total: float
    reference_losses: list[float]
    sharded_losses: list[float]
    tolerance: float = TOLERANCE

    def passed(self, tolerance: float | None = None) -> bool:
        bound = self.tolerance if tolerance is None else float(tolerance)
        return self.max_total <= bound

    def worst_grad_layer(self) -> tuple[str, float]:
        if not self.max_grad_err:
            return "", 0.0
        return max(self.max_grad_err.items(), key=lambda item: item[1])


def make_batches(case: AlignmentCase) -> list[tuple[torch.Tensor, torch.Tensor]]:
    """Deterministic identical ``(input, target)`` batches for both hosts."""
    generator = torch.Generator(device="cpu").manual_seed(case.seed + 7919)
    batches: list[tuple[torch.Tensor, torch.Tensor]] = []
    for _ in range(case.steps):
        x = torch.randn(
            case.batch_size,
            case.channels,
            case.height,
            case.width,
            generator=generator,
            dtype=case.dtype,
        )
        target = torch.randn(
            case.batch_size,
            case.out_channels,
            case.height,
            case.width,
            generator=generator,
            dtype=case.dtype,
        )
        batches.append((x, target))
    return batches


def max_abs_error(reference: torch.Tensor, sharded: torch.Tensor) -> float:
    """Max absolute error accumulated in float64 for a stable metric."""
    if reference.shape != sharded.shape:
        raise ValueError(
            f"shape mismatch: reference {tuple(reference.shape)} vs sharded "
            f"{tuple(sharded.shape)}"
        )
    delta = reference.detach().to(torch.float64) - sharded.detach().to(torch.float64)
    return float(delta.abs().max().item())


def reference_gradients(model: CentralizedAlignNet) -> dict[str, torch.Tensor]:
    return {
        "w1": model.w1.grad,
        "b1": model.b1.grad,
        "gn_weight": model.gn.weight.grad,
        "gn_bias": model.gn.bias.grad,
        "w2": model.w2.grad,
        "b2": model.b2.grad,
    }


def sharded_gradients(model: ShardedAlignNet) -> dict[str, torch.Tensor]:
    """Assemble per-logical-layer gradients from shard parameter slices."""
    return {
        "w1": torch.cat([unit.w1.grad for unit in model.shards], dim=1),
        "b1": model.b1.grad,
        "gn_weight": torch.cat(
            [unit.gn_weight.grad for unit in model.shards], dim=0
        ),
        "gn_bias": torch.cat([unit.gn_bias.grad for unit in model.shards], dim=0),
        "w2": torch.cat([unit.w2.grad for unit in model.shards], dim=1),
        "b2": model.b2.grad,
    }


def run_alignment(
    case: AlignmentCase,
    *,
    tolerance: float = TOLERANCE,
    build_pair_fn=build_matched_pair,
) -> AlignmentReport:
    """Run ``case.steps`` matched optimizer steps and collect all errors.

    The reference and sharded hosts consume the same deterministic batches,
    start from identical logical parameters and use identical optimizer
    hyperparameters.  Every step records forward output error, every
    logical-layer gradient error and the loss error before the optimizer
    updates both hosts.
    """
    torch.manual_seed(case.seed)
    reference, sharded = build_pair_fn(case)
    batches = make_batches(case)

    reference_optimizer = torch.optim.Adam(reference.parameters(), lr=case.lr)
    sharded_optimizer = torch.optim.Adam(sharded.parameters(), lr=case.lr)
    loss_fn = F.mse_loss

    records: list[StepRecord] = []
    reference_losses: list[float] = []
    sharded_losses: list[float] = []
    max_forward = 0.0
    max_loss = 0.0
    max_grad = {key: 0.0 for key in LAYER_KEYS}

    for step, (x, target) in enumerate(batches):
        reference_optimizer.zero_grad()
        sharded_optimizer.zero_grad()

        reference_output = reference(x)
        reference_loss = loss_fn(reference_output, target)
        reference_loss.backward()

        sharded_output = sharded(x)
        sharded_loss = loss_fn(sharded_output, target)
        sharded_loss.backward()

        forward_error = max_abs_error(reference_output, sharded_output)
        loss_error = abs(
            float(reference_loss.detach().item())
            - float(sharded_loss.detach().item())
        )
        ref_grads = reference_gradients(reference)
        shard_grads = sharded_gradients(sharded)
        grad_errors = {
            key: max_abs_error(ref_grads[key], shard_grads[key]) for key in LAYER_KEYS
        }

        max_forward = max(max_forward, forward_error)
        max_loss = max(max_loss, loss_error)
        for key in LAYER_KEYS:
            max_grad[key] = max(max_grad[key], grad_errors[key])

        records.append(
            StepRecord(
                step=step,
                forward_max_abs=forward_error,
                loss_reference=float(reference_loss.detach().item()),
                loss_sharded=float(sharded_loss.detach().item()),
                loss_max_abs=loss_error,
                grad_max_abs=grad_errors,
            )
        )
        reference_losses.append(float(reference_loss.detach().item()))
        sharded_losses.append(float(sharded_loss.detach().item()))

        reference_optimizer.step()
        sharded_optimizer.step()

    max_total = max([max_forward, max_loss, *max_grad.values()])
    return AlignmentReport(
        case=case,
        steps=records,
        max_forward_err=max_forward,
        max_loss_err=max_loss,
        max_grad_err=max_grad,
        max_total=max_total,
        reference_losses=reference_losses,
        sharded_losses=sharded_losses,
        tolerance=tolerance,
    )


def format_report_row(report: AlignmentReport) -> str:
    worst_layer, worst_grad_error = report.worst_grad_layer()
    status = "PASS" if report.passed() else "FAIL"
    return (
        f"{status}  {report.case.name:<28} "
        f"fwd={report.max_forward_err:.3e} "
        f"loss={report.max_loss_err:.3e} "
        f"grad[{worst_layer}]={worst_grad_error:.3e} "
        f"total={report.max_total:.3e} (tol={report.tolerance:.0e})"
    )
