from __future__ import annotations

import itertools
import math
import random
import unittest

from sparse_bipartite import (
    NoPerfectMatchingError,
    ReferenceSparseBipartiteMatcher,
    SparseBipartiteMatcher,
)


def brute(matrix):
    rows = len(matrix)
    cols = len(matrix[0]) if rows else 0
    k = min(rows, cols)
    best = None
    if rows <= cols:
        for col_perm in itertools.permutations(range(cols), rows):
            total = 0.0
            valid = True
            for r, c in enumerate(col_perm):
                value = matrix[r][c]
                if value is None or not math.isfinite(value):
                    valid = False
                    break
                total += value
            if not valid:
                continue
            candidate = (total, list(range(rows)), list(col_perm))
            if best is None or candidate < best:
                best = candidate
    else:
        for row_subset in itertools.combinations(range(rows), cols):
            for col_perm in itertools.permutations(range(cols), cols):
                total = 0.0
                valid = True
                for r, c in zip(row_subset, col_perm):
                    value = matrix[r][c]
                    if value is None or not math.isfinite(value):
                        valid = False
                        break
                    total += value
                if not valid:
                    continue
                candidate = (total, list(row_subset), list(col_perm))
                if best is None or candidate < best:
                    best = candidate
    if best is None:
        raise NoPerfectMatchingError("none")
    return best[1], best[2], best[0]


class MatchingTests(unittest.TestCase):
    def make_matcher(self, cls, matrix):
        return cls.from_matrix(matrix)

    def check(self, matrix):
        expected = brute(matrix)
        compiled = SparseBipartiteMatcher.from_matrix(matrix).solve()
        reference = ReferenceSparseBipartiteMatcher.from_matrix(matrix).solve()
        self.assertEqual((compiled.row_ind, compiled.col_ind), expected[:2])
        self.assertAlmostEqual(compiled.total_cost, expected[2])
        self.assertEqual((reference.row_ind, reference.col_ind), expected[:2])
        self.assertAlmostEqual(reference.total_cost, expected[2])

    def test_rectangular_exhaustive_small(self):
        rng = random.Random(1)
        for rows in range(1, 5):
            for cols in range(1, 5):
                for _ in range(40):
                    matrix = []
                    for r in range(rows):
                        row = []
                        for c in range(cols):
                            if rng.random() < 0.2:
                                row.append(None)
                            else:
                                row.append(rng.randrange(0, 5))
                        matrix.append(row)
                    try:
                        self.check(matrix)
                    except NoPerfectMatchingError:
                        pass

    def test_ties(self):
        self.check([[0, 0], [0, 0]])
        self.check([[1, 0], [0, 1]])
        self.check([[0, 0, 0], [0, 0, 0]])
        self.check([[0, 0], [0, 0], [0, 0]])
        self.check([[1, 2], [1, 2], [2, 1], [2, 1]])

    def test_incremental(self):
        rng = random.Random(2)
        rows, cols = 30, 20
        matcher = SparseBipartiteMatcher(rows, cols)
        reference = ReferenceSparseBipartiteMatcher(rows, cols)
        for r in range(rows):
            for c in range(cols):
                value = rng.randrange(0, 100)
                matcher.set_cost(r, c, value)
                reference.set_cost(r, c, value)
        for _ in range(50):
            for _ in range(5):
                r, c = rng.randrange(rows), rng.randrange(cols)
                value = rng.randrange(0, 100)
                matcher.set_cost(r, c, value)
                reference.set_cost(r, c, value)
            got = matcher.solve()
            expected = reference.solve()
            self.assertEqual((got.row_ind, got.col_ind), (expected.row_ind, expected.col_ind))
            self.assertAlmostEqual(got.total_cost, expected.total_cost)

    def test_infeasible(self):
        matcher = SparseBipartiteMatcher(3, 3, edges=[(0, 0, 1), (1, 1, 1)])
        with self.assertRaises(NoPerfectMatchingError):
            matcher.solve()


if __name__ == "__main__":
    unittest.main()
