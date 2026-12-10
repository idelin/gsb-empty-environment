import pytest

torch = pytest.importorskip("torch")
torch.set_num_threads(1)

from cross_shard_adaln.checks import DEFAULT_TOLERANCE, run_alignment_case
from cross_shard_adaln.sharding import balanced_shard_sizes, make_shard_plan

NON_DIVISIBLE_DIMS = (11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47)


@pytest.mark.parametrize("num_shards", range(1, 9))
@pytest.mark.parametrize("hidden_size", NON_DIVISIBLE_DIMS)
def test_all_shard_counts_and_nondivisible_dims(hidden_size, num_shards):
    report = run_alignment_case(
        hidden_size,
        num_shards,
        steps=10,
        lr=0.05,
        optimizer_name="sgd",
        dtype=torch.float64,
        seed=100_000 + hidden_size * 100 + num_shards,
        tolerance=DEFAULT_TOLERANCE,
    )
    assert report["passed"], report["worst_errors"]
    for metric, value in report["worst_errors"].items():
        assert value <= DEFAULT_TOLERANCE, (hidden_size, num_shards, metric, value)
    assert len(report["loss_trajectory_reference"]) == 10
    assert len(report["loss_trajectory_sharded"]) == 10


@pytest.mark.parametrize("num_shards", range(1, 9))
@pytest.mark.parametrize("gate_scale", (0.0, 1e-12, 1e-8))
def test_near_zero_gate_ten_step_trajectory(num_shards, gate_scale):
    report = run_alignment_case(
        37,
        num_shards,
        steps=10,
        lr=0.08,
        optimizer_name="adam",
        dtype=torch.float64,
        seed=200_000 + num_shards * 10 + int(gate_scale * 1e12),
        gate_scale=gate_scale,
        tolerance=DEFAULT_TOLERANCE,
    )
    assert report["passed"], (num_shards, gate_scale, report["worst_errors"])


@pytest.mark.parametrize(
    "hidden_size,num_shards,shard_sizes",
    [
        (10, 3, (1, 3, 6)),
        (17, 5, (2, 3, 4, 3, 5)),
        (20, 8, (1, 2, 3, 2, 3, 2, 4, 3)),
        (7, 8, (1, 1, 1, 1, 1, 1, 1, 0)),
        (64, 8, (9, 8, 8, 8, 8, 8, 8, 7)),
    ],
)
def test_arbitrary_uneven_and_empty_shards(hidden_size, num_shards, shard_sizes):
    plan = make_shard_plan(hidden_size, num_shards, shard_sizes=shard_sizes)
    assert plan.total_size == hidden_size
    report = run_alignment_case(
        hidden_size,
        num_shards,
        shard_sizes=shard_sizes,
        steps=10,
        dtype=torch.float64,
        seed=300_000 + hidden_size * 10 + num_shards,
        tolerance=DEFAULT_TOLERANCE,
    )
    assert report["passed"], (shard_sizes, report["worst_errors"])


def test_balanced_plan_preserves_every_channel():
    for num_shards in range(1, 9):
        sizes = balanced_shard_sizes(37, num_shards)
        assert sum(sizes) == 37
        assert max(sizes) - min(sizes) <= 1
        assert make_shard_plan(37, num_shards).bounds()


def test_projection_gradient_is_complete_after_backward():
    report = run_alignment_case(
        17,
        4,
        steps=1,
        dtype=torch.float64,
        seed=424242,
        tolerance=DEFAULT_TOLERANCE,
    )
    assert report["worst_errors"]["projection_weight_gradient"] <= DEFAULT_TOLERANCE
    assert report["worst_errors"]["projection_bias_gradient"] <= DEFAULT_TOLERANCE
    assert report["worst_errors"]["condition_gradient"] <= DEFAULT_TOLERANCE


def test_cpu_device_and_deterministic_repeat():
    first = run_alignment_case(13, 3, steps=3, dtype=torch.float64, seed=777)
    second = run_alignment_case(13, 3, steps=3, dtype=torch.float64, seed=777)
    assert first["loss_trajectory_reference"] == second["loss_trajectory_reference"]
    assert first["loss_trajectory_sharded"] == second["loss_trajectory_sharded"]
    assert first["passed"]
