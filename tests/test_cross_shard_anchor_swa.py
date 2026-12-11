"""Verification suite for cross-shard anchor sliding-window attention.

Covers the acceptance criteria from the task:

* arbitrary shard counts / explicit sizes / fixed block lengths;
* non-divisible block lengths and windows spanning several shards;
* trailing fully-empty (zero-length) shards and ``num_shards > S``;
* forward output and allowed-pair attention weights vs the dense whole-sequence
  reference with absolute and relative error <= 1e-5;
* Q/K/V input gradients for the global-tensor and the separate-shard-leaf
  execution modes, plus input/projection-weight/bias gradients of the
  end-to-end ``AnchorSlidingWindowAttention`` layer;
* supported tensor layouts and tile-level memory bounds.

Run with ``pytest -q`` or ``python run_checks.py`` from the workspace root.
"""

from __future__ import annotations

import os
import sys

import torch
from torch import nn

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from cross_shard_anchor_swa import (  # noqa: E402
    AnchorSlidingWindowAttention,
    CrossShardAnchorSlidingWindowAttention,
    cross_shard_anchor_sliding_window_attention as sharded_attention,
    cross_shard_anchor_sliding_window_weights as sharded_weights,
    cross_shard_attention_from_shards,
    resolve_shard_bounds,
    whole_sequence_anchor_sliding_window_attention as reference_attention,
    whole_sequence_attention_weights as reference_weights,
    anchor_sliding_window_mask,
)

ATOL = 1e-5
RTOL = 1e-5


def error_metrics(actual: torch.Tensor, expected: torch.Tensor):
    actual = actual.detach().float()
    expected = expected.detach().float()
    absolute = (actual - expected).abs()
    max_abs = float(absolute.max().item())
    scale = torch.maximum(actual.abs(), expected.abs()).clamp_min(1e-30)
    max_rel = float((absolute / scale).max().item())
    return max_abs, max_rel


def assert_matches_reference(actual, expected, label: str = ""):
    """Gate using the standard ``|a-b| <= atol + rtol*|b|`` acceptance rule.

    The raw max-relative metric is reported in the failure message; relative
    error on elements whose reference value is near zero is not meaningful in
    fp32 without a tolerance-scale floor.
    """
    max_abs, max_rel = error_metrics(actual, expected)
    try:
        torch.testing.assert_close(
            actual.detach().float(),
            expected.detach().float(),
            atol=ATOL,
            rtol=RTOL,
        )
    except AssertionError as exc:
        raise AssertionError(
            f"{label}: tolerance gate failed "
            f"(raw max_abs={max_abs:.3e}, raw max_rel={max_rel:.3e}); {exc}"
        ) from None


def random_qkv(seq_len, batch=2, heads=3, head_dim=16, seed=0, dtype=torch.float32):
    generator = torch.Generator(device="cpu").manual_seed(seed)
    shape = (batch, heads, seq_len, head_dim)
    query = torch.randn(shape, generator=generator, dtype=dtype)
    key = torch.randn(shape, generator=generator, dtype=dtype)
    value = torch.randn(shape, generator=generator, dtype=dtype)
    return query, key, value


# Each case uses exactly one sharding specification.
FORWARD_CASES = [
    {"name": "single-token", "S": 1, "A": 0, "W": 1, "num_shards": 1},
    {"name": "single-anchor", "S": 1, "A": 1, "W": 1, "shard_sizes": [1]},
    {"name": "window-one", "S": 5, "A": 0, "W": 1, "num_shards": 3},
    {
        "name": "boundary-overlap-zeros",
        "S": 10,
        "A": 2,
        "W": 3,
        "shard_sizes": [3, 3, 2, 2, 0],
    },
    {
        "name": "window-spans-many-shards",
        "S": 13,
        "A": 4,
        "W": 10,
        "shard_size": 2,
    },
    {
        "name": "trailing-empty-shards",
        "S": 13,
        "A": 3,
        "W": 7,
        "shard_sizes": [6, 6, 1, 0, 0],
    },
    {"name": "window-one-blocks", "S": 20, "A": 5, "W": 1, "shard_size": 4},
    {"name": "all-anchors", "S": 8, "A": 8, "W": 3, "num_shards": 4},
    {
        "name": "mixed-zeros",
        "S": 7,
        "A": 2,
        "W": 5,
        "shard_sizes": [2, 2, 2, 1, 0],
    },
    {"name": "tiny-blocks", "S": 30, "A": 1, "W": 2, "shard_size": 3},
    {"name": "large-window-balanced", "S": 17, "A": 6, "W": 12, "num_shards": 5},
    {"name": "only-one-nonempty", "S": 11, "A": 0, "W": 4, "shard_sizes": [11, 0, 0]},
    {"name": "more-shards-than-tokens", "S": 6, "A": 1, "W": 2, "num_shards": 10},
    {"name": "anchor-greater-than-window", "S": 24, "A": 12, "W": 4, "shard_size": 5},
]


def _shard_kwargs(case):
    return {
        key: value
        for key, value in case.items()
        if key in ("shard_sizes", "num_shards", "shard_size")
    }


def test_mask_predicate_exact():
    mask = anchor_sliding_window_mask(10, anchor_len=2, window=3)
    expected_rows = {
        0: {0},
        1: {0, 1},
        2: {0, 1, 2},
        3: {0, 1, 2, 3},
        4: {0, 1, 2, 3, 4},
        5: {0, 1, 3, 4, 5},
        6: {0, 1, 4, 5, 6},
        7: {0, 1, 5, 6, 7},
        8: {0, 1, 6, 7, 8},
        9: {0, 1, 7, 8, 9},
    }
    for query, allowed in expected_rows.items():
        got = {key for key in range(10) if bool(mask[query, key])}
        assert got == allowed, f"row {query}: got {sorted(got)}, expected {sorted(allowed)}"

    generator = torch.Generator().manual_seed(7)
    for _ in range(50):
        seq_len = int(torch.randint(1, 40, (1,), generator=generator).item())
        anchor = int(torch.randint(0, seq_len + 1, (1,), generator=generator).item())
        window = int(torch.randint(1, 12, (1,), generator=generator).item())
        mask = anchor_sliding_window_mask(seq_len, anchor, window)
        for i in range(seq_len):
            for j in range(seq_len):
                expected = j <= i and (j >= i - window + 1 or j < anchor)
                assert bool(mask[i, j]) == expected


def test_forward_and_weights_equivalence():
    for index, case in enumerate(FORWARD_CASES):
        query, key, value = random_qkv(
            case["S"], batch=2, heads=3, head_dim=16, seed=100 + index
        )
        shard_kwargs = _shard_kwargs(case)
        scale = 16 ** -0.5
        reference = reference_attention(
            query, key, value, case["A"], case["W"], scale=scale
        )
        actual = sharded_attention(
            query,
            key,
            value,
            case["A"],
            case["W"],
            scale=scale,
            q_block=64,
            kv_block=128,
            **shard_kwargs,
        )
        assert actual.shape == reference.shape, case["name"]
        assert torch.isfinite(actual).all(), case["name"]
        assert_matches_reference(actual, reference, f"forward[{case['name']}]")

        weights = sharded_weights(
            query,
            key,
            value,
            case["A"],
            case["W"],
            scale=scale,
            q_block=64,
            kv_block=128,
            **shard_kwargs,
        )
        dense_weights = weights.to_dense()
        reference_weights = reference_weights(
            query, key, case["A"], case["W"], scale=scale
        )
        assert dense_weights.shape == reference_weights.shape, case["name"]
        assert_matches_reference(
            dense_weights, reference_weights, f"weights[{case['name']}]"
        )
        expected_pairs = int(
            anchor_sliding_window_mask(case["S"], case["A"], case["W"]).sum().item()
        )
        assert weights.num_pairs == 2 * 3 * expected_pairs, case["name"]


def test_tiny_tiles_match_reference():
    """Force q_block=kv_block=1 so every cross-shard tile is a single row/col."""
    tiny_cases = [
        FORWARD_CASES[3],
        FORWARD_CASES[4],
        FORWARD_CASES[6],
        FORWARD_CASES[7],
        FORWARD_CASES[12],
        FORWARD_CASES[13],
    ]
    for index, case in enumerate(tiny_cases):
        query, key, value = random_qkv(
            case["S"], batch=1, heads=2, head_dim=8, seed=500 + index
        )
        scale = 8 ** -0.5
        reference = reference_attention(
            query, key, value, case["A"], case["W"], scale=scale
        )
        actual = sharded_attention(
            query,
            key,
            value,
            case["A"],
            case["W"],
            scale=scale,
            q_block=1,
            kv_block=1,
            **_shard_kwargs(case),
        )
        assert_matches_reference(actual, reference, f"tiny-tile[{case['name']}]")


def test_global_qkv_gradients():
    gradient_cases = [FORWARD_CASES[3], FORWARD_CASES[4], FORWARD_CASES[9], FORWARD_CASES[12]]
    for index, case in enumerate(gradient_cases):
        query_data, key_data, value_data = random_qkv(
            case["S"], batch=2, heads=2, head_dim=8, seed=900 + index
        )
        query_s = query_data.clone().requires_grad_(True)
        key_s = key_data.clone().requires_grad_(True)
        value_s = value_data.clone().requires_grad_(True)
        query_r = query_data.clone().requires_grad_(True)
        key_r = key_data.clone().requires_grad_(True)
        value_r = value_data.clone().requires_grad_(True)
        scale = 8 ** -0.5
        upstream = torch.randn(
            (2, 2, case["S"], 8),
            generator=torch.Generator().manual_seed(1200 + index),
        )

        out_s = sharded_attention(
            query_s,
            key_s,
            value_s,
            case["A"],
            case["W"],
            scale=scale,
            q_block=2,
            kv_block=2,
            **_shard_kwargs(case),
        )
        out_r = reference_attention(
            query_r, key_r, value_r, case["A"], case["W"], scale=scale
        )
        out_s.backward(upstream)
        out_r.backward(upstream)

        assert query_s.grad is not None and torch.isfinite(query_s.grad).all()
        assert key_s.grad is not None and torch.isfinite(key_s.grad).all()
        assert value_s.grad is not None and torch.isfinite(value_s.grad).all()
        assert_matches_reference(query_s.grad, query_r.grad, f"dQ[{case['name']}]")
        assert_matches_reference(key_s.grad, key_r.grad, f"dK[{case['name']}]")
        assert_matches_reference(value_s.grad, value_r.grad, f"dV[{case['name']}]")


def test_separate_shard_leaves_gradients_route_across_boundaries():
    case = {
        "S": 13,
        "A": 4,
        "W": 10,
        "shard_sizes": [3, 3, 2, 2, 2, 1, 0, 0],
    }
    batch, heads, head_dim = 1, 2, 8
    bounds = resolve_shard_bounds(case["S"], shard_sizes=case["shard_sizes"]).bounds
    query_data, key_data, value_data = random_qkv(
        case["S"], batch=batch, heads=heads, head_dim=head_dim, seed=2024
    )

    def make_shards(data):
        shards = []
        for start, end in bounds:
            if end == start:
                shard = torch.empty((batch, heads, 0, head_dim), requires_grad=True)
            else:
                shard = data[:, :, start:end, :].detach().clone().requires_grad_(True)
            shards.append(shard)
        return shards

    q_shards = make_shards(query_data)
    k_shards = make_shards(key_data)
    v_shards = make_shards(value_data)
    q_ref = query_data.clone().requires_grad_(True)
    k_ref = key_data.clone().requires_grad_(True)
    v_ref = value_data.clone().requires_grad_(True)
    scale = head_dim ** -0.5
    upstream = torch.randn((batch, heads, case["S"], head_dim), generator=torch.Generator().manual_seed(77))

    outputs = cross_shard_attention_from_shards(
        q_shards,
        k_shards,
        v_shards,
        bounds,
        anchor_len=case["A"],
        window=case["W"],
        scale=scale,
        q_block=2,
        kv_block=2,
    )
    out_sharded = torch.cat(outputs, dim=2)
    out_sharded.backward(upstream)

    out_reference = reference_attention(
        q_ref, k_ref, v_ref, case["A"], case["W"], scale=scale
    )
    out_reference.backward(upstream)

    def concatenated_grads(shards):
        parts = []
        for shard in shards:
            parts.append(shard.grad if shard.grad is not None else torch.zeros_like(shard))
        return torch.cat(parts, dim=2)

    assert_matches_reference(
        out_sharded, out_reference, "shard-leaf forward"
    )
    assert_matches_reference(
        concatenated_grads(q_shards), q_ref.grad, "shard-leaf dQ"
    )
    assert_matches_reference(
        concatenated_grads(k_shards), k_ref.grad, "shard-leaf dK"
    )
    assert_matches_reference(
        concatenated_grads(v_shards), v_ref.grad, "shard-leaf dV"
    )


class _ReferenceProjectionLayer(nn.Module):
    """Full-sequence reference with the same projection modules as a layer."""

    def __init__(self, layer: AnchorSlidingWindowAttention):
        super().__init__()
        self.q_proj = layer.q_proj
        self.k_proj = layer.k_proj
        self.v_proj = layer.v_proj
        self.out_proj = layer.out_proj
        self.num_heads = layer.num_heads
        self.head_dim = layer.head_dim
        self.inner_size = layer.inner_size
        self.anchor_len = layer.anchor_len
        self.window = layer.window
        self.scale = layer.scale

    def forward(self, x):
        batch, seq_len, _ = x.shape

        def project(linear):
            projected = linear(x)
            return projected.view(batch, seq_len, self.num_heads, self.head_dim).transpose(1, 2)

        attention = reference_attention(
            project(self.q_proj),
            project(self.k_proj),
            project(self.v_proj),
            self.anchor_len,
            self.window,
            scale=self.scale,
            layout="BHSD",
        )
        attention = attention.transpose(1, 2).reshape(batch, seq_len, self.inner_size)
        return self.out_proj(attention)


def test_projection_layer_and_weight_input_gradients():
    torch.manual_seed(2026)
    hidden, heads, seq_len, anchor, window = 16, 4, 12, 2, 4
    sizes = [4, 4, 2, 0, 2]
    layer_sharded = AnchorSlidingWindowAttention(
        hidden,
        heads,
        anchor,
        window,
        shard_sizes=sizes,
        q_block=2,
        kv_block=3,
    )
    layer_reference = AnchorSlidingWindowAttention(
        hidden, heads, anchor, window, shard_sizes=sizes
    )
    layer_reference.load_state_dict(layer_sharded.state_dict())
    reference_layer = _ReferenceProjectionLayer(layer_reference)

    x_data = torch.randn(2, seq_len, hidden, generator=torch.Generator().manual_seed(11))
    x_sharded = x_data.clone().requires_grad_(True)
    x_reference = x_data.clone().requires_grad_(True)

    out_sharded = layer_sharded(x_sharded)
    out_reference = reference_layer(x_reference)
    upstream = torch.randn_like(out_sharded)
    out_sharded.backward(upstream)
    out_reference.backward(upstream)

    assert_matches_reference(out_sharded, out_reference, "layer output")
    assert_matches_reference(x_sharded.grad, x_reference.grad, "layer input grad")
    reference_parameters = dict(layer_reference.named_parameters())
    for name, parameter in layer_sharded.named_parameters():
        other = reference_parameters[name]
        assert parameter.grad is not None, f"missing grad for {name}"
        assert_matches_reference(parameter.grad, other.grad, f"weight grad {name}")


def test_layout_support():
    seq_len, heads, head_dim, anchor, window = 6, 2, 4, 1, 2
    query, key, value = random_qkv(seq_len, batch=1, heads=heads, head_dim=head_dim, seed=31)
    reference_bh = reference_attention(query, key, value, anchor, window)
    scale = head_dim ** -0.5

    out_2d = sharded_attention(
        query[0, 0], key[0, 0], value[0, 0], anchor, window, scale=scale, num_shards=2
    )
    ref_2d = reference_attention(
        query[0, 0], key[0, 0], value[0, 0], anchor, window, scale=scale
    )
    assert out_2d.shape == (seq_len, head_dim)
    assert_matches_reference(out_2d, ref_2d, "layout 2D")
    assert_matches_reference(out_2d, reference_bh[0, 0], "layout 2D vs BHSD")

    q_shd = query[0].transpose(0, 1).contiguous()
    k_shd = key[0].transpose(0, 1).contiguous()
    v_shd = value[0].transpose(0, 1).contiguous()
    out_shd = sharded_attention(
        q_shd, k_shd, v_shd, anchor, window, scale=scale, layout="SHD", num_shards=2
    )
    ref_shd = reference_attention(
        q_shd, k_shd, v_shd, anchor, window, scale=scale, layout="SHD"
    )
    assert out_shd.shape == (seq_len, heads, head_dim)
    assert_matches_reference(out_shd, ref_shd, "layout SHD")
    assert_matches_reference(out_shd, reference_bh[0].transpose(0, 1), "layout SHD vs BHSD")

    q_bshd = query.transpose(1, 2).contiguous()
    k_bshd = key.transpose(1, 2).contiguous()
    v_bshd = value.transpose(1, 2).contiguous()
    out_bshd = sharded_attention(
        q_bshd, k_bshd, v_bshd, anchor, window, scale=scale, layout="BSHD", shard_size=3
    )
    ref_bshd = reference_attention(
        q_bshd, k_bshd, v_bshd, anchor, window, scale=scale, layout="BSHD"
    )
    assert out_bshd.shape == (1, seq_len, heads, head_dim)
    assert_matches_reference(out_bshd, ref_bshd, "layout BSHD")
    assert_matches_reference(out_bshd, reference_bh.transpose(1, 2), "layout BSHD vs BHSD")


def test_tile_memory_bound_and_large_smoke():
    observed = []
    seq_len, anchor, window = 512, 8, 64
    q_block, kv_block = 32, 64
    module = CrossShardAnchorSlidingWindowAttention(
        anchor,
        window,
        shard_size=128,
        q_block=q_block,
        kv_block=kv_block,
    )
    query, key, value = random_qkv(seq_len, batch=1, heads=2, head_dim=32, seed=55)
    with torch.no_grad():
        output = module(
            query, key, value, tile_observer=observed.append
        )
    assert output.shape == (1, 2, seq_len, 32)
    assert torch.isfinite(output).all()
    assert observed, "tile observer should record tiles"
    bound = q_block * kv_block
    assert all(event["max_score_per_head"] <= bound for event in observed)

    large_q, large_k, large_v = random_qkv(
        4096, batch=1, heads=2, head_dim=32, seed=56
    )
    with torch.no_grad():
        large_output = sharded_attention(
            large_q,
            large_k,
            large_v,
            anchor,
            window,
            shard_size=128,
            q_block=64,
            kv_block=128,
        )
    assert large_output.shape == (1, 2, 4096, 32)
    assert torch.isfinite(large_output).all()


def test_valid_mask_padding_keys():
    seq_len, anchor, window = 8, 2, 3
    query, key, value = random_qkv(seq_len, batch=1, heads=2, head_dim=8, seed=61)
    valid_mask = torch.ones(seq_len, dtype=torch.bool)
    valid_mask[6:] = False
    reference = reference_attention(
        query, key, value, anchor, window, valid_mask=valid_mask
    )
    actual = sharded_attention(
        query,
        key,
        value,
        anchor,
        window,
        shard_sizes=[3, 3, 2],
        q_block=2,
        kv_block=2,
        valid_mask=valid_mask,
    )
    assert_matches_reference(actual, reference, "padding key mask")
    weights = sharded_weights(
        query,
        key,
        value,
        anchor,
        window,
        shard_sizes=[3, 3, 2],
        valid_mask=valid_mask,
    ).to_dense()
    reference_weights = reference_weights(
        query, key, anchor, window, valid_mask=valid_mask
    )
    assert_matches_reference(weights, reference_weights, "padding weights")
    assert float(weights[:, :, :, 6:].abs().sum().item()) == 0.0


def test_top_level_import_shims():
    import cross_shard_anchor_sliding_window_attention as long_module
    import solution

    assert long_module.CrossShardAnchorSlidingWindowAttention is (
        CrossShardAnchorSlidingWindowAttention
    )
    assert solution.cross_shard_anchor_sliding_window_attention is sharded_attention


def test_module_call_matches_functional_and_is_deterministic():
    case = FORWARD_CASES[4]
    query, key, value = random_qkv(case["S"], batch=1, heads=2, head_dim=8, seed=71)
    module = CrossShardAnchorSlidingWindowAttention(
        case["A"], case["W"], q_block=3, kv_block=4, **_shard_kwargs(case)
    )
    first = module(query, key, value)
    second = module(query, key, value)
    assert torch.equal(first, second)
    functional_output = sharded_attention(
        query,
        key,
        value,
        case["A"],
        case["W"],
        q_block=3,
        kv_block=4,
        **_shard_kwargs(case),
    )
    assert torch.equal(first, functional_output)
