"""Equivalence, edge-case, memory-quota, and finiteness tests.

Run with:

    pytest -q tests/test_cross_shard_metric.py

or, in a plain Python environment with PyTorch installed:

    python tests/test_cross_shard_metric.py
"""

from __future__ import annotations

import random
import sys
from pathlib import Path

import torch

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import cross_shard_metric as csm

TOL = 3e-6
METRICS = ("euclidean", "cosine")
MINING_MODES = ("hard", "semi", "both")
SHARD_COUNTS = range(2, 9)


def _structured_batch(seed: int = 20261210, n: int = 96, dim: int = 24):
    generator = torch.Generator().manual_seed(seed)
    class_count = 9
    base_size, remainder = divmod(n, class_count)
    class_sizes = [base_size + (1 if class_id < remainder else 0) for class_id in range(class_count)]
    assert sum(class_sizes) == n and all(size > 0 for size in class_sizes)
    labels = torch.cat(
        [torch.full((size,), class_id, dtype=torch.long) for class_id, size in enumerate(class_sizes)]
    )
    embeddings = torch.randn(n, dim, generator=generator, dtype=torch.float32) * 0.7
    permutation = torch.randperm(n, generator=generator)
    return embeddings[permutation].contiguous(), labels[permutation].contiguous()


def _random_cuts(n: int, shard_count: int, seed: int) -> list[int]:
    rng = random.Random(seed)
    cuts = [1] * shard_count
    for _ in range(n - shard_count):
        cuts[rng.randrange(shard_count)] += 1
    assert sum(cuts) == n and all(size > 0 for size in cuts)
    return cuts


def _edge_tie_batch(dtype: torch.dtype = torch.float32):
    n, dim = 12, 3
    labels = [0] * n
    for index in range(1, n):
        labels[index] = 0 if index < 5 else 1 + index % 3
    embeddings = torch.zeros(n, dim, dtype=dtype)
    embeddings[1, 0] = 1.0
    embeddings[2, 0] = -1.0
    embeddings[3] = embeddings[1]
    embeddings[4] = embeddings[2]
    for index in range(5, n):
        embeddings[index, 0] = 2.0 if index % 2 else -2.0
    return embeddings, torch.tensor(labels, dtype=torch.long)


def _coincident_batch(dtype: torch.dtype = torch.float32):
    embeddings = torch.tensor(
        [
            [0.0, 0.0, 0.0, 0.0],
            [0.0, 0.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0],
            [0.0, 1.0, 0.0, 0.0],
            [0.0, -1.0, 0.0, 0.0],
            [2.0, 0.0, 0.0, 0.0],
            [2.0, 0.0, 0.0, 0.0],
        ],
        dtype=dtype,
    )
    labels = torch.tensor([0, 0, 1, 1, 2, 2, 3, 3], dtype=torch.long)
    return embeddings, labels


def _reference(embeddings, labels, metric, mining, margin=0.7, semi_margin=0.9):
    reference_embeddings = embeddings.detach().clone().requires_grad_(True)
    loss, result = csm.global_reference_triplet_loss(
        reference_embeddings,
        labels,
        margin=margin,
        metric=metric,
        mining=mining,
        semi_margin=semi_margin,
        return_result=True,
    )
    loss.backward()
    assert torch.isfinite(loss).all()
    assert torch.isfinite(reference_embeddings.grad).all()
    return loss.detach(), result, reference_embeddings.grad.detach()


def _sharded(
    embeddings,
    labels,
    cuts,
    metric,
    mining,
    *,
    chunk_size=4,
    max_block_elements=None,
    memory_limit_bytes=None,
    margin=0.7,
    semi_margin=0.9,
    global_indices=None,
):
    shard_embeddings = []
    shard_labels = []
    shard_indices = []
    start = 0
    for shard_id, size in enumerate(cuts):
        shard_embedding = embeddings[start : start + size].detach().clone().requires_grad_(True)
        shard_embeddings.append(shard_embedding)
        shard_labels.append(labels[start : start + size].clone())
        if global_indices is not None:
            shard_indices.append(global_indices[start : start + size].clone())
        start += size

    criterion = csm.CrossShardTripletLoss(
        margin=margin,
        metric=metric,
        mining=mining,
        chunk_size=chunk_size,
        max_block_elements=max_block_elements,
        memory_limit_bytes=memory_limit_bytes,
        semi_margin=semi_margin,
    )
    loss, result = criterion(
        shard_embeddings,
        shard_labels,
        global_indices=shard_indices if global_indices is not None else None,
        return_mining=True,
    )
    loss.backward()
    assert torch.isfinite(loss).all()
    gradients = torch.cat([shard.grad.detach() for shard in shard_embeddings], dim=0)
    assert torch.isfinite(gradients).all()
    return loss.detach(), result, gradients, shard_embeddings


def _assert_equivalent(reference, actual):
    ref_loss, ref_result, ref_grad = reference
    shard_loss, shard_result, shard_grad, _ = actual
    torch.testing.assert_close(shard_loss, ref_loss, rtol=TOL, atol=TOL)
    assert shard_result.anchor_indices.tolist() == ref_result.anchor_indices.tolist()
    assert shard_result.positive_indices.tolist() == ref_result.positive_indices.tolist()
    assert shard_result.negative_indices.tolist() == ref_result.negative_indices.tolist()
    torch.testing.assert_close(shard_grad, ref_grad, rtol=TOL, atol=TOL)
    absolute_error = (shard_grad - ref_grad).abs().max().item()
    gradient_scale = max(1.0, float(ref_grad.abs().max()))
    assert absolute_error <= TOL * gradient_scale + TOL


def test_all_shard_counts_and_modes_match_global_reference():
    embeddings, labels = _structured_batch()
    n = embeddings.shape[0]
    for metric in METRICS:
        for mining in MINING_MODES:
            reference = _reference(embeddings, labels, metric, mining)
            for shard_count in SHARD_COUNTS:
                cuts = _random_cuts(n, shard_count, seed=4000 + shard_count * 37 + len(metric) * 101 + len(mining) * 7)
                actual = _sharded(
                    embeddings,
                    labels,
                    cuts,
                    metric,
                    mining,
                    chunk_size=4,
                    max_block_elements=16,
                )
                _assert_equivalent(reference, actual)


def test_extreme_uneven_cuts_and_small_blocks():
    embeddings, labels = _structured_batch(seed=4242, n=48, dim=12)
    n = embeddings.shape[0]
    cut_patterns = [
        [n - 7, 1, 1, 1, 1, 1, 1, 1],
        [1, 1, 1, 1, 1, 1, 1, n - 7],
        [n // 2, n // 4, n - n // 2 - n // 4 - 2, 1, 1],
    ]
    assert all(sum(pattern) == n and all(size > 0 for size in pattern) for pattern in cut_patterns)
    for metric in METRICS:
        reference = _reference(embeddings, labels, metric, "hard", margin=1.0, semi_margin=0.2)
        for cuts in cut_patterns:
            actual = _sharded(
                embeddings,
                labels,
                cuts,
                metric,
                "hard",
                chunk_size=2,
                max_block_elements=4,
                margin=1.0,
                semi_margin=0.2,
            )
            _assert_equivalent(reference, actual)


class RecordingMiner(csm.ChunkedGlobalMiner):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.block_shapes: list[tuple[int, int]] = []

    def _block_distance(self, anchor, candidate):
        self.block_shapes.append((int(anchor.shape[0]), int(candidate.shape[0])))
        return super()._block_distance(anchor, candidate)


def test_block_quota_is_never_exceeded_and_full_matrix_is_absent():
    embeddings, labels = _structured_batch(seed=99, n=32, dim=8)
    quota = csm.ChunkQuota(max_elements=25, max_rows=5)
    miner = RecordingMiner(metric="euclidean", quota=quota)
    result = miner.mine(embeddings, labels, mode="both", margin=1.0)
    n = embeddings.shape[0]
    assert result.peak_block_elements <= quota.max_elements
    assert all(rows * cols <= quota.max_elements for rows, cols in miner.block_shapes)
    assert all(not (rows == n and cols == n) for rows, cols in miner.block_shapes)
    assert miner.block_count == result.block_count

    byte_quota = csm.ChunkQuota(memory_limit_bytes=128)
    byte_miner = RecordingMiner(metric="cosine", quota=byte_quota)
    byte_result = byte_miner.mine(embeddings, labels, mode="hard")
    element_budget = 128 // embeddings.dtype.itemsize
    assert byte_result.peak_block_elements <= element_budget
    assert all(rows * cols <= element_budget for rows, cols in byte_miner.block_shapes)


def test_single_sample_classes_and_empty_batches_are_finite_zero_grad():
    unique_x = torch.randn(8, 5, dtype=torch.float32, requires_grad=True)
    unique_y = torch.arange(8, dtype=torch.long)
    criterion = csm.CrossShardTripletLoss(margin=1.0, mining="hard", chunk_size=2)
    loss, result = criterion(
        [unique_x[:3], unique_x[3:]],
        [unique_y[:3], unique_y[3:]],
        return_mining=True,
    )
    loss.backward()
    assert result.triplet_count == 0
    assert float(loss.item()) == 0.0
    assert torch.isfinite(unique_x.grad).all()
    assert torch.count_nonzero(unique_x.grad) == 0

    one_class_x = torch.randn(10, 4, dtype=torch.float64, requires_grad=True)
    one_class_y = torch.zeros(10, dtype=torch.long)
    loss = csm.cross_shard_triplet_loss(
        [one_class_x[:4], one_class_x[4:7], one_class_x[7:]],
        [one_class_y[:4], one_class_y[4:7], one_class_y[7:]],
        mining="semi",
        chunk_size=2,
    )
    loss.backward()
    assert float(loss.item()) == 0.0
    assert torch.isfinite(one_class_x.grad).all()
    assert torch.count_nonzero(one_class_x.grad) == 0


def test_exact_distance_ties_have_canonical_first_index():
    embeddings, labels = _edge_tie_batch(torch.float64)
    miner = csm.ChunkedGlobalMiner(metric="euclidean", chunk_size=1)
    result = miner.mine(embeddings, labels, mode="hard", margin=1.0)
    assert result.hard_anchor_indices[0].item() == 0
    assert result.hard_positive_indices[0].item() == 1
    assert result.hard_negative_indices[0].item() == 5

    for metric in METRICS:
        reference = _reference(embeddings, labels, metric, "both", margin=1.0, semi_margin=2.0)
        for shard_count in (2, 8):
            cuts = _random_cuts(embeddings.shape[0], shard_count, seed=700 + shard_count)
            actual = _sharded(
                embeddings,
                labels,
                cuts,
                metric,
                "both",
                chunk_size=1,
                max_block_elements=1,
                margin=1.0,
                semi_margin=2.0,
            )
            _assert_equivalent(reference, actual)


def test_coincident_feature_boundary_has_finite_gradients():
    embeddings, labels = _coincident_batch(torch.float32)
    for metric in METRICS:
        reference = _reference(embeddings, labels, metric, "hard", margin=0.5)
        for shard_count in (2, 3, 8):
            cuts = _random_cuts(embeddings.shape[0], shard_count, seed=900 + shard_count)
            actual = _sharded(
                embeddings,
                labels,
                cuts,
                metric,
                "hard",
                chunk_size=1,
                max_block_elements=1,
                margin=0.5,
            )
            _assert_equivalent(reference, actual)


def test_global_indices_restore_original_order_after_shuffling():
    embeddings, labels = _structured_batch(seed=777, n=40, dim=10)
    permutation = torch.randperm(embeddings.shape[0], generator=torch.Generator().manual_seed(88))
    shuffled_x = embeddings[permutation].contiguous()
    shuffled_y = labels[permutation].contiguous()
    reference = _reference(embeddings, labels, "euclidean", "hard", margin=1.0)

    cuts = _random_cuts(40, 7, seed=1234)
    actual = _sharded(
        shuffled_x,
        shuffled_y,
        cuts,
        "euclidean",
        "hard",
        chunk_size=3,
        margin=1.0,
        global_indices=permutation,
    )
    shard_grad_in_shuffled_order = actual[2]
    inverse_permutation = torch.argsort(permutation)
    restored_grad = shard_grad_in_shuffled_order[inverse_permutation]
    restored_actual = (actual[0], actual[1], restored_grad, actual[3])
    _assert_equivalent(reference, restored_actual)


def test_microbatch_accumulator_scales_loss():
    parameter = torch.nn.Parameter(torch.tensor([1.0]))
    optimizer = torch.optim.SGD([parameter], lr=0.1)
    accumulator = csm.MicroBatchAccumulator(optimizer, accumulation_steps=4)
    for _ in range(4):
        loss = (parameter ** 2).sum()
        accumulator.backward(loss)
    assert accumulator.microbatch == 4
    assert torch.isfinite(parameter.grad).all()
    accumulator.step()
    assert abs(parameter.item() - 0.8) < 1e-6


def _run_all():
    tests = [value for name, value in sorted(globals().items()) if name.startswith("test_") and callable(value)]
    for test in tests:
        test()
        print(f"PASS {test.__name__}")
    print(f"All {len(tests)} test functions passed")


if __name__ == "__main__":
    _run_all()
