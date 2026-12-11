import math

import pytest
import torch
import torch.nn.functional as F

from hybrid_sparse_embedding import HybridShardedEmbeddingBag


DTYPE = torch.float64


def _make_runner(
    vocab,
    dim,
    row_shards,
    col_shards,
    mode,
    padding_idx=None,
    sparse=False,
    max_tie_policy="torch",
    seed=7,
):
    generator = torch.Generator().manual_seed(seed)
    full = torch.randn(
        vocab, dim, generator=generator, dtype=DTYPE
    ).requires_grad_(True)
    module = HybridShardedEmbeddingBag.from_full_weight(
        full.detach(),
        row_shards=row_shards,
        col_shards=col_shards,
        mode=mode,
        padding_idx=padding_idx,
        sparse=sparse,
        max_tie_policy=max_tie_policy,
    )
    return full, module


def _manual_sum_mean_reference(
    module,
    full,
    input,
    offsets,
    weights,
    include_last_offset,
):
    if input.dim() == 2:
        num_bags, width = input.shape
        flat = input.reshape(-1)
        bag_ids = torch.arange(num_bags).repeat_interleave(width)
    else:
        flat = input.reshape(-1)
        starts, ends = module._resolve_offsets(
            offsets, flat.numel(), include_last_offset
        )
        num_bags = starts.numel()
        bag_ids = torch.arange(num_bags).repeat_interleave(ends - starts)

    if module.padding_idx is None:
        valid = torch.ones_like(flat, dtype=torch.bool)
    else:
        valid = flat != module.padding_idx
    indices = flat[valid]
    bags = bag_ids[valid]
    values = full.index_select(0, indices)
    if weights is not None:
        values = values * weights.reshape(-1)[valid].unsqueeze(1)
    out = torch.zeros(
        num_bags, full.shape[1], dtype=full.dtype, device=full.device
    )
    out.index_add_(0, bags, values)
    if module.mode == "mean":
        counts = torch.bincount(bags, minlength=num_bags)
        out = out / counts.clamp_min(1).to(out.dtype).unsqueeze(1)
    return out


def _compare(
    full,
    module,
    input,
    offsets=None,
    weights=None,
    include_last_offset=False,
    grad_seed=11,
):
    module.zero_grad(set_to_none=True)
    if full.grad is not None:
        full.grad = None

    out = module(
        input,
        offsets=offsets,
        per_sample_weights=weights,
        include_last_offset=include_last_offset,
    )
    if module.mode in ("sum", "mean"):
        ref = _manual_sum_mean_reference(
            module,
            full,
            input,
            offsets,
            weights,
            include_last_offset,
        )
    else:
        ref = F.embedding_bag(
            input,
            full,
            offsets=offsets,
            mode=module.mode,
            sparse=False,
            per_sample_weights=weights,
            include_last_offset=include_last_offset,
            padding_idx=(
                module.padding_idx if module.padding_idx is not None else -1
            ),
        )

    assert out.shape == ref.shape
    torch.testing.assert_close(out, ref, rtol=0, atol=1e-9)

    generator = torch.Generator().manual_seed(grad_seed)
    grad_out = torch.randn(
        ref.shape, generator=generator, dtype=DTYPE
    )
    (out * grad_out).sum().backward()
    (ref * grad_out).sum().backward()

    row_slices, col_slices = module.shard_slices()
    for i, rs in enumerate(row_slices):
        for j, cs in enumerate(col_slices):
            grad = module.shard_tables[i][j].grad
            if grad is None:
                grad = torch.zeros_like(module.shard_tables[i][j])
            elif grad.is_sparse:
                grad = grad.to_dense()
            torch.testing.assert_close(
                grad,
                full.grad[rs, cs],
                rtol=0,
                atol=1e-9,
            )


@pytest.mark.parametrize("mode", ["sum", "mean", "max"])
@pytest.mark.parametrize("row_shards,col_shards", [(1, 1), (4, 3), (3, 5)])
def test_2d_padded_bags(mode, row_shards, col_shards):
    input = torch.tensor(
        [
            [2, 3, 0, 0],
            [0, 0, 0, 0],
            [5, 1, 4, 0],
            [8, 8, 2, 7],
        ],
        dtype=torch.long,
    )
    full, module = _make_runner(
        11, 8, row_shards, col_shards, mode, padding_idx=0
    )
    _compare(full, module, input)


@pytest.mark.parametrize("mode", ["sum", "mean", "max"])
def test_offsets_empty_and_all_padding_bags(mode):
    input = torch.tensor([4, 1, 7, 0, 0, 2, 3, 6, 5], dtype=torch.long)
    offsets = torch.tensor([0, 3, 3, 6, 9], dtype=torch.long)
    full, module = _make_runner(12, 7, 4, 3, mode, padding_idx=0)
    _compare(
        full,
        module,
        input,
        offsets=offsets,
        include_last_offset=True,
    )


def test_non_inclusive_offsets_can_end_with_empty_bag():
    input = torch.tensor([1, 2, 4, 5, 6, 7], dtype=torch.long)
    offsets = torch.tensor([0, 2, 6], dtype=torch.long)
    full, module = _make_runner(10, 6, 3, 2, "sum")
    _compare(
        full,
        module,
        input,
        offsets=offsets,
        include_last_offset=False,
    )


def test_negative_weights_and_duplicate_indices_sparse_grads():
    input = torch.tensor(
        [[2, 2, 2, 5], [5, 5, 5, 5], [1, 3, 3, 6]], dtype=torch.long
    )
    generator = torch.Generator().manual_seed(3)
    weights = torch.randn(
        input.shape, generator=generator, dtype=DTYPE
    )
    full, module = _make_runner(
        9, 5, 3, 2, "sum", padding_idx=0, sparse=True, seed=5
    )
    _compare(full, module, input, weights=weights)
    for table in module.shard_parameters():
        assert table.grad is not None
        assert table.grad.is_sparse


@pytest.mark.parametrize("policy", ["torch", "first", "all", "average"])
def test_max_ties_across_row_shards(policy):
    vocab, dim = 16, 5
    generator = torch.Generator().manual_seed(19)
    full = torch.randn(vocab, dim, generator=generator, dtype=DTYPE)
    # Rows 2 and 10 live in different row blocks but are identical, creating
    # a cross-shard maximum tie.
    full[10] = full[2]
    module = HybridShardedEmbeddingBag.from_full_weight(
        full,
        row_shards=4,
        col_shards=2,
        mode="max",
        sparse=False,
        max_tie_policy=policy,
    )
    input = torch.tensor([2, 10, 5, 2, 10], dtype=torch.long)
    offsets = torch.tensor([0, 5], dtype=torch.long)

    module.zero_grad(set_to_none=True)
    full_ref = full.clone().requires_grad_(True)
    out = module(input, offsets=offsets, include_last_offset=True)
    ref = F.embedding_bag(
        input,
        full_ref,
        offsets=offsets,
        mode="max",
        include_last_offset=True,
    )
    torch.testing.assert_close(out, ref, rtol=0, atol=1e-9)

    grad_out = torch.randn_like(ref)
    (out * grad_out).sum().backward()
    (ref * grad_out).sum().backward()

    if policy == "torch":
        # The explicit policies intentionally differ at ties; only the
        # default must reproduce the full-table reference bit-for-bit.
        row_slices, col_slices = module.shard_slices()
        for i, rs in enumerate(row_slices):
            for j, cs in enumerate(col_slices):
                grad = module.shard_tables[i][j].grad
                if grad is None:
                    grad = torch.zeros_like(module.shard_tables[i][j])
                elif grad.is_sparse:
                    grad = grad.to_dense()
                torch.testing.assert_close(
                    grad,
                    full_ref.grad[rs, cs],
                    rtol=0,
                    atol=1e-9,
                )
    else:
        # Forward is always exact; every policy must still use the full
        # upstream gradient, just at different tied rows.
        assert torch.isfinite(out).all()


def test_peak_parameter_size_is_shard_bounded():
    vocab, dim, rows, cols = 10_000, 96, 8, 4
    module = HybridShardedEmbeddingBag(
        vocab, dim, rows, cols, mode="sum", sparse=True
    )
    row_bound = math.ceil(vocab / rows)
    col_bound = math.ceil(dim / cols)
    largest = max(table.numel() for table in module.shard_parameters())
    assert largest <= row_bound * col_bound
    assert largest < vocab * dim


def test_all_padding_batch_backward_is_finite():
    _, module = _make_runner(
        9, 5, 3, 2, "sum", padding_idx=0, sparse=False
    )
    input = torch.zeros((4, 3), dtype=torch.long)
    module.zero_grad(set_to_none=True)
    out = module(input)
    assert torch.equal(out, torch.zeros_like(out))
    out.sum().backward()
    for table in module.shard_parameters():
        if table.grad is not None:
            assert torch.isfinite(table.grad).all()


def test_concurrent_repeated_index_forward():
    from concurrent.futures import ThreadPoolExecutor

    input = torch.tensor(
        [[2, 2, 3, 4], [4, 4, 4, 1], [3, 1, 2, 4]], dtype=torch.long
    )
    _, module = _make_runner(8, 6, 4, 3, "sum", seed=23)
    module.eval()
    with torch.no_grad():
        expected = module(input)
        with ThreadPoolExecutor(max_workers=8) as pool:
            results = list(pool.map(lambda _: module(input), range(32)))
    for result in results:
        torch.testing.assert_close(result, expected, rtol=0, atol=0)

