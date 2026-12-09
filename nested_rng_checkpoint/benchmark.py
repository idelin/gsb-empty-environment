"""CPU memory and compute-overhead measurements for checkpoint profiles."""

from __future__ import annotations

import statistics
import time
from dataclasses import dataclass

import torch
import torch.nn.functional as F

from .memory import SavedActivationMeter
from .model import NestedResidualNetwork


@dataclass(frozen=True)
class PerformanceConfig:
    seed: int = 20261210
    batch_size: int = 8
    seq_len: int = 48
    input_dim: int = 96
    d_model: int = 96
    hidden_dim: int = 384
    num_layers: int = 6
    num_classes: int = 10
    dropout_rates: tuple[float, ...] = (0.0, 0.1, 0.25, 0.5)
    stochastic_depth_rates: tuple[float, ...] = (0.0, 0.1, 0.2)
    num_branches: int = 1
    warmup_iterations: int = 1
    timing_repeats: int = 5


def build_performance_model(depth: int, config: PerformanceConfig, dtype: torch.dtype = torch.float32):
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
        conditional_skip_layers=(2,),
        skip_modulus=4,
    )
    return model.to(dtype=dtype)


def make_performance_batch(config: PerformanceConfig, dtype: torch.dtype = torch.float32):
    generator = torch.Generator().manual_seed(config.seed + 700)
    inputs = torch.randn(
        config.batch_size,
        config.seq_len,
        config.input_dim,
        generator=generator,
        dtype=dtype,
    )
    targets = torch.randint(
        0,
        config.num_classes,
        (config.batch_size,),
        generator=torch.Generator().manual_seed(config.seed + 701),
    )
    return inputs, targets


def forward_backward_step(model: NestedResidualNetwork, inputs: torch.Tensor, targets: torch.Tensor) -> None:
    model.zero_grad(set_to_none=True)
    sample_ids = torch.arange(inputs.shape[0], dtype=torch.long, device=inputs.device)
    logits = model(inputs, sample_ids)
    loss = F.cross_entropy(logits, targets)
    loss.backward()


def measure_peak_activation_bytes(depth: int, config: PerformanceConfig | None = None) -> int:
    config = config or PerformanceConfig()
    model = build_performance_model(depth, config)
    inputs, targets = make_performance_batch(config)
    model.train()
    forward_backward_step(model, inputs, targets)

    meter = SavedActivationMeter()
    model.zero_grad(set_to_none=True)
    with meter.measure():
        forward_backward_step(model, inputs, targets)
    return int(meter.peak_bytes)


def measure_forward_backward_time(depth: int, config: PerformanceConfig | None = None) -> dict[str, float]:
    config = config or PerformanceConfig()
    model = build_performance_model(depth, config)
    inputs, targets = make_performance_batch(config)
    model.train()

    for _ in range(config.warmup_iterations):
        forward_backward_step(model, inputs, targets)

    samples: list[float] = []
    for _ in range(config.timing_repeats):
        start = time.perf_counter()
        forward_backward_step(model, inputs, targets)
        samples.append(time.perf_counter() - start)

    return {
        "median_seconds": statistics.median(samples),
        "min_seconds": min(samples),
        "max_seconds": max(samples),
        "samples_seconds": samples,
    }


def run_performance_check(
    config: PerformanceConfig | None = None,
    memory_reduction_min: float = 0.5,
    time_ratio_max: float = 1.6,
) -> dict[str, object]:
    config = config or PerformanceConfig()
    baseline_memory = measure_peak_activation_bytes(depth=0, config=config)
    checkpoint_memory = measure_peak_activation_bytes(depth=1, config=config)
    memory_reduction = 1.0 - checkpoint_memory / baseline_memory

    baseline_time = measure_forward_backward_time(depth=0, config=config)
    checkpoint_time = measure_forward_backward_time(depth=1, config=config)
    time_ratio = checkpoint_time["median_seconds"] / baseline_time["median_seconds"]

    memory_passed = memory_reduction >= memory_reduction_min
    time_passed = time_ratio <= time_ratio_max
    report = {
        "config": {
            "batch_size": config.batch_size,
            "seq_len": config.seq_len,
            "d_model": config.d_model,
            "hidden_dim": config.hidden_dim,
            "num_layers": config.num_layers,
            "num_branches": config.num_branches,
        },
        "baseline_peak_activation_bytes": baseline_memory,
        "checkpoint_peak_activation_bytes": checkpoint_memory,
        "activation_memory_reduction": memory_reduction,
        "memory_reduction_min": memory_reduction_min,
        "memory_passed": memory_passed,
        "baseline_time": baseline_time,
        "checkpoint_time": checkpoint_time,
        "forward_backward_time_ratio": time_ratio,
        "time_ratio_max": time_ratio_max,
        "time_passed": time_passed,
        "passed": memory_passed and time_passed,
    }
    if not memory_passed:
        raise AssertionError(
            f"activation memory reduction {memory_reduction:.4%} < {memory_reduction_min:.0%}"
        )
    if not time_passed:
        raise AssertionError(f"compute ratio {time_ratio:.4f} > {time_ratio_max:.2f}")
    return report
