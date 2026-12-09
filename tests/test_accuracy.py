"""前向输出与 q/k/v 三路梯度相对稠密参考的数值精度验收。"""

from __future__ import annotations

import unittest

import torch

from ring_attention import dense_reference_attention, ring_attention
from tests._utils import (
    assert_close,
    assert_finite,
    max_abs_rel_err,
    tolerance_for,
)


def _make_inputs(
    batch: int,
    heads: int,
    seq: int,
    dim: int,
    dtype: torch.dtype,
    seed: int,
    *,
    magnitude: float = 1.0,
):
    gen = torch.Generator().manual_seed(seed)
    q = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype) * magnitude
    k = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype) * magnitude
    v = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype)
    return q, k, v


def _run_case(
    testcase: unittest.TestCase,
    seq: int,
    split_lengths,
    *,
    causal: bool,
    dtype=torch.float64,
    seed: int = 0,
    valid_key_mask=None,
    magnitude: float = 1.0,
    scale=None,
    batch: int = 2,
    heads: int = 3,
    dim: int = 16,
):
    q0, k0, v0 = _make_inputs(
        batch, heads, seq, dim, dtype, seed, magnitude=magnitude
    )
    q1, k1, v1 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))
    q2, k2, v2 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))

    ref_out = dense_reference_attention(
        q1, k1, v1, causal=causal, scale=scale, valid_key_mask=valid_key_mask
    )
    ring_out = ring_attention(
        q2,
        k2,
        v2,
        split_lengths,
        causal=causal,
        scale=scale,
        valid_key_mask=valid_key_mask,
    )

    tol = tolerance_for(dtype)
    assert_finite(ring_out, "ring 前向输出")
    assert_close(testcase, ring_out, ref_out, tol=tol, label="前向输出")

    upstream = torch.randn_like(ref_out)
    ref_out.backward(upstream)
    ring_out.backward(upstream.clone())

    for name, ring_grad, ref_grad in (
        ("dq", q2.grad, q1.grad),
        ("dk", k2.grad, k1.grad),
        ("dv", v2.grad, v1.grad),
    ):
        assert_finite(ring_grad, f"ring {name}")
        assert_close(testcase, ring_grad, ref_grad, tol=tol, label=name)


class TestWorldSizes(unittest.TestCase):
    """2~8 路切分，双向/因果各跑一遍。"""

    def test_all_world_sizes_uniform(self):
        for world in range(2, 9):
            seq = world * 7
            splits = [7] * world
            for causal in (False, True):
                with self.subTest(world=world, causal=causal):
                    _run_case(self, seq, splits, causal=causal, seed=world)

    def test_non_uniform_splits(self):
        plans = [
            [1, 25],
            [25, 1],
            [1, 1, 30],
            [30, 1, 1],
            [1, 2, 4, 8, 17],
            [17, 3, 1, 9, 2],
            [1, 1, 1, 1, 1, 40],
            [40, 2, 2, 2, 2, 2, 2, 2],
            [3, 1, 4, 1, 5, 9, 2, 6],
        ]
        for splits in plans:
            seq = sum(splits)
            for causal in (False, True):
                with self.subTest(splits=splits, causal=causal):
                    _run_case(
                        self, seq, splits, causal=causal, seed=sum(splits)
                    )


class TestMasks(unittest.TestCase):
    def test_tail_fully_masked_block_bidirectional(self):
        seq = 24
        splits = [8, 8, 8]
        mask = torch.ones(seq, dtype=torch.bool)
        mask[16:] = False  # 尾部整块全屏蔽
        _run_case(self, seq, splits, causal=False, valid_key_mask=mask)

    def test_tail_fully_masked_block_causal(self):
        seq = 24
        splits = [7, 9, 8]
        mask = torch.ones(2, seq, dtype=torch.bool)
        mask[:, 18:] = False
        _run_case(
            self,
            seq,
            splits,
            causal=True,
            valid_key_mask=mask,
        )

    def test_partial_padding_and_singleton(self):
        seq = 20
        splits = [1, 5, 6, 8]
        mask = torch.ones(seq, dtype=torch.bool)
        mask[14:] = False
        _run_case(self, seq, splits, causal=True, valid_key_mask=mask)

    def test_all_positions_masked(self):
        seq = 12
        splits = [3, 4, 5]
        mask = torch.zeros(2, seq, dtype=torch.bool)
        _run_case(self, seq, splits, causal=False, valid_key_mask=mask)
        # 因果模式下同样覆盖一遍。
        _run_case(self, seq, splits, causal=True, valid_key_mask=mask)

    def test_1d_and_2d_key_mask_equivalent(self):
        seq = 16
        splits = [2, 6, 8]
        mask_1d = torch.ones(seq, dtype=torch.bool)
        mask_1d[12:] = False
        mask_2d = mask_1d.unsqueeze(0).repeat(2, 1)

        q0, k0, v0 = _make_inputs(2, 2, seq, 8, torch.float64, 21)
        out_1d = ring_attention(
            q0.clone(), k0.clone(), v0.clone(), splits,
            causal=True, valid_key_mask=mask_1d,
        )
        out_2d = ring_attention(
            q0.clone(), k0.clone(), v0.clone(), splits,
            causal=True, valid_key_mask=mask_2d,
        )
        self.assertLessEqual(
            (out_1d - out_2d).abs().max().item(), 1e-12
        )

    def test_cross_block_causal_boundary(self):
        # 非均匀分片下，跨块边界两侧的因果可见性必须与稠密实现一致。
        seq = 31
        splits = [1, 10, 3, 17]
        _run_case(self, seq, splits, causal=True, seed=42)


class TestExtremeScores(unittest.TestCase):
    def test_huge_dynamic_range_float64(self):
        # 大初始幅值 + 极小缩放，使原始打分跨越数十个数量级。
        seq = 33
        splits = [1, 2, 11, 19]
        for causal in (False, True):
            with self.subTest(causal=causal):
                _run_case(
                    self,
                    seq,
                    splits,
                    causal=causal,
                    dtype=torch.float64,
                    magnitude=8.0,
                    scale=1e-3,
                    seed=7,
                )

    def test_huge_dynamic_range_with_padding(self):
        seq = 40
        splits = [1, 1, 13, 25]
        mask = torch.ones(seq, dtype=torch.bool)
        mask[32:] = False
        _run_case(
            self,
            seq,
            splits,
            causal=True,
            dtype=torch.float64,
            magnitude=10.0,
            scale=1e-4,
            valid_key_mask=mask,
        )

    def test_float32_still_finite_and_close(self):
        seq = 28
        splits = [3, 9, 16]
        q0, k0, v0 = _make_inputs(2, 2, seq, 12, torch.float32, 3, magnitude=6.0)
        q1, k1, v1 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))
        q2, k2, v2 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))
        ref = dense_reference_attention(q1, k1, v1, causal=True, scale=0.01)
        ring = ring_attention(q2, k2, v2, splits, causal=True, scale=0.01)
        assert_finite(ring, "float32 前向")
        self.assertLessEqual(max_abs_rel_err(ring, ref)["atol"], 2e-3)
        upstream = torch.randn_like(ref)
        ref.backward(upstream)
        ring.backward(upstream.clone())
        for grad in (q2.grad, k2.grad, v2.grad):
            assert_finite(grad, "float32 梯度")


class TestMultiHeadAndScaling(unittest.TestCase):
    def test_heads_and_custom_scale(self):
        seq = 36
        splits = [4, 8, 12, 12]
        _run_case(
            self,
            seq,
            splits,
            causal=False,
            batch=3,
            heads=5,
            dim=24,
            scale=0.07,
            seed=11,
        )

    def test_default_scale_matches_sqrt_dim(self):
        seq = 18
        splits = [6, 6, 6]
        q0, k0, v0 = _make_inputs(1, 2, seq, 9, torch.float64, 5)
        q1, k1, v1 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))
        q2, k2, v2 = (x.clone().requires_grad_(True) for x in (q0, k0, v0))
        ref = dense_reference_attention(q1, k1, v1)
        ring = ring_attention(q2, k2, v2, splits)
        self.assertLessEqual(max_abs_rel_err(ring, ref)["atol"], 1e-5)


if __name__ == "__main__":
    unittest.main()
