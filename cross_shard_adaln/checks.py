"""Deterministic numerical parity checks and ten-step trajectory reporting."""

from __future__ import annotations

import argparse
import json
from dataclasses import dataclass, field
from typing import Any

import torch
import torch.nn.functional as F

from .module import CrossShardAdaLNZero
from .reference import SingleCopyAdaLNZero

DEFAULT_TOLERANCE = 1e-6
TRAIN_STEPS = 10
DEFAULT_HIDDEN_SIZES = (11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47)
DEFAULT_SHARD_COUNTS = tuple(range(1, 9))
WORST_KEYS = (
    "forward_output",
    "modulation",
    "loss_value",
    "projection_weight_gradient",
    "projection_bias_gradient",
    "condition_gradient",
    "projection_weight_parameter",
    "projection_bias_parameter",
)


@dataclass
class ParityPair:
    reference: SingleCopyAdaLNZero
    sharded: CrossShardAdaLNZero
    hidden: torch.Tensor
    condition: torch.Tensor
    target: torch.Tensor
    config: dict[str, Any] = field(default_factory=dict)


def max_abs_difference(left: torch.Tensor, right: torch.Tensor) -> float:
    difference = (left.detach().to(torch.float64) - right.detach().to(torch.float64)).abs()
    return float(difference.max().item())


def _make_optimizer(name: str, parameters, lr: float):
    if name == "sgd":
        return torch.optim.SGD(parameters, lr=lr)
    if name == "adam":
        return torch.optim.Adam(parameters, lr=lr)
    raise ValueError(f"unsupported optimizer: {name}")


def build_parity_pair(
    hidden_size: int,
    num_shards: int = 1,
    *,
    cond_dim: int = 12,
    batch_size: int = 2,
    seq_len: int = 4,
    eps: float = 1e-6,
    dtype: torch.dtype = torch.float64,
    device: torch.device | str = "cpu",
    seed: int = 20261211,
    shard_sizes: tuple[int, ...] | list[int] | None = None,
    remainder_location: str = "first",
    zero_init: bool = True,
    gate_scale: float = 0.0,
    use_silu_condition: bool = True,
) -> ParityPair:
    """Build identical data and canonical projection parameters for both models."""

    device = torch.device(device)
    torch.manual_seed(seed)
    data_generator = torch.Generator(device=device).manual_seed(seed + 17)
    parameter_generator = torch.Generator(device=device).manual_seed(seed + 101)

    hidden = torch.randn(
        batch_size, seq_len, hidden_size, generator=data_generator, dtype=dtype, device=device
    ).mul_(0.65)
    condition = torch.randn(
        batch_size, cond_dim, generator=data_generator, dtype=dtype, device=device
    ).mul_(0.45)
    target = torch.randn(
        batch_size, seq_len, hidden_size, generator=data_generator, dtype=dtype, device=device
    ).mul_(0.65)

    reference = SingleCopyAdaLNZero(
        hidden_size,
        cond_dim=cond_dim,
        eps=eps,
        dtype=dtype,
        device=device,
        zero_init=False,
        use_silu_condition=use_silu_condition,
    )
    sharded = CrossShardAdaLNZero(
        hidden_size,
        cond_dim=cond_dim,
        num_shards=num_shards,
        shard_sizes=shard_sizes,
        eps=eps,
        dtype=dtype,
        device=device,
        remainder_location=remainder_location,
        use_silu_condition=use_silu_condition,
    )

    full_weight = torch.empty(6 * hidden_size, cond_dim, dtype=dtype, device=device)
    full_bias = torch.zeros(6 * hidden_size, dtype=dtype, device=device)
    if zero_init and gate_scale == 0.0:
        full_weight.zero_()
    else:
        full_weight.normal_(generator=parameter_generator, mean=0.0, std=0.02)
        if zero_init:
            full_weight.zero_()
        if gate_scale != 0.0:
            with torch.no_grad():
                weight_by_group = full_weight.reshape(6, hidden_size, cond_dim)
                bias_by_group = full_bias.reshape(6, hidden_size)
                for gate_group in (2, 5):
                    weight_by_group[gate_group].normal_(
                        generator=parameter_generator, std=float(gate_scale)
                    )
                    bias_by_group[gate_group].normal_(
                        generator=parameter_generator, std=float(gate_scale)
                    )

    with torch.no_grad():
        reference.modulation_proj.weight.copy_(full_weight)
        reference.modulation_proj.bias.copy_(full_bias)
    sharded.load_reference(reference)

    config = {
        "hidden_size": hidden_size,
        "num_shards": num_shards,
        "shard_sizes": tuple(sharded.plan.sizes),
        "cond_dim": cond_dim,
        "batch_size": batch_size,
        "seq_len": seq_len,
        "dtype": str(dtype).replace("torch.", ""),
        "seed": seed,
        "zero_init": zero_init,
        "gate_scale": gate_scale,
        "use_silu_condition": use_silu_condition,
        "eps": eps,
    }
    return ParityPair(reference, sharded, hidden, condition, target, config)


def run_alignment_case(
    hidden_size: int,
    num_shards: int = 1,
    *,
    steps: int = TRAIN_STEPS,
    lr: float = 0.05,
    optimizer_name: str = "sgd",
    tolerance: float = DEFAULT_TOLERANCE,
    **pair_kwargs: Any,
) -> dict[str, Any]:
    """Run ten training steps and compare outputs, gradients, parameters, and losses."""

    pair = build_parity_pair(hidden_size, num_shards, **pair_kwargs)
    reference_optimizer = _make_optimizer(
        optimizer_name, pair.reference.parameters(), lr
    )
    sharded_optimizer = _make_optimizer(
        optimizer_name, pair.sharded.projection.parameters(), lr
    )

    history: list[dict[str, Any]] = []
    worst_errors = {key: 0.0 for key in WORST_KEYS}

    for step in range(steps):
        reference_optimizer.zero_grad(set_to_none=False)
        sharded_optimizer.zero_grad(set_to_none=False)

        condition_reference = pair.condition.clone().requires_grad_(True)
        condition_sharded = pair.condition.clone().requires_grad_(True)

        reference_output, reference_modulation = pair.reference(
            pair.hidden, condition_reference
        )
        sharded_output, sharded_modulation, _, _ = pair.sharded(
            pair.hidden, condition_sharded, return_parts=True
        )

        reference_loss = F.mse_loss(reference_output, pair.target)
        sharded_loss = F.mse_loss(sharded_output, pair.target)
        reference_loss.backward()
        sharded_loss.backward()

        sharded_weight_gradient = pair.sharded.projection.gather_weight_gradient()
        sharded_bias_gradient = pair.sharded.projection.gather_bias_gradient()
        metrics = {
            "forward_output": max_abs_difference(reference_output, sharded_output),
            "modulation": max_abs_difference(reference_modulation, sharded_modulation),
            "loss_value": abs(
                float(reference_loss.detach().item()) - float(sharded_loss.detach().item())
            ),
            "projection_weight_gradient": max_abs_difference(
                pair.reference.modulation_proj.weight.grad, sharded_weight_gradient
            ),
            "projection_bias_gradient": max_abs_difference(
                pair.reference.modulation_proj.bias.grad, sharded_bias_gradient
            ),
            "condition_gradient": max_abs_difference(
                condition_reference.grad, condition_sharded.grad
            ),
        }

        reference_optimizer.step()
        sharded_optimizer.step()

        with torch.no_grad():
            metrics["projection_weight_parameter"] = max_abs_difference(
                pair.reference.modulation_proj.weight,
                pair.sharded.projection.gather_full_weight(),
            )
            metrics["projection_bias_parameter"] = max_abs_difference(
                pair.reference.modulation_proj.bias,
                pair.sharded.projection.gather_full_bias(),
            )

        for key, value in metrics.items():
            worst_errors[key] = max(worst_errors[key], value)

        history.append(
            {
                "step": step,
                "loss_reference": float(reference_loss.detach().item()),
                "loss_sharded": float(sharded_loss.detach().item()),
                "max_abs_errors": metrics,
            }
        )

    passed = all(value <= tolerance for value in worst_errors.values())
    return {
        "passed": passed,
        "tolerance": tolerance,
        "steps": steps,
        "config": pair.config,
        "worst_errors": worst_errors,
        "loss_trajectory_reference": [item["loss_reference"] for item in history],
        "loss_trajectory_sharded": [item["loss_sharded"] for item in history],
        "history": history,
    }


def default_case_specs(*, quick: bool = False) -> list[dict[str, Any]]:
    dimensions = (11, 17, 37) if quick else DEFAULT_HIDDEN_SIZES
    specs: list[dict[str, Any]] = []
    for num_shards in DEFAULT_SHARD_COUNTS:
        for hidden_size in dimensions:
            specs.append(
                {
                    "hidden_size": hidden_size,
                    "num_shards": num_shards,
                    "seed": 100_000 + hidden_size * 100 + num_shards,
                }
            )
    return specs


def run_default_suite(*, quick: bool = False, **case_kwargs: Any) -> dict[str, Any]:
    reports = [run_alignment_case(**spec, **case_kwargs) for spec in default_case_specs(quick=quick)]
    worst_errors = {key: 0.0 for key in WORST_KEYS}
    for report in reports:
        for key, value in report["worst_errors"].items():
            worst_errors[key] = max(worst_errors[key], value)
    return {
        "passed": all(report["passed"] for report in reports),
        "case_count": len(reports),
        "tolerance": case_kwargs.get("tolerance", DEFAULT_TOLERANCE),
        "worst_errors": worst_errors,
        "reports": reports,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true", help="run a smaller matrix")
    parser.add_argument("--steps", type=int, default=TRAIN_STEPS)
    parser.add_argument("--lr", type=float, default=0.05)
    parser.add_argument("--optimizer", choices=("sgd", "adam"), default="sgd")
    parser.add_argument("--float32", action="store_true", help="use float32 instead of float64")
    parser.add_argument("--gate-scale", type=float, default=0.0)
    parser.add_argument("--json", action="store_true", help="print machine-readable JSON")
    args = parser.parse_args(argv)

    torch.set_num_threads(1)
    dtype = torch.float32 if args.float32 else torch.float64
    suite = run_default_suite(
        quick=args.quick,
        steps=args.steps,
        lr=args.lr,
        optimizer_name=args.optimizer,
        dtype=dtype,
        gate_scale=args.gate_scale,
    )

    if args.json:
        print(json.dumps(suite, indent=2, sort_keys=True))
    else:
        print(f"cases={suite['case_count']} passed={suite['passed']} tolerance={suite['tolerance']}")
        for key, value in suite["worst_errors"].items():
            status = "OK" if value <= suite["tolerance"] else "FAIL"
            print(f"  [{status}] {key}: {value:.12g}")
        if not suite["passed"]:
            for report in suite["reports"]:
                if not report["passed"]:
                    print("failed case:", report["config"], report["worst_errors"])
    return 0 if suite["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
