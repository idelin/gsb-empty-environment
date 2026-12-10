"""Tests for the heterogeneous multi-adapter batch alignment module.

Runs under pytest and also directly: ``python tests/test_hetero_lora.py``.
The full acceptance contract (including the 1e-6 stress and throughput
comparison) is exercised by ``test_full_acceptance_suite`` and
``hetero_lora.acceptance``.
"""

from __future__ import annotations

import os
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

try:
    import pytest
except ImportError:  # allow `python tests/test_hetero_lora.py` without pytest
    class _Raises:
        def __init__(self, expected):
            self.expected = expected

        def __enter__(self):
            return self

        def __exit__(self, exc_type, exc, tb):
            if exc_type is None:
                raise AssertionError(f"expected exception {self.expected!r}")
            return issubclass(exc_type, self.expected)

    class _MarkDecorator:
        def parametrize(self, argnames, argvalues):
            def decorate(func):
                func._param_cases = (argnames, list(argvalues))
                return func

            return decorate

    class _PytestShim:
        raises = staticmethod(_Raises)
        mark = _MarkDecorator()

    pytest = _PytestShim()

from hetero_lora import (
    BatchRequest,
    HeteroLoRABatchEngine,
    LoRAAdapter,
    MultiAdapterInferenceHost,
    hetero_lora_batch_forward,
)
from hetero_lora.acceptance import TOLERANCE, run_all
from hetero_lora.stress import (
    build_mixed_scenario,
    compare_to_job_references,
    independent_reference,
    legacy_buggy_scale_mixup,
    serial_loop_outputs,
    time_min_ms,
)


def _adapter(rng, rank, din, dout, adapter_id=None):
    return LoRAAdapter(
        rng.normal(0.0, 0.05, size=(rank, din)),
        rng.normal(0.0, 0.05, size=(dout, rank)),
        scale=1.0,
        adapter_id=adapter_id or f"r{rank}",
    )


def test_adapter_shape_validation():
    rng = np.random.default_rng(0)
    with pytest.raises(ValueError):
        LoRAAdapter(rng.normal(size=(4, 8)), rng.normal(size=(5, 3)))
    with pytest.raises(ValueError):
        LoRAAdapter(rng.normal(size=(2, 8, 1)), rng.normal(size=(5, 2)))


@pytest.mark.parametrize("rank", [4, 16, 64])
def test_single_request_matches_reference(rank):
    rng = np.random.default_rng(100 + rank)
    din, dout, tokens = 32, 24, 7
    weight = rng.normal(0.0, 0.1, size=(dout, din))
    adapter = _adapter(rng, rank, din, dout)
    scale = 0.375
    x = rng.normal(size=(tokens, din)) * 0.7

    engine = HeteroLoRABatchEngine(weight)
    got = engine.forward_arrays([x], [adapter], [scale])[0]
    expected = independent_reference(x, weight, adapter, scale)
    assert got.shape == expected.shape
    assert np.max(np.abs(got - expected)) <= TOLERANCE


@pytest.mark.parametrize("rank", [0])
def test_rank_zero_and_none_are_passthrough(rank):
    rng = np.random.default_rng(200)
    din, dout = 16, 10
    weight = rng.normal(size=(dout, din))
    x = rng.normal(size=(5, din))
    empty = LoRAAdapter(np.zeros((0, din)), np.zeros((dout, 0)))
    engine = HeteroLoRABatchEngine(weight)

    got_none = engine.forward_arrays([x], [None])[0]
    got_empty = engine.forward_arrays([x], [empty], [3.0])[0]
    base = x @ weight.T
    assert np.array_equal(got_none, base)
    assert np.max(np.abs(got_empty - base)) <= TOLERANCE


def test_shuffled_routing_and_per_request_scales():
    scenario = build_mixed_scenario(seed=1234, batch_size=24, dtype=np.float64)
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    result = engine.forward(scenario.requests_by_slot)

    by_job = {int(req.request_id): out for req, out in zip(scenario.requests_by_slot, result.outputs)}
    job_order = [by_job[job.job_id] for job in scenario.jobs]
    error, worst = compare_to_job_references(scenario, job_order)
    assert error <= TOLERANCE, f"worst job {worst} error {error}"

    # outputs_by_slot must agree with the slot-indexed mapping.
    for slot, request in enumerate(scenario.requests_by_slot):
        job_id = int(request.request_id)
        assert np.allclose(result.outputs_by_slot[slot], by_job[job_id], atol=TOLERANCE)

    # The historical adjacent-scale bug must be caught by this scenario.
    buggy = legacy_buggy_scale_mixup(scenario)
    buggy_by_job = {
        int(request.request_id): out
        for request, out in zip(scenario.requests_by_slot, buggy)
    }
    buggy_order = [buggy_by_job[job.job_id] for job in scenario.jobs]
    buggy_error, _ = compare_to_job_references(scenario, buggy_order)
    assert buggy_error > 1e-3


def test_feature_split_matches_full_computation():
    scenario = build_mixed_scenario(seed=555, batch_size=16, dim_in=32, dim_out=16)
    full_engine = HeteroLoRABatchEngine(scenario.base_weight)
    split_engine = HeteroLoRABatchEngine(scenario.base_weight, feature_split=4)

    full = full_engine.forward(scenario.requests_by_slot)
    split = split_engine.forward(scenario.requests_by_slot)
    for got, want in zip(split.outputs, full.outputs):
        assert np.max(np.abs(got - want)) <= TOLERANCE

    sharded_requests = []
    for request in scenario.requests_by_slot:
        x = np.asarray(request.hidden_states)
        shards = tuple(np.split(x, 2, axis=1))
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
    sharded = full_engine.forward(sharded_requests)
    for got, want in zip(sharded.outputs, full.outputs):
        assert np.max(np.abs(got - want)) <= TOLERANCE


def test_plan_uses_exact_rank_widths_only():
    scenario = build_mixed_scenario(seed=321, batch_size=16)
    plan = HeteroLoRABatchEngine(scenario.base_weight).forward(
        scenario.requests_by_slot
    ).routing
    for group in plan.groups:
        assert group.packed_h_shape[1] == group.rank
        assert group.rank in (4, 16, 64)
    exact = plan.exact_rank_intermediate_elements()
    padded = plan.padded_max_rank_intermediate_elements(64)
    assert exact < padded
    assert plan.memory_saving_ratio(64) > 0.4


def test_packed_tensor_with_routing_permutation():
    rng = np.random.default_rng(4242)
    din, dout, b, t = 12, 8, 6, 5
    weight = rng.normal(size=(dout, din))
    adapters = [None, _adapter(rng, 4, din, dout, "a4"), None,
                _adapter(rng, 16 if din >= 16 else 4, din, dout, "aX"),
                _adapter(rng, 4, din, dout, "a4b"), None]
    scales = [0.0, 0.5, 1.0, 0.25, 1.5, 2.0]
    x = rng.normal(size=(b, t, din))
    route = [5, 0, 3, 1, 4, 2]  # logical request j -> slot route[j]
    engine = HeteroLoRABatchEngine(weight)
    result = engine.forward_packed(
        x, adapters, scales, slot_routing=route
    )
    for job in range(b):
        slot = route[job]
        expected = independent_reference(x[slot], weight, adapters[job], scales[job])
        assert np.max(np.abs(result.outputs[job] - expected)) <= TOLERANCE


def test_host_registry_and_submission():
    rng = np.random.default_rng(7)
    weight = rng.normal(0.1, size=(8, 12))
    host = MultiAdapterInferenceHost(weight)
    host.register_adapter(_adapter(rng, 4, 12, 8, "x4"))
    x0 = rng.normal(size=(4, 12))
    x1 = rng.normal(size=(3, 12))
    host.submit("a", x0, adapter_id="x4", scale=0.5)
    host.submit("b", x1)
    result = host.run_batch()
    assert [r.request_id for r in result.request_ids] == ["a", "b"]
    assert np.max(np.abs(result.outputs[0] - independent_reference(
        x0, weight, host.get_adapter("x4"), 0.5))) <= TOLERANCE
    assert np.array_equal(result.outputs[1], x1 @ weight.T)


def test_functional_list_api():
    rng = np.random.default_rng(8)
    weight = rng.normal(size=(6, 10))
    adapter = _adapter(rng, 4, 10, 6)
    xs = [rng.normal(size=(3, 10)), rng.normal(size=(2, 10))]
    outputs = hetero_lora_batch_forward(xs, weight, [adapter, None], [0.5, None])
    assert np.max(np.abs(outputs[0] - independent_reference(xs[0], weight, adapter, 0.5))) <= TOLERANCE
    assert np.array_equal(outputs[1], xs[1] @ weight.T)


def test_batch_throughput_beats_serial():
    scenario = build_mixed_scenario(
        seed=909, batch_size=64, dim_in=128, dim_out=96,
        min_tokens=16, max_tokens=48, dtype=np.float64,
    )
    engine = HeteroLoRABatchEngine(scenario.base_weight)
    batch_min, batch_med = time_min_ms(
        lambda: engine.forward(scenario.requests_by_slot), repeats=7, warmup=2
    )
    serial_min, serial_med = time_min_ms(
        lambda: serial_loop_outputs(scenario), repeats=3, warmup=1
    )
    assert serial_med > batch_med, (
        f"batch {batch_med:.2f}ms vs serial {serial_med:.2f}ms"
    )
    assert serial_min > batch_min, (
        f"batch min {batch_min:.2f}ms vs serial min {serial_min:.2f}ms"
    )


def test_full_acceptance_suite():
    checks, all_passed = run_all()
    for check in checks:
        assert check.passed, f"{check.name}: {check.detail}"
    assert all_passed


if __name__ == "__main__":
    import traceback

    tests = [(name, obj) for name, obj in sorted(globals().items()) if name.startswith("test_")]
    failures = 0
    total = 0
    for name, func in tests:
        if not callable(func):
            continue
        if getattr(func, "pytestmark", None):
            print(f"SKIP {name} (parametrized; run with pytest)")
            continue
        cases = getattr(func, "_param_cases", None)
        if cases is None:
            calls = [()]
        else:
            argnames, argvalues = cases
            names = [part.strip() for part in argnames.split(",")]
            calls = [tuple(value if len(names) > 1 else (value,)) for value in argvalues]
            if len(names) == 1:
                calls = [(value,) for value in argvalues]
        for call_args in calls:
            total += 1
            label = name if not call_args else f"{name}[{','.join(map(str, call_args))}]"
            try:
                func(*call_args)
                print(f"PASS {label}")
            except Exception:  # noqa: BLE001
                failures += 1
                print(f"FAIL {label}")
                traceback.print_exc()
    print(f"\n{total - failures}/{total} test cases passed")
    raise SystemExit(1 if failures else 0)
