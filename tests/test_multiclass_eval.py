import json
import math
import os
import random
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

import multiclass_eval as me
from multiclass_eval import (
    EvalError,
    ExactSum,
    StreamingMulticlassEvaluator,
    bin_index,
    evaluate,
    expected_calibration_error,
    sample_features,
    stable_cross_entropy,
)


def make_dataset(seed, n, num_classes, adversarial=True):
    """Deterministic dataset with wide weights and extreme predictions."""
    rng = random.Random(seed)
    rows = []
    for _ in range(n):
        mode = rng.random()
        if adversarial and mode < 0.18:
            probs = [0.0] * num_classes
            probs[rng.randrange(num_classes)] = 1.0
        elif adversarial and mode < 0.34:
            probs = [math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-40, 6))
                     for _ in range(num_classes)]
        else:
            probs = [rng.random() ** 2 + 1e-9 for _ in range(num_classes)]
        label = rng.randrange(num_classes)
        weight_mode = rng.random()
        if adversarial and weight_mode < 0.25:
            weight = math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-80, 45))
        elif adversarial and weight_mode < 0.35:
            weight = 0.0 if rng.random() < 0.5 else math.ldexp(
                rng.uniform(0.5, 1.5), rng.randint(-300, -210))
        else:
            weight = 0.5 + rng.random() * 5.0
        rows.append((probs, label, weight))
    return rows


def make_regular_dataset(seed, n, num_classes):
    rng = random.Random(seed)
    rows = []
    for _ in range(n):
        probs = [rng.random() ** 2 + 1e-6 for _ in range(num_classes)]
        label = rng.randrange(num_classes)
        weight = math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-12, 12))
        rows.append((probs, label, weight))
    return rows


def run_nested(rows, num_classes, num_bins):
    ev = StreamingMulticlassEvaluator(num_classes, num_bins)
    ev.update_batch([row[0] for row in rows], [row[1] for row in rows],
                    [row[2] for row in rows])
    return ev


def run_shards(rows, num_classes, num_bins, cuts):
    ev = StreamingMulticlassEvaluator(num_classes, num_bins)
    bounds = [0] + list(cuts) + [len(rows)]
    for start, end in zip(bounds[:-1], bounds[1:]):
        shard = run_nested(rows[start:end], num_classes, num_bins)
        ev.merge(shard)
    return ev


def assert_same_result(testcase, first, second):
    testcase.assertEqual(first.num_samples, second.num_samples)
    testcase.assertEqual(first.num_classes, second.num_classes)
    testcase.assertEqual(first.num_bins, second.num_bins)
    for name in ("cross_entropy", "ece", "accuracy", "total_weight",
                 "infinite_ce_samples", "infinite_ce_weight"):
        left = getattr(first, name)
        right = getattr(second, name)
        if isinstance(left, float) and math.isnan(left):
            testcase.assertTrue(math.isnan(right), name)
        else:
            testcase.assertEqual(left, right, name)
    testcase.assertEqual(len(first.bins), len(second.bins))
    for left_bin, right_bin in zip(first.bins, second.bins):
        for field_name in ("index", "lower_edge", "upper_edge", "sample_count",
                           "correct_count", "weight", "weight_fraction",
                           "accuracy", "confidence", "gap", "ece_contribution"):
            left = getattr(left_bin, field_name)
            right = getattr(right_bin, field_name)
            if isinstance(left, float) and math.isnan(left):
                testcase.assertTrue(math.isnan(right), f"bin {left_bin.index} {field_name}")
            else:
                testcase.assertEqual(left, right, f"bin {left_bin.index} {field_name}")


class TestExactSum(unittest.TestCase):
    def test_matches_fsum_and_partition_invariant(self):
        rng = random.Random(1234)
        for trial in range(40):
            leaves = []
            for _ in range(500):
                kind = rng.random()
                if kind < 0.3:
                    leaves.append(math.ldexp(rng.uniform(0.5, 1.5),
                                             rng.randint(-1070, 1020)))
                elif kind < 0.5:
                    leaves.append(rng.choice((-1.0, 1.0)) *
                                  10.0 ** rng.uniform(-12, 12))
                else:
                    leaves.append(rng.uniform(-1000.0, 1000.0))
            whole = ExactSum(leaves)
            oracle = math.fsum(leaves)
            self.assertTrue(math.isclose(whole.as_float(), oracle,
                                         rel_tol=1e-15, abs_tol=1e-15))
            split = ExactSum(leaves[:250]).merge(ExactSum(leaves[250:]))
            self.assertEqual(split.to_state(), whole.to_state())

    def test_wide_range_small_leaf_kept_exactly(self):
        small = math.ldexp(1.0, -40)
        summator = ExactSum([1e12, small, -1e12])
        self.assertEqual(summator.numerator, 1)
        self.assertEqual(summator.exponent, 40)
        self.assertEqual(summator.as_float(), small)

        tiny = 1e-12
        tiny_num, tiny_den = tiny.as_integer_ratio()
        summator = ExactSum([1e12, tiny, -1e12])
        self.assertEqual(summator.numerator, tiny_num)
        self.assertEqual(summator.exponent, tiny_den.bit_length() - 1)
        self.assertEqual(summator.as_float(), tiny)

    def test_infinity_flags_merge(self):
        left = ExactSum([1.0, math.inf])
        right = ExactSum([2.0, -math.inf])
        merged = left.merge(right)
        self.assertTrue(merged.has_positive_infinity)
        self.assertTrue(merged.has_negative_infinity)
        self.assertTrue(math.isnan(merged.as_float()))

    def test_state_roundtrip(self):
        summator = ExactSum([0.1, 0.2, 1e-300, 1e300])
        restored = ExactSum.from_state(summator.to_state())
        self.assertEqual(restored.to_state(), summator.to_state())


class TestPerSampleFeatures(unittest.TestCase):
    def test_uniform_vector_ce_is_log_k(self):
        for classes in range(2, 9):
            features = sample_features([1.0] * classes, 0, num_bins=10,
                                       num_classes=classes)
            self.assertEqual(features.cross_entropy, math.log(classes))
            self.assertEqual(features.confidence, 1.0 / classes)
            self.assertEqual(features.predicted, 0)
            self.assertTrue(features.correct)

    def test_known_two_class_value(self):
        features = sample_features([0.25, 0.75], 1, num_bins=10, num_classes=2)
        self.assertAlmostEqual(features.cross_entropy, -math.log(0.75),
                               delta=1e-15)
        self.assertEqual(features.predicted, 1)
        self.assertTrue(features.correct)

    def test_extreme_zero_and_one(self):
        correct_onehot = sample_features([0.0, 1.0, 0.0], 1, num_bins=10,
                                         num_classes=3)
        self.assertEqual(correct_onehot.cross_entropy, 0.0)
        self.assertEqual(correct_onehot.confidence, 1.0)
        self.assertEqual(correct_onehot.bin_id, 9)
        self.assertTrue(correct_onehot.correct)

        wrong_onehot = sample_features([0.0, 1.0, 0.0], 0, num_bins=10,
                                       num_classes=3)
        self.assertTrue(math.isinf(wrong_onehot.cross_entropy))
        self.assertFalse(wrong_onehot.correct)

        strict_zero = sample_features([0.0, 0.3, 0.7], 0, num_bins=10,
                                      num_classes=3)
        self.assertTrue(math.isinf(strict_zero.cross_entropy))

    def test_positive_inf_vector_is_deterministic(self):
        features = sample_features([math.inf, 1.0, math.inf], 2,
                                   num_bins=10, num_classes=3)
        self.assertEqual(features.predicted, 0)
        self.assertAlmostEqual(features.confidence, 0.5)
        self.assertEqual(features.cross_entropy, math.log(2.0))
        self.assertFalse(features.correct)
        first_inf = sample_features([math.inf, 1.0, math.inf], 0,
                                    num_bins=10, num_classes=3)
        self.assertTrue(first_inf.correct)
        self.assertEqual(first_inf.cross_entropy, math.log(2.0))

    def test_probability_vector_scale_invariance(self):
        rng = random.Random(99)
        for _ in range(500):
            classes = rng.randint(2, 7)
            probs = [rng.random() ** 2 + 1e-6 for _ in range(classes)]
            label = rng.randrange(classes)
            base = stable_cross_entropy(probs, label)
            for scale in (2.0, 0.5, 4.0, 8.0):
                scaled = stable_cross_entropy([value * scale for value in probs],
                                              label)
                self.assertEqual(scaled, base, f"power-of-two scale {scale}")
            for scale in (3.0, 10.0, 1e-3, 1e3, 123.456, 1.0000001):
                scaled = stable_cross_entropy([value * scale for value in probs],
                                              label)
                self.assertTrue(
                    math.isclose(scaled, base, rel_tol=1e-12, abs_tol=1e-12),
                    f"scale {scale}: {scaled} vs {base}",
                )

    def test_bin_boundary_rule_is_fixed(self):
        self.assertEqual(bin_index(0.0, 10), 0)
        self.assertEqual(bin_index(1.0, 10), 9)
        self.assertEqual(bin_index(0.5, 2), 1)
        self.assertEqual(bin_index(0.5, 10), 5)
        self.assertEqual(bin_index(0.1, 10), 1)
        self.assertEqual(bin_index(0.3, 10), 2)
        self.assertEqual(bin_index(0.9999999999999999, 10), 9)

    def test_invalid_vectors(self):
        with self.assertRaises(EvalError):
            sample_features([0.5, 0.5], 0, num_classes=3)
        with self.assertRaises(EvalError):
            sample_features([0.5, -0.1], 0)
        with self.assertRaises(EvalError):
            sample_features([0.5, math.nan], 0)
        with self.assertRaises(EvalError):
            sample_features([0.0, 0.0], 0)
        with self.assertRaises(EvalError):
            sample_features([0.5, 0.5], 2)
        with self.assertRaises(EvalError):
            bin_index(0.5, 0)


class TestGuarantees(unittest.TestCase):
    def test_shard_merge_state_and_metrics_bitwise_identical(self):
        for trial in range(12):
            rng = random.Random(1000 + trial)
            classes = rng.choice((2, 3, 5, 8))
            bins = rng.choice((5, 10, 15, 20))
            rows = make_dataset(2000 + trial, 700, classes)
            full = run_nested(rows, classes, bins)
            cuts = []
            cursor = 0
            while cursor < len(rows):
                cursor += 1 + rng.randrange(90)
                if cursor < len(rows):
                    cuts.append(cursor)
            merged = run_shards(rows, classes, bins, cuts)
            self.assertEqual(merged.to_state(), full.to_state(),
                             f"trial {trial} state mismatch")
            assert_same_result(self, merged.result(), full.result())

    def test_permutation_with_different_partitions_strictly_equal(self):
        rng = random.Random(77)
        rows = make_dataset(4242, 1200, 6)
        reference = run_nested(rows, 6, 15)
        for trial in range(6):
            shuffled = rows[:]
            rng.shuffle(shuffled)
            cuts = []
            cursor = 0
            while cursor < len(shuffled):
                cursor += 1 + rng.randrange(120)
                if cursor < len(shuffled):
                    cuts.append(cursor)
            merged = run_shards(shuffled, 6, 15, cuts)
            self.assertEqual(merged.to_state(), reference.to_state(),
                             f"perm trial {trial}")
            assert_same_result(self, merged.result(), reference.result())

    def test_hierarchical_merge(self):
        rows = make_dataset(909, 600, 4)
        classes, bins = 4, 10
        shard_a = run_shards(rows[:200], classes, bins, [70, 140])
        shard_b = run_shards(rows[200:420], classes, bins, [90])
        shard_c = run_nested(rows[420:], classes, bins)
        level_one = StreamingMulticlassEvaluator(classes, bins)
        level_one.merge(shard_a).merge(shard_b).merge(shard_c)
        level_two = StreamingMulticlassEvaluator.merge_all(
            [shard_a.clone(), shard_b.clone(), shard_c.clone()])
        full = run_nested(rows, classes, bins)
        self.assertEqual(level_one.to_state(), full.to_state())
        self.assertEqual(level_two.to_state(), full.to_state())

    def test_weight_scale_invariance_metrics(self):
        rows = make_regular_dataset(31337, 800, 4)
        classes, bins = 4, 10
        base = run_nested(rows, classes, bins).result()

        for scale in (2.0, 4.0, 0.5, 1024.0, 1.0 / 1024.0, 8.0):
            scaled_rows = [(p, y, w * scale) for p, y, w in rows]
            scaled = run_nested(scaled_rows, classes, bins).result()
            self.assertEqual(scaled.cross_entropy, base.cross_entropy,
                             f"ce power-of-two scale {scale}")
            self.assertEqual(scaled.ece, base.ece, f"ece scale {scale}")
            self.assertEqual(scaled.accuracy, base.accuracy, f"acc scale {scale}")
            self.assertEqual(scaled.total_weight, base.total_weight * scale,
                             f"weight scale {scale}")
            for left_bin, right_bin in zip(scaled.bins, base.bins):
                self.assertEqual(left_bin.accuracy, right_bin.accuracy)
                self.assertEqual(left_bin.confidence, right_bin.confidence)
                self.assertEqual(left_bin.gap, right_bin.gap)

        for scale in (3.0, 10.0, 1e-3, 1e6, 1e-6, 1.0000001, 7.7):
            scaled_rows = [(p, y, w * scale) for p, y, w in rows]
            scaled = run_nested(scaled_rows, classes, bins).result()
            self.assertTrue(math.isclose(scaled.cross_entropy, base.cross_entropy,
                                          rel_tol=1e-12, abs_tol=1e-12),
                             f"ce scale {scale}")
            self.assertTrue(math.isclose(scaled.ece, base.ece,
                                         rel_tol=1e-12, abs_tol=1e-12),
                             f"ece scale {scale}")
            self.assertTrue(math.isclose(scaled.accuracy, base.accuracy,
                                         rel_tol=1e-12, abs_tol=1e-12))

    def test_probability_vector_scale_invariance_batch(self):
        rows = make_regular_dataset(555, 600, 5)
        base = run_nested(rows, 5, 15).result()
        for scale in (2.0, 3.0, 1e-4, 1e4, 0.5):
            scaled_rows = [([v * scale for v in p], y, w) for p, y, w in rows]
            scaled = run_nested(scaled_rows, 5, 15).result()
            self.assertTrue(math.isclose(scaled.cross_entropy, base.cross_entropy,
                                        rel_tol=1e-12, abs_tol=1e-12),
                            f"ce prob scale {scale}")
            self.assertTrue(math.isclose(scaled.ece, base.ece,
                                        rel_tol=1e-12, abs_tol=1e-12),
                            f"ece prob scale {scale}")

    def test_extreme_predictions_and_inf_merge(self):
        correct_rows = [([0.0, 0.0, 1.0], 2, 1.0)] * 100
        result = run_nested(correct_rows, 3, 10).result()
        self.assertEqual(result.cross_entropy, 0.0)
        self.assertEqual(result.ece, 0.0)
        self.assertEqual(result.accuracy, 1.0)

        extreme_rows = [
            ([1.0, 0.0, 0.0], 1, 2.5),
            ([0.0, 1.0, 0.0], 1, 3.0),
            ([0.2, 0.3, 0.5], 2, 1.0),
        ]
        full = run_nested(extreme_rows, 3, 10)
        self.assertTrue(math.isinf(full.result().cross_entropy))
        self.assertEqual(full.result().infinite_ce_samples, 1)
        shard_a = run_nested(extreme_rows[:1], 3, 10)
        shard_b = run_nested(extreme_rows[1:], 3, 10)
        merged = StreamingMulticlassEvaluator(3, 10).merge(shard_a).merge(shard_b)
        self.assertTrue(math.isinf(merged.result().cross_entropy))
        self.assertEqual(merged.to_state(), full.to_state())

    def test_ece_known_calibration_value(self):
        balanced = [([1.0, 1.0], 0, 1.0)] * 100 + [([1.0, 1.0], 1, 1.0)] * 100
        result = run_nested(balanced, 2, 10).result()
        self.assertEqual(result.ece, 0.0)
        self.assertEqual(result.bins[5].accuracy, 0.5)
        self.assertEqual(result.bins[5].confidence, 0.5)

        miscalibrated = [([1.0, 1.0], 0, 1.0)] * 60 + [([1.0, 1.0], 1, 1.0)] * 40
        result = run_nested(miscalibrated, 2, 10).result()
        self.assertAlmostEqual(result.ece, 0.2, delta=1e-15)
        self.assertAlmostEqual(result.bins[5].gap, 0.2, delta=1e-15)
        self.assertAlmostEqual(result.accuracy, 0.3, delta=1e-15)

    def test_zero_weights_do_not_affect_metrics(self):
        rows = make_regular_dataset(8, 300, 3)
        without_zero = [(p, y, w) for p, y, w in rows if w > 0]
        with_zero = [(p, y, w if i % 7 else 0.0) for i, (p, y, w) in enumerate(rows)]
        base = run_nested(without_zero, 3, 10).result()
        padded = run_nested(with_zero, 3, 10).result()
        self.assertEqual(padded.num_samples, len(rows))
        assert_same_result(self, padded, base)
        evaluator = run_nested(with_zero, 3, 10)
        self.assertEqual(evaluator.zero_weight_count, sum(1 for _, _, w in with_zero if w == 0))

    def test_flat_api_matches_nested(self):
        rows = make_dataset(2024, 250, 4)
        classes, bins = 4, 10
        nested = run_nested(rows, classes, bins)
        flat = [value for probs, _, _ in rows for value in probs]
        labels = [label for _, label, _ in rows]
        weights = [weight for _, _, weight in rows]
        flat_evaluator = StreamingMulticlassEvaluator(classes, bins)
        flat_evaluator.update_flat(flat, labels, weights)
        self.assertEqual(flat_evaluator.to_state(), nested.to_state())
        assert_same_result(self, flat_evaluator.result(), nested.result())

    def test_scalar_weight_broadcast_and_records(self):
        rows = make_regular_dataset(5, 100, 3)
        expected = run_nested([(p, y, 2.0) for p, y, _ in rows], 3, 8)
        evaluator = StreamingMulticlassEvaluator(3, 8)
        evaluator.update_batch([p for p, _, _ in rows],
                               [y for _, y, _ in rows], weights=2.0)
        self.assertEqual(evaluator.to_state(), expected.to_state())
        records = [(p, y, w) for p, y, w in rows]
        record_evaluator = StreamingMulticlassEvaluator(3, 8)
        record_evaluator.update_records(records)
        self.assertEqual(record_evaluator.num_samples, len(rows))

    def test_json_state_roundtrip_and_result_json(self):
        rows = make_dataset(606, 200, 3)
        evaluator = run_nested(rows, 3, 10)
        restored = StreamingMulticlassEvaluator.from_json(evaluator.to_json())
        self.assertEqual(restored.to_state(), evaluator.to_state())
        payload = evaluator.result().to_dict()
        encoded = json.dumps(payload, ensure_ascii=False)
        decoded = json.loads(encoded)
        self.assertEqual(decoded["num_samples"], len(rows))
        self.assertEqual(len(decoded["bins"]), 10)

    def test_result_dict_is_strict_json_even_for_extremes(self):
        rows = [([1.0, 0.0, 0.0], 1, 2.0), ([0.0, 1.0, 0.0], 1, 1.0)]
        result = run_nested(rows, 3, 15).result()
        payload = result.to_dict()
        self.assertTrue(math.isinf(result.cross_entropy))
        self.assertIsNone(payload["cross_entropy"])
        encoded = json.dumps(payload, allow_nan=False)
        decoded = json.loads(encoded)
        self.assertEqual(decoded["infinite_ce_samples"], 1)
        self.assertEqual(len(decoded["bins"]), 15)
        self.assertTrue(all(
            all(v is None or isinstance(v, (int, float, str, bool)) for v in bin_dict.values())
            for bin_dict in decoded["bins"]
        ))

    def test_merge_rejects_mismatched_shape(self):
        left = StreamingMulticlassEvaluator(3, 10)
        right = StreamingMulticlassEvaluator(4, 10)
        with self.assertRaises(EvalError):
            left.merge(right)
        wrong_bins = StreamingMulticlassEvaluator(3, 5)
        with self.assertRaises(EvalError):
            left.merge(wrong_bins)

    def test_batch_length_validation(self):
        evaluator = StreamingMulticlassEvaluator(3, 10)
        with self.assertRaises(EvalError):
            evaluator.update_batch([[0.5, 0.3, 0.2]], [0, 1])
        with self.assertRaises(EvalError):
            evaluator.update_batch([[0.5, 0.3, 0.2]], [0], [1.0, 2.0])
        with self.assertRaises(EvalError):
            evaluator.update_one([0.5, 0.3, 0.2], 0, weight=-1.0)
        with self.assertRaises(EvalError):
            evaluator.update_one([0.5, 0.3, 0.2], 0, weight=math.inf)
        with self.assertRaises(EvalError):
            evaluator.update_flat([0.5, 0.3], [0, 1])

    def test_functional_evaluate_api(self):
        rows = make_regular_dataset(11, 120, 4)
        probs = [p for p, _, _ in rows]
        labels = [y for _, y, _ in rows]
        weights = [w for _, _, w in rows]
        result = evaluate(probs, labels, weights, num_classes=4, num_bins=10)
        self.assertIsInstance(result, me.EvalResult)
        direct = run_nested(rows, 4, 10).result()
        assert_same_result(self, result, direct)
        self.assertTrue(math.isfinite(expected_calibration_error(
            probs, labels, weights, num_classes=4, num_bins=10)))

    def test_aliases_and_package_export(self):
        self.assertIs(me.MulticlassEvalAccumulator, StreamingMulticlassEvaluator)
        self.assertIs(me.StreamingECE, StreamingMulticlassEvaluator)
        import streaming_multiclass as package
        self.assertIs(package.StreamingMulticlassEvaluator,
                      StreamingMulticlassEvaluator)
        import streaming_eval
        self.assertIs(streaming_eval.StreamingMulticlassEvaluator,
                      StreamingMulticlassEvaluator)
        self.assertEqual(streaming_eval.__version__, me.__version__)

    def test_performance_smoke(self):
        rows = make_dataset(999, 20000, 8)
        full = run_nested(rows, 8, 15)
        cuts = [5000, 10000, 15000]
        merged = run_shards(rows, 8, 15, cuts)
        self.assertEqual(merged.to_state(), full.to_state())
        result = full.result()
        self.assertTrue(0.0 <= result.ece <= 1.0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
