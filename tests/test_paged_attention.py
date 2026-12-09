from __future__ import annotations

import math

import pytest
import torch

from paged_attention import (
    PagedAttention,
    PagedKVCache,
    PagedScheduler,
    RotaryEmbedding,
    SchedulerConfig,
    mixed_attention_forward,
)


def _rotate(x: torch.Tensor, positions: torch.Tensor, dim: int) -> torch.Tensor:
    rope = RotaryEmbedding(dim)
    cos, sin = rope.get_cos_sin(positions, dtype=x.dtype)
    return rope.apply(x, cos, sin)


def _reference(q, k, v, query_start: int):
    query = _rotate(q, torch.arange(q.shape[0]) + query_start, q.shape[-1])
    key = _rotate(k, torch.arange(k.shape[0]), k.shape[-1])
    scores = torch.einsum("qhd,khd->hqk", query, key)
    scores = scores / math.sqrt(q.shape[-1])
    q_pos = torch.arange(q.shape[0])[:, None] + query_start
    k_pos = torch.arange(k.shape[0])[None, :]
    scores = scores.masked_fill(k_pos > q_pos, float("-inf"))
    probs = torch.softmax(scores, dim=-1)
    return torch.einsum("hqk,khd->qhd", probs, v)


@pytest.mark.parametrize("page_size", [1, 2, 3, 5, 7, 8, 16, 32])
def test_paged_matches_contiguous_reference(page_size: int):
    torch.manual_seed(1234 + page_size)
    heads, dim, length = 2, 8, 23
    q = torch.randn(length, heads, dim)
    k = torch.randn(length, heads, dim)
    v = torch.randn(length, heads, dim)

    cache = PagedKVCache(
        num_blocks=PagedKVCache.pages_for_tokens(length + 4, page_size) + 7,
        page_size=page_size,
        num_heads=heads,
        head_dim=dim,
    )
    request_id = cache.create_request()
    attention = PagedAttention(heads, dim)

    first = 6
    out0 = attention(
        q[:first],
        k[:first],
        v[:first],
        cache=cache,
        request_ids=[request_id],
        positions=torch.arange(first),
    )
    outputs = [out0]
    cursor = first
    while cursor < length:
        step = 1 + (cursor % 3)
        stop = min(cursor + step, length)
        out = attention(
            q[cursor:stop],
            k[cursor:stop],
            v[cursor:stop],
            cache=cache,
            request_ids=[request_id],
            positions=torch.arange(cursor, stop),
        )
        outputs.append(out)
        table = cache.block_table(request_id)
        if len(table) > 1:
            cache.reorder_block_table(request_id, table[1:] + table[:1])
        cursor = stop

    observed = torch.cat(outputs, dim=0)
    expected = _reference(q, k, v, query_start=0)
    error = (observed - expected).abs().max().item()
    assert torch.isfinite(observed).all()
    assert error < 3e-5, error
    cache.validate()
    assert cache.allocated_blocks == PagedKVCache.pages_for_tokens(
        length, page_size
    )
    cache.release(request_id)
    assert cache.allocated_blocks == 0
    cache.validate()


@pytest.mark.parametrize("page_size", [3, 4, 7, 8])
def test_copy_on_write_bifurcation(page_size: int):
    torch.manual_seed(900 + page_size)
    heads, dim, prefix = 2, 8, 5
    q = torch.randn(prefix + 2, heads, dim)
    k = torch.randn(prefix + 2, heads, dim)
    v = torch.randn(prefix + 2, heads, dim)
    cache = PagedKVCache(
        num_blocks=32, page_size=page_size, num_heads=heads, head_dim=dim
    )
    source = cache.create_request()
    attention = PagedAttention(heads, dim)
    attention(
        q[:prefix],
        k[:prefix],
        v[:prefix],
        cache=cache,
        request_ids=[source],
        positions=torch.arange(prefix),
    )
    branch = cache.fork(source, prefix_len=prefix)

    source_out = attention(
        q[prefix : prefix + 1],
        k[prefix : prefix + 1],
        v[prefix : prefix + 1],
        cache=cache,
        request_ids=[source],
        positions=torch.tensor([prefix]),
    )
    branch_out = attention(
        q[prefix + 1 : prefix + 2],
        k[prefix + 1 : prefix + 2],
        v[prefix + 1 : prefix + 2],
        cache=cache,
        request_ids=[branch],
        positions=torch.tensor([prefix]),
    )

    source_expected = _reference(q[: prefix + 1], k[: prefix + 1], v[: prefix + 1], 0)
    branch_sequence_k = torch.cat((k[:prefix], k[prefix + 1 : prefix + 2]), dim=0)
    branch_sequence_v = torch.cat((v[:prefix], v[prefix + 1 : prefix + 2]), dim=0)
    branch_expected = _reference(
        q[prefix + 1 : prefix + 2],
        branch_sequence_k,
        branch_sequence_v,
        prefix,
    )
    assert (source_out - source_expected[-1:]).abs().max().item() < 3e-5
    assert (branch_out - branch_expected).abs().max().item() < 3e-5
    assert cache.stats["cow_events"] >= 1
    assert cache.allocated_blocks <= 2 * PagedKVCache.pages_for_tokens(
        prefix + 1, page_size
    )
    cache.release(branch)
    cache.release(source)
    assert cache.allocated_blocks == 0
    cache.validate()


def test_mixed_short_and_long_requests_do_not_crosstalk():
    torch.manual_seed(77)
    heads, dim = 2, 8
    short_q = torch.randn(1, heads, dim)
    short_k = torch.randn(1, heads, dim)
    short_v = torch.randn(1, heads, dim)
    long_q = torch.randn(1, heads, dim)
    long_k = torch.randn(257, heads, dim)
    long_v = torch.randn(257, heads, dim)

    outputs, stats = mixed_attention_forward(
        [short_q, long_q],
        [short_k, long_k],
        [short_v, long_v],
        query_starts=[0, 256],
    )
    short_expected = _reference(short_q, short_k, short_v, 0)
    long_expected = _reference(long_q, long_k, long_v, 256)
    assert (outputs[0] - short_expected).abs().max().item() < 3e-5
    assert (outputs[1] - long_expected).abs().max().item() < 3e-5
    assert stats["groups"] == 2
    assert all(torch.isfinite(output).all() for output in outputs)


@pytest.mark.parametrize("page_size", [1, 2, 4, 8, 16])
def test_exact_page_boundary_branches(page_size: int):
    cache = PagedKVCache(
        num_blocks=32, page_size=page_size, num_heads=2, head_dim=4
    )
    prefix = 2 * page_size
    source = cache.create_request()
    prefix_key = torch.randn(prefix, 2, 4)
    prefix_value = torch.randn(prefix, 2, 4)
    cache.append(source, prefix_key, prefix_value)
    branch = cache.fork(source, prefix_len=prefix)

    source_token = torch.full((1, 2, 4), 3.0)
    branch_token = torch.full((1, 2, 4), -7.0)
    cache.append(source, source_token, source_token)
    cache.append(branch, branch_token, branch_token)
    source_key, _ = cache.gather(source)
    branch_key, _ = cache.gather(branch)
    assert torch.equal(source_key[:prefix], prefix_key)
    assert torch.equal(branch_key[:prefix], prefix_key)
    assert source_key[prefix].eq(3.0).all()
    assert branch_key[prefix].eq(-7.0).all()
    assert cache.stats["cow_events"] == 0
    cache.release(branch)
    cache.release(source)
    assert cache.allocated_blocks == 0
    cache.validate()


def test_release_and_preempt_are_exactly_zero():
    cache = PagedKVCache(
        num_blocks=40, page_size=8, num_heads=1, head_dim=4
    )
    requests = [cache.create_request(f"r{i}") for i in range(6)]
    for i, request_id in enumerate(requests):
        tokens = 8 + i * 3
        key = torch.randn(tokens, 1, 4)
        value = torch.randn(tokens, 1, 4)
        cache.append(request_id, key, value)
    cache.validate()
    assert cache.allocated_blocks <= sum(
        PagedKVCache.pages_for_tokens(8 + i * 3, 8) for i in range(6)
    )
    cache.release(requests[3])
    cache.preempt(requests[1])
    cache.validate()
    for request_id in (requests[5], requests[0], requests[4], requests[2]):
        cache.release(request_id)
    assert cache.allocated_blocks == 0
    assert cache.free_block_count == cache.num_blocks
    cache.validate()


def test_scheduler_mixes_and_releases_on_completion():
    cache = PagedKVCache(
        num_blocks=24, page_size=4, num_heads=1, head_dim=4
    )
    scheduler = PagedScheduler(
        cache,
        SchedulerConfig(
            max_num_seqs=8,
            max_num_batched_tokens=64,
            max_model_len=128,
        ),
    )
    scheduler.add_request("job", prompt_len=12, max_new_tokens=2)
    batch = scheduler.schedule()
    assert batch.query_lens == [12]
    assert batch.num_prefill_tokens == 12
    cache.append("job", torch.zeros(12, 1, 4), torch.zeros(12, 1, 4))
    scheduler.advance(batch)
    assert scheduler.get_request("job").status.value == "decoding"

    for expected_generation in (1, 2):
        batch = scheduler.schedule()
        assert batch.query_lens == [1]
        assert batch.num_decode_tokens == 1
        cache.append("job", torch.zeros(1, 1, 4), torch.zeros(1, 1, 4))
        scheduler.advance(batch)
        assert scheduler.get_request("job").generated_tokens == expected_generation

    assert cache.allocated_blocks == 0
    assert scheduler.num_requests == 0
    cache.validate()

