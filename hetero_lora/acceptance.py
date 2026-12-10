"""Acceptance stress runner for the heterogeneous multi-adapter module.

Run with::

    python -m hetero_lora.acceptance
    python scripts/run_acceptance.py

Exit code ``0`` means every acceptance criterion passed:

* mixed ranks 0/4/16/64 with shuffled slot routing and per-request scales;
* max abs error vs the per-request reference <= 1e-6;
* feature-split simulation (auto partition and explicit shards) matches;
* rank intermediates use exact ranks (no padding to the max rank);
* grouped batch throughput beats the serial per-request loop.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass
from typing import Callable, List, Optional, Tuple

import numpy as np

from .engine import HeteroLoRABatchEngine, hetero_lora_batch_forward
from .host import MultiAdapterInferenceHost
from .reference import python_scalar_matmul
from .stress import (
    build_mixed_scenario,
    compare_to_job_references,
    independent_reference,
    legacy_buggy_scale_mixup,
    naive_padded_rank_bytes,
    serial_loop_outputs,
    time_min_ms,
)
from .types import BatchRequest, LoRAAdapter

TOLERANCE = 1e-6


@dataclass
class Check:
    name: str
    passed: bool
    detail: str


def _map_slot_outputs_to_jobs(scenario, slot_outputs) -> List[np.ndarray]:
    by_job = {}
    for request, output in zip(scenario.requests_by_slot, slot_outputs):
        by_job[int(request.request_id)] = output
    return [by_job[job.job_id] for job in scenario.jobs]


def _check_correctness_float64() -> Check:
    scenario = build_mixed_scenario(seed=20261211, dtype=np.float64)
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    result = engine.forward(scenario.requests_by_slot)
    job_order_outputs = _map_slot_outputs_to_jobs(scenario, result.outputs)
    max_error, worst_job = compare_to_job_references(scenario, job_order_outputs)

    # Second ordering: requests listed in canonical job order while each
    # request carries its permuted explicit slot.
    requests_by_job_order = []
    for job in scenario.jobs:
        requests_by_job_order.append(
            BatchRequest(
                hidden_states=job.hidden_states,
                adapter=job.adapter,
                scale=job.scale,
                request_id=job.job_id,
                slot=job.slot,
            )
        )
    result2 = engine.forward(requests_by_job_order)
    max_error2, worst2 = compare_to_job_references(scenario, result2.outputs)

    # Third ordering: stacked padded tensor with an explicit slot permutation.
    max_tokens = max(job.hidden_states.shape[0] for job in scenario.jobs)
    batch_size = len(scenario.jobs)
    stacked = np.zeros((batch_size, max_tokens, scenario.dim_in), dtype=scenario.dtype)
    lengths_slot = [0] * batch_size
    adapters_by_slot = [None] * batch_size
    scales_by_slot = [0.0] * batch_size
    for request in scenario.requests_by_slot:
        slot = int(request.slot)
        x = np.asarray(request.hidden_states)
        stacked[slot, : x.shape[0], :] = x
        lengths_slot[slot] = x.shape[0]
        adapters_by_slot[slot] = request.adapter
        scales_by_slot[slot] = float(request.effective_scale())
    adapters_by_job = [job.adapter for job in scenario.jobs]
    scales_by_job = [job.scale for job in scenario.jobs]
    packed_result = engine.forward_packed(
        stacked,
        adapters_by_job,
        scales_by_job,
        lengths=lengths_slot,
        slot_routing=[job.slot for job in scenario.jobs],
        request_ids=[job.job_id for job in scenario.jobs],
    )
    max_error3, worst3 = compare_to_job_references(scenario, packed_result.outputs)

    worst = max(max_error, max_error2, max_error3)
    ok = worst <= TOLERANCE
    detail = (
        f"max|err| slot-batch={max_error:.3e} (job {worst_job}), "
        f"job-order-slots={max_error2:.3e} (job {worst2}), "
        f"packed-routed={max_error3:.3e} (job {worst3}); tolerance={TOLERANCE:g}"
    )
    return Check("mixed ranks 0/4/16/64 + shuffled routing + scales (float64)", ok, detail)


def _check_feature_split() -> List[Check]:
    checks = []
    scenario = build_mixed_scenario(seed=424242, batch_size=48, dtype=np.float64)

    engine_split4 = HeteroLoRABatchEngine(scenario.base_weight, feature_split=4)
    result = engine_split4.forward(scenario.requests_by_slot)
    outputs = _map_slot_outputs_to_jobs(scenario, result.outputs)
    error, worst = compare_to_job_references(scenario, outputs)
    checks.append(
        Check(
            "feature-split mode auto partition into 4 shards",
            error <= TOLERANCE,
            f"max|err|={error:.3e} (job {worst}), partition={result.routing.feature_partition}",
        )
    )

    engine_widths = HeteroLoRABatchEngine(
        scenario.base_weight, feature_split=(32, 32, 32, 32)
    )
    result_w = engine_widths.forward(scenario.requests_by_slot)
    outputs_w = _map_slot_outputs_to_jobs(scenario, result_w.outputs)
    error_w, worst_w = compare_to_job_references(scenario, outputs_w)
    checks.append(
        Check(
            "feature-split mode explicit widths (32,32,32,32)",
            error_w <= TOLERANCE,
            f"max|err|={error_w:.3e} (job {worst_w})",
        )
    )

    sharded_requests = []
    for request in scenario.requests_by_slot:
        x = np.asarray(request.hidden_states)
        shards = tuple(np.array_split(x, 2, axis=1))
        sharded_requests.append(
            BatchRequest(
                hidden_states=x,
                adapter=request.adapter,
                scale=request.scale,
                request_id=request.request_id,
                slot=request.slot,
                feature_shards=shards,
            )
        )
    engine_shards = HeteroLoRABatchEngine(scenario.base_weight)
    result_sh = engine_shards.forward(sharded_requests)
    outputs_sh = _map_slot_outputs_to_jobs(scenario, result_sh.outputs)
    error_sh, worst_sh = compare_to_job_references(scenario, outputs_sh)
    checks.append(
        Check(
            "feature-split mode explicit feature_shards input",
            error_sh <= TOLERANCE,
            f"max|err|={error_sh:.3e} (job {worst_sh})",
        )
    )
    return checks


def _check_float32() -> Check:
    scenario = build_mixed_scenario(
        seed=777,
        batch_size=32,
        dim_in=64,
        dim_out=48,
        min_tokens=8,
        max_tokens=24,
        dtype=np.float32,
    )
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    result = engine.forward(scenario.requests_by_slot)
    outputs = _map_slot_outputs_to_jobs(scenario, result.outputs)
    error, worst = compare_to_job_references(scenario, outputs)
    return Check(
        "float32 mixed batch versus per-request reference",
        error <= TOLERANCE,
        f"max|err|={error:.3e} (job {worst}); tolerance={TOLERANCE:g}",
    )


def _check_scalar_oracle() -> Check:
    rng = np.random.default_rng(99)
    din, dout, rank = 4, 3, 2
    weight = rng.normal(size=(dout, din))
    matrix_a = rng.normal(size=(rank, din))
    matrix_b = rng.normal(size=(dout, rank))
    scale = 0.375
    x = rng.normal(size=(5, din))
    adapter = LoRAAdapter(matrix_a, matrix_b, scale=1.0, adapter_id="tiny")
    engine = HeteroLoRABatchEngine(weight)
    got = engine.forward_arrays([x], [adapter], [scale])[0]

    x_list = x.tolist()
    w_t = weight.T.tolist()
    a_t = matrix_a.T.tolist()
    b_t = matrix_b.T.tolist()
    base_scalar = python_scalar_matmul(x_list, w_t)
    hidden_scalar = python_scalar_matmul(x_list, a_t)
    delta_scalar = python_scalar_matmul(hidden_scalar, b_t)
    expected = np.asarray(
        [[base_scalar[i][j] + scale * delta_scalar[i][j] for j in range(dout)] for i in range(5)],
        dtype=np.float64,
    )
    error = float(np.max(np.abs(got - expected)))
    return Check(
        "tiny case against pure-Python scalar matmul oracle",
        error <= 1e-10,
        f"max|err|={error:.3e}",
    )


def _check_memory_no_max_rank_padding() -> Check:
    scenario = build_mixed_scenario(seed=20261211, dtype=np.float64)
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    result = engine.forward(scenario.requests_by_slot)
    plan = result.routing

    exact_elements = plan.exact_rank_intermediate_elements()
    padded_elements = plan.padded_max_rank_intermediate_elements(scenario.max_rank)
    exact_bytes = exact_elements * np.dtype(scenario.dtype).itemsize
    padded_bytes = naive_padded_rank_bytes(scenario, itemsize=np.dtype(scenario.dtype).itemsize)

    width_ok = all(group.packed_h_shape[1] == group.rank for group in plan.groups)
    no_padding = exact_elements < padded_elements and exact_bytes < padded_bytes
    ratio = plan.memory_saving_ratio(scenario.max_rank)
    rank_widths = sorted({group.rank for group in plan.groups})
    ok = width_ok and no_padding and set(rank_widths) == {4, 16, 64}
    detail = (
        f"group ranks={rank_widths}; exact H elements={exact_elements} "
        f"({exact_bytes/1024:.1f} KiB) vs max-rank padded={padded_elements} "
        f"({padded_bytes/1024:.1f} KiB); rank-memory reduction={ratio*100:.1f}%; "
        f"per-group width==rank: {width_ok}"
    )
    return Check("memory uses exact ranks, no padding to max rank 64", ok, detail)


def _check_legacy_bug_discriminated() -> Check:
    scenario = build_mixed_scenario(seed=20261211, dtype=np.float64)
    buggy_slot_outputs = legacy_buggy_scale_mixup(scenario)
    buggy_job_outputs = _map_slot_outputs_to_jobs(scenario, buggy_slot_outputs)
    buggy_error, worst = compare_to_job_references(scenario, buggy_job_outputs)

    engine = HeteroLoRABatchEngine(scenario.base_weight)
    result = engine.forward(scenario.requests_by_slot)
    engine_outputs = _map_slot_outputs_to_jobs(scenario, result.outputs)
    engine_error, _ = compare_to_job_references(scenario, engine_outputs)

    ok = buggy_error > 1e-3 and engine_error <= TOLERANCE
    detail = (
        f"legacy adjacent-scale mixup max|err|={buggy_error:.3e} (job {worst}) "
        f"-> scenario discriminates the historical bug; aligned engine max|err|="
        f"{engine_error:.3e}"
    )
    return Check("regression: legacy scale misrouting is detectable and fixed", ok, detail)


def _check_throughput() -> Check:
    scenario = build_mixed_scenario(
        seed=20261211,
        batch_size=64,
        dim_in=128,
        dim_out=96,
        min_tokens=16,
        max_tokens=48,
        dtype=np.float64,
    )
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    batch_min, batch_median = time_min_ms(
        lambda: engine.forward(scenario.requests_by_slot), repeats=7, warmup=2
    )
    serial_min, serial_median = time_min_ms(
        lambda: serial_loop_outputs(scenario), repeats=3, warmup=1
    )
    speedup_min = serial_min / batch_min
    speedup_median = serial_median / batch_median
    requests_per_s = len(scenario.jobs) / (batch_median / 1000.0)
    ok = speedup_median > 1.0 and speedup_min > 1.0
    detail = (
        f"batch median={batch_median:.2f} ms (min {batch_min:.2f}); serial median="
        f"{serial_median:.2f} ms (min {serial_min:.2f}); speedup median="
        f"{speedup_median:.2f}x (min-of-runs {speedup_min:.2f}x); "
        f"batch throughput≈{requests_per_s:.0f} requests/s"
    )
    return Check("throughput: grouped batch faster than serial per-request loop", ok, detail)


def _check_host_api_and_functional() -> Check:
    rng = np.random.default_rng(31337)
    din, dout = 16, 12
    weight = rng.normal(0.0, 0.1, size=(dout, din))
    adapter4 = LoRAAdapter(
        rng.normal(0.0, 0.05, size=(4, din)),
        rng.normal(0.0, 0.05, size=(dout, 4)),
        scale=0.5,
        adapter_id="a4",
    )
    adapter16 = LoRAAdapter(
        rng.normal(0.0, 0.05, size=(16, din)),
        rng.normal(0.0, 0.05, size=(dout, 16)),
        scale=1.25,
        adapter_id="a16",
    )
    host = MultiAdapterInferenceHost(weight)
    host.register_adapters([adapter4, adapter16])

    xs = [rng.normal(size=(6, din)) for _ in range(4)]
    host.submit("req-0", xs[0], adapter_id="a4", scale=0.25)
    host.submit("req-1", xs[1])  # passthrough
    host.submit("req-2", xs[2], adapter_id="a16", scale=2.0)
    host.submit("req-3", xs[3], adapter_id="a4")  # adapter default scale 0.5
    result = host.run_batch()

    expected = [
        independent_reference(xs[0], weight, adapter4, 0.25),
        independent_reference(xs[1], weight, None, 0.0),
        independent_reference(xs[2], weight, adapter16, 2.0),
        independent_reference(xs[3], weight, adapter4, 0.5),
    ]
    error = max(
        float(np.max(np.abs(got - want))) for got, want in zip(result.outputs, expected)
    )

    functional_outputs = hetero_lora_batch_forward(
        xs, weight, adapters=[adapter4, None, adapter16, adapter4],
        scales=[0.25, None, 2.0, None],
    )
    functional_error = max(
        float(np.max(np.abs(got - want))) for got, want in zip(functional_outputs, expected)
    )
    ok = error <= TOLERANCE and functional_error <= TOLERANCE
    detail = f"host max|err|={error:.3e}; functional max|err|={functional_error:.3e}"
    return Check("host registry/submit API and functional entry point", ok, detail)


def run_all() -> Tuple[List[Check], bool]:
    checks: List[Check] = [
        _check_correctness_float64(),
        *_check_feature_split(),
        _check_float32(),
        _check_scalar_oracle(),
        _check_memory_no_max_rank_padding(),
        _check_legacy_bug_discriminated(),
        _check_host_api_and_functional(),
        _check_throughput(),
    ]
    return checks, all(check.passed for check in checks)


def main(argv: Optional[List[str]] = None) -> int:
    print("=" * 78)
    print("Heterogeneous multi-adapter batch alignment - acceptance stress")
    print(f"Python {sys.version.split()[0]} | NumPy {np.__version__}")
    print("=" * 78)
    checks, all_passed = run_all()
    for index, check in enumerate(checks, start=1):
        marker = "PASS" if check.passed else "FAIL"
        print(f"[{marker}] {index:02d}. {check.name}")
        print(f"       {check.detail}")
    print("-" * 78)
    if all_passed:
        print(f"ACCEPTANCE PASSED: all {len(checks)} checks (tolerance {TOLERANCE:g}).")
        return 0
    failed = [check.name for check in checks if not check.passed]
    print(f"ACCEPTANCE FAILED: {len(failed)} check(s): {failed}")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
