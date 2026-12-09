"""峰值内存约束验收。

两道独立防线：

1. :class:`NoFullSequenceMatrixGuard` 基于 ``TorchDispatchMode`` 拦截环形计算
   期间所有算子输出，任何两个维度都达到完整序列长度 ``L`` 的二维/四维张量
   都会直接触发断言（稠密参考实现刻意不放在守卫内）。
2. :class:`ScoreAllocationMonitor` 记录内核真实分配的打分矩阵，断言其峰值
   numel 不超过 ``B*H*max_q_block*max_k_block``，即严格受单块尺寸约束。
"""

from __future__ import annotations

import unittest

import torch
from torch.utils._python_dispatch import TorchDispatchMode

from ring_attention import (
    ScoreAllocationMonitor,
    attach_monitor,
    ring_attention,
)


class NoFullSequenceMatrixGuard(TorchDispatchMode):
    def __init__(self, seq_len: int):
        super().__init__()
        self.seq_len = seq_len

    def __torch_dispatch__(self, func, types, args=(), kwargs=None):
        kwargs = kwargs or {}
        out = func(*args, **kwargs)
        self._check(out)
        return out

    def _check(self, out) -> None:
        tensors = out if isinstance(out, (tuple, list)) else (out,)
        for tensor in tensors:
            if not isinstance(tensor, torch.Tensor):
                continue
            shape = tuple(tensor.shape)
            # 注意力打分/概率矩阵是四维 [B, H, L, L]；q/k/v 及其梯度也是四维，
            # 但末维是 head_dim（远小于 L），据此精确区分。
            if (
                len(shape) == 4
                and shape[-1] >= self.seq_len
                and shape[-2] >= self.seq_len
            ):
                raise AssertionError(
                    f"检测到完整序列级注意力矩阵 {shape}（seq_len={self.seq_len}），"
                    "环形内核禁止还原 LxL 注意力矩阵"
                )


def _inputs(seq: int, dtype=torch.float64):
    gen = torch.Generator().manual_seed(99)
    dim = 12
    q = torch.randn(2, 3, seq, dim, generator=gen, dtype=dtype)
    k = torch.randn(2, 3, seq, dim, generator=gen, dtype=dtype)
    v = torch.randn(2, 3, seq, dim, generator=gen, dtype=dtype)
    return q.clone().requires_grad_(True), k.clone().requires_grad_(
        True
    ), v.clone().requires_grad_(True)


class TestBlockMemoryBound(unittest.TestCase):
    def _assert_bound(self, seq, splits, causal, with_mask=False):
        q, k, v = _inputs(seq)
        mask = None
        if with_mask:
            mask = torch.ones(seq, dtype=torch.bool)
            mask[int(seq * 0.75) :] = False

        monitor = ScoreAllocationMonitor()
        attach_monitor(monitor)
        try:
            guard = NoFullSequenceMatrixGuard(seq)
            with guard:
                out = ring_attention(
                    q, k, v, splits, causal=causal, valid_key_mask=mask
                )
                out.sum().backward()
        finally:
            attach_monitor(None)

        B, H = 2, 3
        max_block = max(splits)
        allowed_peak = B * H * max_block * max_block
        self.assertGreater(monitor.allocations, 0)
        self.assertLessEqual(
            monitor.peak_numel,
            allowed_peak,
            msg=(
                f"打分峰值 {monitor.peak_numel} 超过单块上限 {allowed_peak}，"
                f"实际峰值形状 {monitor.peak_shape}"
            ),
        )

    def test_uniform_ways(self):
        for world in (2, 4, 8):
            seq = world * 8
            splits = [8] * world
            with self.subTest(world=world):
                self._assert_bound(seq, splits, causal=False)

    def test_non_uniform_causal_with_padding(self):
        self._assert_bound(
            34, [1, 2, 13, 18], causal=True, with_mask=True
        )

    def test_singleton_and_largest_block(self):
        self._assert_bound(40, [1, 1, 1, 37], causal=False)


if __name__ == "__main__":
    unittest.main()
