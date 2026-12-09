import math
import random
import unittest

from contingency_analysis import (
    SparseContingencyTable,
    analyze_table,
    chi2_survival,
)


class ContingencyPropertyTests(unittest.TestCase):
    def test_chi2_survival_reference_values(self):
        cases = [
            (3.841458820694124, 1, 0.05),
            (5.991464547107979, 2, 0.05),
            (11.070497693516351, 5, 0.05),
            (1.0, 1, 0.31731050786291415),
            (0.0, 1, 1.0),
        ]
        for statistic, degrees_of_freedom, expected in cases:
            self.assertAlmostEqual(
                chi2_survival(statistic, degrees_of_freedom),
                expected,
                places=12,
            )

    def test_random_tables_are_invariant_and_homogeneous(self):
        rng = random.Random(42)
        for _ in range(12):
            rows = rng.randint(3, 7)
            cols = rng.randint(3, 7)
            data = [
                [rng.randint(0, 20) for _ in range(cols)]
                for _ in range(rows)
            ]
            if sum(map(sum, data)) == 0:
                continue

            base = analyze_table(
                SparseContingencyTable.from_dense(data)
            )
            row_order = rng.sample(range(rows), rows)
            col_order = rng.sample(range(cols), cols)
            permuted = analyze_table(
                SparseContingencyTable.from_dense(
                    [
                        [data[row][col] for col in col_order]
                        for row in row_order
                    ]
                )
            )
            transposed = analyze_table(
                SparseContingencyTable.from_dense(
                    [
                        [data[row][col] for row in range(rows)]
                        for col in range(cols)
                    ]
                )
            )

            self.assertEqual(base.statistic, permuted.statistic)
            self.assertEqual(base.statistic, transposed.statistic)
            self.assertEqual(base.effect_size, permuted.effect_size)
            self.assertEqual(base.effect_size, transposed.effect_size)
            self.assertEqual(
                base.degrees_of_freedom,
                permuted.degrees_of_freedom,
            )
            self.assertEqual(
                base.degrees_of_freedom,
                transposed.degrees_of_freedom,
            )

            for factor in (2, 3, 17, 10**6):
                scaled = analyze_table(
                    SparseContingencyTable.from_dense(
                        [[value * factor for value in row] for row in data]
                    )
                )
                self.assertAlmostEqual(
                    scaled.statistic,
                    base.statistic * factor,
                    places=12,
                )
                self.assertEqual(scaled.effect_size, base.effect_size)
                self.assertGreaterEqual(scaled.statistic, 0.0)
                self.assertGreaterEqual(scaled.effect_size, 0.0)
                self.assertLessEqual(scaled.effect_size, 1.0)

    def test_extreme_marginal_skew_is_finite_and_bounded(self):
        records = [((0, col), 1) for col in range(1000)]
        records.append(((1, 0), 10**12))
        result = analyze_table(
            SparseContingencyTable.from_records(records)
        )
        self.assertTrue(math.isfinite(result.statistic))
        self.assertGreaterEqual(result.statistic, 0.0)
        self.assertGreaterEqual(result.effect_size, 0.0)
        self.assertLessEqual(result.effect_size, 1.0)

    def test_three_way_product_table_is_exactly_independent(self):
        row_margins = [20, 80]
        col_margins = [50, 50]
        layer_margins = [50, 50]
        table = SparseContingencyTable.from_records(
            [
                ((i, j, k), row * col * layer // 10000)
                for i, row in enumerate(row_margins)
                for j, col in enumerate(col_margins)
                for k, layer in enumerate(layer_margins)
            ],
            ndim=3,
        )
        result = analyze_table(table)
        self.assertEqual(result.statistic, 0.0)
        self.assertEqual(result.effect_size, 0.0)
        self.assertEqual(result.degrees_of_freedom, 1)


if __name__ == "__main__":
    unittest.main()
