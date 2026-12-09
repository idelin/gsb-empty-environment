import math
import random
import unittest

from streaming_second_order import (
    CorrelationMatrix,
    DimensionMismatchError,
    InsufficientStatisticsError,
    InvalidObservationError,
    WeightedCovarianceAccumulator,
    symmetric_eigenvalues,
)


def close_matrix(testcase, actual, expected, *, rel_tol=1e-10, abs_tol=1e-12):
    testcase.assertEqual(len(actual), len(expected))
    for i, row in enumerate(actual):
        testcase.assertEqual(len(row), len(expected[i]))
        for j, value in enumerate(row):
            reference = expected[i][j]
            scale = max(1.0, abs(reference), abs(value))
            testcase.assertLessEqual(
                abs(value - reference),
                max(abs_tol, rel_tol * scale),
                f"matrix[{i}][{j}]={value!r} expected {reference!r}",
            )


def make_correlated_rows(rng, n, dimension, scales, shift=None):
    latent = [rng.gauss(0.0, 1.0) for _ in range(n)]
    rows = []
    for sample in range(n):
        common = latent[sample]
        row = []
        for column in range(dimension):
            independent = rng.gauss(0.0, 1.0)
            value = scales[column] * (0.75 * common + 0.25 * independent)
            if shift is not None:
                value += shift[column]
            row.append(value)
        rows.append(row)
    return rows


def weighted_reference(rows, weights):
    dimension = len(rows[0])
    weight_sum = math.fsum(weights)
    mean = [
        math.fsum(weight * row[column] for row, weight in zip(rows, weights)) / weight_sum
        for column in range(dimension)
    ]
    centered = [
        [
            math.fsum(
                weight
                * (row[i] - mean[i])
                * (row[j] - mean[j])
                for row, weight in zip(rows, weights)
            )
            for j in range(dimension)
        ]
        for i in range(dimension)
    ]
    weight_square_sum = math.fsum(weight * weight for weight in weights)
    factor = weight_sum / (weight_sum * weight_sum - weight_square_sum)
    covariance = [[factor * centered[i][j] for j in range(dimension)] for i in range(dimension)]
    correlation = [[0.0] * dimension for _ in range(dimension)]
    for i in range(dimension):
        for j in range(dimension):
            denominator = math.sqrt(covariance[i][i] * covariance[j][j])
            correlation[i][j] = 1.0 if i == j else covariance[i][j] / denominator
    return mean, covariance, correlation


class StreamingSecondOrderTests(unittest.TestCase):
    def test_matches_two_pass_weighted_reference(self):
        rng = random.Random(1729)
        rows = make_correlated_rows(rng, 800, 6, [1.0, 0.3, 4.0, 0.07, 12.0, 0.5])
        weights = [0.2 + rng.random() * 2.5 for _ in rows]

        accumulator = WeightedCovarianceAccumulator(6)
        accumulator.update(rows, weights)
        mean, expected_cov, expected_corr = weighted_reference(rows, weights)

        actual_mean = accumulator.mean_vector()
        self.assertEqual(len(actual_mean), len(mean))
        for actual_value, expected_value in zip(actual_mean, mean):
            self.assertAlmostEqual(actual_value, expected_value, delta=2e-12 * max(1.0, abs(expected_value)))
        close_matrix(self, accumulator.covariance_matrix(), expected_cov, rel_tol=2e-11)
        close_matrix(self, accumulator.correlation_matrix(), expected_corr, rel_tol=2e-11, abs_tol=1e-12)

    def test_unit_weights_use_unbiased_sample_covariance(self):
        rows = [[0.0, 0.0], [1.0, 1.0], [2.0, 0.0]]
        accumulator = WeightedCovarianceAccumulator(2).update(rows)
        covariance = accumulator.covariance_matrix()
        self.assertAlmostEqual(covariance[0][0], 1.0, places=12)
        self.assertAlmostEqual(covariance[1][1], 1.0, places=12)
        self.assertAlmostEqual(covariance[0][1], 1.0, places=12)

        population = accumulator.covariance_matrix(correction="population")
        self.assertAlmostEqual(population[0][0], 2.0 / 3.0, places=12)
        self.assertAlmostEqual(population[0][1], 2.0 / 3.0, places=12)

    def test_exact_integer_translation_at_ten_billion_is_bitwise_invariant(self):
        rng = random.Random(424242)
        scales = [1.0, 0.5, 2.0, 0.25, 3.0]
        dimension = len(scales)
        base = []
        for _ in range(1200):
            common = rng.randint(-80, 80)
            base.append([
                scales[column] * (common + rng.randint(-8, 8))
                for column in range(dimension)
            ])
        shifts = [10**10, -(10**10), 7 * 10**9, -(3 * 10**10), 10**8]
        shifted = [[value + shift for value, shift in zip(row, shifts)] for row in base]

        base_acc = WeightedCovarianceAccumulator(len(scales)).update(base)
        shifted_acc = WeightedCovarianceAccumulator(len(scales)).update(shifted)

        self.assertEqual(
            shifted_acc.covariance_matrix(psd_guard=False),
            base_acc.covariance_matrix(psd_guard=False),
        )
        self.assertEqual(
            shifted_acc.correlation_matrix(psd_guard=False),
            base_acc.correlation_matrix(psd_guard=False),
        )

    def test_continuous_extreme_translation_is_stable(self):
        rng = random.Random(424243)
        scales = [1.0, 0.5, 2.0, 0.25, 3.0]
        base = make_correlated_rows(rng, 1200, len(scales), scales)
        shifts = [1.0e10, -1.0e10, 7.0e9, -3.0e10, 1.0e8]
        shifted = [[value + shift for value, shift in zip(row, shifts)] for row in base]

        base_acc = WeightedCovarianceAccumulator(len(scales)).update(base)
        shifted_acc = WeightedCovarianceAccumulator(len(scales)).update(shifted)

        close_matrix(
            self,
            shifted_acc.covariance_matrix(psd_guard=False),
            base_acc.covariance_matrix(psd_guard=False),
            rel_tol=1.0e-6,
            abs_tol=1.0e-7,
        )
        close_matrix(
            self,
            shifted_acc.correlation_matrix(psd_guard=False),
            base_acc.correlation_matrix(psd_guard=False),
            rel_tol=1.0e-7,
            abs_tol=1.0e-7,
        )

    def test_extreme_positive_scaling_has_bilinear_covariance_and_invariant_correlation(self):
        rng = random.Random(98765)
        scales = [1.0e-5, 1.0e-2, 1.0, 1.0e3, 1.0e5]
        base = make_correlated_rows(rng, 1000, len(scales), [1.0] * len(scales))
        scaled = [[value * scale for value, scale in zip(row, scales)] for row in base]

        base_acc = WeightedCovarianceAccumulator(len(scales)).update(base)
        scaled_acc = WeightedCovarianceAccumulator(len(scales)).update(scaled)
        base_cov = base_acc.covariance_matrix(psd_guard=False)
        scaled_cov = scaled_acc.covariance_matrix(psd_guard=False)

        for i in range(len(scales)):
            for j in range(len(scales)):
                expected = scales[i] * scales[j] * base_cov[i][j]
                self.assertAlmostEqual(
                    scaled_cov[i][j],
                    expected,
                    delta=max(1e-12 * max(1.0, abs(expected)), 1e-300),
                    msg=f"scaling cov[{i}][{j}]",
                )

        close_matrix(
            self,
            scaled_acc.correlation_matrix(psd_guard=False),
            base_acc.correlation_matrix(psd_guard=False),
            rel_tol=1e-11,
            abs_tol=1e-12,
        )

    def test_permutation_and_tree_merge_match_single_pass(self):
        rng = random.Random(20261210)
        dimension = 8
        scales = [1.0e-4, 1.0e-1, 1.0, 1.0e2, 1.0e4, 0.3, 7.0, 50.0]
        shifts = [1.0e10, -2.0e10, 3.0e9, 0.0, -1.0e10, 5.0e8, 1.0e9, -7.0e9]
        rows = make_correlated_rows(rng, 2400, dimension, scales, shifts)
        weights = [0.5 + rng.random() * 3.0 for _ in rows]

        full = WeightedCovarianceAccumulator(dimension).update(rows, weights)
        full_cov = full.covariance_matrix()
        full_corr = full.correlation_matrix()

        paired_samples = list(zip(rows, weights))
        rng.shuffle(paired_samples)
        permuted_rows = [sample_row for sample_row, _ in paired_samples]
        permuted_weights = [sample_weight for _, sample_weight in paired_samples]
        shuffled = WeightedCovarianceAccumulator(dimension).update(
            permuted_rows, permuted_weights
        )
        close_matrix(self, shuffled.covariance_matrix(), full_cov, rel_tol=1e-10, abs_tol=1e-12)
        close_matrix(self, shuffled.correlation_matrix(), full_corr, rel_tol=1e-11, abs_tol=1e-12)

        block_size = 137
        blocks = []
        block_weights = []
        for start in range(0, len(rows), block_size):
            block_rows = rows[start : start + block_size]
            block_w = weights[start : start + block_size]
            blocks.append(WeightedCovarianceAccumulator.from_rows(dimension, block_rows, block_w))
            block_weights.append(block_w)

        sequential_tree = WeightedCovarianceAccumulator(dimension)
        sequential_tree.merge_many(blocks)
        close_matrix(
            self,
            sequential_tree.covariance_matrix(),
            full_cov,
            rel_tol=1e-11,
            abs_tol=1e-12,
        )
        close_matrix(
            self,
            sequential_tree.correlation_matrix(),
            full_corr,
            rel_tol=1e-12,
            abs_tol=1e-12,
        )

        def balanced_merge(items):
            while len(items) > 1:
                next_items = []
                for index in range(0, len(items), 2):
                    if index + 1 < len(items):
                        merged = items[index].copy().merge(items[index + 1])
                        next_items.append(merged)
                    else:
                        next_items.append(items[index])
                items = next_items
            return items[0]

        balanced = balanced_merge([block.copy() for block in blocks])
        close_matrix(self, balanced.covariance_matrix(), full_cov, rel_tol=1e-11, abs_tol=1e-12)
        close_matrix(self, balanced.correlation_matrix(), full_corr, rel_tol=1e-12, abs_tol=1e-12)

        chunked = WeightedCovarianceAccumulator(dimension)
        for start in range(0, len(rows), 256):
            chunked.update(rows[start : start + 256], weights[start : start + 256])
        close_matrix(self, chunked.covariance_matrix(), full_cov, rel_tol=1e-12, abs_tol=1e-12)

    def test_matrices_are_symmetric_bounded_and_psd(self):
        rng = random.Random(31337)
        dimension = 16
        rows = make_correlated_rows(
            rng,
            1500,
            dimension,
            [10.0 ** (index - 8) for index in range(dimension)],
            [1.0e10 if index % 2 == 0 else -1.0e10 for index in range(dimension)],
        )
        accumulator = WeightedCovarianceAccumulator(dimension).update(rows)
        covariance = accumulator.covariance_matrix()
        correlation = accumulator.correlation_matrix()

        for i in range(dimension):
            for j in range(dimension):
                self.assertEqual(covariance[i][j], covariance[j][i])
                self.assertEqual(correlation[i][j], correlation[j][i])
                if i != j:
                    self.assertGreaterEqual(correlation[i][j], -1.0)
                    self.assertLessEqual(correlation[i][j], 1.0)
            self.assertEqual(correlation[i][i], 1.0)

        cov_min = min(symmetric_eigenvalues(covariance))
        corr_min = min(symmetric_eigenvalues(correlation))
        self.assertGreaterEqual(cov_min, -1.0e-12, f"covariance min eigenvalue {cov_min}")
        self.assertGreaterEqual(corr_min, -1.0e-12, f"correlation min eigenvalue {corr_min}")

    def test_constant_column_has_explicit_marker_and_safe_matrix(self):
        rows = [
            [5.0e10, 1.0, 2.0],
            [5.0e10, 2.0, 4.0],
            [5.0e10, 3.0, 6.0],
            [5.0e10, 4.0, 8.0],
        ]
        accumulator = WeightedCovarianceAccumulator(3).update(rows)
        covariance = accumulator.covariance_matrix()
        correlation = accumulator.correlation_matrix()

        self.assertEqual(covariance[0][0], 0.0)
        self.assertEqual(correlation[0][0], 1.0)
        self.assertIsInstance(correlation, CorrelationMatrix)
        self.assertEqual(correlation.zero_variance_columns, (0,))
        self.assertTrue(correlation.zero_variance_mask[0])
        self.assertEqual(correlation[0][1], 0.0)
        self.assertEqual(correlation[1][0], 0.0)
        self.assertAlmostEqual(correlation[1][2], 1.0, places=12)

        masked = accumulator.correlation_matrix(constant_fill=None)
        self.assertIsNone(masked[0][1])
        self.assertIsNone(masked[1][0])
        self.assertEqual(masked[0][0], 1.0)

        with self.assertRaises(InsufficientStatisticsError):
            WeightedCovarianceAccumulator(2).add([1.0, 2.0]).covariance_matrix()

    def test_invalid_inputs_are_rejected_without_polluting_state(self):
        accumulator = WeightedCovarianceAccumulator(3)
        accumulator.add([1.0, 2.0, 3.0], 2.0)
        before = accumulator.copy()
        before_state = before.to_dict()

        bad_cases = [
            ([1.0, 2.0], None),
            ([1.0, 2.0, float("nan")], None),
            ([1.0, 2.0, float("inf")], None),
            ([1.0, 2.0, 3.0], 0.0),
            ([1.0, 2.0, 3.0], -1.0),
            ([1.0, 2.0, 3.0], float("nan")),
            ("not-a-vector", None),
        ]
        for observation, weight in bad_cases:
            with self.subTest(observation=observation, weight=weight):
                with self.assertRaises((InvalidObservationError, DimensionMismatchError, ValueError)):
                    accumulator.add(observation, 1.0 if weight is None else weight)

        self.assertEqual(accumulator.observation_count, 1)
        self.assertEqual(accumulator.total_weight, 2.0)
        self.assertEqual(accumulator.to_dict(), before_state)

        with self.assertRaises(DimensionMismatchError):
            accumulator.update([[1.0, 2.0, 3.0], [1.0, 2.0]])
        with self.assertRaises(InvalidObservationError):
            accumulator.update([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], weights=[1.0, 0.0])
        with self.assertRaises(InvalidObservationError):
            accumulator.update(
                [[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]],
                weights=[1.0, 1.0, 2.0],
            )

        self.assertEqual(accumulator.observation_count, 1)
        self.assertEqual(accumulator.total_weight, 2.0)
        self.assertEqual(accumulator.to_dict(), before_state)

        other_dimension = WeightedCovarianceAccumulator(2)
        with self.assertRaises(DimensionMismatchError):
            accumulator.merge(other_dimension)
        self.assertEqual(accumulator.observation_count, 1)

        with self.assertRaises(ValueError):
            WeightedCovarianceAccumulator(0)
        with self.assertRaises(ValueError):
            WeightedCovarianceAccumulator(3, correction="unknown")

    def test_serialization_round_trip(self):
        rows = [[1.0, 2.0], [3.0, 4.0], [5.0, 6.0]]
        accumulator = WeightedCovarianceAccumulator(2).update(rows, [1.0, 2.0, 3.0])
        restored = WeightedCovarianceAccumulator.from_json(accumulator.to_json())
        close_matrix(
            self,
            restored.covariance_matrix(),
            accumulator.covariance_matrix(),
            rel_tol=0.0,
            abs_tol=0.0,
        )
        self.assertEqual(restored.mean_vector(), accumulator.mean_vector())

    def test_high_dimension_many_blocks_remain_consistent(self):
        rng = random.Random(777)
        dimension = 32
        rows = [
            [rng.gauss(0.0, 10.0 ** rng.choice([-6, -3, 0, 3, 6])) for _ in range(dimension)]
            for _ in range(900)
        ]
        full = WeightedCovarianceAccumulator(dimension).update(rows)
        blocks = [
            WeightedCovarianceAccumulator.from_rows(dimension, rows[start : start + 47])
            for start in range(0, len(rows), 47)
        ]
        merged = WeightedCovarianceAccumulator.merge_all(blocks)
        close_matrix(
            self,
            merged.covariance_matrix(psd_guard=False),
            full.covariance_matrix(psd_guard=False),
            rel_tol=1e-10,
            abs_tol=1e-12,
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
