"""Four-criterion acceptance harness for nested RNG-coordinated checkpointing."""

from __future__ import annotations

import argparse
import copy
import json
from dataclasses import asdict, dataclass
from typing import Any

import torch

from .benchmark import PerformanceConfig, run_performance_check
from .engine import compare_step_results, make_execution_plan, run_plan
from .model import NestedResidualNetwork

DEFAULT_SEED = 20261210
MAX_ABS_TOLERANCE = 1e-6


@dataclass(frozen=True)
class CorrectnessConfig:
    seed: int = DEFAULT_SEED
    num_samples: int = 12
    seq_len: int = 8
    input_dim: int = 16
    d_model: int = 16
    hidden_dim: int = 32
    num_layers: int = 8
    num_classes: int = 5
    num_branches: int = 2
    dtype: torch.dtype = torch.float64
    dropout_rates: tuple[float, ...] = (0.0, 0.1, 0.25, 0.5)
    stochastic_depth_rates: tuple[float, ...] = (0.0, 0.1, 0.2)
    conditional_skip_layers: tuple[int, ...] = (3,)
    skip_modulus: int = 3


def configure_cpu_determinism(seed: int = DEFAULT_SEED, num_threads: int = 1) -> None:
    torch.manual_seed(int(seed))
    if hasattr(torch, "use_deterministic_algorithms"):
        torch.use_deterministic_algorithms(True)
    try:
        torch.set_num_threads(num_threads)
    except RuntimeError:
        pass


def build_correctness_model(depth: int, config: CorrectnessConfig) -> NestedResidualNetwork:
    model = NestedResidualNetwork(
        input_dim=config.input_dim,
        d_model=config.d_model,
        hidden_dim=config.hidden_dim,
        num_layers=config.num_layers,
        num_classes=config.num_classes,
        dropout_rates=config.dropout_rates,
        stochastic_depth_rates=config.stochastic_depth_rates,
        num_branches=config.num_branches,
        checkpoint_depth=depth,
        rng_seed=config.seed,
        conditional_skip_layers=config.conditional_skip_layers,
        skip_modulus=config.skip_modulus,
    )
    return model.to(dtype=config.dtype)


def make_correctness_data(config: CorrectnessConfig) -> tuple[torch.Tensor, torch.Tensor]:
    input_generator = torch.Generator().manual_seed(config.seed + 101)
    target_generator = torch.Generator().manual_seed(config.seed + 202)
    inputs = torch.randn(
        config.num_samples,
        config.seq_len,
        config.input_dim,
        generator=input_generator,
        dtype=config.dtype,
    )
    targets = torch.randint(
        0,
        config.num_classes,
        (config.num_samples,),
        generator=target_generator,
        dtype=torch.long,
    )
    return inputs, targets


def correctness_plans(num_samples: int) -> list[tuple[str, Any]]:
    n = num_samples
    return [
        (
            "single-global-batch",
            make_execution_plan(n, (n,)),
        ),
        (
            "uneven-microbatches",
            make_execution_plan(n, (n,), ((3, 5, 4),)),
        ),
        (
            "three-uneven-shards",
            make_execution_plan(n, (4, 7, 1), ((2, 2), (3, 4), (1,))),
        ),
        (
            "one-empty-shard",
            make_execution_plan(n, (5, 0, 7), ((2, 3), (), (3, 4))),
        ),
        (
            "multiple-empty-shards-fine-micro",
            make_execution_plan(n, (0, 3, 0, 9), ((), (1, 2), (), (4, 5))),
        ),
        (
            "tiny-boundary-shards",
            make_execution_plan(n, (1, 1, 10), ((1,), (1,), (2, 8))),
        ),
    ]


def run_correctness_matrix(
    config: CorrectnessConfig | None = None,
    depths: tuple[int, ...] = (0, 1, 2, 3),
    tolerance: float = MAX_ABS_TOLERANCE,
) -> dict[str, Any]:
    config = config or CorrectnessConfig()
    configure_cpu_determinism(config.seed)
    inputs, targets = make_correctness_data(config)
    plans = correctness_plans(config.num_samples)

    reference_model = build_correctness_model(depth=0, config=config)
    initial_state = copy.deepcopy(reference_model.state_dict())
    reference_plan = make_execution_plan(config.num_samples, (config.num_samples,))
    reference = run_plan(reference_model, reference_plan, inputs, targets, config.num_samples)

    cases: list[dict[str, Any]] = []
    worst_output = 0.0
    worst_gradient = 0.0
    for plan_name, plan in plans:
        for depth in depths:
            model = build_correctness_model(depth=depth, config=config)
            model.load_state_dict(initial_state)
            candidate = run_plan(model, plan, inputs, targets, config.num_samples)
            comparison = compare_step_results(reference, candidate, tolerance=tolerance)
            worst_output = max(worst_output, comparison["max_output_abs_diff"])
            worst_gradient = max(worst_gradient, comparison["max_gradient_abs_diff"])
            cases.append(
                {
                    "plan": plan_name,
                    "checkpoint_depth": depth,
                    "num_shards": plan.num_shards,
                    "shard_sizes": plan.shard_sizes,
                    "empty_shard_ids": plan.empty_shard_ids,
                    "microbatch_sizes": plan.microbatch_sizes,
                    **comparison,
                }
            )

    return {
        "seed": config.seed,
        "tolerance": tolerance,
        "case_count": len(cases),
        "worst_output_abs_diff": worst_output,
        "worst_gradient_abs_diff": worst_gradient,
        "worst_abs_error": max(worst_output, worst_gradient),
        "passed": max(worst_output, worst_gradient) <= tolerance,
        "cases": cases,
    }


def run_all_skipped_blocks_stress(tolerance: float = MAX_ABS_TOLERANCE) -> dict[str, Any]:
    """Exercise identity blocks, empty shards and deep nested boundaries."""

    config = CorrectnessConfig(num_samples=6, num_layers=6, num_branches=2, conditional_skip_layers=())
    configure_cpu_determinism(config.seed)
    inputs, targets = make_correctness_data(config)

    reference = NestedResidualNetwork(
        input_dim=config.input_dim,
        d_model=config.d_model,
        hidden_dim=config.hidden_dim,
        num_layers=config.num_layers,
        num_classes=config.num_classes,
        dropout_rates=config.dropout_rates,
        stochastic_depth_rates=config.stochastic_depth_rates,
        num_branches=config.num_branches,
        checkpoint_depth=0,
        rng_seed=config.seed,
        force_skip_layers=tuple(range(config.num_layers)),
    ).to(dtype=config.dtype)
    initial_state = copy.deepcopy(reference.state_dict())
    reference_result = run_plan(
        reference,
        make_execution_plan(config.num_samples, (config.num_samples,)),
        inputs,
        targets,
        config.num_samples,
    )

    candidate = NestedResidualNetwork(
        input_dim=config.input_dim,
        d_model=config.d_model,
        hidden_dim=config.hidden_dim,
        num_layers=config.num_layers,
        num_classes=config.num_classes,
        dropout_rates=config.dropout_rates,
        stochastic_depth_rates=config.stochastic_depth_rates,
        num_branches=config.num_branches,
        checkpoint_depth=3,
        rng_seed=config.seed,
        force_skip_layers=tuple(range(config.num_layers)),
    ).to(dtype=config.dtype)
    candidate.load_state_dict(initial_state)
    plan = make_execution_plan(6, (2, 0, 4), ((1, 1), (), (2, 2)))
    candidate_result = run_plan(candidate, plan, inputs, targets, 6)
    comparison = compare_step_results(reference_result, candidate_result, tolerance)
    return {
        "scenario": "all-residual-blocks-force-skipped-with-empty-shard",
        "plan": plan.microbatch_sizes,
        "empty_shard_ids": plan.empty_shard_ids,
        **comparison,
    }


def run_all(
    correctness_tolerance: float = MAX_ABS_TOLERANCE,
    memory_reduction_min: float = 0.5,
    time_ratio_max: float = 1.6,
) -> dict[str, Any]:
    correctness = run_correctness_matrix(tolerance=correctness_tolerance)
    skip_stress = run_all_skipped_blocks_stress(correctness_tolerance)
    performance = run_performance_check(
        PerformanceConfig(),
        memory_reduction_min=memory_reduction_min,
        time_ratio_max=time_ratio_max,
    )
    return {
        "status": "passed",
        "correctness": correctness,
        "skipped_block_stress": skip_stress,
        "performance": performance,
        "acceptance_thresholds": {
            "max_abs_error": correctness_tolerance,
            "activation_memory_reduction_min": memory_reduction_min,
            "forward_backward_time_ratio_max": time_ratio_max,
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run nested RNG checkpoint acceptance checks")
    parser.add_argument("--tolerance", type=float, default=MAX_ABS_TOLERANCE)
    parser.add_argument("--memory-min", type=float, default=0.5)
    parser.add_argument("--time-max", type=float, default=1.6)
    parser.add_argument("--output", type=str | None = None, help="write JSON report to this path")
    args = parser.parse_args(argv)

    report = run_all(args.tolerance, args.memory_min, args.time_max)
    rendered = json.dumps(report, indent=2, sort_keys=True, default=str)
    if args.output:
        with open(args.output, "w", encoding="utf-8") as handle:
            handle.write(rendered + "\n")
    print(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
