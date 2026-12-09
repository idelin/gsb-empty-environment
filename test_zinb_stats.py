import math
import random
import unittest

import zinb_stats as zs


def direct_nb_logpmf(y, lam, alpha):
    if alpha == 0.0:
        if y == 0:
            return -lam
        return -lam + y * math.log(lam) - math.lgamma(y + 1)
    r = 1.0 / alpha
    return (
        math.lgamma(y + r)
        - math.lgamma(r)
        - math.lgamma(y + 1)
        + r * math.log(r / (r + lam))
        + y * math.log(lam / (r + lam))
    )


def direct_zinb_logpmf(y, lam, alpha, pi):
    nb = direct_nb_logpmf(y, lam, alpha)
    if y:
        return math.log1p(-pi) + nb
    q = math.exp(nb)
    return math.log(pi + (1.0 - pi) * q)


class ReferenceTests(unittest.TestCase):
    def test_mean_vs_direct_formula(self):
        records = [
            (0, 1.0, 0.4),
            (1, 0.7, 2.0),
            (7, 1.2, 3.5),
            (20, 0.1, 100.0),
        ]
        alpha = 0.25
        pi = 0.3
        acc = zs.ZINBAccumulator(pi, alpha)
        acc.update([r[0] for r in records], [r[1] for r in records], [r[2] for r in records])
        ref = sum(direct_zinb_logpmf(y, t * m, alpha, pi) for y, t, m in records)
        self.assertAlmostEqual(acc.total_log_likelihood, ref, delta=1e-12 * max(1.0, abs(ref)))

    def test_extreme_dispersion_is_finite(self):
        for alpha in (0.0, 1e-14, 1e-8, 1.0, 1e6, 1e14):
            value = zs.zinb_log_likelihood(
                [0, 1, 1000, 10_000_000],
                [2.0, 0.01, 1e20, 1.0],
                [0.5, 50.0, 1e-20, 10_000_000.0],
                zero_inflation=0.95,
                dispersion=alpha,
            )
            self.assertTrue(math.isfinite(value), (alpha, value))

    def test_large_dispersion_high_precision_anchor(self):
        value = zs.zinb_log_likelihood([10_000_000], 1.0, 20.0, 0.0, 1e6)
        self.assertAlmostEqual(value, -30.433606312355032, delta=1e-12)
        value = zs.zinb_log_likelihood([10_000_000], 1.0, 1e6, 0.0, 1e12)
        self.assertAlmostEqual(value, -43.74911676692162, delta=1e-12)

    def test_zero_inflation_boundaries(self):
        for pi in (0.0, 1e-15, 1.0 - 1e-15, 1.0):
            value = zs.zinb_log_likelihood([0, 0, 0], 1.0, 1.0, pi, 0.0)
            self.assertTrue(math.isfinite(value), (pi, value))
        value = zs.zinb_log_likelihood([0], 1.0, 1.0, 1.0, 1e-12)
        self.assertEqual(value, 0.0)

    def test_deviance_nonnegative_and_saturated_zero(self):
        for alpha in (0.0, 1e-14, 1e-6, 1.0, 1e12):
            for pi in (0.0, 0.5, 0.999999):
                value = zs.zinb_residual_deviance([4], 1.0, 4.0, pi, alpha)
                self.assertEqual(value, 0.0)
                value = zs.zinb_residual_deviance([0, 2, 9], [1.0, 2.0, 0.3], [0.2, 1.0, 4.0], pi, alpha)
                self.assertGreaterEqual(value, 0.0)


class ShardTests(unittest.TestCase):
    def setUp(self):
        random.seed(17)
        self.counts = [random.randrange(0, 30) for _ in range(300)]
        self.exp = [10 ** random.uniform(-2, 2) for _ in range(300)]
        self.mu = [10 ** random.uniform(-2, 2) for _ in range(300)]

    def test_partition_and_permutation(self):
        full = zs.accumulate(self.counts, self.exp, self.mu, 0.4, 0.2)
        cutoff = 137
        left = zs.accumulate(self.counts[:cutoff], self.exp[:cutoff], self.mu[:cutoff], 0.4, 0.2)
        right = zs.accumulate(self.counts[cutoff:], self.exp[cutoff:], self.mu[cutoff:], 0.4, 0.2)
        merged = left + right
        self.assertAlmostEqual(
            merged.total_log_likelihood,
            full.total_log_likelihood,
            delta=1e-12 * max(1.0, abs(full.total_log_likelihood)),
        )
        self.assertAlmostEqual(
            merged.residual_deviance,
            full.residual_deviance,
            delta=1e-12 * max(1.0, abs(full.residual_deviance)),
        )

        order = list(range(len(self.counts)))
        random.shuffle(order)
        shuffled = zs.accumulate(
            [self.counts[i] for i in order],
            [self.exp[i] for i in order],
            [self.mu[i] for i in order],
            0.4,
            0.2,
        )
        self.assertAlmostEqual(
            shuffled.total_log_likelihood,
            full.total_log_likelihood,
            delta=1e-12 * max(1.0, abs(full.total_log_likelihood)),
        )

    def test_tree_merge(self):
        shards = []
        for start, stop in ((0, 50), (50, 120), (120, 210), (210, 300)):
            shards.append(
                zs.accumulate(
                    self.counts[start:stop],
                    self.exp[start:stop],
                    self.mu[start:stop],
                    0.4,
                    0.2,
                )
            )
        tree = (shards[0] + shards[1]) + (shards[2] + shards[3])
        chain = shards[0].copy()
        for shard in shards[1:]:
            chain.merge(shard)
        self.assertAlmostEqual(
            tree.total_log_likelihood,
            chain.total_log_likelihood,
            delta=1e-12 * max(1.0, abs(chain.total_log_likelihood)),
        )
        self.assertAlmostEqual(
            tree.residual_deviance,
            chain.residual_deviance,
            delta=1e-12 * max(1.0, abs(chain.residual_deviance)),
        )


class ValidationTests(unittest.TestCase):
    def test_invalid_inputs(self):
        with self.assertRaises(ValueError):
            zs.accumulate([-1], 1.0, 1.0)
        with self.assertRaises(ValueError):
            zs.accumulate([1], 0.0, 1.0)
        with self.assertRaises(ValueError):
            zs.accumulate([1], -2.0, 1.0)
        with self.assertRaises(ValueError):
            zs.accumulate([1], 1.0, 0.0)
        with self.assertRaises(ValueError):
            zs.ZINBAccumulator(-0.1, 0.0)
        with self.assertRaises(ValueError):
            zs.ZINBAccumulator(1.1, 0.0)
        with self.assertRaises(ValueError):
            zs.ZINBAccumulator(0.0, -1.0)
        with self.assertRaises((TypeError, ValueError)):
            zs.accumulate([1.5], 1.0, 1.0)
        with self.assertRaises(ValueError):
            zs.accumulate([1], math.inf, 1.0)


if __name__ == "__main__":
    unittest.main()
