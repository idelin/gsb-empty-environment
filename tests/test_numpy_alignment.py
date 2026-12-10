import pytest

np = pytest.importorskip("numpy")

from cross_shard_adaln.numpy_contract import (
    TOLERANCE,
    reference_backward,
    reference_forward,
    run_numpy_case,
)

NON_DIVISIBLE_DIMS = (11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47)


@pytest.mark.parametrize("num_shards", range(1, 9))
@pytest.mark.parametrize("hidden_size", NON_DIVISIBLE_DIMS)
def test_numpy_shard_alignment_matrix(hidden_size, num_shards):
    report = run_numpy_case(
        hidden_size,
        num_shards,
        steps=10,
        lr=0.05,
        dtype=np.float64,
        seed=500_000 + hidden_size * 100 + num_shards,
        tolerance=TOLERANCE,
    )
    assert report.passed, report.worst_errors
    for metric, value in report.worst_errors.items():
        assert value <= TOLERANCE, (hidden_size, num_shards, metric, value)
    assert len(report.loss_trajectory_reference) == 10
    assert len(report.loss_trajectory_sharded) == 10


@pytest.mark.parametrize("num_shards", range(1, 9))
@pytest.mark.parametrize("gate_scale", (0.0, 1e-12, 1e-8))
def test_numpy_near_zero_gate(num_shards, gate_scale):
    report = run_numpy_case(
        37,
        num_shards,
        steps=10,
        lr=0.08,
        dtype=np.float64,
        seed=600_000 + num_shards * 10 + int(gate_scale * 1e12),
        gate_scale=gate_scale,
        tolerance=TOLERANCE,
    )
    assert report.passed, (num_shards, gate_scale, report.worst_errors)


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
def test_numpy_arbitrary_shard_sizes(hidden_size, num_shards, shard_sizes):
    report = run_numpy_case(
        hidden_size,
        num_shards,
        shard_sizes=shard_sizes,
        steps=10,
        dtype=np.float64,
        seed=700_000 + hidden_size * 10 + num_shards,
        tolerance=TOLERANCE,
    )
    assert report.passed, (shard_sizes, report.worst_errors)


def test_numpy_reference_gradients_match_central_differences():
    rng = np.random.default_rng(123)
    batch_size, seq_len, hidden_size, cond_dim = 1, 2, 5, 3
    hidden = rng.normal(size=(batch_size, seq_len, hidden_size))
    condition = rng.normal(size=(batch_size, cond_dim))
    target = rng.normal(size=(batch_size, seq_len, hidden_size))
    weight = rng.normal(scale=0.05, size=(6 * hidden_size, cond_dim))
    bias = rng.normal(scale=0.01, size=6 * hidden_size)
    eps = 1e-6

    def loss(current_weight, current_bias):
        output, _, _ = reference_forward(
            hidden, condition, current_weight, current_bias, eps
        )
        return np.mean((output - target) ** 2)

    output, _, cache = reference_forward(hidden, condition, weight, bias, eps)
    upstream = 2.0 * (output - target) / (batch_size * seq_len * hidden_size)
    weight_grad, bias_grad, _ = reference_backward(
        upstream, condition, weight, cache
    )

    finite_weight_grad = np.zeros_like(weight)
    finite_bias_grad = np.zeros_like(bias)
    step = 1e-6
    for index in np.ndindex(weight.shape):
        old = weight[index]
        weight[index] = old + step
        plus = loss(weight, bias)
        weight[index] = old - step
        minus = loss(weight, bias)
        weight[index] = old
        finite_weight_grad[index] = (plus - minus) / (2 * step)
    for index in range(bias.shape[0]):
        old = bias[index]
        bias[index] = old + step
        plus = loss(weight, bias)
        bias[index] = old - step
        minus = loss(weight, bias)
        bias[index] = old
        finite_bias_grad[index] = (plus - minus) / (2 * step)

    assert np.max(np.abs(weight_grad - finite_weight_grad)) < 2e-7
    assert np.max(np.abs(bias_grad - finite_bias_grad)) < 2e-7
