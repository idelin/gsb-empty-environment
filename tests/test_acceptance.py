from __future__ import annotations

import torch

from nested_rng_checkpoint.acceptance import (
    CorrectnessConfig,
    run_all_skipped_blocks_stress,
    run_correctness_matrix,
)
from nested_rng_checkpoint.benchmark import run_performance_check
from nested_rng_checkpoint.engine import make_execution_plan
from nested_rng_checkpoint.rng import RNGCoordinator


def test_keyed_masks_are_invariant_to_microbatch_grouping() -> None:
    coordinator = RNGCoordinator(seed=1234)
    x = torch.randn(4, 3, 2, dtype=torch.float64)
    full = coordinator.dropout_keep_masks(
        x, 0.25, scope="block.1.dropout", sample_ids=[0, 1, 2, 3]
    )
    subset_ids = [3, 1]
    subset = coordinator.dropout_keep_masks(
        x[subset_ids], 0.25, scope="block.1.dropout", sample_ids=subset_ids
    )
    assert torch.equal(full[3], subset[0])
    assert torch.equal(full[1], subset[1])
    assert full.shape == x.shape


def test_stateful_rng_snapshot_restore_replays_stream() -> None:
    coordinator = RNGCoordinator(seed=99)
    stream = coordinator.get_stream("engine-stream")
    first = stream.rand((8,), dtype=torch.float64)
    snapshot = coordinator.snapshot()
    second = stream.rand((8,), dtype=torch.float64)
    coordinator.restore(snapshot)
    replayed = coordinator.get_stream("engine-stream").rand((8,), dtype=torch.float64)
    assert torch.equal(second, replayed)
    assert not torch.equal(first, second)


def test_plan_supports_empty_shards_and_validates_coverage() -> None:
    plan = make_execution_plan(
        8,
        shard_sizes=(3, 0, 5),
        microbatch_sizes=((1, 2), (), (2, 3)),
    )
    assert plan.empty_shard_ids == (1,)
    assert plan.all_sample_ids == tuple(range(8))
    assert [batch.sample_ids for batch in plan.batches] == [
        (0,),
        (1, 2),
        (3, 4),
        (5, 6, 7),
    ]

    try:
        make_execution_plan(8, (3, 0, 5), ((1, 2), (), (2, 2)))
    except ValueError:
        pass
    else:
        raise AssertionError("micro-batch sum mismatch must raise ValueError")


def test_empty_batch_mask_shape() -> None:
    coordinator = RNGCoordinator(seed=5)
    x = torch.empty((0, 4, 8), dtype=torch.float32)
    mask = coordinator.dropout_keep_masks(
        x, 0.2, scope="empty", sample_ids=torch.empty((0,), dtype=torch.long)
    )
    assert mask.shape == x.shape and mask.dtype == torch.bool


def test_correctness_matrix_all_plans_and_depths() -> None:
    report = run_correctness_matrix(
        CorrectnessConfig(),
        depths=(0, 1, 2, 3),
        tolerance=1e-6,
    )
    assert report["case_count"] == 24
    assert report["passed"]
    assert report["worst_abs_error"] <= 1e-6
    for case in report["cases"]:
        assert case["max_abs_error"] <= 1e-6
        assert case["compared_parameters"] > 0


def test_all_skipped_blocks_and_empty_shard_stress() -> None:
    report = run_all_skipped_blocks_stress(tolerance=1e-6)
    assert report["passed"]
    assert report["empty_shard_ids"] == (1,)
    assert report["max_abs_error"] <= 1e-6


def test_memory_reduction_and_compute_overhead() -> None:
    report = run_performance_check(
        memory_reduction_min=0.5,
        time_ratio_max=1.6,
    )
    assert report["memory_passed"]
    assert report["time_passed"]
    assert report["activation_memory_reduction"] >= 0.5
    assert report["forward_backward_time_ratio"] <= 1.6
