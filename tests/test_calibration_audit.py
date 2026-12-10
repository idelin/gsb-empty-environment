from __future__ import annotations

import json
import math
import random
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from calibration_audit import (
    CODE_INVALID_PROBABILITY,
    CODE_INVALID_LABEL,
    CODE_LENGTH_MISMATCH,
    CODE_ZERO_WEIGHT,
    CalibrationAuditError,
    CalibrationAccumulator,
    CalibrationInputError,
    compute_calibration_decomposition,
    brier_score,
    merge_calibration_states,
    merge_reports,
)

ROOT = Path(__file__).resolve().parents[1]


def reference_decomposition(
    probabilities: list[float],
    labels: list[int],
    weights: list[float] | None = None,
) -> dict[str, float]:
    """Independent direct implementation used as an oracle in tests."""
    if weights is None:
        weights = [1.0] * len(probabilities)

    total_weight = math.fsum(weights)
    direct_brier = math.fsum(
        weight * (probability - label) ** 2
        for probability, label, weight in zip(probabilities, labels, weights)
    ) / total_weight

    cells: dict[float, list[float]] = {}
    positive_total = 0.0
    for probability, label, weight in zip(probabilities, labels, weights):
        cell = cells.setdefault(probability, [0.0, 0.0])
        cell[0] += weight
        cell[1] += weight * label
        positive_total += weight * label

    base_rate = positive_total / total_weight
    reliability = math.fsum(
        (cell_weight / total_weight)
        * (probability - positive_weight / cell_weight) ** 2
        for probability, (cell_weight, positive_weight) in cells.items()
    )
    resolution = math.fsum(
        (cell_weight / total_weight)
        * (positive_weight / cell_weight - base_rate) ** 2
        for probability, (cell_weight, positive_weight) in cells.items()
    )
    uncertainty = base_rate * (1.0 - base_rate)
    return {
        "brier_score": direct_brier,
        "reliability": reliability,
        "resolution": resolution,
        "uncertainty": uncertainty,
        "base_rate": base_rate,
    }


def assert_metrics_close(testcase: unittest.TestCase, actual, expected: dict[str, float], delta: float = 1e-12) -> None:
    for field_name in ("brier_score", "reliability", "resolution", "uncertainty", "base_rate"):
        actual_value = getattr(actual, field_name)
        expected_value = expected[field_name]
        testcase.assertLess(
            abs(actual_value - expected_value),
            delta,
            f"{field_name}: {actual_value!r} != {expected_value!r}",
        )


class MurphyDecompositionTests(unittest.TestCase):
    def test_exact_murphy_identity_on_duplicated_cells(self) -> None:
        probabilities = [0.2, 0.2, 0.8, 0.8]
        labels = [0, 0, 1, 1]
        report = compute_calibration_decomposition(probabilities, labels)

        self.assertTrue(report.ok, report.error_message)
        self.assertEqual(report.group_count, 2)
        self.assertEqual(
            report.brier_score,
            report.reliability - report.resolution + report.uncertainty,
        )
        self.assertEqual(report.conservation_residual, 0.0)
        assert_metrics_close(self, report, reference_decomposition(probabilities, labels), 1e-14)
        self.assertAlmostEqual(report.brier_score, 0.04, places=12)
        self.assertAlmostEqual(report.reliability, 0.04, places=12)
        self.assertAlmostEqual(report.resolution, 0.25, places=12)
        self.assertAlmostEqual(report.uncertainty, 0.25, places=12)

    def test_mixed_labels_inside_repeated_probability_cell(self) -> None:
        probabilities = [0.2, 0.2]
        labels = [0, 1]
        report = compute_calibration_decomposition(probabilities, labels)

        self.assertTrue(report.ok, report.error_message)
        self.assertEqual(
            report.brier_score,
            report.reliability - report.resolution + report.uncertainty,
        )
        self.assertAlmostEqual(report.resolution, 0.0, places=14)
        self.assertAlmostEqual(report.uncertainty, 0.25, places=14)
        self.assertAlmostEqual(report.reliability, 0.09, places=12)
        self.assertAlmostEqual(report.brier_score, 0.34, places=12)
        assert_metrics_close(
            self, report, reference_decomposition(probabilities, labels), 1e-14
        )

    def test_extreme_class_imbalance_preserves_conservation(self) -> None:
        probabilities = [0.01] * 1000 + [0.9]
        labels = [0] * 1000 + [1]
        report = compute_calibration_decomposition(probabilities, labels)
        oracle = reference_decomposition(probabilities, labels)

        self.assertTrue(report.ok, report.error_message)
        self.assertEqual(
            report.brier_score,
            report.reliability - report.resolution + report.uncertainty,
        )
        assert_metrics_close(self, report, oracle, delta=1e-14)
        self.assertLess(abs(report.raw_conservation_error or 0.0), 1e-14)
        self.assertLess(report.brier_score, 0.0002)

    def test_weight_scaling_is_invariant(self) -> None:
        rng = random.Random(20261211)
        probabilities = [rng.choice([0.03, 0.1, 0.2, 0.37, 0.5, 0.63, 0.8, 0.97]) for _ in range(120)]
        labels = [rng.randrange(2) for _ in range(120)]
        weights = [float(rng.randint(1, 5)) for _ in range(120)]

        baseline = compute_calibration_decomposition(probabilities, labels, weights)
        for scale in (2.0, 3.5, 1_000_003.0):
            scaled = compute_calibration_decomposition(
                probabilities, labels, [weight * scale for weight in weights]
            )
            self.assertTrue(scaled.ok, scaled.error_message)
            for field_name in (
                "base_rate",
                "brier_score",
                "reliability",
                "resolution",
                "uncertainty",
            ):
                base_value = getattr(baseline, field_name)
                scaled_value = getattr(scaled, field_name)
                self.assertLess(
                    abs(base_value - scaled_value),
                    1e-12,
                    f"scale={scale} field={field_name}: {base_value!r} vs {scaled_value!r}",
                )

    def test_permutation_and_arbitrary_shards_match_full_result(self) -> None:
        rng = random.Random(987654)
        probabilities = [rng.choice([0.05, 0.1, 0.25, 0.5, 0.75, 0.9]) for _ in range(300)]
        labels = [rng.randrange(2) for _ in range(300)]
        weights = [float(rng.choice([1, 1, 2, 3, 4])) for _ in range(300)]
        baseline = compute_calibration_decomposition(probabilities, labels, weights)
        oracle = reference_decomposition(probabilities, labels, weights)
        assert_metrics_close(self, baseline, oracle, delta=1e-12)

        permuted_indices = list(range(len(probabilities)))
        rng.shuffle(permuted_indices)
        permuted = compute_calibration_decomposition(
            [probabilities[i] for i in permuted_indices],
            [labels[i] for i in permuted_indices],
            [weights[i] for i in permuted_indices],
        )
        self.assertTrue(permuted.ok, permuted.error_message)
        assert_metrics_close(self, permuted, baseline, delta=1e-12)

        split_plans = (
            (0, 37, 100, 180, 300),
            (0, 11, 83, 167, 250, 299, 300),
            (0, 150, 300),
        )
        for plan_index, boundaries in enumerate(split_plans):
            accumulator = CalibrationAccumulator()
            states = []
            shard_reports = []
            for start, end in zip(boundaries, boundaries[1:]):
                shard = CalibrationAccumulator()
                summary = shard.add_batch(
                    probabilities[start:end],
                    labels[start:end],
                    weights[start:end],
                )
                self.assertEqual(summary.rows, end - start)
                accumulator.merge(shard)
                states.append(shard.to_state())
                shard_reports.append(shard.report())

            merged_report = accumulator.report()
            self.assertTrue(merged_report.ok, merged_report.error_message)
            assert_metrics_close(self, merged_report, baseline, delta=1e-12)

            state_merged = merge_calibration_states(*states).report()
            assert_metrics_close(self, state_merged, baseline, delta=1e-12)

            report_merged = merge_reports(*shard_reports, include_groups=True)
            assert_metrics_close(self, report_merged, baseline, delta=1e-12)

            reversed_state_merged = merge_calibration_states(*reversed(states)).report()
            assert_metrics_close(self, reversed_state_merged, baseline, delta=1e-12)

    def test_state_json_round_trip_preserves_report(self) -> None:
        probabilities = [0.1, 0.1, 0.3, 0.5, 0.5, 0.9]
        labels = [0, 1, 0, 1, 1, 1]
        weights = [1.0, 2.0, 1.5, 1.0, 3.0, 2.0]
        accumulator = CalibrationAccumulator()
        accumulator.add_batch(probabilities, labels, weights)
        state = accumulator.to_state()
        restored = CalibrationAccumulator.from_json(json.dumps(state))

        self.assertEqual(restored.to_state(), state)
        original_report = accumulator.report()
        restored_report = restored.report()
        self.assertEqual(restored_report.brier_score, original_report.brier_score)
        self.assertEqual(restored_report.reliability, original_report.reliability)
        self.assertEqual(restored_report.resolution, original_report.resolution)
        self.assertEqual(restored_report.uncertainty, original_report.uncertainty)
        self.assertEqual(len(restored_report.groups), original_report.group_count)

    def test_many_repeated_values_stream_incrementally(self) -> None:
        rng = random.Random(42)
        probabilities = [rng.choice([0.01, 0.05, 0.1, 0.2, 0.3, 0.5, 0.7, 0.9, 0.95, 0.99])
                         for _ in range(20_000)]
        labels = [rng.randrange(2) for _ in range(20_000)]
        accumulator = CalibrationAccumulator()
        for start in range(0, len(probabilities), 2_000):
            accumulator.add_batch(
                probabilities[start:start + 2_000],
                labels[start:start + 2_000],
            )
        report = accumulator.report(include_groups=False)
        oracle = reference_decomposition(probabilities, labels)

        self.assertTrue(report.ok, report.error_message)
        self.assertEqual(report.group_count, 10)
        self.assertEqual(
            report.brier_score,
            report.reliability - report.resolution + report.uncertainty,
        )
        assert_metrics_close(self, report, oracle, delta=1e-12)

    def test_brier_score_helper_uses_same_validation(self) -> None:
        score = brier_score([0.2, 0.2, 0.8, 0.8], [0, 0, 1, 1])
        self.assertAlmostEqual(score, 0.04, places=12)
        with self.assertRaises(CalibrationAuditError) as context:
            brier_score([1.2], [0])
        self.assertEqual(context.exception.code, CODE_INVALID_PROBABILITY)


class ValidationAndStatusTests(unittest.TestCase):
    def assert_error_report(self, report, code: str) -> None:
        self.assertFalse(report.ok)
        self.assertEqual(report.status, "error")
        self.assertEqual(report["status"], "error")
        self.assertEqual(report.error_code, code)
        self.assertTrue(report.error_message)
        self.assertEqual(report["error"]["code"], code)

    def test_invalid_probability_bounds_and_non_finite(self) -> None:
        for invalid in (1.0000001, -0.0001, float("nan"), float("inf"), -float("inf")):
            report = compute_calibration_decomposition([invalid], [0])
            self.assert_error_report(report, CODE_INVALID_PROBABILITY)

    def test_invalid_labels(self) -> None:
        for invalid_label in (0.5, 2, -1, "1"):
            report = compute_calibration_decomposition([0.2], [invalid_label])
            self.assert_error_report(report, CODE_INVALID_LABEL)

    def test_zero_and_negative_weights_return_error_status(self) -> None:
        report = compute_calibration_decomposition([0.2, 0.8], [0, 1], [1.0, 0.0])
        self.assert_error_report(report, CODE_ZERO_WEIGHT)

        negative = compute_calibration_decomposition([0.2], [0], [-1.0])
        self.assert_error_report(negative, "NEGATIVE_WEIGHT")

        all_zero_ignored = compute_calibration_decomposition(
            [0.2, 0.8], [0, 1], [0.0, 0.0], allow_zero_weights=True
        )
        self.assert_error_report(all_zero_ignored, "ZERO_TOTAL_WEIGHT")

    def test_length_mismatch_and_empty_batch(self) -> None:
        mismatch = compute_calibration_decomposition([0.1, 0.2], [0], [1.0])
        self.assert_error_report(mismatch, CODE_LENGTH_MISMATCH)
        empty = compute_calibration_decomposition([], [], [])
        self.assert_error_report(empty, "EMPTY_BATCH")

    def test_invalid_batch_is_atomic(self) -> None:
        accumulator = CalibrationAccumulator()
        accumulator.add_batch([0.1], [0], [1.0])
        before = accumulator.report()

        with self.assertRaises(CalibrationInputError) as context:
            accumulator.add_batch([0.2, 1.5], [0, 1], [1.0, 1.0])
        self.assertEqual(context.exception.code, CODE_INVALID_PROBABILITY)
        self.assertEqual(accumulator.group_count, 1)
        after = accumulator.report()
        self.assertEqual(after.brier_score, before.brier_score)

    def test_invalid_state_is_rejected(self) -> None:
        with self.assertRaises(Exception):
            CalibrationAccumulator.from_state({"format": "wrong", "groups": []})
        with self.assertRaises(Exception):
            CalibrationAccumulator.from_state({"format": "pairwise-gsb.calibration-brier-state", "groups": [{"p": 2, "w": 1}]})

    def test_generator_inputs_return_error_status_without_secondary_error(self) -> None:
        def invalid_probabilities():
            yield 0.1
            yield 1.5

        report = compute_calibration_decomposition(invalid_probabilities(), [0, 1])
        self.assert_error_report(report, CODE_INVALID_PROBABILITY)

        valid = compute_calibration_decomposition(
            iter([0.2, 0.8]),
            iter([0, 1]),
            iter([1.0, 2.0]),
        )
        self.assertTrue(valid.ok, valid.error_message)
        self.assertEqual(valid.sample_count, 2)
        self.assertAlmostEqual(valid.brier_score, 0.04, places=12)


class CliTests(unittest.TestCase):
    def test_cli_streams_csv_and_prints_conservation_report(self) -> None:
        csv_content = (
            "probability,label,weight\n"
            "0.2,0,1\n"
            "0.2,1,1\n"
            "0.8,0,1\n"
            "0.8,1,1\n"
        )
        with tempfile.TemporaryDirectory() as temporary_directory:
            csv_path = Path(temporary_directory) / "events.csv"
            csv_path.write_text(csv_content, encoding="utf-8")
            completed = subprocess.run(
                [sys.executable, str(ROOT / "calibration_audit.py"), str(csv_path)],
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
            )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        payload = json.loads(completed.stdout)
        self.assertEqual(payload["status"], "ok")
        self.assertEqual(
            payload["brier_score"],
            payload["reliability"] - payload["resolution"] + payload["uncertainty"],
        )
        self.assertAlmostEqual(payload["brier_score"], 0.34, places=12)

    def test_cli_invalid_probability_returns_error_json(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            csv_path = Path(temporary_directory) / "bad.csv"
            csv_path.write_text("probability,label\n1.2,0\n", encoding="utf-8")
            completed = subprocess.run(
                [sys.executable, str(ROOT / "calibration_audit.py"), str(csv_path)],
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
            )
        self.assertEqual(completed.returncode, 2)
        payload = json.loads(completed.stderr)
        self.assertEqual(payload["status"], "error")
        self.assertEqual(payload["error"]["code"], CODE_INVALID_PROBABILITY)


if __name__ == "__main__":
    unittest.main(verbosity=2)
