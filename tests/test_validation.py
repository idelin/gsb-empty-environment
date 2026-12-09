"""输入校验与边界约定。"""

from __future__ import annotations

import unittest

import torch

from ring_attention import ring_attention


class TestValidation(unittest.TestCase):
    def setUp(self):
        self.q = torch.randn(1, 1, 6, 4, dtype=torch.float64)
        self.k = torch.randn_like(self.q)
        self.v = torch.randn_like(self.q)

    def test_split_sum_mismatch(self):
        with self.assertRaises(ValueError):
            ring_attention(self.q, self.k, self.v, [3, 2])

    def test_zero_length_split_rejected(self):
        with self.assertRaises(ValueError):
            ring_attention(self.q, self.k, self.v, [3, 3, 0])

    def test_bad_dim(self):
        with self.assertRaises(ValueError):
            ring_attention(
                torch.zeros(6, 4, dtype=torch.float64),
                self.k,
                self.v,
                [3, 3],
            )

    def test_single_shard_supported(self):
        out = ring_attention(self.q, self.k, self.v, [6])
        self.assertEqual(tuple(out.shape), tuple(self.q.shape))
        self.assertTrue(torch.isfinite(out).all())

    def test_int_dtype_rejected(self):
        qi = torch.zeros(1, 1, 6, 4, dtype=torch.int64)
        with self.assertRaises((TypeError, RuntimeError)):
            ring_attention(qi, qi, qi, [3, 3])


if __name__ == "__main__":
    unittest.main()
