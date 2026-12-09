#!/usr/bin/env python3
"""Standalone acceptance runner for cross_shard_ssm.

Usage:
    python verify_acceptance.py                # correctness + 4000-step timing
    python verify_acceptance.py --correctness   # skip the timing benchmark
    python verify_acceptance.py --benchmark    # only run the timing benchmark
"""

from __future__ import annotations

import argparse
import json
import statistics
import sys
import time
from pathlib import Path

import torch
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from cross_shard_ssm import (
    cross_shard_scan,
    cross_shard_state_scan,
    serial_selective_scan,
    serial_state_scan,
)


TOLERANCE = 2.0e-5
UNEVEN_SHARDS = {
    2: [13, 59],
    3: [1, 23, 48],
    4: [1, 7, 24, 40],
    5: [1, 2, 11, 23, 35],
    6: [1, 1, 3, 12, 25, 30],
    7: [1, 1, 2, 4, 13, 20, 31],
    8: [1, 1, 1, 2, 5, 12, 20, 30],
}


def metrics(actual: torch.Tensor, expected: torch.Tensor) -> tuple[float, float]:
    diff = (actual.detach() - expected.detach()).abs()
    max_abs = float(diff.max().item())
    scale = torch.maximum(actual.detach().abs(), expected.detach().abs()).clamp_min(1e-12)
    max_rel = float((diff / scale).max().item())
    return max_abs, max_rel


def check_close(actual, expected, label, failures, tolerance=TOLERANCE):
    if not torch.isfinite(actual).all():
        failures.append(f"{label}: non-finite candidate output")
        return
    if not torch.isfinite(expected).all():
        failures.append(f"{label}: non-finite reference output")
        return
    max_abs, max_rel = metrics(actual, expected)
    if max_abs > tolerance:
        failures.append(f"{label}: max_abs={max_abs:.3e} > {tolerance:.3e}")
    if max_rel > tolerance:
        failures.append(f"{label}: max_rel={max_rel:.3e} > {tolerance:.3e}")
    print(f"  {label:28s} abs={max_abs:.3e} rel={max_rel:.3e}")


def reference_selective(x, delta_raw, a_log, B, C, gate_raw, D, dt_bias, sample_lengths):
    total, d_model = x.shape
    d_state = a_log.shape[1]
    dt = F.softplus(delta_raw + dt_bias)
    decay = torch.exp(torch.clamp(dt.unsqueeze(-1) * (-torch.exp(a_log)).unsqueeze(0), max=0))
    drive = dt.unsqueeze(-1) * B.unsqueeze(-2) * x.unsqueeze(-1)
    reset_steps = set()
    cursor = 0
    for length in sample_lengths:
        reset_steps.add(cursor)
        cursor += length
    state = torch.zeros(d_model, d_state, dtype=x.dtype)
    outputs = []
    for step in range(total):
        if step in reset_steps:
            state = torch.zeros_like(state)
        state = decay[step] * state + drive[step]
        output = (state * C[step].unsqueeze(0)).sum(-1) + D * x[step]
        outputs.append(output * F.silu(gate_raw[step]))
    return torch.stack(outputs), state


def run_selective_case(num_shards: int, dtype: torch.dtype, failures: list[str]) -> None:
    shard_lengths = UNEVEN_SHARDS[num_shards]
    sample_lengths = list(shard_lengths)
    total = sum(shard_lengths)
    generator = torch.Generator().manual_seed(1000 + num_shards)
    d_model, d_state = 4, 5

    base = {
        "x": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.45,
        "delta": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.65,
        "a_log": torch.log(torch.rand(d_model, d_state, generator=generator, dtype=dtype) * 2 + 0.25),
        "B": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.35,
        "C": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.35,
        "gate": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.5,
        "D": torch.randn(d_model, generator=generator, dtype=dtype) * 0.15 + 0.08,
        "dt_bias": torch.zeros(d_model, dtype=dtype),
    }
    candidate = {name: value.clone().requires_grad_(True) for name, value in base.items()}
    reference = {name: value.clone().requires_grad_(True) for name, value in base.items()}

    result = cross_shard_scan(
        candidate["x"], candidate["delta"], A_log=candidate["a_log"],
        B=candidate["B"], C=candidate["C"], gate=candidate["gate"],
        D=candidate["D"], dt_bias=candidate["dt_bias"], gate_activation="silu",
        sample_lengths=sample_lengths, shard_lengths=shard_lengths,
        time_dim=0,
    )
    ref_outputs, ref_state = reference_selective(
        reference["x"], reference["delta"], reference["a_log"], reference["B"],
        reference["C"], reference["gate"], reference["D"], reference["dt_bias"],
        sample_lengths,
    )
    check_close(result.outputs, ref_outputs, f"k={num_shards} outputs {dtype}", failures)
    check_close(result.final_state, ref_state, f"k={num_shards} state {dtype}", failures)

    names = ["x", "delta", "a_log", "B", "C", "gate", "D", "dt_bias"]
    candidate_loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
    reference_loss = ref_outputs.pow(2).mean() + ref_state.pow(2).mean()
    candidate_grads = torch.autograd.grad(candidate_loss, [candidate[name] for name in names])
    reference_grads = torch.autograd.grad(reference_loss, [reference[name] for name in names])
    for name, candidate_grad, reference_grad in zip(names, candidate_grads, reference_grads):
        check_close(
            candidate_grad, reference_grad,
            f"k={num_shards} grad_{name} {dtype}", failures,
        )


def run_extreme_case(failures: list[str]) -> None:
    total, channels = 24, 6
    values = torch.tensor([0.0, 1e-12, 1e-8, 0.5, 1 - 1e-8, 1 - 1e-12, 1.0], dtype=torch.float64)
    index = torch.arange(total)[:, None] + torch.arange(channels)[None, :]
    decay_base = values[index % len(values)]
    drive_base = torch.randn(total, channels, dtype=torch.float64) * 0.12
    readout_base = torch.randn(total, channels, dtype=torch.float64) * 0.25
    gate_base = torch.randn(total, dtype=torch.float64) * 0.4
    mask = torch.ones(total, dtype=torch.bool)
    mask[11:15] = False

    decay = decay_base.clone().requires_grad_(True)
    drive = drive_base.clone().requires_grad_(True)
    readout = readout_base.clone().requires_grad_(True)
    gate = gate_base.clone().requires_grad_(True)
    result = cross_shard_state_scan(
        decay, drive, readout=readout, gate=gate,
        shard_lengths=[6, 5, 4, 9], valid_mask=mask,
        scan_impl="block_tree", block_size=8,
    )

    ref_decay = decay_base.clone().requires_grad_(True)
    ref_drive = drive_base.clone().requires_grad_(True)
    ref_readout = readout_base.clone().requires_grad_(True)
    ref_gate = gate_base.clone().requires_grad_(True)
    ref_masked_drive = ref_drive * mask.double().unsqueeze(-1)
    reference = serial_state_scan(
        ref_decay, ref_masked_drive, readout=ref_readout, gate=ref_gate,
    )
    check_close(result.outputs, reference.outputs, "extreme outputs", failures)
    check_close(result.final_state, reference.final_state, "extreme state", failures)
    loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
    ref_loss = reference.outputs.pow(2).mean() + reference.final_state.pow(2).mean()
    grads = torch.autograd.grad(loss, [decay, drive, readout, gate])
    ref_grads = torch.autograd.grad(ref_loss, [ref_decay, ref_drive, ref_readout, ref_gate])
    for name, grad, ref_grad in zip(["decay", "drive", "readout", "gate"], grads, ref_grads):
        check_close(grad, ref_grad, f"extreme grad_{name}", failures)


def run_correctness() -> int:
    failures: list[str] = []
    torch.manual_seed(20261210)
    print("== Cross-shard correctness matrix ==")
    for num_shards in range(2, 9):
        run_selective_case(num_shards, torch.float64, failures)
    for num_shards in range(2, 9):
        run_selective_case(num_shards, torch.float32, failures)
    run_extreme_case(failures)

    if failures:
        print("\nACCEPTANCE FAILED:")
        for failure in failures:
            print(" -", failure)
        return 1
    print(f"\nAll correctness checks passed with tolerance {TOLERANCE:.0e}.")
    return 0


def _make_benchmark_inputs(dtype=torch.float32):
    total, d_model, d_state = 4000, 8, 16
    generator = torch.Generator().manual_seed(424242)
    inputs = {
        "x": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.3,
        "delta": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.5,
        "A_log": torch.log(torch.rand(d_model, d_state, generator=generator, dtype=dtype) * 2 + 0.2),
        "B": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.3,
        "C": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.3,
        "gate": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.4,
        "D": torch.ones(d_model, dtype=dtype),
        "dt_bias": torch.zeros(d_model, dtype=dtype),
    }
    return inputs


def _step_timings(kind: str, repeats: int = 5) -> list[float]:
    base = _make_benchmark_inputs()
    params = {name: value.clone().detach().requires_grad_(True) for name, value in base.items()}
    sample_lengths = [1200, 1400, 1400]
    shard_lengths = [1, 37, 211, 500, 700, 900, 1000, 651]
    timings = []

    def one_step() -> None:
        for value in params.values():
            value.grad = None
        if kind == "candidate":
            result = cross_shard_scan(
                params["x"], params["delta"], A_log=params["A_log"],
                B=params["B"], C=params["C"], gate=params["gate"],
                D=params["D"], dt_bias=params["dt_bias"], gate_activation="silu",
                sample_lengths=sample_lengths, shard_lengths=shard_lengths,
                time_dim=0, scan_impl="auto", block_size=16,
            )
        else:
            result = serial_selective_scan(
                params["x"], params["delta"], A_log=params["A_log"],
                B=params["B"], C=params["C"], gate=params["gate"],
                D=params["D"], dt_bias=params["dt_bias"], gate_activation="silu",
                sample_lengths=sample_lengths, time_dim=0,
            )
        loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
        loss.backward()

    for index in range(repeats + 2):
        start = time.perf_counter()
        one_step()
        elapsed = time.perf_counter() - start
        if index >= 2:
            timings.append(elapsed)
    return timings


def run_benchmark() -> int:
    print("\n== 4000-step timing (forward + backward, median of 5) ==")
    print(f"torch={torch.__version__} threads={torch.get_num_threads()}")
    candidate = _step_timings("candidate")
    serial = _step_timings("serial")
    candidate_median = statistics.median(candidate)
    serial_median = statistics.median(serial)
    ratio = candidate_median / serial_median
    report = {
        "candidate_median_seconds": candidate_median,
        "serial_median_seconds": serial_median,
        "ratio": ratio,
        "threshold": 0.45,
        "candidate_runs": candidate,
        "serial_runs": serial,
        "torch_version": torch.__version__,
        "threads": torch.get_num_threads(),
    }
    (ROOT / "acceptance_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"candidate: {candidate_median * 1000:.2f} ms")
    print(f"serial:    {serial_median * 1000:.2f} ms")
    print(f"ratio:     {ratio:.3f} (requirement <= 0.450)")
    if ratio > 0.45:
        print("BENCHMARK FAILED: candidate is not fast enough")
        return 1
    print("Benchmark passed. Report: acceptance_report.json")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--correctness", action="store_true")
    parser.add_argument("--benchmark", action="store_true")
    args = parser.parse_args()

    if args.benchmark and not args.correctness:
        return run_benchmark()
    if args.correctness and not args.benchmark:
        return run_correctness()

    correctness_status = run_correctness()
    benchmark_status = run_benchmark() if correctness_status == 0 else 1
    return correctness_status or benchmark_status


if __name__ == "__main__":
    raise SystemExit(main())
