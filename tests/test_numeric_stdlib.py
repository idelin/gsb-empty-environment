"""Pure standard-library cross-check of the saturation math.

This test does not import torch, so it runs even on hosts without a Python
scientific stack.  It verifies that the ``softplus(-x)`` identity used for the
stable DPO loss matches ``-log(sigmoid(x))`` across the whole dynamic range,
including the extreme margins where a naive ``exp`` would overflow.
"""

from __future__ import annotations

import math
import unittest


def softplus(value: float) -> float:
    if value >= 0:
        return value + math.log1p(math.exp(-value))
    return math.log1p(math.exp(value))


def naive_neg_log_sigmoid(value: float) -> float:
    return -math.log(1.0 / (1.0 + math.exp(-value)))


class SaturationMathTest(unittest.TestCase):
    def test_softplus_matches_logsigmoid(self) -> None:
        for exponent in range(-12, 4):
            value = float(10**exponent)
            for signed in (value, -value):
                expected = naive_neg_log_sigmoid(signed)
                actual = softplus(-signed)
                self.assertTrue(math.isfinite(actual))
                self.assertLess(abs(actual - expected) / max(abs(expected), 1e-300), 1e-14)

    def test_extreme_range_stays_finite(self) -> None:
        for magnitude in (1e3, 1e6, 1e12, 1e30, 1e100):
            self.assertAlmostEqual(softplus(-magnitude), magnitude, places=0)
            # softplus(x) for large positive x behaves linearly, not as zero.
            self.assertAlmostEqual(softplus(magnitude), magnitude, places=0)
            self.assertAlmostEqual(softplus(-magnitude), magnitude, places=0)
            # The loss branch softplus(-x) vanishes when x is strongly positive.
            self.assertEqual(softplus(-magnitude) - magnitude, 0.0)


if __name__ == "__main__":
    unittest.main()
