import copy

import pytest
import torch

from bucket_attention import (
    CentralBucketAttention,
    CrossShardBucketAttention,
    central_bucket_attention,
    cross_shard_bucket_attention,
)


def _dense_reference(q, k, v, bucket_ids, *, causal=False, key_padding_mask=None):
    scale = 1.0 / (q.shape[-1] ** 0.5)
    scores = torch.matmul(q, k.transpose(-1, -2)) * scale
    allowed = bucket_ids.unsqueeze(-1) == bucket_ids.unsqueeze(-2)
    allowed = allowed & (bucket_ids.unsqueeze(-1) >= 0)
    if causal:
        seq = q.shape[-2]
        positions = torch.arange(seq, device=q.device)
        allowed = allowed & (positions[None, :] <= positions[:, None])
    if key_padding_mask is not None:
        allowed = allowed & ~key_padding_mask.unsqueeze(-1)

    valid = allowed.any(dim=-1)
    scores = scores.masked_fill(~allowed, torch.finfo(scores.dtype).min)
    scores = torch.where(valid.unsqueeze(-1), scores, torch.zeros_like(scores))
    weights = torch.softmax(scores, dim=-1)
    weights = weights * valid.unsqueeze(-1).to(weights.dtype)
    out = torch.matmul(weights, v)
    if key_padding_mask is not None:
        out = out * (~key_padding_mask).unsqueeze(-1).to(out.dtype)
    return out


@pytest.mark.parametrize("num_shards", [2, 4])
def test_functional_shard_invariance(num_shards):
    torch.manual_seed(0)
    batch, heads, seq, dim = 2, 3, 17, 5
    q = torch.randn(batch, heads, seq, dim)
    k = torch.randn(batch, heads, seq, dim)
    v = torch.randn(batch, heads, seq, dim)

    # Seven used buckets out of sixteen: empty buckets are exercised too.
    bucket_ids = torch.randint(0, 7, (batch, seq))
    # Force a bucket to span every simulated shard boundary.
    bucket_ids[:, ::4] = 0

    ref = central_bucket_attention(q, k, v, bucket_ids)
    dense = _dense_reference(q, k, v, bucket_ids)
    sharded = cross_shard_bucket_attention(
        q, k, v, bucket_ids, num_shards=num_shards
    )

    assert (ref - dense).abs().max().item() <= 1e-6
    assert (sharded - ref).abs().max().item() <= 1e-6
    assert (sharded - dense).abs().max().item() <= 1e-6


def test_causal_and_padding_alignment():
    torch.manual_seed(1)
    q = torch.randn(1, 2, 11, 4)
    k = torch.randn_like(q)
    v = torch.randn_like(q)
    bucket_ids = torch.tensor([[0, 1, 2, 0, 3, 2, 0, 3, 1, 2, 0]])
    key_padding = torch.zeros(1, 11, dtype=torch.bool)
    key_padding[:, -1] = True

    dense = _dense_reference(
        q, k, v, bucket_ids, causal=True, key_padding_mask=key_padding
    )
    ref = central_bucket_attention(
        q,
        k,
        v,
        bucket_ids,
        causal=True,
        key_padding_mask=key_padding,
    )
    sharded = cross_shard_bucket_attention(
        q,
        k,
        v,
        bucket_ids,
        num_shards=4,
        causal=True,
        key_padding_mask=key_padding,
    )
    assert (ref - dense).abs().max().item() <= 1e-6
    assert (sharded - ref).abs().max().item() <= 1e-6


def test_empty_and_fully_masked_buckets_are_zero():
    torch.manual_seed(2)
    q = torch.randn(1, 1, 6, 3)
    k = torch.randn_like(q)
    v = torch.randn_like(q)
    bucket_ids = torch.tensor([[5, 5, 5, -1, 5, 5]])

    out = central_bucket_attention(
        q, k, v, bucket_ids, key_padding_mask=None
    )
    assert torch.equal(out[0, :, 3], torch.zeros_like(out[0, :, 3]))

    fully_masked = torch.ones(1, 6, dtype=torch.bool)
    out_masked = cross_shard_bucket_attention(
        q, k, v, bucket_ids, num_shards=2, key_padding_mask=fully_masked
    )
    assert torch.equal(out_masked, torch.zeros_like(out_masked))


def test_list_of_shards_matches_concatenated_reference():
    torch.manual_seed(3)
    seq, heads, dim = 10, 2, 4
    q = torch.randn(seq, heads, dim)
    k = torch.randn_like(q)
    v = torch.randn_like(q)
    bucket_ids = torch.tensor([3, 3, 1, 2, 2, 3, 0, 1, 3, 2])

    sizes = [3, 2, 5]
    q_shards = list(torch.split(q, sizes, dim=0))
    k_shards = list(torch.split(k, sizes, dim=0))
    v_shards = list(torch.split(v, sizes, dim=0))

    out_list = cross_shard_bucket_attention(
        q_shards, k_shards, v_shards, bucket_ids
    )
    out_ref = central_bucket_attention(q, k, v, bucket_ids)
    assert (out_list - out_ref).abs().max().item() <= 1e-6


@pytest.mark.parametrize("num_shards", [2, 4])
def test_projection_gradients_match_reference(num_shards):
    torch.manual_seed(4)
    model = CrossShardBucketAttention(
        d_model=16, num_heads=4, num_buckets=9, dropout=0.0
    )
    reference = CentralBucketAttention(
        d_model=16, num_heads=4, num_buckets=9, dropout=0.0
    )
    reference.load_state_dict(copy.deepcopy(model.state_dict()))

    x = torch.randn(2, 12, 16)
    input_ids = torch.randint(0, 50, (2, 12))
    target = torch.randn_like(x)

    out = model(x, input_ids=input_ids, num_shards=num_shards)
    ref = reference(x, input_ids=input_ids)
    assert (out - ref).abs().max().item() <= 1e-6

    loss = torch.nn.functional.mse_loss(out, target)
    ref_loss = torch.nn.functional.mse_loss(ref, target)
    assert (loss - ref_loss).abs().item() <= 1e-6
    loss.backward()
    ref_loss.backward()

    for name in ("q_proj", "k_proj", "v_proj", "out_proj"):
        got = getattr(model, name).weight.grad
        want = getattr(reference, name).weight.grad
        assert (got - want).abs().max().item() <= 1e-6


def test_ten_step_training_alignment():
    torch.manual_seed(5)
    sharded = CrossShardBucketAttention(
        d_model=8, num_heads=2, num_buckets=5, dropout=0.0
    ).train()
    reference = CentralBucketAttention(
        d_model=8, num_heads=2, num_buckets=5, dropout=0.0
    ).train()
    reference.load_state_dict(copy.deepcopy(sharded.state_dict()))

    opt_s = torch.optim.SGD(sharded.parameters(), lr=0.05)
    opt_r = torch.optim.SGD(reference.parameters(), lr=0.05)

    for step in range(10):
        torch.manual_seed(100 + step)
        x = torch.randn(2, 9, 8)
        input_ids = torch.randint(0, 20, (2, 9))
        target = torch.randn_like(x)

        opt_s.zero_grad()
        opt_r.zero_grad()
        out_s = sharded(
            x,
            input_ids=input_ids,
            num_shards=2 if step % 2 == 0 else 4,
        )
        out_r = reference(x, input_ids=input_ids)
        assert (out_s - out_r).abs().max().item() <= 1e-6

        loss_s = torch.nn.functional.mse_loss(out_s, target)
        loss_r = torch.nn.functional.mse_loss(out_r, target)
        loss_s.backward()
        loss_r.backward()

        for name, param in sharded.named_parameters():
            ref_param = dict(reference.named_parameters())[name]
            assert param.grad is not None
            assert (param.grad - ref_param.grad).abs().max().item() <= 1e-6

        opt_s.step()
        opt_r.step()
        for name, param in sharded.named_parameters():
            ref_param = dict(reference.named_parameters())[name]
            assert (param - ref_param).abs().max().item() <= 1e-6

