import json
import math
import random
import sys
import unittest
from itertools import permutations
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

import sequential_monitor as sm  # noqa: E402


def normal_samples(seed: int, count: int, mean: float = 0.0, scale: float = 1.0):
    rng = random.Random(seed)
    return [rng.gauss(mean, scale) for _ in range(count)]


class StatisticalPrimitiveTests(unittest.TestCase):
    def test_student_t_known_values(self):
        self.assertAlmostEqual(
            sm.student_t_two_sided_p(12.7062047361747, 1), 0.05, delta=2e-6
        )
        self.assertAlmostEqual(
            sm.student_t_two_sided_p(2.093024054408263, 19), 0.05, delta=2e-5
        )
        critical = sm.student_t_two_sided_critical(0.95, 19)
        self.assertAlmostEqual(critical, 2.093024054408263, delta=1e-5)
        self.assertEqual(sm.student_t_two_sided_p(0.0, 10), 1.0)
        self.assertEqual(sm.student_t_two_sided_p(math.inf, 10), 0.0)

    def test_confidence_level_boundaries_and_strict_mode(self):
        self.assertEqual(sm.normalize_confidence_level(0.0), (0.0, False))
        self.assertEqual(sm.normalize_confidence_level(1.0), (1.0, False))
        self.assertEqual(sm.normalize_confidence_level(1.7), (1.0, False))
        self.assertEqual(sm.normalize_confidence_level(-0.2), (0.0, False))
        self.assertEqual(sm.normalize_confidence_level("bad"), (0.0, False))
        with self.assertRaises(ValueError):
            sm.normalize_confidence_level(1.2, strict=True)
        with self.assertRaises(TypeError):
            sm.normalize_confidence_level("bad", strict=True)


class SequentialMonitorTests(unittest.TestCase):
    def test_monotone_p_range_and_width_trend(self):
        rng = random.Random(20261210)
        monitor = sm.SequentialMonitor(confidence_level=0.95)
        p_values = []
        widths = []

        for _ in range(40):
            batch = [rng.gauss(0.0, 1.0) for _ in range(10)]
            snapshot = monitor.update(batch)
            p_values.append(snapshot.p_value)
            widths.append(snapshot.confidence_interval.half_width)

        self.assertEqual(len(p_values), 40)
        for previous, current in zip(p_values, p_values[1:]):
            self.assertLessEqual(current, previous + 1e-15)
        self.assertTrue(all(0.0 <= value <= 1.0 for value in p_values))
        self.assertLess(widths[-1], widths[0])
        self.assertTrue(all(math.isfinite(width) for width in widths))

    def test_affine_covariance_exact_for_integer_affine_transform(self):
        values = [-4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7]
        original = sm.SequentialMonitor(0.95, null_value=0)
        original_snapshot = original.update(values)

        scale = 100
        shift = 37
        transformed = [scale * value + shift for value in values]
        shifted_null = scale * 0 + shift
        scaled = sm.SequentialMonitor(0.95, null_value=shifted_null)
        scaled_snapshot = scaled.update(transformed)

        self.assertEqual(
            original_snapshot.p_value, scaled_snapshot.p_value
        )
        original_interval = original_snapshot.confidence_interval
        scaled_interval = scaled_snapshot.confidence_interval
        self.assertTrue(
            math.isclose(
                scaled_interval.center,
                scale * original_interval.center + shift,
                rel_tol=1e-12,
                abs_tol=1e-10,
            )
        )
        self.assertTrue(
            math.isclose(
                scaled_interval.half_width,
                scale * original_interval.half_width,
                rel_tol=1e-12,
                abs_tol=1e-10,
            )
        )

        translated = [value + 1000 for value in values]
        translated_monitor = sm.SequentialMonitor(0.95, null_value=1000)
        translated_snapshot = translated_monitor.update(translated)
        self.assertEqual(
            original_snapshot.p_value, translated_snapshot.p_value
        )
        self.assertEqual(
            original_snapshot.confidence_interval.half_width,
            translated_snapshot.confidence_interval.half_width,
        )

    def test_float_affine_covariance_is_tight(self):
        rng = random.Random(77)
        values = [rng.gauss(1.0, 2.0) for _ in range(256)]
        original = sm.SequentialMonitor(0.95, null_value=1.0)
        original_snapshot = original.update(values)

        scale = 1.25
        shift = 0.5
        transformed = [scale * value + shift for value in values]
        transformed_monitor = sm.SequentialMonitor(
            0.95, null_value=scale * 1.0 + shift
        )
        transformed_snapshot = transformed_monitor.update(transformed)
        interval = original_snapshot.confidence_interval
        transformed_interval = transformed_snapshot.confidence_interval

        self.assertLess(
            abs(transformed_interval.center
                - (scale * interval.center + shift)) / max(1.0, abs(interval.center)),
            1e-12,
        )
        self.assertLess(
            abs(transformed_interval.half_width
                - scale * interval.half_width)
            / interval.half_width,
            1e-12,
        )
        self.assertLess(
            abs(transformed_snapshot.p_value - original_snapshot.p_value),
            1e-12,
        )

    def test_permutation_and_tree_merge_are_exact(self):
        rng = random.Random(909)
        data = [rng.gauss(0.0, 1.0) for _ in range(1000)]
        shard_size = 200
        shard_monitors = []
        for index in range(5):
            shard = data[index * shard_size : (index + 1) * shard_size]
            monitor = sm.SequentialMonitor(name=f"shard-{index}")
            monitor.update(shard)
            shard_monitors.append(monitor)

        baseline = shard_monitors[0]
        order_states = []
        for order in permutations(range(5)):
            merged = shard_monitors[order[0]]
            for index in order[1:]:
                merged = merged.merge(shard_monitors[index])
            order_states.append(merged.to_state_dict())
        for state in order_states[1:]:
            self.assertEqual(state, order_states[0])

        first, second, third, fourth, fifth = shard_monitors
        left_tree = first.merge(second).merge(third).merge(fourth).merge(fifth)
        right_tree = first.merge(second).merge(
            third.merge(fourth).merge(fifth)
        )
        balanced_tree = (first.merge(second)).merge(
            third.merge(fourth).merge(fifth)
        )
        self.assertEqual(
            left_tree.snapshot().as_dict(), right_tree.snapshot().as_dict()
        )
        self.assertEqual(
            left_tree.to_state_dict(), balanced_tree.to_state_dict()
        )

        shuffled = data[:]
        random.Random(1234).shuffle(shuffled)
        ordered_monitor = sm.SequentialMonitor()
        ordered_monitor.update(data)
        shuffled_monitor = sm.SequentialMonitor()
        shuffled_monitor.update(shuffled)
        self.assertEqual(
            ordered_monitor.to_state_dict()["moments"],
            shuffled_monitor.to_state_dict()["moments"],
        )
        self.assertEqual(
            ordered_monitor.snapshot().as_dict(),
            shuffled_monitor.snapshot().as_dict(),
        )

    def test_state_json_roundtrip(self):
        monitor = sm.SequentialMonitor(name="roundtrip")
        monitor.update([0.1, 0.2, 0.3, 0.4])
        state = monitor.to_state_dict()
        encoded = json.dumps(state)
        restored = sm.SequentialMonitor.from_state_dict(json.loads(encoded))
        self.assertEqual(restored.to_state_dict(), state)
        self.assertEqual(
            restored.snapshot().as_dict(), monitor.snapshot().as_dict()
        )

    def test_zero_variance_single_sample_and_invalid_levels(self):
        single = sm.SequentialMonitor()
        single_snapshot = single.update([5.0])
        self.assertEqual(single_snapshot.count, 1)
        self.assertEqual(single_snapshot.p_value, 1.0)
        self.assertEqual(single_snapshot.confidence_interval.half_width, 0.0)
        self.assertEqual(
            single_snapshot.confidence_interval.lower,
            single_snapshot.confidence_interval.upper,
        )

        null_match = sm.SequentialMonitor(null_value=2.0)
        match_snapshot = null_match.update([2.0] * 8)
        self.assertEqual(match_snapshot.p_value, 1.0)
        self.assertEqual(match_snapshot.confidence_interval.half_width, 0.0)

        null_mismatch = sm.SequentialMonitor(null_value=0.0)
        mismatch_snapshot = null_mismatch.update([2.0] * 8)
        self.assertEqual(mismatch_snapshot.p_value, 0.0)
        self.assertEqual(mismatch_snapshot.confidence_interval.lower, 2.0)
        self.assertEqual(mismatch_snapshot.confidence_interval.upper, 2.0)

        for level in (0.0, -1.0, 1.0, 1.5, float("nan"), None):
            first = sm.SequentialMonitor(confidence_level=level)
            second = sm.SequentialMonitor(confidence_level=level)
            first.update([1.0, 2.0, 3.0])
            second.update([1.0, 2.0, 3.0])
            self.assertEqual(
                first.snapshot().as_dict(), second.snapshot().as_dict()
            )

    def test_small_null_simulation_respects_alpha(self):
        rng = random.Random(20261210)
        trials = 200
        batches = 30
        batch_size = 20
        alpha = 0.05
        rejections = 0

        for _ in range(trials):
            monitor = sm.SequentialMonitor(alpha=alpha)
            for _ in range(batches):
                batch = [rng.gauss(0.0, 1.0) for _ in range(batch_size)]
                snapshot = monitor.update(batch)
                if snapshot.p_value <= alpha:
                    rejections += 1
                    break

        self.assertLessEqual(rejections / trials, alpha + 1e-12)
        self.assertLessEqual(rejections, int(alpha * trials) + 4)


class MultiArmAndComparisonTests(unittest.TestCase):
    def test_bonferroni_and_multi_arm_merge(self):
        self.assertEqual(
            sm.bonferroni_adjust([0.01, 0.02, 0.03]), [0.03, 0.06, 0.09]
        )
        monitor = sm.MultiArmSequentialMonitor(["control", "a", "b"], alpha=0.05)
        snapshot = monitor.update(
            {
                "control": [0.0] * 12,
                "a": [0.0] * 12,
                "b": [0.0] * 12,
            }
        )
        self.assertEqual(snapshot.global_p_value, 1.0)
        self.assertFalse(snapshot.significant)

        left = sm.MultiArmSequentialMonitor(["a", "b"], alpha=0.05)
        right = sm.MultiArmSequentialMonitor(["a", "b"], alpha=0.05)
        left.update({"a": [1.0] * 6, "b": [2.0] * 6})
        right.update({"a": [3.0] * 6, "b": [4.0] * 6})
        merged = left.merge(right)
        merged_snapshot = merged.snapshot()
        self.assertEqual(merged_snapshot.global_p_value, 0.0)
        self.assertTrue(merged_snapshot.significant)
        self.assertEqual(merged.arms["a"].moments.count, 12)

    def test_two_arm_affine_covariance_and_merge(self):
        treatment = [1, 2, 3, 4, 5, 6]
        control = [0, 1, 2, 3, 4, 5]
        monitor = sm.TwoArmSequentialMonitor(0.95)
        snapshot = monitor.update(treatment, control)

        scale = 100
        shift = 10
        transformed_treatment = [scale * x + shift for x in treatment]
        transformed_control = [scale * x + shift for x in control]
        transformed = sm.TwoArmSequentialMonitor(0.95)
        transformed_snapshot = transformed.update(
            transformed_treatment, transformed_control
        )

        self.assertEqual(snapshot.p_value, transformed_snapshot.p_value)
        self.assertTrue(
            math.isclose(
                transformed_snapshot.confidence_interval.half_width,
                scale * snapshot.confidence_interval.half_width,
                rel_tol=1e-12,
                abs_tol=1e-10,
            )
        )

        shard_one = sm.TwoArmSequentialMonitor()
        shard_two = sm.TwoArmSequentialMonitor()
        shard_one.update(treatment[:3], control[:3])
        shard_two.update(treatment[3:], control[3:])
        merged_one = shard_one.merge(shard_two)
        merged_two = shard_two.merge(shard_one)
        self.assertEqual(
            merged_one.to_state_dict(), merged_two.to_state_dict()
        )
        self.assertEqual(
            merged_one.snapshot().as_dict(), merged_two.snapshot().as_dict()
        )

    def test_multi_arm_comparison_bonferroni(self):
        monitor = sm.MultiArmComparisonMonitor(
            ["a", "b"], control_name="control", alpha=0.05
        )
        snapshot = monitor.update(
            {
                "control": [0.0] * 20,
                "a": [0.0] * 20,
                "b": [0.0] * 20,
            }
        )
        self.assertEqual(snapshot.global_p_value, 1.0)
        self.assertFalse(snapshot.significant)
        self.assertEqual(
            set(snapshot.adjusted_p_values), {"a", "b"}
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
