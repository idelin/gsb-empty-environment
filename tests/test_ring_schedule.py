"""RingExchange 调度语义：相遇组合恰好覆盖 P*P，且分片回环后梯度齐全。"""

from __future__ import annotations

import unittest

import torch

from ring_attention import RingExchange


class TestRingExchange(unittest.TestCase):
    def test_schedule_covers_all_pairs(self):
        world = 5
        lengths = [2, 3, 1, 4, 2]
        offsets = [0]
        for length in lengths:
            offsets.append(offsets[-1] + length)
        k_shards = [torch.zeros(1, 1, length, 2) for length in lengths]
        v_shards = [torch.zeros(1, 1, length, 2) for length in lengths]
        ring = RingExchange.from_shards(
            k_shards, v_shards, offsets, with_grad=True
        )

        seen = set()
        for rank in range(world):
            owners = [parcel.owner for _, parcel in ring.schedule_for_rank(rank)]
            self.assertEqual(sorted(owners), list(range(world)))
            for owner in owners:
                seen.add((rank, owner))
        self.assertEqual(len(seen), world * world)

    def test_parcel_rotation_returns_home(self):
        lengths = [3, 2, 4]
        offsets = [0, 3, 5, 9]
        k_shards = [torch.randn(1, 1, length, 2) for length in lengths]
        v_shards = [torch.randn(1, 1, length, 2) for length in lengths]
        ring = RingExchange.from_shards(
            k_shards, v_shards, offsets, with_grad=True
        )
        # 初始时刻 rank i 持有 owner i。
        for rank in range(3):
            self.assertEqual(ring.parcel_at(rank).owner, rank)

        for _ in range(3):
            ring.advance()
        # 推进整轮后每个分片回到归属 rank。
        for rank in range(3):
            self.assertEqual(ring.parcel_at(rank).owner, rank)

    def test_gradient_accumulators(self):
        lengths = [2, 2]
        offsets = [0, 2, 4]
        k_shards = [torch.randn(1, 1, 2, 2) for _ in lengths]
        v_shards = [torch.randn(1, 1, 2, 2) for _ in lengths]
        ring = RingExchange.from_shards(
            k_shards, v_shards, offsets, with_grad=True
        )
        for rank in range(2):
            for step, parcel in ring.schedule_for_rank(rank):
                parcel.accumulate(
                    torch.ones_like(parcel.key),
                    torch.full_like(parcel.value, float(step + 1)),
                )
        for owner in range(2):
            dk, dv = ring.owned_gradients(owner)
            self.assertEqual(dk.shape, k_shards[owner].shape)
            # 每个 owner 的分片被两个 rank 各累加一次。
            self.assertAlmostEqual(dk.sum().item(), float(dk.numel() * 2))
            self.assertTrue(torch.isfinite(dk).all())
            self.assertTrue(torch.isfinite(dv).all())


if __name__ == "__main__":
    unittest.main()
