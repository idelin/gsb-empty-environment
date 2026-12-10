import math
import random
import unittest

import competing_risks as plural_module
from competing_risk import (
    CompetingRiskAnalyzer,
    CompetingRiskError,
    analyze_arrays,
    chi2_sf,
    gray_test,
)


class ModuleAliasTests(unittest.TestCase):
    def test_plural_module_reexports_implementation(self):
        self.assertIs(plural_module.analyze_arrays, analyze_arrays)
        self.assertIs(plural_module.CompetingRiskAnalyzer, CompetingRiskAnalyzer)
        self.assertTrue(plural_module.__all__)


class CompetingRiskTests(unittest.TestCase):
    def test_hand_calculated_aalen_johansen_with_ties_and_censor(self):
        times = [1, 1, 2, 2, 3]
        causes = [1, 2, 1, 0, 2]
        groups = ["A", "A", "A", "A", "A"]
        entries = [0, 0, 0, 0, 0]
        result = analyze_arrays(times, causes, groups, entries)

        c1 = result.overall[1]
        c2 = result.overall[2]
        self.assertEqual(c1.times.tolist(), [1.0, 2.0])
        self.assertEqual(c2.times.tolist(), [1.0, 3.0])

        self.assertAlmostEqual(c1.cif[0], 0.2, places=12)
        self.assertAlmostEqual(c2.cif[0], 0.2, places=12)
        self.assertAlmostEqual(c1.cif[1], 0.2 + 0.6 * (1 / 3), places=12)
        self.assertAlmostEqual(c2.cif[1], 0.2 + 0.4 * (1 / 1), places=12)

        evaluation = result.evaluate(3)
        self.assertLessEqual(evaluation.conservation_error, 1e-12)
        self.assertAlmostEqual(
            evaluation.total_failure_probability,
            c1.cif[-1] + c2.cif[-1],
            places=12,
        )
        self.assertTrue(all(value >= 0.0 for value in c1.variance))
        self.assertTrue(all(value >= 0.0 for value in c2.variance))

    def test_probability_conservation_random_dense_data(self):
        rng = random.Random(20261210)
        n = 1200
        times = [rng.randint(1, 40) * 1.0 for _ in range(n)]
        causes = [rng.choice([0, 1, 2, 3, 4]) for _ in range(n)]
        groups = [rng.choice(["A", "B", "C"]) for _ in range(n)]
        entries = [
            0.0
            if rng.random() < 0.75
            else float(rng.randint(0, min(5, int(time) - 1)))
            for time in times
        ]
        result = analyze_arrays(times, causes, groups, entries)

        self.assertLessEqual(result.conservation_error, 1e-12)
        for time in sorted(set(times)):
            evaluation = result.evaluate(time)
            self.assertLessEqual(evaluation.conservation_error, 1e-12)
            self.assertLessEqual(sum(evaluation.cif.values()), 1.0 + 1e-12)
            for value in evaluation.cif.values():
                self.assertTrue(0.0 <= value <= 1.0)
            for variance in evaluation.variance.values():
                self.assertGreaterEqual(variance, 0.0)

        for group in result.groups:
            for cause in result.causes:
                table = result.table(cause, group)
                values = table.cif.tolist()
                self.assertEqual(values, sorted(values))
                self.assertTrue(all(0.0 <= value <= 1.0 for value in values))
                self.assertTrue(all(value >= 0.0 for value in table.variance))

    def test_strict_time_transform_is_value_invariant(self):
        rng = random.Random(7)
        n = 700
        times = [rng.uniform(0.1, 100.0) for _ in range(n)]
        causes = [rng.choice([1, 2, 3]) for _ in range(n)]
        groups = [rng.choice(["A", "B"]) for _ in range(n)]

        original = analyze_arrays(times, causes, groups)
        transformed_times = [math.log1p(value) * 3.125 + 2.0 for value in times]
        transformed = analyze_arrays(transformed_times, causes, groups)

        for cause in original.causes:
            self.assertEqual(
                original.overall[cause].cif.tolist(),
                transformed.overall[cause].cif.tolist(),
            )
            self.assertEqual(
                original.overall[cause].variance.tolist(),
                transformed.overall[cause].variance.tolist(),
            )
            self.assertEqual(
                original.tests[cause].statistic,
                transformed.tests[cause].statistic,
            )

    def test_group_label_permutation_is_invariant(self):
        rng = random.Random(11)
        n = 900
        times = [rng.randint(1, 80) * 1.0 for _ in range(n)]
        causes = [rng.choice([1, 2, 3, 4]) for _ in range(n)]
        groups = [rng.choice([0, 1, 2]) for _ in range(n)]

        first = analyze_arrays(times, causes, groups)
        mapping = {0: 2, 1: 0, 2: 1}
        permuted_groups = [mapping[group] for group in groups]
        second = analyze_arrays(times, causes, permuted_groups)

        for cause in first.causes:
            self.assertEqual(
                first.tests[cause].statistic,
                second.tests[cause].statistic,
            )
            self.assertEqual(
                first.tests[cause].p_value,
                second.tests[cause].p_value,
            )

    def test_unknown_cause_bad_interval_and_nonfinite(self):
        analyzer = CompetingRiskAnalyzer(causes=["hardware", "software"])
        analyzer.add("A", 1.0, "hardware")
        with self.assertRaises(CompetingRiskError):
            analyzer.add("A", 2.0, "unknown_reason")

        with self.assertRaises(CompetingRiskError):
            analyze_arrays([2.0, 1.0], [1, 1], entries=[3.0, 0.0])
        with self.assertRaises(CompetingRiskError):
            analyze_arrays([1.0, float("nan")], [1, 0])
        with self.assertRaises(CompetingRiskError):
            analyze_arrays([1.0, float("inf")], [1, 0])
        with self.assertRaises(CompetingRiskError):
            analyze_arrays([1.0, 2.0], [1, "missing"], known_causes=[1])

    def test_gray_test_two_groups_known_direction(self):
        times = [1] * 40 + [2] * 40
        causes = [1] * 20 + [0] * 20 + [1] * 20 + [0] * 20
        groups = ["A"] * 40 + ["B"] * 40
        result = gray_test(times, causes, groups, cause=1)
        self.assertEqual(result.df, 1)
        self.assertGreater(result.statistic, 0.0)
        self.assertLess(result.p_value, 0.05)
        self.assertTrue(0.0 <= result.p_value <= 1.0)

    def test_chi_square_survival_values(self):
        self.assertAlmostEqual(chi2_sf(0.0, 2), 1.0)
        self.assertAlmostEqual(chi2_sf(0.0, 1), 1.0)
        self.assertAlmostEqual(chi2_sf(5.991464547107982, 2), 0.05, places=10)
        self.assertAlmostEqual(chi2_sf(3.841458820694124, 1), 0.05, places=10)
        self.assertAlmostEqual(chi2_sf(7.814727903251179, 3), 0.05, places=10)


if __name__ == "__main__":
    unittest.main(verbosity=2)
