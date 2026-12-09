"""直接用 RingExchange 驱动在线 softmax 内核的集成测试。"""

from __future__ import annotations

import unittest

import torch

from ring_attention import (
    RingExchange,
    dense_reference_attention,
    online_softmax_forward,
)
from ring_attention.masks import block_attention_mask, block_offsets


class TestKernelViaRing(unittest.TestCase):
    def test_forward_matches_dense_bidirectional(self):
        B, H, D = 2, 2, 8
        lengths = [1, 3, 4]
        offsets = block_offsets(lengths)
        seq = sum(lengths)
        gen = torch.Generator().manual_seed(123)
        q = torch.randn(B, H, seq, D, generator=gen, dtype=torch.float64)
        k = torch.randn_like(q)
        v = torch.randn_like(q)
        q_shards = list(torch.split(q, lengths, dim=-2))
        k_shards = list(torch.split(k, lengths, dim=-2))
        v_shards = list(torch.split(v, lengths, dim=-2))

        ring = RingExchange.from_shards(k_shards, v_shards, offsets)
        scale = D ** -0.5
        block_outputs = []
        for rank, q_block in enumerate(q_shards):
            kv_blocks = []
            for _step, parcel in ring.schedule_for_rank(rank):
                mask = block_attention_mask(
                    offsets[rank],
                    q_block.shape[-2],
                    parcel.global_start,
                    parcel.key.shape[-2],
                    batch_size=B,
                    causal=False,
                    valid_key_mask=None,
                    dtype=q.dtype,
                    device=q.device,
                )
                kv_blocks.append((parcel.key, parcel.value, mask))
            out_block, _lse = online_softmax_forward(
                q_block, kv_blocks, scale
            )
            block_outputs.append(out_block)

        ring_out = torch.cat(block_outputs, dim=-2)
        dense_out = dense_reference_attention(q, k, v, causal=False)
        self.assertLessEqual(
            (ring_out - dense_out).abs().max().item(), 1e-10
        )
        self.assertTrue(torch.isfinite(ring_out).all())


if __name__ == "__main__":
    unittest.main()
