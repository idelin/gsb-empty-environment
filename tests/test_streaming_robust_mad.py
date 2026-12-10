"""Tests for the dependency-free streaming weighted MAD module."""

from __future__ import annotations

import sys
import unittest
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from streaming_robust_mad import (  # noqa: E402
    NORMAL_MAD_CONSISTENCY_FACTOR,
    StreamingRobustMAD,
    merge_streams,
    robust_statistics,
    weighted_mad,
    weighted_median,
)
import robust_mad  # noqa: E402


class WeightedMedianMadTests(unittest.TestCase):
    def test_unweighted_odd_sample(self) -> None:
        stream = StreamingRobustMAD([1, 2, 3, 4, 5])

        self.assertEqual(stream.median, Fraction(3))
        self.assertEqual(stream.mad_raw, Fraction(1))
        self.assertEqual(stream.mad, Fraction(1))
        self.assertEqual(
            stream.normalized_mad,
            Fraction(1) * NORMAL_MAD_CONSISTENCY_FACTOR,
        )
        self.assertAlmostEqual(stream.normalized_mad_float(), 1.4826, places=12)

    def test_weighted_example_with_nonzero_mad(self) -> None:
        values = [0, 10, 20, 30]
        weights = [1, 2, 2, 1]
        stream = StreamingRobustMAD(values, weights)

        self.assertEqual(stream.median, 10)
        self.assertEqual(stream.mad_raw, 10)

    def test_upper_rule(self) -> None:
        stream = StreamingRobustMAD([1, 2, 3, 4], median_rule="upper")
        self.assertEqual(stream.median, 3)
        self.assertEqual(stream.mad_raw, 1)

    def test_functional_pair_and_scale_api(self) -> None:
        pairs = [(1, 1), (2, 1), (3, 1)]
        self.assertEqual(weighted_median(pairs), 2)
        self.assertEqual(weighted_mad(pairs), Fraction(1))
        self.assertEqual(weighted_mad(pairs, scale=2), Fraction(2))

        boundary_pairs = [(1, 1), (2, 2), (3, 1)]
        self.assertEqual(weighted_median(boundary_pairs), 2)
        self.assertEqual(weighted_mad(boundary_pairs), 0)

        self.assertIs(robust_mad.StreamingRobustMAD, StreamingRobustMAD)
        self.assertIs(robust_mad.mad, weighted_mad)
        self.assertIs(robust_mad.StreamingMAD, StreamingRobustMAD)

        estimate = robust_statistics([1, 2, 3], mad_scale=Fraction(3, 2))
        self.assertEqual(estimate.median, 2)
        self.assertEqual(estimate.mad_raw, 1)
        self.assertEqual(estimate.mad, Fraction(3, 2))

    def test_all_equal_constant_stream_has_zero_mad(self) -> None:
        constants = [
            0,
            7,
            -123456789,
            10**100,
            Fraction(1, 3),
            1.25,
        ]
        for constant in constants:
            with self.subTest(constant=constant):
                stream = StreamingRobustMAD(
                    [constant, constant, constant, constant],
                    [1, 2, 0, 3],
                )
                self.assertEqual(stream.median, constant)
                self.assertEqual(stream.mad_raw, 0)
                self.assertEqual(stream.mad, 0)

        single = StreamingRobustMAD().add(42, weight=3)
        self.assertEqual(single.median, 42)
        self.assertEqual(single.mad_raw, 0)


class EquivarianceTests(unittest.TestCase):
    DATASETS = [
        ([1, 2, 3, 4, 5], [1, 1, 1, 1, 1]),
        ([0, 10, 20, 30], [1, 2, 2, 1]),
        ([-5, 0, 7, 100, 250], [3, 1, 4, 1, 2]),
        ([100, -200, 300, -400], [2, 3, 1, 4]),
    ]

    def test_translation_is_exact_and_mad_invariant(self) -> None:
        shifts = [0, 1, -10**6, 10**9, 10**10, 10**100]
        for values, weights in self.DATASETS:
            base = StreamingRobustMAD(values, weights)
            base_median = base.median
            base_mad = base.mad_raw
            for shift in shifts:
                with self.subTest(values=values, shift=shift):
                    shifted = StreamingRobustMAD(
                        [value + shift for value in values],
                        weights,
                    )
                    self.assertEqual(shifted.median, base_median + shift)
                    self.assertEqual(shifted.mad_raw, base_mad)

    def test_positive_scale_is_first_order_homogeneous(self) -> None:
        scales = [2, 10**10, 10**100, Fraction(3, 2)]
        for values, weights in self.DATASETS:
            base = StreamingRobustMAD(values, weights)
            base_median = base.median
            base_mad = base.mad_raw
            for scale in scales:
                with self.subTest(values=values, scale=scale):
                    scaled = StreamingRobustMAD(
                        [value * scale for value in values],
                        weights,
                    )
                    self.assertEqual(scaled.median, base_median * scale)
                    self.assertEqual(scaled.mad_raw, base_mad * scale)

    def test_affine_huge_bias_and_scale(self) -> None:
        values = [1, 2, 3, 4, 5]
        weights = [1, 2, 1, 2, 1]
        shift = 10**9
        scale = 10**10

        base = StreamingRobustMAD(values, weights)
        transformed_values = [value * scale + shift for value in values]
        transformed = StreamingRobustMAD(transformed_values, weights)

        self.assertEqual(transformed.median, base.median * scale + shift)
        self.assertEqual(transformed.mad_raw, base.mad_raw * scale)

        for split in (2, 3):
            shards = [
                StreamingRobustMAD(transformed_values[:split], weights[:split]),
                StreamingRobustMAD(transformed_values[split:], weights[split:]),
            ]
            merged = merge_streams(shards)
            self.assertEqual(merged.median, transformed.median)
            self.assertEqual(merged.mad_raw, transformed.mad_raw)

    def test_float_production_magnitudes_remain_close(self) -> None:
        values = [0.1, 0.2, 0.3, 0.4, 0.5]
        shifted = StreamingRobustMAD([value + 1e9 for value in values])
        scaled = StreamingRobustMAD([value * 1e10 for value in values])

        self.assertAlmostEqual(shifted.median_float(), 1_000_000_000.3, delta=1e-6)
        self.assertAlmostEqual(shifted.mad_float(), 0.1, delta=1e-6)
        self.assertAlmostEqual(scaled.median_float(), 3_000_000_000.0, rel=1e-12)
        self.assertAlmostEqual(scaled.mad_float(), 1_000_000_000.0, rel=1e-12)


class IncrementalMergeTests(unittest.TestCase):
    VALUES = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3]
    WEIGHTS = [1, 2, 1, 3, 1, 1, 2, 1, 4, 1, 1, 2, 1, 1, 3, 1]

    def test_individual_add_and_batch_update_match_full(self) -> None:
        full = StreamingRobustMAD(self.VALUES, self.WEIGHTS)

        incremental = StreamingRobustMAD()
        for value, weight in zip(self.VALUES, self.WEIGHTS):
            incremental.add(value, weight)

        batched = StreamingRobustMAD()
        for start in range(0, len(self.VALUES), 3):
            end = min(start + 3, len(self.VALUES))
            batched.update(self.VALUES[start:end], self.WEIGHTS[start:end])

        for stream in (incremental, batched):
            self.assertEqual(stream.count, len(self.VALUES))
            self.assertEqual(stream.median, full.median)
            self.assertEqual(stream.mad_raw, full.mad_raw)
            self.assertEqual(stream.groups, full.groups)

    def test_arbitrary_shard_partitions_merge_exactly(self) -> None:
        full = StreamingRobustMAD(self.VALUES, self.WEIGHTS)
        endpoints_list = [
            [0, len(self.VALUES)],
            [0, 1, len(self.VALUES)],
            [0, 0, 5, 11, 16],
            [0, 3, 7, 12, 16],
            [0, 15, 16],
        ]

        for endpoints in endpoints_list:
            shards: list[StreamingRobustMAD] = []
            for start, end in zip(endpoints, endpoints[1:]):
                shards.append(
                    StreamingRobustMAD(
                        self.VALUES[start:end],
                        self.WEIGHTS[start:end],
                    )
                )

            merged = merge_streams(shards)
            self.assertEqual(merged.median, full.median, endpoints)
            self.assertEqual(merged.mad_raw, full.mad_raw, endpoints)
            self.assertEqual(merged.groups, full.groups, endpoints)

            accumulator = shards[0] if shards else StreamingRobustMAD()
            for shard in shards[1:]:
                accumulator.merge_inplace(shard)
            self.assertEqual(accumulator.median, full.median)
            self.assertEqual(accumulator.mad_raw, full.mad_raw)

    def test_merge_order_is_irrelevant(self) -> None:
        chunks = [(0, 4), (4, 9), (9, 13), (13, 16)]
        shards = [
            StreamingRobustMAD(
                self.VALUES[start:end],
                self.WEIGHTS[start:end],
            )
            for start, end in chunks
        ]
        full = StreamingRobustMAD(self.VALUES, self.WEIGHTS)

        import itertools

        for order in itertools.permutations(range(len(shards))):
            merged = merge_streams([shards[index] for index in order])
            self.assertEqual(merged.median, full.median)
            self.assertEqual(merged.mad_raw, full.mad_raw)

    def test_merge_returns_new_stream_and_supports_operators(self) -> None:
        left = StreamingRobustMAD([1, 2], [1, 1])
        right = StreamingRobustMAD([3, 4], [1, 1])

        combined = left.merge(right)
        self.assertIsNot(combined, left)
        self.assertEqual(left.count, 2)
        self.assertEqual(right.count, 2)
        self.assertEqual(combined.count, 4)
        self.assertEqual(combined.median, 2)
        self.assertEqual(combined.mad_raw, 1)

        operator_combined = left | right
        self.assertEqual(operator_combined.groups, combined.groups)

        left |= right
        self.assertEqual(left.count, 4)
        self.assertEqual(left.median, combined.median)

    def test_serialized_shards_merge_without_loss(self) -> None:
        shards = [
            StreamingRobustMAD(self.VALUES[:8], self.WEIGHTS[:8]),
            StreamingRobustMAD(self.VALUES[8:], self.WEIGHTS[8:]),
        ]
        encoded = [shard.to_json() for shard in shards]
        restored = [StreamingRobustMAD.from_json(text) for text in encoded]
        merged = merge_streams(restored)
        full = StreamingRobustMAD(self.VALUES, self.WEIGHTS)

        self.assertEqual(merged.to_state()["groups"], full.to_state()["groups"])
        self.assertEqual(merged.median, full.median)
        self.assertEqual(merged.mad_raw, full.mad_raw)


class ValidationTests(unittest.TestCase):
    def test_empty_stream_has_clear_error(self) -> None:
        with self.assertRaises(ValueError):
            StreamingRobustMAD().median
        with self.assertRaises(ValueError):
            StreamingRobustMAD().mad

    def test_zero_total_weight_is_invalid(self) -> None:
        stream = StreamingRobustMAD([1, 2], [0, 0])
        with self.assertRaises(ValueError):
            stream.calculate()

    def test_negative_weight_rejected(self) -> None:
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1], [-1])

    def test_non_finite_values_rejected(self) -> None:
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1.0, float("nan")])
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1.0, float("inf")])

    def test_length_mismatch_rejected(self) -> None:
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1, 2], [1])

    def test_bad_rule_and_scale_rejected(self) -> None:
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1], median_rule="magic")
        with self.assertRaises(ValueError):
            StreamingRobustMAD([1], mad_scale=-0.1)
        with self.assertRaises(ValueError):
            weighted_median([1], rule="magic")
        with self.assertRaises(ValueError):
            weighted_mad([1], rule="magic")


if __name__ == "__main__":
    unittest.main(verbosity=2)
