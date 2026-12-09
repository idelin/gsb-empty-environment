import pytest
import torch

from shadow_gsb.aggregate import aggregate_window_gradients
from shadow_gsb.records import MicroBatch


def test_sample_weighted_normalization_matches_hand_computation():
    records = [
        MicroBatch(seq=0, gradients={"w": torch.tensor([1.0, 2.0])}, sample_weight=2.0),
        MicroBatch(seq=1, gradients={"w": torch.tensor([3.0, 4.0])}, sample_weight=1.0),
    ]
    grads, info = aggregate_window_gradients(records, weight_mode="sample_weighted")
    expected = torch.tensor([(2 * 1 + 1 * 3) / 3, (2 * 2 + 1 * 4) / 3])
    assert grads["w"] == pytest.approx(expected, abs=1e-12)
    assert info.total_weight == pytest.approx(3.0)
    assert info.valid_count == 2


def test_microbatch_equal_mode_ignores_weights():
    records = [
        MicroBatch(seq=0, gradients={"w": torch.tensor([2.0])}, sample_weight=100.0),
        MicroBatch(seq=1, gradients={"w": torch.tensor([4.0])}, sample_weight=1.0),
    ]
    grads, _ = aggregate_window_gradients(records, weight_mode="microbatch_equal")
    assert grads["w"] == pytest.approx(torch.tensor([3.0]), abs=1e-12)


def test_raw_sum_mode_does_not_normalize():
    records = [
        MicroBatch(seq=0, gradients={"w": torch.tensor([2.0])}, sample_weight=3.0),
        MicroBatch(seq=1, gradients={"w": torch.tensor([4.0])}, sample_weight=3.0),
    ]
    grads, _ = aggregate_window_gradients(records, weight_mode="raw_sum")
    assert grads["w"] == pytest.approx(torch.tensor([18.0]), abs=1e-12)


def test_all_bad_window_returns_none_and_zero_info():
    records = [
        MicroBatch(seq=0, valid=False, sample_weight=0.0, reason="bad"),
        MicroBatch(seq=1, valid=False, sample_weight=0.0, reason="bad"),
    ]
    grads, info = aggregate_window_gradients(records)
    assert grads is None
    assert info.valid_count == 0
    assert info.bad_count == 2


def test_canonical_order_makes_summation_order_deterministic():
    base = [
        MicroBatch(seq=0, slot=0, gradients={"w": torch.tensor([1.0])}, sample_weight=1.0),
        MicroBatch(seq=1, slot=1, gradients={"w": torch.tensor([1e-7])}, sample_weight=1.0),
        MicroBatch(seq=2, slot=2, gradients={"w": torch.tensor([1.0])}, sample_weight=1.0),
    ]
    reversed_records = list(reversed(base))
    g1, _ = aggregate_window_gradients(base, weight_mode="microbatch_equal")
    g2, _ = aggregate_window_gradients(reversed_records, weight_mode="microbatch_equal")
    assert torch.equal(g1["w"], g2["w"])


def test_global_shard_normalization_differs_from_buggy_per_shard():
    """Regression for the 'inconsistent per-shard normalization' clue.

    Two shards contribute microbatches with very different sample weights.
    The correct window gradient normalizes by the global weight sum; a buggy
    implementation that normalizes each shard independently (or averages shard
    means equally) produces a measurably different result.
    """
    # shard-0: one large microbatch (weight 10) with gradient 1.0
    # shard-1: one small microbatch (weight 1) with gradient 0.0
    records = [
        MicroBatch(
            seq=0, window_id=0, slot=0, window_slots=2, shard_id="shard-0",
            gradients={"w": torch.tensor([1.0])}, sample_weight=10.0,
        ),
        MicroBatch(
            seq=1, window_id=0, slot=1, window_slots=2, shard_id="shard-1",
            gradients={"w": torch.tensor([0.0])}, sample_weight=1.0,
        ),
    ]
    global_grads, info = aggregate_window_gradients(records, weight_mode="sample_weighted")
    global_value = float(global_grads["w"].item())
    assert global_value == pytest.approx(10.0 / 11.0, abs=1e-12)
    assert info.total_weight == pytest.approx(11.0)

    # Buggy per-shard口径: each shard normalized by its own weight (here each
    # shard has a single microbatch so its local mean is the raw gradient),
    # then shard results are averaged equally across shards.
    shard_means = {}
    for shard_id in ("shard-0", "shard-1"):
        shard_records = [r for r in records if r.shard_id == shard_id]
        shard_grads, shard_info = aggregate_window_gradients(
            shard_records, weight_mode="sample_weighted"
        )
        shard_means[shard_id] = float(shard_grads["w"].item())
    buggy_value = sum(shard_means.values()) / len(shard_means)
    assert buggy_value == pytest.approx(0.5, abs=1e-12)
    assert abs(global_value - buggy_value) > 0.01
