import itertools
import math
import unittest

from contingency_analysis import (
    AnalysisStatus,
    SparseContingencyTable,
    analyze_table,
    export_statistics,
)


def table_from_matrix(matrix):
    labels = [
        list(range(len(matrix))),
        list(range(len(matrix[0]))),
    ]
    return SparseContingencyTable.from_dense(matrix, labels=labels)


class SparseContingencyAnalysisTests(unittest.TestCase):
    def test_llr_matches_direct_definition(self):
        table = table_from_matrix([[1, 1], [0, 1]])
        result = analyze_table(table)
        self.assertEqual(result.status, AnalysisStatus.OK)
        self.assertAlmostEqual(result.statistic, 2 * math.log(1.6875), places=14)
        self.assertEqual(result.degrees_of_freedom, 1)

    def test_zero_margins_are_stripped_with_exact_dof(self):
        table = table_from_matrix(
            [
                [0, 0, 0],
                [0, 4, 2],
                [0, 3, 5],
            ]
        )
        result = analyze_table(table)
        self.assertEqual(result.original_shape, (3, 3))
        self.assertEqual(result.active_shape, (2, 2))
        self.assertEqual(result.degrees_of_freedom, 1)

        expected = 2 * (
            4 * math.log(4 * 14 / (6 * 7))
            + 2 * math.log(2 * 14 / (6 * 7))
            + 3 * math.log(3 * 14 / (8 * 7))
            + 5 * math.log(5 * 14 / (8 * 7))
        )
        self.assertAlmostEqual(result.statistic, expected, places=12)

    def test_product_table_has_exactly_zero_g2(self):
        table = table_from_matrix([[2, 4], [3, 6]])
        result = analyze_table(table)
        self.assertEqual(result.statistic, 0.0)
        self.assertEqual(result.effect_size, 0.0)
        self.assertEqual(result.p_value, 1.0)

    def test_permutation_and_transpose_are_bitwise_invariant(self):
        matrix = [[7, 2, 11], [3, 19, 5], [13, 17, 23]]
        base = table_from_matrix(matrix)
        base_result = analyze_table(base)

        permuted = [[matrix[row][col] for col in (2, 0, 1)] for row in (1, 2, 0)]
        permuted_result = analyze_table(table_from_matrix(permuted))
        self.assertEqual(base_result.statistic, permuted_result.statistic)
        self.assertEqual(base_result.effect_size, permuted_result.effect_size)
        self.assertEqual(
            base_result.degrees_of_freedom,
            permuted_result.degrees_of_freedom,
        )

        transposed = [[matrix[row][col] for row in range(3)] for col in range(3)]
        transposed_result = analyze_table(table_from_matrix(transposed))
        self.assertEqual(base_result.statistic, transposed_result.statistic)
        self.assertEqual(base_result.effect_size, transposed_result.effect_size)
        self.assertEqual(
            base_result.degrees_of_freedom,
            transposed_result.degrees_of_freedom,
        )

    def test_axis_permutations_are_bitwise_invariant(self):
        records = [
            ((0, 0, 0), 3),
            ((0, 0, 1), 4),
            ((0, 1, 0), 5),
            ((0, 1, 1), 7),
            ((1, 0, 0), 11),
            ((1, 0, 1), 13),
            ((1, 1, 0), 17),
            ((1, 1, 1), 19),
        ]
        base = SparseContingencyTable.from_records(records)
        base_result = analyze_table(base)
        for axis_order in itertools.permutations(range(3)):
            permuted_records = [
                (tuple(coord[axis] for axis in axis_order), count)
                for coord, count in records
            ]
            result = analyze_table(
                SparseContingencyTable.from_records(permuted_records)
            )
            self.assertEqual(base_result.statistic, result.statistic)
            self.assertEqual(base_result.effect_size, result.effect_size)
            self.assertEqual(
                base_result.degrees_of_freedom,
                result.degrees_of_freedom,
            )

    def test_integer_scaling_is_linear_and_effect_is_invariant(self):
        records = [
            ((0, 0), 7),
            ((0, 1), 11),
            ((1, 0), 13),
            ((1, 1), 17),
            ((2, 0), 19),
            ((2, 1), 23),
        ]
        base = SparseContingencyTable.from_records(records)
        base_result = analyze_table(base)
        for factor in (2, 7, 1000, 10**6):
            scaled = SparseContingencyTable.from_records(
                [(coord, count * factor) for coord, count in records]
            )
            result = analyze_table(scaled)
            self.assertAlmostEqual(
                result.statistic,
                base_result.statistic * factor,
                places=12,
            )
            self.assertEqual(result.effect_size, base_result.effect_size)
            self.assertEqual(
                result.degrees_of_freedom,
                base_result.degrees_of_freedom,
            )
            self.assertGreaterEqual(result.statistic, 0.0)
            self.assertGreaterEqual(result.effect_size, 0.0)
            self.assertLessEqual(result.effect_size, 1.0)

    def test_skewed_marginals_do_not_produce_negative_or_oversized_values(self):
        rows = 20
        cols = 12
        records = []
        for row in range(rows):
            for col in range(cols):
                records.append(((row, col), 1 + ((row * 31 + col * 17) % 23)))
        table = SparseContingencyTable.from_records(records)
        # Create a marginal ratio comfortably above one million.
        table.add((0, 0), 10**9)
        result = analyze_table(table)
        self.assertGreaterEqual(result.statistic, 0.0)
        self.assertGreaterEqual(result.effect_size, 0.0)
        self.assertLessEqual(result.effect_size, 1.0)

    def test_empty_negative_and_degenerate_statuses(self):
        empty = table_from_matrix([[0, 0], [0, 0]])
        empty_result = analyze_table(empty)
        self.assertEqual(empty_result.status, AnalysisStatus.EMPTY)
        self.assertEqual(empty_result.statistic, 0.0)
        self.assertEqual(empty_result.degrees_of_freedom, 0)

        negative = SparseContingencyTable(2)
        negative.add((0, 0), 4)
        negative.add((0, 1), -3)
        negative_result = analyze_table(negative)
        self.assertEqual(
            negative_result.status,
            AnalysisStatus.NEGATIVE_FREQUENCY,
        )
        self.assertEqual(negative_result.statistic, 0.0)

        degenerate = table_from_matrix([[5, 3, 9]])
        degenerate_result = analyze_table(degenerate)
        self.assertEqual(
            degenerate_result.status,
            AnalysisStatus.DEGENERATE,
        )
        self.assertEqual(degenerate_result.statistic, 0.0)
        self.assertEqual(degenerate_result.degrees_of_freedom, 0)

    def test_merge_accumulates_duplicates_and_declared_zero_levels(self):
        left = SparseContingencyTable(2, labels=[[0, 1, 2], [0, 1, 2]])
        left.add((0, 0), 3)
        left.add((0, 1), 5)
        right = SparseContingencyTable(2, labels=[[0, 1, 2], [0, 1, 2]])
        right.add((0, 0), 7)
        right.add((1, 1), 11)

        merged = left.merge(right)
        self.assertEqual(merged.count((0, 0)), 10)
        self.assertEqual(merged.count((0, 1)), 5)
        self.assertEqual(merged.count((1, 1)), 11)
        self.assertEqual(merged.shape, (3, 3))
        self.assertEqual(merged.total, 26)

    def test_streaming_constructor_accepts_coordinate_and_flat_records(self):
        coordinate_records = [((0, 0), 4), ((0, 1), 6), ((1, 0), 8)]
        flat_records = [(0, 0, 4), (0, 1, 6), (1, 0, 8)]
        first = SparseContingencyTable.from_records(iter(coordinate_records))
        second = SparseContingencyTable.from_records(iter(flat_records))
        self.assertEqual(first.cells, second.cells)

        coordinate_only = SparseContingencyTable.from_records([(0, 0), (1, 1)])
        self.assertEqual(coordinate_only.ndim, 2)
        self.assertEqual(coordinate_only.count((0, 0)), 1)
        self.assertEqual(coordinate_only.count((1, 1)), 1)

    def test_json_and_csv_statistics_export(self):
        table = table_from_matrix([[2, 5], [7, 3]])
        result = analyze_table(table)
        payload = result.to_json(indent=2)
        self.assertIn('"status": "ok"', payload)
        self.assertIn('"degrees_of_freedom": 1', payload)
        self.assertIn("cramers_v", payload)

        csv_text = export_statistics(table, format="csv")
        self.assertIn("status,statistic,degrees_of_freedom", csv_text)
        self.assertIn("ok,", csv_text)


if __name__ == "__main__":
    unittest.main()
